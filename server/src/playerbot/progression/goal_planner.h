/**
 * Builds top-level playerbot goal candidates from one immutable observation.
 */
#ifndef FS_PLAYERBOTGOALPLANNER_H
#define FS_PLAYERBOTGOALPLANNER_H

#include "playerbot/progression/goal_arbiter.h"
#include "playerbot/economy/preparation.h"

#include <string>

namespace playerbot {

struct PlayerBotGoalPlannerSnapshot {
	bool departureRequired = false;
	bool departureEligible = false;
	bool departurePlanAvailable = false;
	bool alreadyDeparted = false;
	bool belowDepartureLevel = false;
	bool aboveDepartureLevel = false;

	bool lowCapacity = false;
	bool criticalHealing = false;
	uint32_t missingSupplies = 0;
	// Names the highest-priority supply kind below its floor.
	std::string supplyReserveReason = "healing_reserve";
	uint32_t sellableItems = 0;
	bool cashAdjustment = false;

	bool pickupCoolingDown = false;
	bool rewardPlanAvailable = false;
	int32_t rewardUtility = 0;

	bool spellCoolingDown = false;
	bool spellPlanAvailable = false;

	bool equipmentCoolingDown = false;
	bool equipmentEnabled = false;
	bool equipmentPlanAvailable = false;
	bool equipmentToolAcquisition = false;
	std::string equipmentReason;

	bool magicCoolingDown = false;
	std::string magicTrainingReason;

	bool sellLootCoolingDown = false;
	bool sellLootPlanAvailable = false;
	int32_t sellLootUtility = 0;
	std::string sellLootReason;
	bool recoverySpellPlanAvailable = false;
	PlayerBotGoalReadiness huntReadiness;
	std::vector<PlayerBotPreparationOption> preparations;
};

class PlayerBotGoalPlanner {
	public:
		static std::optional<PlayerBotGoalArbiter::TopLevelGoal> requiredGoal(
		    bool departureRequired, bool criticalHealing)
		{
			if (!departureRequired) return std::nullopt;
			return criticalHealing ? PlayerBotGoalArbiter::TopLevelGoal::Service :
			                         PlayerBotGoalArbiter::TopLevelGoal::Departure;
		}

		static bool shouldContinueRecovery(PlayerBotGoalArbiter::TopLevelGoal activeGoal, bool needsHealing)
		{
			// Service includes the depot trip, not only the NPC transaction phase.
			return activeGoal == PlayerBotGoalArbiter::TopLevelGoal::Service && needsHealing;
		}

		std::vector<PlayerBotGoalArbiter::GoalCandidate> candidates(const PlayerBotGoalPlannerSnapshot& snapshot) const;
		PlayerBotGoalArbiter::GoalCandidate departureCandidate(const PlayerBotGoalPlannerSnapshot& snapshot) const;
		PlayerBotGoalArbiter::GoalCandidate serviceCandidate(const PlayerBotGoalPlannerSnapshot& snapshot) const;
		PlayerBotGoalArbiter::GoalCandidate forcedServiceCandidate(std::string reason) const;
};

} // namespace playerbot

#endif
