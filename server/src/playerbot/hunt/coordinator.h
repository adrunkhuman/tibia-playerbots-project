/**
 * Owns combat, corpse-loot, and hunt transitions for one playerbot. Shared hunt
 * cooldowns outlive controllers; scheduling and world actions remain outside.
 */
#ifndef FS_PLAYERBOTHUNTCOORDINATOR_H
#define FS_PLAYERBOTHUNTCOORDINATOR_H

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "gameclock.h"
#include "playerbot/combat/combat_runtime.h"
#include "playerbot/combat/transit_combat.h"
#include "playerbot/hunt/runtime.h"
#include "playerbot/economy/loot_workflow.h"

namespace playerbot {

struct PlayerBotHuntCoordinatorConfig {
	PlayerBotCombatRuntimeConfig combat;
	PlayerBotLootWorkflowConfig loot;
	std::vector<Position> fallbackPatrol;
};

struct PlayerBotHuntTurnObservation {
	bool regionSelectionRequired = false;
	bool planningActive = false;
	bool lootNavigationSuspended = false;
	bool cycleFinished = false;
};

class PlayerBotHuntCoordinator
{
	public:
		explicit PlayerBotHuntCoordinator(PlayerBotHuntCoordinatorConfig config,
		                                  std::map<uint64_t, GameClock::time_point>& sharedCooldowns);

		std::optional<PlayerBotCombatDecision> selectTraversalAttack(std::vector<PlayerBotTraversalCandidate> candidates,
		                                                            const Position& currentPosition,
		                                                            GameClock::time_point now);
		std::optional<PlayerBotCombatDecision> selectDefensiveAttack(std::vector<PlayerBotDefensiveTarget> candidates,
		                                                           const Position& currentPosition,
		                                                           GameClock::time_point now,
		                                                           bool planningDefense = false);
		PlayerBotCombatDecision confirmCombatAttack(const PlayerBotCombatDecision& command, bool accepted,
		                                           GameClock::time_point now);
		PlayerBotCombatDecision advanceCombat(const PlayerBotCombatSnapshot& snapshot);
		void suppressTraversalTarget(uint32_t id, GameClock::time_point now,
		                             GameClock::duration suppression);
		std::optional<PlayerBotTraversalTarget> clearTraversalTarget();
		std::optional<PlayerBotDefensiveTarget> clearDefensiveTarget();
		bool hasDefensiveCombat() const;
		bool hasActiveCombat() const;
		std::optional<PlayerBotTarget> activeTarget() const;
		std::optional<PlayerBotTraversalTarget> traversalTarget() const;
		std::optional<PlayerBotDefensiveTarget> defensiveTarget() const;

		// A defeated hunt target starts the loot workflow and counts as a hunt kill together.
		PlayerBotLootCommand beginLoot(const PlayerBotCombatDecision& defeatedTarget, const Position& currentPosition,
		                              GameClock::time_point now);
		void resetLoot();
		PlayerBotLootDecision advanceLoot(const PlayerBotLootWorkflowSnapshot& snapshot);
		PlayerBotLootNavigationTransition observeLootNavigationFailure(const Position& currentPosition,
		                                                              GameClock::time_point now);
		PlayerBotLootNavigationTransition resumeLootNavigation(const Position& currentPosition,
		                                                      GameClock::time_point now);
		bool hasPendingLootMove() const;
		void cancelPendingLootMove();
		void cancelPendingDiscardMove();
		bool lootNavigationSuspended() const;
		bool lootTimedOut(GameClock::time_point now) const;
		uint32_t lootTargetId() const;
		const PlayerBotExpectedCorpse& expectedCorpse() const;
		const Position& lootDeathPosition() const;
		const Position& corpsePosition() const;
		bool corpseObserved() const;
		bool lootedCurrentCorpse() const;
		uint32_t lootSearchAttempts() const;
		uint32_t lootNavigationFailures() const;
		uint32_t lootNavigationSuspensions() const;
		int64_t lootElapsedMilliseconds(GameClock::time_point now) const;
		GameClock::time_point lootNavigationRetryAt() const;

		void beginDangerRetreat() { dangerReturn = true; }
		void finishDangerRetreat() { dangerReturn = false; }
		bool retreatingFromDanger() const { return dangerReturn; }
		bool observeTransit(bool transit, uint64_t goal, PlayerBotCyclePhase phase)
		{
			return transitCombat.observe(transit, goal, phase);
		}
		bool enterHuntArea(const PlayerBotHuntRuntimePlayerObservation& player,
		                   const PlayerBotSupplyProfile& supplyProfile,
		                   GameClock::time_point now);
		bool inTransit() const { return transitCombat.active(); }
		void observeTransitMovementFailure(const Position& currentPosition,
		                                  std::optional<Position> intendedStep = std::nullopt)
		{
			transitCombat.observeMovementFailure(currentPosition, intendedStep);
		}
		void observeTransitPosition(const Position& currentPosition) { transitCombat.observePosition(currentPosition); }
		void observeViableTransitMovement() { transitCombat.observeViableMovement(); }
		bool transitMovementFallbackRequired() const { return transitCombat.movementFallbackRequired(); }
		std::optional<Position> transitIntendedStep() const { return transitCombat.intendedStep(); }
		bool retainTransitDefense(uint32_t blockerId, const Position& currentPosition,
		                          const Position& blockerPosition, bool safe) const
		{
			return transitCombat.retainsDefense(blockerId, currentPosition, blockerPosition, safe);
		}
		void clearTransitMovementFallback() { transitCombat.clearFallback(); }

		PlayerBotHuntRuntimeOutcome cancelPlanning();
		void setSupplyRecovery(bool degraded) { huntRuntime.setSupplyRecovery(degraded); }
		void resetScopeExhaustion() { huntRuntime.resetScopeExhaustion(); }
		bool planningStartRequired(GameClock::time_point now) const;
		bool planningActive() const;
		PlayerBotHuntRuntimeOutcome advancePlanning(const PlayerBotHuntRuntimePlanningInput& input,
		                                           GameClock::time_point now,
		                                           const PlayerBotHuntPlanningObservation& observation = {});
		PlayerBotHuntRuntimeOutcome completeTransportWork(
		    const std::vector<PlayerBotHuntRuntimeTransportObservation>& observations);
		PlayerBotHuntRuntimeOutcome completeScoreWork(const std::vector<PlayerBotHuntRuntimeScoreObservation>& observations,
		                                             uint64_t elapsedUs);
		const PlayerBotHuntPlanningSession* planningSession() const;
		void completePlanningSelection();
		bool beginRouteSelection(uint64_t pass, uint64_t revision, const std::vector<PlayerBotHuntRegion>& candidates);
		std::optional<PlayerBotHuntRouteRequest> nextRouteRequest();
		PlayerBotHuntRouteResult observeRoute(const PlayerBotHuntRouteRequest& request,
		                                    const PlayerBotHuntRouteObservation& observation);
		void selectPlanningRegion(PlayerBotHuntRegion region, const PlayerBotHuntRuntimePlayerObservation& player,
		                         GameClock::time_point now);
		void rejectHuntVariant(uint64_t variantId, GameClock::time_point now,
		                       GameClock::duration cooldown);

		void beginHuntCycle(GameClock::time_point now, uint32_t durationSeconds);
		bool huntDeadlineReached(GameClock::time_point now) const;
		uint32_t completedHuntCycles() const;
		bool huntActive() const;
		std::optional<PlayerBotHuntRegion> huntRegion() const { return huntRuntime.region(); }
		bool refreshRecoveryDeparture(PlayerBotHuntRegion proof) { return huntRuntime.refreshRecoveryDeparture(std::move(proof)); }
		bool huntArrived() const { return huntRuntime.arrived(); }
		void observeHuntArrivalTimeout(GameClock::time_point now);
		uint32_t effectiveHuntDurationSeconds() const { return huntRuntime.effectiveDurationSeconds(); }
		bool insideHuntArea(const Position& position, uint32_t westRange, uint32_t eastRange,
		                    uint32_t northRange, uint32_t southRange) const;
		PlayerBotHuntTurnObservation observeTurn(bool inHuntPhase, bool selectRegion,
		                                               GameClock::time_point now) const;
		bool matchesHuntMonster(const std::string& name) const;
		void sampleHuntCombat(const PlayerBotHuntCombatSnapshot& snapshot);
		void observeHuntDamage(uint32_t damage, bool activeCombat = true);
		void observeCoinAcquisition(uint64_t gold) { huntRuntime.observeCoinAcquisition(gold); }
		void observeHuntRecovery(bool potion);
		void observeHuntLevelRestoration(uint32_t health, uint32_t mana);
		bool observeHuntDanger(int32_t maximumHealth, GameClock::time_point now,
		                      GameClock::duration cooldown);
		void observeHuntDeath(bool activeCombat, GameClock::time_point now,
		                     GameClock::duration cooldown);
		std::optional<PlayerBotHuntRuntimeCompletion> finishHunt(const PlayerBotHuntRuntimePlayerObservation& player,
		                                                        GameClock::time_point now,
		                                                        uint32_t configuredDurationSeconds);
		PlayerBotHuntPlanningProfile huntPlanningProfile(PlayerBotHuntPlanningProfile profile) const;
		std::map<uint64_t, PlayerBotHuntRegionPerformance> huntRegionPerformance() const;
		PlayerBotEquipmentHuntSummary summarizeEquipmentHunts(const std::vector<PlayerBotHuntRegion>& regions, bool truncated) const;
		PlayerBotHuntPatrolOutcome huntPatrolTarget() const;
		PlayerBotHuntPatrolOutcome observeHuntPatrolNavigation(const PlayerBotNavigationRuntimeOutcome& navigation,
		                                                      GameClock::time_point now,
		                                                      uint32_t repeatedStepLimit, uint32_t routeFailureLimit);
		std::set<uint64_t> activeHuntCooldowns(GameClock::time_point now);

	private:
		void applyCooldown(const std::optional<PlayerBotHuntRuntimeCooldownCommand>& command,
		                   GameClock::time_point now);

		// Danger return also defers departure arbitration; combat uses the general transit policy.
		bool dangerReturn = false;
		PlayerBotTransitCombat transitCombat;
		PlayerBotCombatRuntime combatRuntime;
		PlayerBotLootWorkflow lootWorkflow;
		PlayerBotHuntRuntime huntRuntime;
		std::map<uint64_t, GameClock::time_point>& huntRegionCooldowns;
};

} // namespace playerbot

#endif
