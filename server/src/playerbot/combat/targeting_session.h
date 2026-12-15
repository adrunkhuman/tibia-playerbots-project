/**
 * The Forgotten Server - a free and open-source MMORPG server emulator
 * Copyright (C) 2019 Mark Samman <mark.samman@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef FS_PLAYERBOTTARGETINGSESSION_H
#define FS_PLAYERBOTTARGETINGSESSION_H

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "gameclock.h"
#include "playerbot/combat/combat_target.h"

namespace playerbot {

// The combat runtime supplies only candidates that are valid under controller policy.
class PlayerBotTargetingSession
{
	public:
		std::optional<PlayerBotTarget> selectVisibleTarget(std::vector<PlayerBotTarget> candidates,
		                                                   const Position& currentPosition,
		                                                   GameClock::time_point now);
		std::optional<PlayerBotDefensiveTarget> selectDefensiveTarget(
			std::vector<PlayerBotDefensiveTarget> candidates, const Position& currentPosition,
			GameClock::time_point now);

		void beginTraversalCombat(PlayerBotTarget target, PlayerBotExpectedCorpse expectedCorpse,
		                          GameClock::time_point now);
		const std::optional<PlayerBotTraversalTarget>& traversalTarget() const { return activeTraversalTarget; }
		void updateTraversalTargetPosition(const Position& position);
		bool traversalCombatTimedOut(GameClock::time_point now,
		                             GameClock::duration timeout) const;
		std::optional<PlayerBotTraversalTarget> takeDefeatedTraversalTarget();
		std::optional<PlayerBotTraversalTarget> clearTraversalTarget();
		void suppressTraversalTarget(uint32_t id, GameClock::time_point expires);

		void beginDefensiveCombat(PlayerBotDefensiveTarget target, GameClock::time_point now);
		const std::optional<PlayerBotDefensiveTarget>& defensiveTarget() const { return activeDefensiveTarget; }
		void updateDefensiveTargetPosition(const Position& position);
		void observeDefensiveTargetHealth(int32_t health, GameClock::time_point now);
		bool defensiveCombatTimedOut(GameClock::time_point now,
		                             GameClock::duration timeout) const;
		bool defensiveCombatNoProgressTimedOut(GameClock::time_point now,
		                                       GameClock::duration timeout) const;
		std::optional<PlayerBotDefensiveTarget> clearDefensiveTarget();
		void suppressDefensiveTarget(uint32_t id, GameClock::time_point expires);

		std::optional<PlayerBotTarget> activeTarget() const;

	private:
		std::optional<PlayerBotTraversalTarget> activeTraversalTarget;
		std::optional<PlayerBotDefensiveTarget> activeDefensiveTarget;
		GameClock::time_point traversalCombatStarted;
		GameClock::time_point defensiveCombatStarted;
		PlayerBotDefensiveProgressTracker defensiveProgress;
		std::unordered_map<uint32_t, GameClock::time_point> suppressedTraversalTargets;
		std::unordered_map<uint32_t, GameClock::time_point> suppressedDefensiveTargets;
};

} // namespace playerbot

#endif
