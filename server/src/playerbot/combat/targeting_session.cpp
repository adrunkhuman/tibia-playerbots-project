/**
 * The Forgotten Server - a free and open-source MMORPG server emulator
 * Copyright (C) 2019 Mark Samman <mark.samman@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include "otpch.h"

#include "playerbot/combat/targeting_session.h"
#include "gameclock.h"

namespace playerbot {

namespace {
	uint32_t targetDistance(const Position& from, const Position& target)
	{
		return std::max(Position::getDistanceX(from, target), Position::getDistanceY(from, target));
	}
}

std::optional<PlayerBotTarget> PlayerBotTargetingSession::selectVisibleTarget(
	std::vector<PlayerBotTarget> candidates, const Position& currentPosition, GameClock::time_point now)
{
	for (auto suppressed = suppressedTraversalTargets.begin(); suppressed != suppressedTraversalTargets.end();) {
		if (suppressed->second <= now) {
			suppressed = suppressedTraversalTargets.erase(suppressed);
		} else {
			++suppressed;
		}
	}
	std::sort(candidates.begin(), candidates.end(), [&currentPosition](const PlayerBotTarget& left, const PlayerBotTarget& right) {
		const uint32_t leftDistance = targetDistance(currentPosition, left.position);
		const uint32_t rightDistance = targetDistance(currentPosition, right.position);
		return leftDistance == rightDistance ? left.id < right.id : leftDistance < rightDistance;
	});
	for (const PlayerBotTarget& candidate : candidates) {
		if (suppressedTraversalTargets.find(candidate.id) == suppressedTraversalTargets.end()) {
			return candidate;
		}
	}
	return std::nullopt;
}

std::optional<PlayerBotDefensiveTarget> PlayerBotTargetingSession::selectDefensiveTarget(
	std::vector<PlayerBotDefensiveTarget> candidates, const Position& currentPosition, GameClock::time_point now)
{
	for (auto suppressed = suppressedDefensiveTargets.begin(); suppressed != suppressedDefensiveTargets.end();) {
		if (suppressed->second <= now) {
			suppressed = suppressedDefensiveTargets.erase(suppressed);
		} else {
			++suppressed;
		}
	}
	candidates.erase(std::remove_if(candidates.begin(), candidates.end(), [this](const PlayerBotDefensiveTarget& candidate) {
		return !candidate.routeCritical && suppressedDefensiveTargets.find(candidate.id) != suppressedDefensiveTargets.end();
	}), candidates.end());
	std::sort(candidates.begin(), candidates.end(), [&currentPosition](const PlayerBotDefensiveTarget& left,
	                                                                  const PlayerBotDefensiveTarget& right) {
		return playerBotPreferDefensiveTarget(left, right, currentPosition);
	});
	return candidates.empty() ? std::nullopt : std::optional<PlayerBotDefensiveTarget>(candidates.front());
}

void PlayerBotTargetingSession::beginTraversalCombat(PlayerBotTarget target, PlayerBotExpectedCorpse expectedCorpse,
	                                                  GameClock::time_point now)
{
	PlayerBotTraversalTarget traversalTarget;
	traversalTarget.id = target.id;
	traversalTarget.position = target.position;
	traversalTarget.name = std::move(target.name);
	traversalTarget.expectedCorpse = expectedCorpse;
	activeTraversalTarget = std::move(traversalTarget);
	traversalCombatStarted = now;
}

void PlayerBotTargetingSession::updateTraversalTargetPosition(const Position& position)
{
	if (activeTraversalTarget) {
		activeTraversalTarget->position = position;
	}
}

bool PlayerBotTargetingSession::traversalCombatTimedOut(GameClock::time_point now,
	                                                       GameClock::duration timeout) const
{
	return activeTraversalTarget && now - traversalCombatStarted >= timeout;
}

std::optional<PlayerBotTraversalTarget> PlayerBotTargetingSession::takeDefeatedTraversalTarget()
{
	std::optional<PlayerBotTraversalTarget> target = std::move(activeTraversalTarget);
	activeTraversalTarget.reset();
	return target;
}

std::optional<PlayerBotTraversalTarget> PlayerBotTargetingSession::clearTraversalTarget()
{
	return takeDefeatedTraversalTarget();
}

void PlayerBotTargetingSession::suppressTraversalTarget(uint32_t id, GameClock::time_point expires)
{
	if (id != 0) {
		suppressedTraversalTargets[id] = expires;
	}
}

void PlayerBotTargetingSession::beginDefensiveCombat(PlayerBotDefensiveTarget target, GameClock::time_point now)
{
	activeDefensiveTarget = std::move(target);
	defensiveCombatStarted = now;
	defensiveProgress.reset(now);
}

void PlayerBotTargetingSession::updateDefensiveTargetPosition(const Position& position)
{
	if (activeDefensiveTarget) {
		activeDefensiveTarget->position = position;
	}
}

void PlayerBotTargetingSession::observeDefensiveTargetHealth(int32_t health, GameClock::time_point now)
{
	if (activeDefensiveTarget) {
		defensiveProgress.observeHealth(health, now);
	}
}

bool PlayerBotTargetingSession::defensiveCombatTimedOut(GameClock::time_point now,
	                                                       GameClock::duration timeout) const
{
	return activeDefensiveTarget && now - defensiveCombatStarted >= timeout;
}

bool PlayerBotTargetingSession::defensiveCombatNoProgressTimedOut(GameClock::time_point now,
	                                                                 GameClock::duration timeout) const
{
	return activeDefensiveTarget && defensiveProgress.timedOut(now, timeout);
}

std::optional<PlayerBotDefensiveTarget> PlayerBotTargetingSession::clearDefensiveTarget()
{
	std::optional<PlayerBotDefensiveTarget> target = std::move(activeDefensiveTarget);
	activeDefensiveTarget.reset();
	defensiveProgress.lowestHealth.reset();
	return target;
}

void PlayerBotTargetingSession::suppressDefensiveTarget(uint32_t id, GameClock::time_point expires)
{
	if (id != 0) {
		suppressedDefensiveTargets[id] = expires;
	}
}

std::optional<PlayerBotTarget> PlayerBotTargetingSession::activeTarget() const
{
	if (activeDefensiveTarget) {
		PlayerBotTarget target;
		target.id = activeDefensiveTarget->id;
		target.position = activeDefensiveTarget->position;
		target.name = activeDefensiveTarget->name;
		return target;
	}
	if (activeTraversalTarget) {
		PlayerBotTarget target;
		target.id = activeTraversalTarget->id;
		target.position = activeTraversalTarget->position;
		target.name = activeTraversalTarget->name;
		return target;
	}
	return std::nullopt;
}

} // namespace playerbot
