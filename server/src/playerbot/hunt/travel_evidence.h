#ifndef FS_PLAYERBOTHUNTTRAVELEVIDENCE_H
#define FS_PLAYERBOTHUNTTRAVELEVIDENCE_H

#include "playerbot/hunt/travel_policy.h"
#include "playerbot/hunt/route_selection.h"
#include "playerbot/nav/route_changes.h"
#include "playerbot/nav/navigation_runtime.h"
#include "playerbot/nav/travel_safety.h"

#include <map>
#include <memory>
#include <tuple>

namespace playerbot {

// Completed route facts only; no search frontier or live engine pointers. The
// watch covers all detailed connections, not just the executable first paid leg.
struct PlayerBotHuntTravelEvidence {
	using Actor = std::tuple<uint32_t, int32_t, int32_t, int32_t, int32_t, int32_t, float,
	                         uint64_t, bool, bool, bool, bool, uint32_t, uint32_t, bool,
	                         uint64_t, uint32_t, uint32_t, Position, int32_t, bool,
	                         bool, int32_t, int32_t, uint32_t, uint32_t>;
	using Offer = std::tuple<uint32_t, Position, Position, uint32_t, uint32_t, bool, std::vector<std::string>>;
	Position source, destination;
	Actor actor;
	std::string travelSafetyIdentity; // Raid/planning epoch, not the observation cache key.
	std::string observationIdentity;
	std::shared_ptr<const PlayerBotTravelRouteExposure> travelExposure;
	uint64_t topologyGeneration = 0, riskRevision = 0, transportReserve = 0;
	PlayerBotNavigationRiskProfile risk;
	PlayerBotRouteChanges::Watch watch;
	// Execution depends on the chosen first leg, not explored alternatives.
	PlayerBotRouteChanges::Watch executionWatch;
	int32_t executionStepSpeed = 0;
	std::vector<Offer> offers;
	PlayerBotHuntProviderValidation providers;
	bool paid = false, walkingOnly = false;
	enum class Exit { None, Depot, Supplier };
	Exit exit = Exit::None;
	uint16_t supplyItemId = 0;

	bool validContext(Position from, Position to, const Actor& liveActor, uint64_t topology,
	                  uint64_t revision, const PlayerBotNavigationRiskProfile& liveRisk) {
		return source == from && destination == to && actor == liveActor && topologyGeneration == topology &&
		    riskRevision == revision && risk.healthLossCost == liveRisk.healthLossCost &&
		    risk.maximumRouteHealthLoss == liveRisk.maximumRouteHealthLoss &&
		    risk.maximumHealthLossPerSecond == liveRisk.maximumHealthLossPerSecond && watch.valid();
	}
	void retainExecutionLeg(const PlayerBotNavigationRoutePlan& route, int32_t stepSpeed) {
		executionStepSpeed = stepSpeed;
		executionWatch = watch;
		executionWatch.tiles.clear();
		executionWatch.imports.clear();
		PlayerBotRouteChanges::Scope execution(executionWatch);
		PlayerBotRouteChanges::read(source);
		for (const auto& step : route.steps) {
			PlayerBotRouteChanges::read(step.target);
			PlayerBotRouteChanges::read(step.expectedPosition);
		}
	}
	const char* executionContextChange(Actor liveActor, int32_t liveStepSpeed, uint64_t topology,
	                                   uint64_t revision, const PlayerBotNavigationRiskProfile& liveRisk) {
		// Position advances normally; these durations also change with the
		// ground under the actor. Actual speed remains a material risk fact.
		std::get<12>(liveActor) = std::get<12>(actor);
		std::get<13>(liveActor) = std::get<13>(actor);
		std::get<18>(liveActor) = std::get<18>(actor);
		if (actor != liveActor) return "actor_facts_changed";
		if (executionStepSpeed != liveStepSpeed) return "actor_speed_changed";
		if (topologyGeneration != topology) return "topology_changed";
		if (riskRevision != revision || risk != liveRisk) return "risk_changed";
		if (!executionWatch.valid()) return "execution_world_changed";
		return nullptr;
	}
	// Canonically sorted by provider ID and offer semantics. Provider motion
	// within talking range is allowed, but used anchors never drift.
	bool validOffers(const std::vector<Offer>& liveOffers) {
		if (!paid) return true;
		std::map<uint32_t, Position> live;
		for (const auto& offer : liveOffers) live[std::get<0>(offer)] = std::get<1>(offer);
		auto semantics = liveOffers;
		if (semantics.size() == offers.size()) {
			for (size_t i = 0; i < semantics.size(); ++i) std::get<1>(semantics[i]) = std::get<1>(offers[i]);
		}
		return semantics == offers && providers.update(live);
	}
};

// Exactly the successful legs required by one candidate. A restarted request
// replaces its proof; rejected alternatives and abandoned work are never merged.
struct PlayerBotHuntRouteEvidence {
	std::shared_ptr<PlayerBotHuntTravelEvidence> outbound, depot;
	std::map<uint16_t, std::shared_ptr<PlayerBotHuntTravelEvidence>> suppliers;

	void accept(PlayerBotHuntRouteStage stage, bool accepted,
	            std::shared_ptr<PlayerBotHuntTravelEvidence> completed, uint16_t supplyItemId = 0) {
		if (!accepted) return;
		if (stage == PlayerBotHuntRouteStage::Supplier) {
			// A missing endpoint proof must invalidate this leg, not reuse an
			// earlier supplier's proof. Retried requests replace only their item.
			suppliers[supplyItemId] = std::move(completed);
			return;
		}
		if (!completed) return;
		switch (stage) {
			case PlayerBotHuntRouteStage::Outbound: outbound = std::move(completed); break;
			case PlayerBotHuntRouteStage::Depot: depot = std::move(completed); break;
			default: break;
		}
	}
	template<class Validate>
	bool valid(Validate validate) {
		if (!outbound || !depot || !validate(*outbound) || !validate(*depot)) return false;
		for (auto& [itemId, supplier] : suppliers) {
			(void)itemId;
			if (!supplier || !validate(*supplier)) return false;
		}
		return true;
	}
};

} // namespace playerbot

#endif
