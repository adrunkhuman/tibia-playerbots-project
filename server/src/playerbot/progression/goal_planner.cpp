/**
 * The Forgotten Server - a free and open-source MMORPG server emulator
 * Copyright (C) 2019 Mark Samman
 */

#include "playerbot/progression/goal_planner.h"

#include <algorithm>
#include <utility>

namespace playerbot {

namespace {
	constexpr int32_t serviceGoalBaseUtility = 400;
	constexpr int32_t spellTrainingGoalUtility = 550;
	constexpr int32_t equipmentPurchaseGoalUtility = 500;
	constexpr int32_t toolReplenishmentGoalUtility = 600;
	constexpr int32_t magicTrainingGoalUtility = 350;
	constexpr int32_t huntGoalUtility = 300;
	constexpr int32_t oracleDepartureUtility = 950;
	constexpr int32_t capacityServiceUtility = 900;
	constexpr int32_t criticalHealingServiceUtility = 1000;
	constexpr int32_t missingSupplyUtility = 15;
}

PlayerBotGoalArbiter::GoalCandidate PlayerBotGoalPlanner::departureCandidate(const PlayerBotGoalPlannerSnapshot& snapshot) const
{
	using Goal = PlayerBotGoalArbiter::TopLevelGoal;
	const bool feasible = snapshot.departureEligible && snapshot.departurePlanAvailable;
	return {Goal::Departure, feasible, feasible ? oracleDepartureUtility : 0,
	        snapshot.alreadyDeparted ? "already_departed" :
	        snapshot.belowDepartureLevel ? "below_minimum_level" :
	        snapshot.aboveDepartureLevel ? "above_maximum_level" :
	        feasible ? "oracle_reachable" : "oracle_unreachable"};
}

PlayerBotGoalArbiter::GoalCandidate PlayerBotGoalPlanner::serviceCandidate(const PlayerBotGoalPlannerSnapshot& snapshot) const
{
	using Goal = PlayerBotGoalArbiter::TopLevelGoal;
	const bool feasible = snapshot.criticalHealing || snapshot.lowCapacity || snapshot.missingSupplies != 0 || snapshot.cashAdjustment;
	int32_t utility = feasible ? serviceGoalBaseUtility : 0;
	utility += static_cast<int32_t>(snapshot.missingSupplies) * missingSupplyUtility;
	utility += snapshot.cashAdjustment ? 10 : 0;
	if (snapshot.lowCapacity) utility = std::max(utility, capacityServiceUtility);
	if (snapshot.criticalHealing) utility = std::max(utility, criticalHealingServiceUtility);
	return {Goal::Service, feasible, utility,
	        snapshot.criticalHealing ? "critical_healing" : snapshot.lowCapacity ? "capacity" :
	        snapshot.missingSupplies != 0 ? snapshot.supplyReserveReason : snapshot.cashAdjustment ? "cash_reserve" :
	        "no_service_need"};
}

PlayerBotGoalArbiter::GoalCandidate PlayerBotGoalPlanner::forcedServiceCandidate(std::string reason) const
{
	return {PlayerBotGoalArbiter::TopLevelGoal::Service, true, criticalHealingServiceUtility, std::move(reason)};
}

std::vector<PlayerBotGoalArbiter::GoalCandidate> PlayerBotGoalPlanner::candidates(const PlayerBotGoalPlannerSnapshot& snapshot) const
{
	using Goal = PlayerBotGoalArbiter::TopLevelGoal;
	const auto departure = departureCandidate(snapshot);
	auto service = serviceCandidate(snapshot);
	const bool blocked = snapshot.huntReadiness.state == PlayerBotReadiness::Blocked;
	auto available = [&snapshot](PlayerBotPreparationOption option) {
		return std::find(snapshot.preparations.begin(), snapshot.preparations.end(), option) != snapshot.preparations.end();
	};
	if (blocked && !snapshot.criticalHealing && !snapshot.lowCapacity) {
		service.feasible = available(PlayerBotPreparationOption::ServiceStock);
		service.reason = service.feasible ? "prepare_stock" : "blocked_service_unavailable";
		if (service.feasible) service.utility = std::max(service.utility, serviceGoalBaseUtility);
	}
	const auto pickup = PlayerBotGoalArbiter::GoalCandidate{Goal::PickupReward, !snapshot.pickupCoolingDown && snapshot.rewardPlanAvailable,
		snapshot.pickupCoolingDown || !snapshot.rewardPlanAvailable ? 0 : snapshot.rewardUtility,
		snapshot.pickupCoolingDown ? "cooldown" : snapshot.rewardPlanAvailable ? "useful_reachable_reward" : "no_useful_reward"};
	const auto spell = PlayerBotGoalArbiter::GoalCandidate{Goal::LearnSpell, !snapshot.spellCoolingDown && snapshot.spellPlanAvailable,
		snapshot.spellCoolingDown || !snapshot.spellPlanAvailable ? 0 : spellTrainingGoalUtility,
		snapshot.spellCoolingDown ? "cooldown" : snapshot.spellPlanAvailable ? "eligible_reachable_spell" : "no_eligible_spell"};
	const auto equipment = PlayerBotGoalArbiter::GoalCandidate{Goal::BuyEquipment,
		!snapshot.equipmentCoolingDown && snapshot.equipmentEnabled && snapshot.equipmentPlanAvailable,
		snapshot.equipmentCoolingDown || !snapshot.equipmentEnabled || !snapshot.equipmentPlanAvailable ? 0 :
			snapshot.equipmentToolAcquisition ? toolReplenishmentGoalUtility : equipmentPurchaseGoalUtility,
		snapshot.equipmentCoolingDown ? "cooldown" : !snapshot.equipmentEnabled ? "shadow_only" :
		snapshot.equipmentPlanAvailable ? snapshot.equipmentReason : "no_justified_offer"};
	const auto magic = PlayerBotGoalArbiter::GoalCandidate{Goal::MagicTraining,
		!snapshot.magicCoolingDown && snapshot.magicTrainingReason.empty(),
		!snapshot.magicCoolingDown && snapshot.magicTrainingReason.empty() ? magicTrainingGoalUtility : 0,
		snapshot.magicCoolingDown ? "cooldown" : snapshot.magicTrainingReason.empty() ? "next_tick_overflow" : snapshot.magicTrainingReason};
	const auto sellLoot = PlayerBotGoalArbiter::GoalCandidate{Goal::SellLoot,
		!snapshot.sellLootCoolingDown && snapshot.sellLootPlanAvailable && snapshot.sellLootUtility > huntGoalUtility,
		!snapshot.sellLootCoolingDown && snapshot.sellLootPlanAvailable && snapshot.sellLootUtility > huntGoalUtility ? snapshot.sellLootUtility : 0,
		snapshot.sellLootCoolingDown ? "cooldown" : snapshot.sellLootPlanAvailable && snapshot.sellLootUtility > huntGoalUtility ?
			snapshot.sellLootReason : snapshot.sellLootPlanAvailable ? "utility_below_hunt" : snapshot.sellLootReason};
	std::vector<PlayerBotGoalArbiter::GoalCandidate> result{departure, service, pickup, spell, equipment, magic, sellLoot,
	        {Goal::Hunt, !blocked || available(PlayerBotPreparationOption::RecoveryIncome), huntGoalUtility,
	            blocked ? (available(PlayerBotPreparationOption::RecoveryIncome) ? "evaluate_recovery_income" : "blocked_requirement") :
	            snapshot.huntReadiness.state == PlayerBotReadiness::Pending ? "pending_hunt_evaluation" : "autonomous_hunting_available"}};
	// Providers publish independently supported options; arbitration owns the
	// preference. No provider executes a failure-specific fallback chain.
	result.push_back({Goal::Prepare, blocked && available(PlayerBotPreparationOption::Regenerate),
	    650, "prepare_regeneration", PlayerBotPreparationOption::Regenerate});
	result.push_back({Goal::Prepare, blocked && available(PlayerBotPreparationOption::RestoreHealth),
	    660, "prepare_health", PlayerBotPreparationOption::RestoreHealth});
	result.push_back({Goal::Prepare, blocked && available(PlayerBotPreparationOption::BuyFood),
	    640, "prepare_food", PlayerBotPreparationOption::BuyFood});
	if (snapshot.recoverySpellPlanAvailable && spell.feasible) {
		for (auto& candidate : result) {
			if (candidate.goal == Goal::LearnSpell) {
				candidate.reason = "priority_recovery_spell";
			} else if (candidate.goal != Goal::Departure &&
			           !(candidate.goal == Goal::Service &&
			             (snapshot.lowCapacity || snapshot.criticalHealing || snapshot.missingSupplies != 0))) {
				candidate.feasible = false;
				candidate.reason = "deferred_recovery_spell";
			}
		}
	}
	return result;
}

} // namespace playerbot
