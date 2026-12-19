/**
 * The Forgotten Server - a free and open-source MMORPG server emulator
 * Copyright (C) 2019 Mark Samman <mark.samman@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef FS_PLAYERBOTNAVIGATIONSESSION_H
#define FS_PLAYERBOTNAVIGATIONSESSION_H

#include "gameclock.h"
#include "playerbot/nav/navigation.h"

#include <chrono>
#include <deque>
#include <limits>
#include <map>
#include <optional>
#include <set>

namespace playerbot {

enum class PlayerBotPendingMovementResult : uint8_t {
	None,
	Completed,
	Waiting,
	Mismatch,
	// A floor change landed next to its predicted tile; replan from there.
	LandingOffset,
};

struct PlayerBotNavigationOscillation {
	Position blockedTarget;
	Position blockedExpected;
	Position previousPosition;
};

class PlayerBotNavigationSession
{
	public:
		void clear();
		void adopt(const PlayerBotNavigationGoal& goal, std::deque<PlayerBotNavigationStep> steps);
		void prepareGoal(const PlayerBotNavigationGoal& goal);
		void installRoute(const PlayerBotNavigationGoal& goal, std::deque<PlayerBotNavigationStep> steps);

		const PlayerBotNavigationGoal& goal() const { return target; }
		bool routeEmpty() const { return steps.empty(); }
		const PlayerBotNavigationStep& nextStep() const { return steps.front(); }
		const PlayerBotNavigationStep* followingStep() const { return steps.size() < 2 ? nullptr : &steps[1]; }
		// Replace the next move with one that rejoins the route at the following
		// step. The caller validates both moves against the live map.
		void sidestep(const PlayerBotNavigationStep& via, Direction onward)
		{
			steps[0] = via;
			steps[1].direction = onward;
		}
		void clearRoute() { steps.clear(); }
		// Walk to a moved provider before its pending interaction step.
		void prepend(const std::deque<PlayerBotNavigationStep>& leading) { steps.insert(steps.begin(), leading.begin(), leading.end()); }
		size_t routeSize() const { return steps.size(); }
		bool hasPendingWork() const { return movementPending || worldChangePending || !steps.empty(); }
		std::optional<Position> pendingMoveTarget() const
		{
			return movementPending ? std::optional<Position>(stepTarget) : std::nullopt;
		}
		std::optional<PlayerBotNavigationStep> pendingMoveStep() const
		{
			return movementPending ? std::optional<PlayerBotNavigationStep>(movingStep) : std::nullopt;
		}

		PlayerBotPendingMovementResult observeMovement(const Position& currentPosition, bool actionPending,
		                                                   GameClock::time_point now,
		                                                   GameClock::duration timeout,
		                                                   GameClock::duration suppression);
		void beginMovement(const PlayerBotNavigationStep& step, GameClock::time_point now);
		void beginWorldChange(const PlayerBotNavigationStep& step);
		std::optional<PlayerBotNavigationStep> takeWorldChange();

		std::set<Position> activeBlockedPositions(GameClock::time_point now);
		void suppress(const Position& position, GameClock::time_point expires);
		void release(const Position& position) { temporarilyBlockedPositions.erase(position); }
		void clearBlockedPositions() { temporarilyBlockedPositions.clear(); }
		// Re-baseline the oscillation detector after a deliberate retreat.
		void resetProgress() { progressTargetSet = false; oscillationCount = 0; }

		std::optional<PlayerBotNavigationOscillation> observeProgress(
			const Position& currentPosition, const PlayerBotNavigationGoal& goal,
			GameClock::time_point now, GameClock::duration suppression);

		bool hasActiveRouteBlock(GameClock::time_point now) const { return now < blockedTargetExpires; }
		bool oscillationDetected() const { return detectedOscillation; }
		uint32_t stepFailureCount() const { return blockedStepCount; }
		void resetStepFailures() { blockedStepCount = 0; }

	private:
		std::deque<PlayerBotNavigationStep> steps;
		PlayerBotNavigationGoal target;
		bool targetSet = false;
		Position expectedPosition;
		Position stepTarget;
		PlayerBotNavigationStep movingStep;
		PlayerBotNavigationGoal progressTarget;
		bool progressTargetSet = false;
		Position progressPrevious;
		Position progressTwoAgo;
		uint32_t bestDistance = std::numeric_limits<uint32_t>::max();
		uint32_t oscillationCount = 0;
		Position blockedTarget;
		GameClock::time_point stepStarted;
		GameClock::time_point blockedTargetExpires;
		PlayerBotNavigationStep worldChangeStep;
		std::map<Position, GameClock::time_point> temporarilyBlockedPositions;
		uint32_t blockedStepCount = 0;
		bool movementPending = false;
		bool worldChangePending = false;
		bool detectedOscillation = false;
};

} // namespace playerbot

#endif
