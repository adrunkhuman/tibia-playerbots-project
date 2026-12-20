/** Fixture-only driver for integration scenarios. It is inert outside test policy. */
#ifndef FS_PLAYERBOTFIXTUREDRIVER_H
#define FS_PLAYERBOTFIXTUREDRIVER_H

#include "gameclock.h"
#include "playerbot/core/test_policy.h"
#include "position.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

class Player;
class DepotChest;

namespace playerbot {
	struct PlayerBotHuntPlanningObservation;
	struct PlayerBotHuntRuntimeOutcome;
	struct PlayerBotNavigationCostPolicy;

	enum class PlayerBotFixtureInitialization : uint8_t { NotPending, Waiting, Cancelled, Ready };
	struct PlayerBotFixtureRoutePlan {
		bool forceFailure = false;
		uint64_t maximumExpandedNodes = 0;
	};
	struct PlayerBotFixtureLocalRouteRecovery {
		bool enabled = false;
		Position destination;
		Position suppressedPosition;
	};
	struct PlayerBotFixtureEngineCommand {
		bool dispatch = true;
		uint8_t count = 0;
	};
	struct PlayerBotFixtureProviderObservation {
		bool available = false;
		uint32_t inventoryCount = 0;
	};
	struct PlayerBotFixtureStorageObservation {
		bool pause = false;
		bool selectGoal = false;
	};
	struct PlayerBotFixtureHuntObservation {
		bool selectRegion = true;
	};
	struct PlayerBotFixtureDepotEndpoint {
		bool synthetic = false;
		Position lockerPosition;
		Position approachPosition;
		Position destinationPosition;
		uint16_t depotId = 0;
		uint16_t lockerItemId = 0;
	};

	struct PlayerBotFixturePassageStep {
		Position goal;
		uint32_t reached = 0; // Goals reached so far, including this call.
		uint32_t goals = 0;
		bool arrived = false; // This call arrived at a goal.
		bool started = false; // First call after fixture setup.
	};

	struct PlayerBotFixtureEvent {
		const char* name;
		std::string fields;
	};

	class PlayerBotFixtureDriver {
		public:
			explicit PlayerBotFixtureDriver(const PlayerBotTestPolicy& policy);
			PlayerBotFixtureStorageObservation goalLoop(bool engineSelectGoal) const;
			PlayerBotFixtureStorageObservation progressionGoalLoop(bool engineSelectGoal) const;
			bool startWithGoalSelection() const { return policy.progressionEnabled; }
			bool mapRewardsEnabled() const { return !policy.equipmentPurchaseFixture && !policy.toolReplenishmentFixture; }
			PlayerBotFixtureHuntObservation huntObservation() const;
			bool startInHunt() const { return policy.startInHunt; }
			bool detailAllHuntCandidates() const { return policy.detailAllHuntCandidates; }
			bool remoteHuntScenario() const { return policy.remoteHuntFixture; }
			bool rangedPositionDisabled() const { return policy.rangedPositionDisabled; }
			PlayerBotFixtureLocalRouteRecovery localRouteRecovery() const;
			NavigationPreflightFixture navigationPreflightFixture() const { return policy.navigationPreflightFixture; }
			Position navigationPreflightGoal() const;
			std::optional<Position> travelSafetyGoal() const;
			// The raid runway is flat; the real-map bridge leg changes floors.
			bool travelSafetySameFloorOnly() const { return !policy.bridgeRouteFixture; }
			bool passageScenario() const { return policy.passageFixture != PassageFixture::None; }
			// Per-bot goal sequence on the synthetic passage; intermediate goals
			// hold briefly, like a bot trading at a counter.
			std::optional<PlayerBotFixturePassageStep> passageStep(const std::string& botName, const Position& current,
			                                                       GameClock::time_point now);
			uint32_t huntPlanningDuration(uint32_t configuredDurationSeconds) const
			{
				return playerBotFixtureHuntPlanningDuration(policy.mainlandLoopFixture, configuredDurationSeconds);
			}
			std::vector<Position> huntPatrol() const;
			bool depotScenario() const { return policy.depotFixture; }
			bool spellCalibrationScenario() const { return policy.spellCalibrationFixture; }
			bool magicTrainingScenario() const { return policy.magicTrainingFixture; }
			bool deferInitialization() const { return policy.deferProgressionFixtureInitialization; }
			PlayerBotFixtureProviderObservation observeProvider(bool engineAvailable, uint16_t itemId, bool buying,
			                                                     uint32_t engineInventoryCount = 0) const;
			PlayerBotFixtureProviderObservation observeEquipmentOffer(bool engineAvailable) const;
			PlayerBotFixtureStorageObservation equipmentStorageObservation() const;
			PlayerBotFixtureRoutePlan navigationPlan(uint64_t engineMaximumExpandedNodes, bool npcApproach) const;
			PlayerBotFixtureEngineCommand navigationStepCommand();
			void observeNavigationPlan(bool attempted);
			PlayerBotFixtureStorageObservation navigationRecovery(bool routeUnavailable) const;
			void resetHuntPlanningRouteFailures();
			PlayerBotFixtureRoutePlan huntRoutePlan(uint64_t engineMaximumExpandedNodes);
			PlayerBotHuntPlanningObservation huntPlanningObservation() const;
			void observeHuntPlanning(const PlayerBotHuntRuntimeOutcome& outcome);
			void beginDelayedInitialization();
			PlayerBotFixtureInitialization delayedInitializationStatus(Player& player);
			PlayerBotFixtureStorageObservation depotRestartObservation(Player& player, DepotRestartCheckpoint checkpoint);
			PlayerBotFixtureDepotEndpoint depotEndpoint() const;
			PlayerBotFixtureEngineCommand depotMoveCommand(uint8_t requestedCount) const;
			void prepareDepotMoveDestination(DepotChest& chest) const;
			PlayerBotFixtureEngineCommand equipmentPurchaseCommand() const;
			PlayerBotFixtureStorageObservation equipmentPurchaseCompletion(Player& player) const;
			uint64_t observedMagicTrainingMana(uint64_t engineObservation) const;
			std::vector<PlayerBotFixtureEvent> runAdaptiveChallenge(Player& player);
			std::vector<PlayerBotFixtureEvent> runDepotRiskFallbackContract() const;
			void runMultibotLifecycleProbe(Player& player, bool recovered, std::function<bool()> queuedTurn);
			std::vector<PlayerBotFixtureEvent> runDoorPassagesContract(Player& player);
			std::vector<PlayerBotFixtureEvent> runShovelPassagesContract(Player& player);
			std::vector<PlayerBotFixtureEvent> runBridgeShovelProbe(Player& player, const PlayerBotNavigationCostPolicy& costPolicy);
			std::vector<PlayerBotFixtureEvent> runSpellCalibration(Player& player);
			std::vector<PlayerBotFixtureEvent> runMagicTraining(Player& player);

		private:
			const PlayerBotTestPolicy policy;
			uint32_t forcedNavigationStepFailuresRemaining = 0;
			uint32_t forcedNavigationPlanFailuresRemaining = 0;
			bool adaptiveChallengeRun = false;
			uint8_t huntPlanningStarts = 0;
			bool planningCancelled = false;
			bool planningRevisionInvalidated = false;
			bool forcedUnreachable = false;
			bool forcedNodeLimit = false;
			bool delayedInitializationPending = false;
			uint32_t passageReached = 0;
			bool passageStarted = false;
			std::optional<GameClock::time_point> passageArrivedAt;
	};
}

#endif
