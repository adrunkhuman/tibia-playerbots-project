#include "otpch.h"
#include "playerbot/core/controller.h"
#include "gameclock.h"
#include "playerbot/progression/npc_capabilities.h"
#include "playerbot/hunt/walk.h"
#include <cstring>
#include <iomanip>
#include "playerbot/nav/route_changes.h"
#include "playerbot/nav/transport_search.h"
#include "playerbot/nav/transport_segment_cache.h"
#include "playerbot/hunt/travel_policy.h"
#include "playerbot/hunt/travel_evidence.h"
#include "groups.h"
#include "guild.h"
#include "house.h"


namespace playerbot {

namespace {
	constexpr uint16_t shovelToolItemId = 2554;
	constexpr uint64_t localNodesPerTurn = 512;
	constexpr uint32_t graphOperationsPerTurn = 1024;
	constexpr std::chrono::milliseconds graphSliceTime(8);
	using OfferFact = PlayerBotHuntTravelEvidence::Offer;
	using ActorFact = PlayerBotHuntTravelEvidence::Actor;

	ActorFact actorFacts(Player& player, const PlayerBotCombatProfile& combat, bool rope, bool shovel) {
		return {combat.level, combat.maximumHealth, combat.armor, combat.defense, combat.attack,
		    combat.attackSkill, combat.attackFactor, player.getMoney() + player.getBankBalance(),
		    player.isPremium(), player.isPzLocked(), rope, shovel,
		    player.getStepDuration(), player.getStepDuration(DIRECTION_NORTHEAST), player.getGroup() && player.getGroup()->access,
		    player.getGroup() ? player.getGroup()->flags : 0, player.getGuild() ? player.getGuild()->getId() : 0,
		    player.getGuildRank() ? player.getGuildRank()->id : 0, player.getPosition(), combat.hitChance,
		    combat.blockedByShield, combat.magicWeapon, combat.magicMinDamage, combat.magicMaxDamage,
		    combat.magicManaCost, combat.magicCombatType};
	}

	using UnavailableOffers = std::map<std::pair<uint32_t, Position>, GameClock::time_point>;
	const std::vector<Npc*>& cachedTravelNpcs() {
		static uint64_t cachedGeneration = std::numeric_limits<uint64_t>::max();
		static std::vector<Npc*> travelNpcs;
		const uint64_t generation = g_game.getNpcGeneration();
		if (cachedGeneration != generation) {
			travelNpcs.clear();
			for (const auto& entry : g_game.getNpcs()) {
				Npc* npc = entry.second;
				if (npc && !npc->getTravelOffers().empty()) {
					travelNpcs.push_back(npc);
				}
			}
			cachedGeneration = generation;
		}
		return travelNpcs;
	}

	std::vector<OfferFact> offerFacts(Player& player, Position source, uint64_t money, bool walkingOnly,
	                                  const UnavailableOffers& unavailableOffers) {
		std::vector<OfferFact> offers;
		if (!walkingOnly && !player.isPzLocked()) {
			const auto now = GameClock::now();
			const bool hasUnavailable = !unavailableOffers.empty();
			for (Npc* npc : cachedTravelNpcs()) {
				if (!playerBotNpcHasCapability(*npc, PlayerBotNpcCapability::Travel)) continue;
				const uint32_t npcId = npc->getID();
				const Position npcPos = npc->getPosition();
				for (const auto& offer : npc->getTravelOffers()) {
					if (!playerBotNpcTravelOfferEligible(player.getLevel(), player.isPremium(), money, offer.level,
					    offer.premium, offer.price, offer.hasOpaqueCondition, offer.hasOpaqueAction) || offer.destination == source) continue;
					if (hasUnavailable) {
						const auto unavailable = unavailableOffers.find({npcId, offer.destination});
						if (unavailable != unavailableOffers.end() && unavailable->second > now) continue;
					}
					offers.emplace_back(npcId, npcPos, offer.destination, offer.price, offer.level,
					                    offer.premium, offer.dialogue);
				}
			}
		}
		std::sort(offers.begin(), offers.end());
		return offers;
	}

	bool safe(const PlayerBotNavigationRoutePlan& p, const PlayerBotNavigationRiskProfile& risk) {
		return p.metrics.result == PlayerBotNavigationResult::Reached &&
		       playerBotNavigationRiskAccepts(risk, p.metrics.dangerCost, p.metrics.maximumHealthLossPerSecond);
	}
	double cost(const PlayerBotNavigationRoutePlan& p, bool sellEconomy) {
		return playerBotTransportRouteCost(p.metrics.estimatedTravelSeconds, p.metrics.fare, p.metrics.dangerCost, sellEconomy);
	}

	bool playerHasHouseAccess(const Player& player) {
		for (const auto& entry : g_game.map.houses.getHouses()) {
			House* house = entry.second;
			if (house && house->isInvited(&player)) return true;
		}
		return false;
	}

	PlayerBotTransportDefinitiveCache& definitiveTransportSegments() {
		static PlayerBotTransportDefinitiveCache shared;
		return shared;
	}

	PlayerBotAsyncWalkContext buildAsyncWalkContext(
	    const Player& player, const PlayerBotCombatProfile& combat, bool rope, bool shovel,
	    uint64_t riskRevision, std::shared_ptr<const PlayerBotTravelDangerField> dynamicField)
	{
		PlayerBotAsyncWalkContext ctx;
		ctx.actor.level = player.getLevel();
		ctx.actor.stepSpeed = static_cast<const Creature&>(player).getStepSpeed();
		ctx.actor.cardinalStepMs = player.getStepDuration(DIRECTION_NORTH);
		ctx.actor.diagonalStepMs = player.getStepDuration(DIRECTION_NORTHEAST);
		ctx.actor.actionMs = static_cast<uint32_t>(std::max<int32_t>(0, g_config.getNumber(ConfigManager::ACTIONS_DELAY_INTERVAL)));
		ctx.actor.exActionMs = static_cast<uint32_t>(std::max<int32_t>(0, g_config.getNumber(ConfigManager::EX_ACTIONS_DELAY_INTERVAL)));
		ctx.actor.canUseRope = rope;
		ctx.actor.canUseShovel = shovel;
		ctx.actor.pzLocked = player.isPzLocked();
		if (const Tile* curTile = player.getTile()) {
			ctx.actor.sourceInPvpZone = curTile->hasFlag(TILESTATE_PVPZONE);
			ctx.actor.sourceInNoPvpZone = curTile->hasFlag(TILESTATE_NOPVPZONE);
			ctx.actor.sourceInProtectionZone = curTile->hasFlag(TILESTATE_PROTECTIONZONE);
		}
		ctx.nav = PlayerBotNavSnapshot::current(g_game.map);
		ctx.graph = PlayerBotTopology::instance().snapshotGraph();
		ctx.danger = PlayerBotHuntRegionAdapter::workerDangerSnapshot(combat, std::move(dynamicField));
		ctx.riskRevision = riskRevision;
		return ctx;
	}
}

// One pending selector request, including all walking/transport frontiers.
// Destroying this value cancels it; there is no callback, event, or live pointer.
struct PlayerBotHuntTravelWork {
	uint64_t pass = 0, revision = 0, sequence = 0, topologyGeneration = 0, riskRevision = 0;
	Position source, destination;
	std::vector<Position> destinations;
	std::set<Position> blockedPositions;
	ActorFact actor;
	std::vector<OfferFact> offers;
	PlayerBotRouteChanges::Watch watch;
	PlayerBotNavigationCostPolicy policy;
	PlayerBotNavigationRiskProfile riskProfile;
	std::string travelSafetyIdentity;
	PlayerBotNavigationRoutePlan walking;
	std::unique_ptr<PlayerBotHuntWalkSearch> local;
	PlayerBotRouteChanges::Watch localWatch;
	std::string localDefinitiveKey, localPassKey;
	uint64_t localAllowance = 0;
	bool localNeedsPath = false;
	std::string profile, transportCachePrefix;
	std::chrono::steady_clock::duration connectionTime{};
	// Connections that expanded no tiles, by fallback reason. The first of each
	// is logged; slice counters cover the rest.
	std::set<std::string> trivialConnections;
	bool walkingDone = false;
	std::vector<Position> states;
	std::vector<uint32_t> providers;
	PlayerBotHuntProviderValidation providerValidation;
	PlayerBotHuntRequestRestartBudget restartBudget;
	std::unique_ptr<PlayerBotTransportSearch> transport;
	uint64_t npcNodes = 0;
	uint64_t transportReserve = 0;
	bool sellEconomy = false;
	bool walkingOnly = false;
	bool preferSafeWalking = false;

	// Whole-request off-thread travel solver state (replaces per-connection wakeups).
	std::shared_ptr<PlayerBotAsyncTravelJob> asyncTravelJob;
	uint32_t asyncTravelHorizonMs = 150;
	uint8_t asyncTravelRetries = 0;
	bool asyncTravelFallback = false;

	~PlayerBotHuntTravelWork() {
		if (asyncTravelJob) asyncTravelJob->cancelled.store(true, std::memory_order_release);
	}

	bool sameRequest(const PlayerBotHuntRouteRequest& r, Position from, uint64_t reserve, bool sell,
	                 const PlayerBotNavigationRiskProfile& risk) const {
		return pass == r.planningPass && revision == r.scoringRevision && sequence == r.sequence &&
		       source == from && destination == r.to && destinations == (r.destinations.empty() ? std::vector<Position>{r.to} : r.destinations) && transportReserve == reserve && sellEconomy == sell &&
		       walkingOnly == r.walkingOnly && preferSafeWalking == r.preferSafeWalking && blockedPositions == r.blockedPositions &&
		       riskProfile.healthLossCost == risk.healthLossCost &&
		       riskProfile.maximumRouteHealthLoss == risk.maximumRouteHealthLoss &&
		       riskProfile.maximumHealthLossPerSecond == risk.maximumHealthLossPerSecond;
	}

	void resetLocal() {
		local.reset();
		localWatch = {};
		localDefinitiveKey.clear();
		localPassKey.clear();
		localAllowance = 0;
		localNeedsPath = false;
	}

	void beginTransport(uint64_t money) {
		resetLocal();
		providers.clear();
		std::map<uint32_t, Position> live;
		for (const auto& offer : offers) live[std::get<0>(offer)] = std::get<1>(offer);
		providerValidation.reset(live);
		states.clear();
		states.reserve(offers.size() + 1);
		states.push_back(source);
		auto packPosKey = [](const Position& p) -> uint64_t {
			return (static_cast<uint64_t>(p.z) << 32) | (static_cast<uint64_t>(p.x) << 16) | p.y;
		};
		std::unordered_map<uint64_t, size_t> indices;
		indices.reserve(offers.size() + 1);
		indices.emplace(packPosKey(source), 0);
		std::unordered_map<uint32_t, size_t> connections;
		connections.reserve(offers.size());
		std::vector<PlayerBotTransportSearch::Offer> graph;
		graph.reserve(offers.size());
		std::vector<Position> providerPositions;
		providerPositions.reserve(offers.size());
		// Geometry only schedules graph work. Boats and portals can cross the
		// map instantly, so this estimate must never enter a cost bound.
		const auto rank = [&](Position p) {
			return double(std::max(Position::getDistanceX(p, destination), Position::getDistanceY(p, destination)));
		};
		for (const auto& offer : offers) {
			const auto [npc, position, to, fare, level, premium, dialogue] = offer;
			(void)level; (void)premium; (void)dialogue;
			const uint64_t toKey = packPosKey(to);
			auto [toIt, toInserted] = indices.emplace(toKey, states.size());
			if (toInserted) states.push_back(to);
			auto [connIt, connInserted] = connections.emplace(npc, providers.size());
			if (connInserted) {
				providers.push_back(npc);
				providerPositions.push_back(position);
			}
			graph.push_back({connIt->second, toIt->second, fare, rank(to)});
		}
		std::optional<PlayerBotTransportSearch::Label> incumbent;
		if (safe(walking, riskProfile)) {
			incumbent.emplace();
			incumbent->cost = cost(walking, sellEconomy);
			incumbent->seconds = walking.metrics.estimatedTravelSeconds;
			incumbent->danger = walking.metrics.dangerCost;
			incumbent->peak = walking.metrics.maximumHealthLossPerSecond;
		}
		std::vector<double> stateRanks;
		stateRanks.reserve(states.size());
		for (const auto& state : states) stateRanks.push_back(rank(state));
		transport = std::make_unique<PlayerBotTransportSearch>(states.size(), std::move(graph), money, incumbent,
		    std::move(stateRanks), states, std::move(providerPositions), sellEconomy, riskProfile);
	}
};

bool PlayerBotController::huntTravelExitValid(Player& player, const PlayerBotHuntTravelEvidence& evidence) const
{
	using Exit = PlayerBotHuntTravelEvidence::Exit;
	if (evidence.exit == Exit::None) return true;
	const Position approach = evidence.destination;
	if (!playerBotStableApproachTile(g_game.map.getTile(approach), player)) return false;
	if (evidence.exit == Exit::Depot) {
		for (const auto& [depotId, lockers] : g_game.map.getDepotLockerPositions()) {
			for (const Position& locker : lockers) {
				if (locker == approach || !Position::areInRange<1, 1, 0>(locker, approach)) continue;
				uint16_t itemId = 0;
				if (findDepotLocker(locker, depotId, itemId)) return true;
			}
		}
		return false;
	}
	const uint16_t itemId = evidence.supplyItemId ? evidence.supplyItemId : recoveryPotionItemId(player.getVocationId());
	for (const auto& [id, npc] : g_game.getNpcs()) {
		(void)id;
		if (!npc || !playerBotNpcHasCapability(*npc, PlayerBotNpcCapability::Shop) ||
		    npc->getPosition() == approach || !Position::areInRange<3, 3, 0>(npc->getPosition(), approach)) continue;
		if (std::any_of(npc->getShopOffers().begin(), npc->getShopOffers().end(), [itemId](const ShopInfo& offer) {
			return offer.itemId == itemId && offer.buyPrice != 0;
		})) return true;
	}
	return false;
}

bool PlayerBotController::huntTravelEvidenceValid(Player& player, const Position& source,
    const Position& destination, PlayerBotHuntTravelEvidence& evidence)
{
	const auto combat = cachedCombatProfile(player);
	const bool rope = g_game.findItemOfType(&player, ropeItemId, true) != nullptr;
	const bool shovel = g_game.findItemOfType(&player, shovelToolItemId, true) != nullptr;
	if (evidence.travelSafetyIdentity != travelSafety.planningIdentity()) return false;
	if (evidence.observationIdentity != travelSafety.safetyIdentity() && evidence.travelExposure &&
	    evidence.travelExposure->refreshed(*travelSafety.dangerField(combat)).transientRiskRejected) return false;
	if (!evidence.validContext(source, destination, actorFacts(player, combat, rope, shovel),
	    PlayerBotTopology::instance().generation(), PlayerBotHuntRegionPlanner::getCacheRevision(), riskProfile)) return false;
	if (evidence.paid && !evidence.validOffers(offerFacts(player, source, playerBotHuntTransportFunds(
	    player.getMoney() + player.getBankBalance(), evidence.transportReserve), evidence.walkingOnly, unavailableTravelOffers))) return false;
	if (!huntTravelExitValid(player, evidence)) return false;
	PlayerBotRouteChanges::absorb(evidence.watch);
	return true;
}

const char* PlayerBotController::trainerTravelExecutionChange(Player& player, PlayerBotHuntTravelEvidence& evidence)
{
	const auto combat = cachedCombatProfile(player);
	const bool rope = g_game.findItemOfType(&player, ropeItemId, true) != nullptr;
	const bool shovel = g_game.findItemOfType(&player, shovelToolItemId, true) != nullptr;
	if (evidence.travelSafetyIdentity != travelSafety.planningIdentity()) return "travel_threat_changed";
	if (evidence.observationIdentity != travelSafety.safetyIdentity() && evidence.travelExposure &&
	    evidence.travelExposure->refreshed(*travelSafety.dangerField(combat)).transientRiskRejected) return "travel_threat_changed";
	return evidence.executionContextChange(actorFacts(player, combat, rope, shovel), static_cast<const Creature&>(player).getStepSpeed(),
	    PlayerBotTopology::instance().generation(), PlayerBotHuntRegionPlanner::getCacheRevision(), riskProfile);
}

std::optional<PlayerBotNavigationRoutePlan> PlayerBotController::advanceHuntTravelRoute(
	Player& player, const PlayerBotHuntRouteRequest& request, const Position& source, PlayerBotHuntRouteTiming& timing,
	uint64_t transportReserve, bool sellEconomy, PlayerBotNavigationRoutePlan* walkingAlternative,
	std::shared_ptr<PlayerBotHuntTravelEvidence>* completedEvidence,
	const PlayerBotNavigationRiskProfile* riskOverride)
{
	// All request, cache, search, and acceptance dependencies use one policy.
	const PlayerBotNavigationRiskProfile& riskProfile = riskOverride ? *riskOverride : this->riskProfile;
	if (completedEvidence) completedEvidence->reset();
	const auto began = std::chrono::steady_clock::now();
	timing.requestSequence = request.sequence;
	const auto combat = request.combat ? *request.combat : cachedCombatProfile(player);
	const bool rope = g_game.findItemOfType(&player, playerbot::ropeItemId, true) != nullptr;
	const bool shovel = g_game.findItemOfType(&player, shovelToolItemId, true) != nullptr;
	const uint64_t funds = player.getMoney() + player.getBankBalance();
	const uint64_t money = playerBotHuntTransportFunds(funds, transportReserve);
	timing.transportSpendableFunds = money;
	const ActorFact actor = actorFacts(player, combat, rope, shovel);
	const uint64_t generation = PlayerBotTopology::instance().generation();
	const uint64_t riskRevision = PlayerBotHuntRegionPlanner::getCacheRevision();
	const std::string safetyIdentity = travelSafety.planningIdentity();
	const bool sameRequest = huntTravelWork && huntTravelWork->sameRequest(request, source, transportReserve, sellEconomy, riskProfile);
	const auto journalReason = sameRequest ? huntTravelWork->watch.check() : PlayerBotRouteChanges::Reason::None;
	const char* invalidationReason = !sameRequest ? "request" :
	    huntTravelWork->travelSafetyIdentity != safetyIdentity ? "travel_threat" :
	    huntTravelWork->actor != actor ? "actor" :
	    huntTravelWork->topologyGeneration != generation ? "topology" :
	    huntTravelWork->riskRevision != riskRevision ? "risk" :
	    PlayerBotRouteChanges::reasonName(journalReason);
	const bool reuse = sameRequest && huntTravelWork->travelSafetyIdentity == safetyIdentity && huntTravelWork->actor == actor &&
	    huntTravelWork->topologyGeneration == generation && huntTravelWork->riskRevision == riskRevision &&
	    journalReason == PlayerBotRouteChanges::Reason::None;
	if (!reuse) {
		PlayerBotHuntRequestRestartBudget restartBudget;
		if (sameRequest) {
			++timing.invalidations;
			timing.invalidationReason = invalidationReason;
			timing.invalidationCause = PlayerBotRouteChanges::causeName(huntTravelWork->watch.changedCause);
			timing.invalidationChangedTile = huntTravelWork->watch.changedTile;
			timing.invalidationJournalDelta = huntTravelWork->watch.delta;
			timing.invalidationWatchedTiles = huntTravelWork->watch.tiles.size();
			restartBudget = huntTravelWork->restartBudget;
			if (!restartBudget.retry()) {
				++timing.requestRestartLimits;
				huntTravelWork.reset();
				PlayerBotNavigationRoutePlan unknown;
				unknown.metrics.attempted = true;
				unknown.metrics.result = PlayerBotNavigationResult::NodeLimit;
				return unknown;
			}
		}
		huntTravelWork = std::make_shared<PlayerBotHuntTravelWork>();
		auto& w = *huntTravelWork;
		w.pass = request.planningPass; w.revision = request.scoringRevision; w.sequence = request.sequence;
		w.source = source; w.destination = request.to;
		w.destinations = request.destinations.empty() ? std::vector<Position>{request.to} : request.destinations;
		w.blockedPositions = request.blockedPositions;
		w.transportReserve = transportReserve; w.sellEconomy = sellEconomy;
		w.walkingOnly = request.walkingOnly; w.preferSafeWalking = request.preferSafeWalking;
		w.actor = actor; w.topologyGeneration = generation;
		auto profile = actor;
		std::get<7>(profile) = 0; // Money does not change a walking connection.
		std::get<18>(profile) = Position{};
		std::ostringstream key;
		key << std::setprecision(17);
		std::apply([&](const auto&... fields) { ((key << fields << ';'), ...); }, profile);
		w.travelSafetyIdentity = safetyIdentity;
		// Bots with no private travel threats or house access share static
		// walking/transport caches across identical capability profiles.
		const std::string obsSafety = travelSafety.safetyIdentity();
		const bool shareAcrossBots = obsSafety.empty() && !hasHouseAccess(player);
		w.profile = key.str() + ";safety:" + (shareAcrossBots ? std::string("shared:0") : safetyIdentity + ":" + obsSafety);
		w.restartBudget = restartBudget;
		w.riskRevision = riskRevision;
		w.policy = navigationCostPolicy(player, request.combat ? &*request.combat : nullptr);
		w.policy.risk = riskProfile;
		w.riskProfile = riskProfile;
		w.transportCachePrefix = playerBotTransportSegmentContextPrefix(
		    w.profile, w.blockedPositions, w.riskProfile, shareAcrossBots ? 0u : player.getGUID(),
		    player.getVocationId(), static_cast<const Creature&>(player).getStepSpeed(),
		    w.topologyGeneration, w.riskRevision);
		w.walking.metrics.attempted = true;
		w.walking.metrics.result = PlayerBotNavigationResult::Reached;
		w.walking.metrics.waypoint = request.to;
		++timing.attempts;
	}
	const auto work = huntTravelWork; // Keep the scoped tile observer alive through return.
	auto& w = *work;
	auto refreshRoute = [&](PlayerBotNavigationRoutePlan& route) -> std::shared_ptr<PlayerBotTravelRouteExposure> {
		if (!safe(route, riskProfile)) return nullptr;
		auto exposure = std::make_shared<PlayerBotTravelRouteExposure>(PlayerBotTravelSafetyCoordinator::routeExposure(player, source, route, w.policy));
		const auto refreshed = exposure->refreshed(*travelSafety.dangerField(combat));
		auto livePolicy = navigationCostPolicy(player, &combat);
		livePolicy.risk = riskProfile;
		const auto transient = playerBotNavigationTransientRouteRisk(livePolicy, route.steps,
		    [&](const PlayerBotNavigationStep& step) { return step.action == PlayerBotNavigationAction::Move ?
		        player.getStepDuration(step.direction) : 1000u; });
		if (refreshed.transientRiskRejected || transient.transientRiskRejected) {
			route.metrics.result = PlayerBotNavigationResult::RiskRejected;
			route.metrics.transientRiskRejected = true;
			route.metrics.dangerCost = std::max(refreshed.dangerCost, transient.dangerCost);
			route.metrics.maximumHealthLossPerSecond = std::max(refreshed.maximumHealthLossPerSecond, transient.maximumHealthLossPerSecond);
			return nullptr;
		}
		route.metrics.dangerCost = refreshed.dangerCost;
		route.metrics.maximumHealthLossPerSecond = refreshed.maximumHealthLossPerSecond;
		return exposure;
	};
	auto retainEvidence = [&](PlayerBotNavigationRoutePlan& route,
	                          const PlayerBotRouteChanges::TileSet* asyncWatched = nullptr) {
		auto exposure = refreshRoute(route);
		if (!exposure) return;
		if (asyncWatched) PlayerBotRouteChanges::absorbTiles(*asyncWatched);
		auto evidence = std::make_shared<PlayerBotHuntTravelEvidence>();
		evidence->source = w.source; evidence->destination = w.destination;
		evidence->actor = w.actor; evidence->topologyGeneration = w.topologyGeneration;
		evidence->riskRevision = w.riskRevision; evidence->transportReserve = w.transportReserve;
		evidence->risk = w.riskProfile; evidence->watch = w.watch;
		evidence->travelSafetyIdentity = w.travelSafetyIdentity;
		evidence->observationIdentity = travelSafety.safetyIdentity();
		evidence->travelExposure = std::move(exposure);
		evidence->retainExecutionLeg(route, static_cast<const Creature&>(player).getStepSpeed());
		evidence->paid = route.metrics.firstNpcTravelOffer.has_value();
		evidence->walkingOnly = w.walkingOnly;
		if (evidence->paid) { evidence->offers = w.offers; evidence->providers = w.providerValidation; }
		lastCompletedTravelEvidence = evidence;
		if (completedEvidence) *completedEvidence = std::move(evidence);
	};
	if (w.transport) {
		const auto offers = offerFacts(player, source, money, request.walkingOnly, unavailableTravelOffers);
		std::map<uint32_t, Position> live;
		for (const auto& offer : offers) live[std::get<0>(offer)] = std::get<1>(offer);
		// Compare offer semantics separately from positions. Canonical order is
		// NPC ID first, so movement does not reorder a provider's offers.
		auto semantics = offers;
		if (semantics.size() == w.offers.size()) {
			for (size_t i = 0; i < semantics.size(); ++i) std::get<1>(semantics[i]) = std::get<1>(w.offers[i]);
		}
		if (semantics != w.offers || !w.providerValidation.update(live)) {
			++timing.invalidations;
			if (!w.providerValidation.restartAllowed()) {
				++timing.transportRestartLimits;
				// No stale paid result can escape. Walking remains usable if safe;
				// otherwise this is incomplete evidence, never unreachability.
				auto result = std::move(w.walking);
				result.metrics.result = playerBotHuntAggregateRouteResult(result.metrics.result,
				    result.metrics.dangerCost, result.metrics.maximumHealthLossPerSecond, true, riskProfile);
				retainEvidence(result);
				huntTravelWork.reset();
				return result;
			}
			++timing.transportRestarts;
			w.offers = offers;
			w.beginTransport(money);
		}
	}
	PlayerBotRouteChanges::Scope watch(w.watch);
	PlayerBotRouteChanges::read(player.getPosition()); // PZ checks also read the actor's current tile.
	const auto& policy = w.policy;
	w.walking.metrics.dangerAware = policy.enabled();
	// This necessary condition applies to every route, including NPC travel.
	// Keep explicit endpoint evidence instead of an empty failed-plan summary.
	auto rejectedEndpoints = [&](Position from, const std::vector<Position>& targets, const char* kind) {
		const auto peak = playerBotNavigationRejectedEndpointPeak(from, PlayerBotNavigationGoal::anyOf(targets),
		    riskProfile.maximumHealthLossPerSecond, [&](Position p) { return policy.dangerAt(p); });
		if (!peak) return peak;
		++timing.riskRejects;
		// Keep one explicit record per (request, kind); slice counters retain totals.
		if (!w.trivialConnections.emplace(std::string("endpoint_peak_danger:") + kind).second) return peak;
		std::ostringstream fields;
		fields << std::setprecision(17) << "\"planning_pass\":" << w.pass << ",\"scoring_revision\":" << w.revision
		       << ",\"request_sequence\":" << w.sequence << ",\"kind\":\"" << kind << "\""
		       << ",\"from\":{\"x\":" << from.x << ",\"y\":" << from.y << ",\"z\":" << unsigned(from.z) << "}"
		       << ",\"result\":\"risk_rejected\",\"fallback_reason\":\"endpoint_peak_danger\",\"expanded_nodes\":0"
		       << ",\"endpoint_minimum_peak\":" << *peak << ",\"maximum_peak\":" << riskProfile.maximumHealthLossPerSecond
		       << ",\"requested_target_count\":" << targets.size() << ",\"requested_targets\":[";
		for (size_t i = 0; i < std::min<size_t>(targets.size(), 8); ++i) {
			if (i) fields << ',';
			fields << "{\"x\":" << targets[i].x << ",\"y\":" << targets[i].y << ",\"z\":" << unsigned(targets[i].z) << '}';
		}
		fields << ']';
		emit("hunt_route_connection", player.getPosition(), fields.str());
		return peak;
	};
	if (!w.walkingDone && !w.local) {
		if (const auto peak = rejectedEndpoints(source, w.destinations, "walking")) {
			w.walking.metrics.result = PlayerBotNavigationResult::RiskRejected;
			w.walking.metrics.maximumHealthLossPerSecond = *peak;
			w.walking.metrics.transientRiskRejected = policy.transientHealthLossPerSecond &&
			    playerBotNavigationRejectedEndpointPeak(source, PlayerBotNavigationGoal::anyOf(w.destinations),
			        riskProfile.maximumHealthLossPerSecond, policy.transientHealthLossPerSecond).has_value();
			if (walkingAlternative) *walkingAlternative = w.walking;
			PlayerBotNavigationRoutePlan rejected = std::move(w.walking);
			huntTravelWork.reset();
			return rejected;
		}
	}
	uint64_t localBudget = localNodesPerTurn;
	std::optional<PlayerBotAsyncWalkContext> asyncCtx;
	auto getAsyncCtx = [&]() -> const PlayerBotAsyncWalkContext* {
		if (!PlayerBotPlanningPool::instance().enabled() || hasHouseAccess(player)) return nullptr;
		if (!asyncCtx) {
			asyncCtx = buildAsyncWalkContext(player, combat, rope, shovel, riskRevision, travelSafety.dangerField(combat));
		}
		return &*asyncCtx;
	};

	// Whole-request async travel solver: runs walking + full NPC transport search
	// in a single worker job.
	if (!w.walkingDone && !w.local && !w.asyncTravelFallback &&
	    PlayerBotPlanningPool::instance().enabled() && !hasHouseAccess(player)) {
		auto paidOfferStillValid = [&](const PlayerBotAsyncTravelResult& res,
		                               const std::vector<OfferFact>& savedOffers,
		                               const std::vector<OfferFact>& liveOffers) -> bool {
			if (!res.hasPaid) return true;
			if (res.paidFirstOfferIndex >= savedOffers.size()) return false;
			const auto& sel = savedOffers[res.paidFirstOfferIndex];
			const Position arrival = res.paidFirstLegSteps.empty() ? source : res.paidFirstLegSteps.back().expectedPosition;
			for (const auto& live : liveOffers) {
				if (std::get<0>(live) == std::get<0>(sel) &&
				    std::get<2>(live) == std::get<2>(sel) &&
				    std::get<3>(live) == std::get<3>(sel) &&
				    std::get<4>(live) == std::get<4>(sel) &&
				    std::get<5>(live) == std::get<5>(sel) &&
				    std::get<6>(live) == std::get<6>(sel) &&
				    Position::areInRange<1, 1, 0>(arrival, std::get<1>(live)) &&
				    arrival != std::get<1>(live)) {
					return true;
				}
			}
			return false;
		};

		auto emitTravelLogs = [&](const std::vector<PlayerBotAsyncTravelConnectionLog>& logs) {
			for (const auto& log : logs) {
				std::ostringstream fields;
				if (log.endpointPeakRejected) {
					fields << std::setprecision(17) << "\"planning_pass\":" << w.pass << ",\"scoring_revision\":" << w.revision
					       << ",\"request_sequence\":" << w.sequence << ",\"kind\":\"" << log.kind << "\""
					       << ",\"from\":{\"x\":" << log.from.x << ",\"y\":" << log.from.y << ",\"z\":" << unsigned(log.from.z) << "}"
					       << ",\"result\":\"risk_rejected\",\"fallback_reason\":\"endpoint_peak_danger\",\"expanded_nodes\":0"
					       << ",\"endpoint_minimum_peak\":" << log.endpointMinimumPeak
					       << ",\"maximum_peak\":" << riskProfile.maximumHealthLossPerSecond
					       << ",\"requested_target_count\":" << log.requestedTargets.size() << ",\"requested_targets\":[";
				} else {
					fields << "\"planning_pass\":" << w.pass << ",\"scoring_revision\":" << w.revision
					       << ",\"request_sequence\":" << w.sequence << ",\"kind\":\"" << log.kind << "\""
					       << ",\"from\":{\"x\":" << log.from.x << ",\"y\":" << log.from.y << ",\"z\":" << unsigned(log.from.z) << "}"
					       << ",\"to\":{\"x\":" << log.to.x << ",\"y\":" << log.to.y << ",\"z\":" << unsigned(log.to.z) << "}"
					       << ",\"result\":\"" << playerBotNavigationResultName(log.result) << "\""
					       << ",\"expanded_nodes\":" << log.expanded << ",\"cache_hits\":0"
					       << ",\"incomplete_reused\":false"
					       << ",\"unrestricted_fallback\":" << (log.unrestricted ? "true" : "false")
					       << ",\"alternate_itineraries\":" << log.alternateItineraries
					       << ",\"corridor_searches\":" << log.corridorSearches
					       << ",\"corridor_radius\":" << log.corridorRadius
					       << ",\"heuristic_restarts\":0"
					       << ",\"elapsed_us\":" << log.elapsedUs
					       << ",\"fallback_reason\":\"" << log.fallbackReason << "\",\"requested_target_count\":"
					       << log.requestedTargets.size() << ",\"requested_targets\":[";
				}
				for (size_t i = 0; i < log.requestedTargets.size(); ++i) {
					if (i != 0) fields << ',';
					fields << "{\"x\":" << log.requestedTargets[i].x << ",\"y\":" << log.requestedTargets[i].y
					       << ",\"z\":" << unsigned(log.requestedTargets[i].z) << '}';
				}
				fields << ']';
				emit("hunt_route_connection", player.getPosition(), fields.str());
			}
		};

		auto finalizeTravelResult = [&](const PlayerBotAsyncTravelResult& res, const std::vector<OfferFact>& offers) -> PlayerBotNavigationRoutePlan {
			timing.add(res.timing);
			emitTravelLogs(res.loggedConnections);
			w.offers = offers;
			w.walking = res.walking;
			w.walking.metrics.dangerAware = policy.enabled();
			if (res.hasPaid) {
				std::map<uint32_t, Position> live;
				for (const auto& offer : w.offers) live[std::get<0>(offer)] = std::get<1>(offer);
				w.providerValidation.reset(live);
			}
			if (walkingAlternative) {
				*walkingAlternative = w.walking;
				refreshRoute(*walkingAlternative);
			}
			PlayerBotNavigationRoutePlan result = w.walking;
			const double paidCost = playerBotTransportRouteCost(res.paidSeconds, res.paidFare, res.paidDanger, w.sellEconomy);
			if (res.hasPaid && res.paidFirstOfferIndex < w.offers.size() &&
			    (!safe(result, riskProfile) || paidCost < cost(result, w.sellEconomy))) {
				result = {};
				result.metrics.attempted = true;
				result.metrics.result = PlayerBotNavigationResult::Reached;
				result.metrics.expandedNodes = res.npcNodes;
				result.metrics.steps = res.paidSteps;
				result.metrics.estimatedTravelSeconds = res.paidSeconds;
				result.metrics.fare = res.paidFare;
				result.metrics.dangerCost = res.paidDanger;
				result.metrics.maximumHealthLossPerSecond = res.paidPeak;
				result.metrics.dangerAware = policy.enabled();
				const auto& offer = w.offers.at(res.paidFirstOfferIndex);
				PlayerBotNavigationStep step;
				step.action = PlayerBotNavigationAction::NpcTravel;
				step.npcId = std::get<0>(offer);
				step.target = std::get<1>(offer);
				if (const Npc* liveNpc = g_game.getNpcByID(step.npcId); liveNpc && !liveNpc->isRemoved()) {
					step.target = liveNpc->getPosition();
				}
				step.expectedPosition = std::get<2>(offer);
				step.price = std::get<3>(offer);
				step.minimumLevel = std::get<4>(offer);
				step.premium = std::get<5>(offer);
				step.dialogue = std::get<6>(offer);
				result.steps = res.paidFirstLegSteps;
				result.metrics.localDangerCost = res.paidFirstLegDanger;
				result.metrics.localMaximumHealthLossPerSecond = res.paidFirstLegPeak;
				result.metrics.firstNpcTravelOffer = PlayerBotNpcTravelOfferIdentity{
				    step.npcId, step.expectedPosition, step.price, step.minimumLevel, step.premium, step.dialogue};
				result.steps.push_back(std::move(step));
			}
			const bool hasPaidRoute = result.metrics.firstNpcTravelOffer.has_value();
			if (!hasPaidRoute) {
				result.metrics.result = playerBotHuntAggregateRouteResult(
				    result.metrics.result, result.metrics.dangerCost,
				    result.metrics.maximumHealthLossPerSecond, res.transportIncomplete, riskProfile);
			}
			retainEvidence(result, &res.watched);
			huntTravelWork.reset();
			return result;
		};

		auto validateSpecialSteps = [&](const std::deque<PlayerBotNavigationStep>& stepsToCheck) -> bool {
			const PlayerBotNavigator navigator;
			Position cursor = source;
			for (const auto& step : stepsToCheck) {
				if ((step.action != PlayerBotNavigationAction::Move || step.expectedPosition != step.target) &&
				    !navigator.validateStep(player, cursor, step, w.blockedPositions)) {
					return false;
				}
				cursor = step.expectedPosition;
			}
			return true;
		};

		// Collect finished whole-travel job.
		if (w.asyncTravelJob) {
			if (!w.asyncTravelJob->completed.load(std::memory_order_acquire)) {
				pendingAsyncWalk = true;
				asyncWalkFallbackDelayMs = w.asyncTravelHorizonMs;
				++timing.yields;
				return std::nullopt;
			}
			auto finished = std::move(w.asyncTravelJob);
			const auto& res = finished->result;
			const auto liveOffers = offerFacts(player, source, money, w.walkingOnly, unavailableTravelOffers);
			const auto curNav = PlayerBotNavSnapshot::current(g_game.map);
			bool valid = !finished->cancelled.load(std::memory_order_acquire) &&
			             curNav && curNav->snapshotEpoch() == res.snapshotEpoch &&
			             PlayerBotNavSnapshot::tilesUnchangedSinceContentRev(
			                 res.snapshotEpoch, res.navContentRevision, curNav->navContentRevision(), res.watched);
			if (valid && res.hasPaid) {
				valid = paidOfferStillValid(res, w.offers, liveOffers) && validateSpecialSteps(res.paidFirstLegSteps);
			}
			if (valid && res.walking.metrics.result == PlayerBotNavigationResult::Reached) {
				valid = validateSpecialSteps(res.walking.steps);
			}
			if (valid) return finalizeTravelResult(res, w.offers);
			if (++w.asyncTravelRetries >= 3) {
				w.asyncTravelFallback = true;
			}
		}

		// Submit fresh whole-travel job.
		if (!w.asyncTravelFallback) {
			const PlayerBotAsyncWalkContext* ctx = getAsyncCtx();
			if (ctx) {
				const auto liveOffers = offerFacts(player, source, money, w.walkingOnly, unavailableTravelOffers);
				const bool hasDynamic = ctx->danger.dynamicField && !ctx->danger.dynamicField->empty();
				PlayerBotAsyncTravelRequest tReq;
				tReq.source = source;
				tReq.destination = w.destination;
				tReq.destinations = w.destinations;
				if (!w.blockedPositions.empty()) {
					tReq.blockedKeys.reserve(w.blockedPositions.size());
					for (const Position& p : w.blockedPositions) {
						tReq.blockedKeys.push_back((static_cast<uint64_t>(p.z) << 32) |
						                           (static_cast<uint64_t>(p.x) << 16) | p.y);
					}
					if (tReq.blockedKeys.size() > 16) std::sort(tReq.blockedKeys.begin(), tReq.blockedKeys.end());
				}
				tReq.allowance = playerBotNavigationMaximumExpandedNodes * request.searchBudgetScale;
				tReq.maxConnectionNodes = playerBotTransportSegmentMaxConnectionNodes;
				tReq.topologyExposureMs = policy.topologyExposureMs;
				tReq.risk = riskProfile;
				tReq.actor = ctx->actor;
				tReq.nav = ctx->nav;
				tReq.graph = ctx->graph;
				tReq.danger = ctx->danger;
				tReq.riskRevision = riskRevision;
				tReq.money = money;
				tReq.sellEconomy = w.sellEconomy;
				tReq.walkingOnly = w.walkingOnly;
				tReq.preferSafeWalking = w.preferSafeWalking;
				static const bool compactLogs = [] {
					const char* v = std::getenv("PLAYERBOT_LOG_MODE");
					return v && std::strcmp(v, "compact") == 0;
				}();
				tReq.collectConnectionLogs = !compactLogs;

				// Precompute stable adjacent approach tiles per unique travel NPC once.
				std::unordered_map<uint32_t, std::vector<Position>> approachByNpc;
				tReq.offers.reserve(liveOffers.size());
				for (const auto& o : liveOffers) {
					const uint32_t npcId = std::get<0>(o);
					const Position& npcPos = std::get<1>(o);
					auto [apIt, inserted] = approachByNpc.emplace(npcId, std::vector<Position>{});
					if (inserted) {
						apIt->second.reserve(8);
						for (int dx = -1; dx <= 1; ++dx) {
							for (int dy = -1; dy <= 1; ++dy) {
								if (!dx && !dy) continue;
								const Position cand(npcPos.x + dx, npcPos.y + dy, npcPos.z);
								if (playerBotStableApproachTile(g_game.map.getTile(cand), player)) {
									apIt->second.push_back(cand);
								}
							}
						}
					}
					PlayerBotAsyncTravelOffer to;
					to.npcId = npcId;
					to.npcPosition = npcPos;
					to.destination = std::get<2>(o);
					to.fare = std::get<3>(o);
					to.minimumLevel = std::get<4>(o);
					to.premium = std::get<5>(o);
					to.dialogue = std::get<6>(o);
					to.approachTiles = apIt->second;
					tReq.offers.push_back(std::move(to));
				}

				auto job = std::make_shared<PlayerBotAsyncTravelJob>();
				const bool inPz = player.getTile() && player.getTile()->hasFlag(TILESTATE_PROTECTIONZONE);
				// The field covers raids anywhere on the map; only danger here needs the tight limit.
				const bool threatened = hasDynamic && ctx->danger.transientDangerAt(player.getPosition()) > 0.0;
				const uint32_t barrierHorizonMs = inPz ? 2000 : (threatened ? 200 : 1000);
				const uint32_t fallbackMs = inPz ? 2050 : (threatened ? 200 : 250);
				std::weak_ptr<PlayerBotController> weakSelf = weak_from_this();
				if (PlayerBotPlanningPool::instance().submit(
				        barrierHorizonMs,
				        [job, request = std::move(tReq)]() mutable {
					        if (!job->cancelled.load(std::memory_order_acquire)) {
						        job->result = playerBotRunAsyncTravelSearch(request, &job->cancelled);
					        }
				        },
				        [job, weakSelf]() {
					        job->completed.store(true, std::memory_order_release);
					        if (auto self = weakSelf.lock()) self->wakeFromAsyncWork();
				        })) {
					w.asyncTravelJob = job;
					w.asyncTravelHorizonMs = fallbackMs;
					w.offers = liveOffers;
					pendingAsyncWalk = true;
					asyncWalkFallbackDelayMs = fallbackMs;
					++timing.yields;
					return std::nullopt;
				}
				++timing.yields;
				return std::nullopt;
			}
		}
	}
	auto connectionEvent = [&](const char* kind, PlayerBotNavigationResult result) {
		// Transport searches probe hundreds of arrivals per request; most end in
		// a graph verdict or cache hit without expanding a tile.
		if (w.local->expanded == 0 && !w.trivialConnections.emplace(w.local->fallbackReason).second) {
			w.connectionTime = {};
			return;
		}
		// Ordinary successes dominated live logs; slice counters already total
		// them. Keep failures, refinement fallbacks, and expensive successes.
		constexpr uint64_t expensiveConnectionNodes = 10000;
		if (result == PlayerBotNavigationResult::Reached && std::strcmp(w.local->fallbackReason, "none") == 0 &&
		    !w.local->unrestricted && w.local->expanded < expensiveConnectionNodes) {
			w.connectionTime = {};
			return;
		}
		constexpr size_t loggedTargets = 8;
		std::ostringstream fields;
		fields << "\"planning_pass\":" << w.pass << ",\"scoring_revision\":" << w.revision
		       << ",\"request_sequence\":" << w.sequence << ",\"kind\":\"" << kind << "\""
		       << ",\"from\":{\"x\":" << w.local->source.x << ",\"y\":" << w.local->source.y << ",\"z\":" << unsigned(w.local->source.z) << "}"
		       << ",\"to\":{\"x\":" << w.local->current.x << ",\"y\":" << w.local->current.y << ",\"z\":" << unsigned(w.local->current.z) << "}"
		       << ",\"result\":\"" << playerBotNavigationResultName(result) << "\""
		       << ",\"expanded_nodes\":" << w.local->expanded << ",\"cache_hits\":" << w.local->cacheHits
		       << ",\"incomplete_reused\":" << (w.local->incompleteReused ? "true" : "false")
		       << ",\"unrestricted_fallback\":" << (w.local->unrestricted ? "true" : "false")
		       << ",\"alternate_itineraries\":" << w.local->alternateItineraries
		       << ",\"corridor_searches\":" << w.local->corridorSearches
		       << ",\"corridor_radius\":" << w.local->corridorRadius
		       << ",\"heuristic_restarts\":" << w.local->heuristicRestarts
		       << ",\"elapsed_us\":" << std::chrono::duration_cast<std::chrono::microseconds>(w.connectionTime).count();
		const auto& targets = w.local->destinations();
		fields << ",\"fallback_reason\":\"" << w.local->fallbackReason << "\",\"requested_target_count\":"
		       << targets.size() << ",\"requested_targets\":[";
		for (size_t i = 0; i < std::min(targets.size(), loggedTargets); ++i) {
			if (i != 0) fields << ',';
			fields << "{\"x\":" << targets[i].x << ",\"y\":" << targets[i].y << ",\"z\":" << unsigned(targets[i].z) << '}';
		}
		fields << ']';
		emit("hunt_route_connection", player.getPosition(), fields.str());
		w.connectionTime = {};
	};
	if (!w.walkingDone) {
		if (!w.local) w.local = std::make_unique<PlayerBotHuntWalkSearch>(source, w.destinations, playerBotNavigationMaximumExpandedNodes, w.blockedPositions);
		const auto before = w.local->expanded;
		const PlayerBotAsyncWalkContext* ctx = w.local->hasPendingAsyncJob() ? nullptr : getAsyncCtx();
		std::weak_ptr<PlayerBotController> weakSelf = weak_from_this();
		auto wakeCb = [weakSelf]() {
			if (auto self = weakSelf.lock()) self->wakeFromAsyncWork();
		};
		const auto result = w.local->advance(player, policy, rope, shovel, w.profile, riskRevision, timing, localBudget, w.pass, ctx, std::move(wakeCb));
		timing.walkingExpandedNodes += w.local->expanded - before;
		const auto elapsed = std::chrono::steady_clock::now() - began;
		w.connectionTime += elapsed;
		timing.walkingTime += elapsed;
		if (!result) {
			if (w.local->hasPendingAsyncJob()) {
				pendingAsyncWalk = true;
				asyncWalkFallbackDelayMs = w.local->pendingAsyncHorizonMs() + 50;
			}
			++timing.yields;
			return std::nullopt;
		}
		connectionEvent("walking", *result);
		w.walking.metrics.result = *result;
		w.walking.metrics.expandedNodes = w.local->expanded;
		w.walking.metrics.movementCost = w.local->summary.movementCost;
		w.walking.metrics.transientRiskRejected = w.local->summary.transientRiskRejected;
		w.walking.metrics.dangerCost = w.local->summary.dangerCost;
		w.walking.metrics.maximumHealthLossPerSecond = w.local->summary.maximumHealthLossPerSecond;
		w.walking.metrics.estimatedTravelSeconds = w.local->seconds;
		w.walking.steps = std::move(w.local->steps);
		w.walking.metrics.steps = w.walking.steps.size();
		if (*result == PlayerBotNavigationResult::Reached)
			w.walking.metrics.waypoint = w.walking.steps.empty() ? source : w.walking.steps.back().expectedPosition;
		w.walkingDone = true;
		timing.walkingReached += *result == PlayerBotNavigationResult::Reached;
		w.offers = offerFacts(player, source, money, request.walkingOnly, unavailableTravelOffers);
		const bool allDestinationsBlocked = !w.destinations.empty() && !w.blockedPositions.empty() &&
		    std::all_of(w.destinations.begin(), w.destinations.end(), [&](const Position& goal) {
			    return goal != source && w.blockedPositions.count(goal) != 0;
		    }) &&
		    std::none_of(w.offers.begin(), w.offers.end(), [&](const OfferFact& offer) {
			    return std::find(w.destinations.begin(), w.destinations.end(), std::get<2>(offer)) != w.destinations.end();
		    });
		if (allDestinationsBlocked) {
			PlayerBotNavigationRoutePlan blocked = std::move(w.walking);
			if (walkingAlternative) *walkingAlternative = blocked;
			huntTravelWork.reset();
			return blocked;
		}
		if (w.preferSafeWalking && safe(w.walking, riskProfile) && !w.walking.steps.empty()) {
			PlayerBotNavigationRoutePlan route = std::move(w.walking);
			retainEvidence(route);
			if (walkingAlternative) *walkingAlternative = route;
			huntTravelWork.reset();
			return route;
		}
		w.beginTransport(money);
	}

	const auto npcBegan = std::chrono::steady_clock::now();
	const auto prior = w.transport->counters;
	bool queryPending = false;
	auto pending = [&]() -> std::optional<PlayerBotTransportSegment> { queryPending = true; return std::nullopt; };
	auto query = [&](size_t state, size_t connection, bool /*detailed*/) -> std::optional<PlayerBotTransportSegment> {
		const bool final = connection == SIZE_MAX;
		const auto from = w.states[state];
		const bool needPath = state == 0 && !final;
		std::vector<Position> targets;
		if (final) targets = w.destinations;
		else {
			const auto provider = w.providerValidation.use(w.providers[connection]);
			for (int x = -1; x <= 1; ++x) for (int y = -1; y <= 1; ++y) {
				if (x || y) targets.emplace_back(provider.x + x, provider.y + y, provider.z);
			}
		}
		if (!w.local) {
			if (!final) targets.erase(std::remove_if(targets.begin(), targets.end(), [&](Position target) {
				// Redirect tiles cannot be conversation goals. The topology omits
				// teleports too; keeping one hides a provable disconnection behind
				// a full detailed search.
				return !playerBotStableApproachTile(g_game.map.getTile(target), player);
			}), targets.end());
			if (targets.empty()) return PlayerBotTransportSegment{};
			if (const auto peak = rejectedEndpoints(from, targets, final ? "transport_destination" : "npc_approach")) {
				return PlayerBotTransportSegment{PlayerBotNavigationResult::RiskRejected, 0, 0, 0, *peak};
			}
			// An any-of request keeps its safe alternatives; do not guide coarse
			// routing toward an endpoint the detailed graph can never enter.
			targets.erase(std::remove_if(targets.begin(), targets.end(), [&](Position target) {
				return target != from && !playerBotNavigationPeakAccepts(riskProfile.maximumHealthLossPerSecond, policy.dangerAt(target));
			}), targets.end());
			const std::string definitiveKey = playerBotTransportSegmentKey(w.transportCachePrefix, from, targets);
			if (auto cached = definitiveTransportSegments().lookup(definitiveKey, needPath)) {
				++timing.sharedCacheHits;
				return cached;
			}
			if (w.npcNodes >= playerBotNavigationMaximumExpandedNodes)
				return PlayerBotTransportSegment{PlayerBotNavigationResult::NodeLimit};
			const uint64_t connectionAllowance = std::min<uint64_t>(
			    playerBotTransportSegmentMaxConnectionNodes, playerBotNavigationMaximumExpandedNodes - w.npcNodes);
			std::string passKey;
			if (w.pass != 0) {
				passKey = playerBotTransportSegmentPassKey(definitiveKey, player.getID(), player.getPosition(), w.pass, w.revision);
				if (huntTransportIncompleteCache) {
					if (auto cached = huntTransportIncompleteCache->lookup(w.pass, w.revision, passKey, connectionAllowance)) {
						++timing.sharedCacheHits;
						++timing.incompleteCacheHits;
						return cached;
					}
				}
			}
			w.localWatch = {};
			w.localDefinitiveKey = definitiveKey;
			w.localPassKey = std::move(passKey);
			w.localAllowance = connectionAllowance;
			w.localNeedsPath = needPath;
			w.local = std::make_unique<PlayerBotHuntWalkSearch>(from, targets, connectionAllowance, w.blockedPositions);
		}
		if (localBudget == 0) return pending();
		const auto connectionBegan = std::chrono::steady_clock::now();
		const auto before = w.local->expanded;
		std::optional<PlayerBotNavigationResult> result;
		{
			PlayerBotRouteChanges::Scope segmentDependencies(w.localWatch);
			const PlayerBotAsyncWalkContext* ctx = w.local->hasPendingAsyncJob() ? nullptr : getAsyncCtx();
			std::weak_ptr<PlayerBotController> weakSelf = weak_from_this();
			auto wakeCb = [weakSelf]() {
				if (auto self = weakSelf.lock()) self->wakeFromAsyncWork();
			};
			result = w.local->advance(player, policy, rope, shovel, w.profile, riskRevision, timing, localBudget, w.pass, ctx, std::move(wakeCb));
		}
		w.npcNodes += w.local->expanded - before;
		w.connectionTime += std::chrono::steady_clock::now() - connectionBegan;
		if (!result) {
			if (w.local->hasPendingAsyncJob()) {
				pendingAsyncWalk = true;
				asyncWalkFallbackDelayMs = w.local->pendingAsyncHorizonMs() + 50;
			}
			return pending();
		}
		connectionEvent(final ? "transport_destination" : "npc_approach", *result);
		PlayerBotTransportSegment segment{*result, w.local->seconds, static_cast<uint32_t>(w.local->steps.size()),
		    w.local->summary.dangerCost, w.local->summary.maximumHealthLossPerSecond};
		if (w.localNeedsPath && *result == PlayerBotNavigationResult::Reached) segment.path = std::move(w.local->steps);
		if (*result == PlayerBotNavigationResult::Reached || *result == PlayerBotNavigationResult::Unreachable) {
			definitiveTransportSegments().store(w.localDefinitiveKey, segment,
			    w.localNeedsPath && *result == PlayerBotNavigationResult::Reached, std::move(w.localWatch));
		} else if (*result == PlayerBotNavigationResult::NodeLimit && w.pass != 0) {
			if (!huntTransportIncompleteCache) {
				huntTransportIncompleteCache = std::make_shared<PlayerBotTransportPassIncompleteCache>();
			}
			const uint64_t effectiveAllowance = std::strcmp(w.local->fallbackReason, "unsafe_itinerary") == 0 ?
			    playerBotTransportSegmentMaxConnectionNodes : w.localAllowance;
			huntTransportIncompleteCache->store(w.pass, w.revision, w.localPassKey, segment, effectiveAllowance,
			    std::move(w.localWatch));
		}
		w.resetLocal();
		return segment;
	};
	bool done = false;
	// Cheap cached graph operations share a time slice instead of each small
	// batch imposing another scheduler wait. Individual topology queries remain atomic.
	const auto graphDeadline = began + graphSliceTime;
	for (uint32_t operation = 0; operation < graphOperationsPerTurn &&
	     std::chrono::steady_clock::now() < graphDeadline; ++operation) {
		if (w.transport->advance(query)) { done = true; break; }
		if (queryPending) break;
	}
	const auto& counters = w.transport->counters;
	timing.connectionCacheHits += counters.cacheHits - prior.cacheHits;
	timing.boundRejects += counters.boundRejects - prior.boundRejects;
	timing.riskRejects += counters.riskRejects - prior.riskRejects;
	timing.coarseConnections += counters.coarseQueries - prior.coarseQueries;
	timing.localConnections += counters.localQueries - prior.localQueries;
	timing.unknownConnections += counters.unknown - prior.unknown;
	timing.graphLabels += counters.labels - prior.labels;
	timing.npcTime += std::chrono::steady_clock::now() - npcBegan;
	if (!done) { ++timing.yields; return std::nullopt; }

	if (w.transport->bestPaid) {
		++timing.npcReturned; ++timing.npcReached;
		timing.npcReturnedExpandedNodes += w.npcNodes;
	}
	if (walkingAlternative) {
		*walkingAlternative = w.walking;
		refreshRoute(*walkingAlternative);
	}
	PlayerBotNavigationRoutePlan result = std::move(w.walking);
	if (const auto& paid = w.transport->bestPaid; paid && (!safe(result, riskProfile) || paid->cost < cost(result, w.sellEconomy))) {
		result = {};
		result.metrics.attempted = true;
		result.metrics.result = PlayerBotNavigationResult::Reached;
		result.metrics.expandedNodes = w.npcNodes;
		result.metrics.steps = paid->steps;
		result.metrics.estimatedTravelSeconds = paid->seconds;
		result.metrics.fare = paid->fare;
		result.metrics.dangerCost = paid->danger;
		result.metrics.maximumHealthLossPerSecond = paid->peak;
		result.metrics.dangerAware = policy.enabled();
		// Executable through boarding: the validated walk to the first NPC, then
		// travel. Later legs are replanned from each arrival.
		const auto& offer = w.offers.at(paid->firstOffer);
		PlayerBotNavigationStep step;
		step.action = PlayerBotNavigationAction::NpcTravel;
		step.npcId = std::get<0>(offer); step.target = w.providerValidation.use(step.npcId); step.expectedPosition = std::get<2>(offer);
		step.price = std::get<3>(offer); step.minimumLevel = std::get<4>(offer); step.premium = std::get<5>(offer);
		step.dialogue = std::get<6>(offer);
		if (const PlayerBotTransportSegment* firstLeg = w.transport->firstLeg(*paid)) {
			result.steps = firstLeg->path;
			result.metrics.localDangerCost = firstLeg->danger;
			result.metrics.localMaximumHealthLossPerSecond = firstLeg->peak;
		}
		result.metrics.firstNpcTravelOffer = PlayerBotNpcTravelOfferIdentity{
		    step.npcId, step.expectedPosition, step.price, step.minimumLevel, step.premium, step.dialogue};
		result.steps.push_back(std::move(step));
	}
	result.metrics.result = playerBotHuntAggregateRouteResult(result.metrics.result,
	    result.metrics.dangerCost, result.metrics.maximumHealthLossPerSecond, w.transport->incomplete, riskProfile);
	retainEvidence(result);
	huntTravelWork.reset();
	return result;
}

} // namespace playerbot
