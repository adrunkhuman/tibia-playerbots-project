/**
 * The Forgotten Server - a free and open-source MMORPG server emulator
 * Copyright (C) 2019 Mark Samman <mark.samman@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef FS_PLAYERBOTGOALARBITER_H
#define FS_PLAYERBOTGOALARBITER_H

#include "gameclock.h"
#include "playerbot/economy/preparation.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace playerbot {

class PlayerBotGoalArbiter {
	public:
		enum class TopLevelGoal : uint8_t {
			Departure,
			Service,
			PickupReward,
			LearnSpell,
			BuyEquipment,
			MagicTraining,
			SellLoot,
			Hunt,
			Prepare,
		};

		struct GoalCandidate {
			TopLevelGoal goal;
			bool feasible;
			int32_t utility;
			std::string reason;
			PlayerBotPreparationOption preparation = PlayerBotPreparationOption::None;
		};

		struct GoalDecision {
			uint64_t id;
			TopLevelGoal previousGoal;
			std::vector<GoalCandidate> candidates;
			std::optional<GoalCandidate> selected;
			bool forced = false;

			const GoalCandidate& candidate(TopLevelGoal goal) const;
		};

		TopLevelGoal activeGoal() const;
		uint64_t decisionId() const;
		bool isCoolingDown(TopLevelGoal goal, GameClock::time_point now) const;

		static const char* goalName(TopLevelGoal goal);

	private:
		friend class PlayerBotProgressionRuntime;

		GoalDecision decide(std::vector<GoalCandidate> candidates);
		GoalDecision force(GoalCandidate candidate);
		void apply(const GoalDecision& decision);
		void setActiveGoal(TopLevelGoal goal);
		void setCooldown(TopLevelGoal goal, GameClock::duration duration);
		GameClock::time_point& cooldownUntil(TopLevelGoal goal);
		const GameClock::time_point& cooldownUntil(TopLevelGoal goal) const;

		TopLevelGoal currentGoal = TopLevelGoal::Service;
		uint64_t currentDecisionId = 0;
		GameClock::time_point pickupRewardCooldownUntil;
		GameClock::time_point spellTrainingCooldownUntil;
		GameClock::time_point equipmentPurchaseCooldownUntil;
		GameClock::time_point magicTrainingCooldownUntil;
		GameClock::time_point sellLootCooldownUntil;
};

} // namespace playerbot

#endif
