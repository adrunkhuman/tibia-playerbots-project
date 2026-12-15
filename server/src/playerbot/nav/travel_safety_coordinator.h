/**
 * Owns travel-safety observations, danger fields, route exposure checks, and
 * withdrawal/escape execution for one playerbot. Shared observation memory
 * outlives controller restarts; controller-wide actions go through the host.
 */
#ifndef FS_PLAYERBOTTRAVELSAFETYCOORDINATOR_H
#define FS_PLAYERBOTTRAVELSAFETYCOORDINATOR_H

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>

#include "gameclock.h"
#include "position.h"
#include "playerbot/nav/navigation.h"
#include "playerbot/nav/navigation_runtime.h"
#include "playerbot/nav/travel_safety.h"
#include "playerbot/progression/equipment_policy.h"

class Player;

namespace playerbot {

struct PlayerBotTravelSafetyHost {
	PlayerBotNavigationRiskProfile riskProfile;
	std::chrono::seconds stepTimeout{2};
	uint32_t blockedRetryIntervalMs = 500;
	std::function<PlayerBotCombatProfile(const Player&)> combatProfile;
	std::function<void(const char*, const Position&, const std::string&)> emit;
	std::function<void(uint32_t)> schedule;
	std::function<bool(Player*, const PlayerBotNavigationStep&)> executeNavigationStep;
	std::function<void(Player&, const Position&)> verifySpellCast;
	std::function<void(Player*, const Position&)> onEnterWithdrawal;
	std::function<uint8_t(const Player&)> rangedAttackRange;
	std::function<bool(Player*, const Position&)> handleHealingAndAlive;
};

class PlayerBotTravelSafetyCoordinator
{
	public:
		using EmitFn = std::function<void(const char*, const Position&, const std::string&)>;
		using DispatchStepFn = std::function<bool(Player*, const PlayerBotNavigationStep&)>;

		PlayerBotTravelSafetyCoordinator(uint32_t playerId, uint32_t playerGuid,
		                                 PlayerBotTravelSafetyMemory& memory) :
			playerId(playerId), playerGuid(playerGuid), memory(memory) {}

		void observe(Player& player);
		std::shared_ptr<const PlayerBotTravelDangerField> dangerField(const PlayerBotCombatProfile& combat) const;
		std::string safetyIdentity() const;
		std::string planningIdentity() const;

		static PlayerBotTravelRouteExposure routeExposure(const Player& player, const Position& source,
		    const PlayerBotNavigationRoutePlan& route, const PlayerBotNavigationCostPolicy& policy);

		bool required(const Player& player, const PlayerBotCombatProfile& combat,
		              const PlayerBotNavigationRiskProfile& risk) const;
		bool stepSafe(const Player& player, const PlayerBotNavigationStep& step,
		              const PlayerBotCombatProfile& combat, const PlayerBotNavigationRiskProfile& risk) const;

		void deferUnsafe(const Position& position, double danger, const char* reason, const EmitFn& emit);
		void resumeSafe(const Position& position, const EmitFn& emit);
		void approachFrontier(Player& player, const PlayerBotNavigationGoal& goal,
		                      const PlayerBotNavigationCostPolicy& cost, const DispatchStepFn& dispatch);
		bool process(Player* player, const Position& position, const PlayerBotTravelSafetyHost& host);

		bool deferredWaitActive(GameClock::time_point now) const { return deferred && now < retryAt; }
		bool isDeferred() const { return deferred; }
		bool isWithdrawing() const { return withdrawing; }
		bool isEscapeDispatch() const { return escapeDispatch; }

		void resetNavigationExposure() { navigationExposure.reset(); }
		void beginNavigationExposure(const Position& position)
		{
			navigationExposure.reset();
			navigationIdentity = safetyIdentity();
			navigationEpoch = planningIdentity();
			navigationExposurePosition = position;
		}
		void installNavigationExposure(PlayerBotTravelRouteExposure exposure)
		{
			navigationExposure = std::move(exposure);
		}
		// Updates passed-tile tracking and returns true if the current route
		// must be deferred due to an epoch change or increased local danger.
		bool refreshNavigationExposure(const Position& currentPosition, const PlayerBotCombatProfile& combat);

	private:
		uint32_t playerId;
		uint32_t playerGuid;
		PlayerBotTravelSafetyMemory& memory;
		GameClock::time_point observedAt{}, retryAt{}, loggedAt{};
		Position observedPosition;
		uint64_t observedRaidRevision = 0;
		std::string navigationIdentity, navigationEpoch;
		std::optional<PlayerBotTravelRouteExposure> navigationExposure;
		Position navigationExposurePosition;
		mutable std::string fieldIdentity;
		mutable std::map<std::array<uint32_t, 19>, std::shared_ptr<const PlayerBotTravelDangerField>> fields;
		bool deferred = false, withdrawing = false, escapeDispatch = false;
		uint32_t withdrawStreak = 0;
		GameClock::time_point lastWithdrawEndedAt{};
		std::optional<Position> escapeExpected;
		Position escapeFrom;
		GameClock::time_point escapeStarted{};
		// Multi-step escape when no single neighbour lowers exposure.
		std::deque<PlayerBotNavigationStep> escapeRoute;
		GameClock::time_point escapePlanAt{};
};

} // namespace playerbot

#endif
