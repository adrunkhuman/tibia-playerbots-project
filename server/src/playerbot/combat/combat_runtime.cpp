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

#include "playerbot/combat/combat_runtime.h"
#include "gameclock.h"
#include "playerbot/combat/targeting_session.h"

namespace playerbot {

class PlayerBotCombatRuntime::PlayerBotTargetingSessionImpl {
	public:
		PlayerBotTargetingSession value;
};

PlayerBotCombatRuntime::PlayerBotCombatRuntime(PlayerBotCombatRuntimeConfig config) :
	config(config), session(std::make_unique<PlayerBotTargetingSessionImpl>())
{}

PlayerBotCombatRuntime::~PlayerBotCombatRuntime() = default;

namespace {
	uint32_t targetDistance(const Position& from, const Position& target)
	{
		return std::max(Position::getDistanceX(from, target), Position::getDistanceY(from, target));
	}
}

std::optional<PlayerBotCombatDecision> PlayerBotCombatRuntime::selectTraversalAttack(
	std::vector<PlayerBotTraversalCandidate> candidates, const Position& currentPosition, GameClock::time_point now)
{
	std::vector<PlayerBotTarget> targets;
	targets.reserve(candidates.size());
	for (const PlayerBotTraversalCandidate& candidate : candidates) {
		targets.push_back({candidate.id, candidate.position, candidate.name});
	}
	const auto selected = session->value.selectVisibleTarget(std::move(targets), currentPosition, now);
	if (!selected) {
		return std::nullopt;
	}
	auto candidate = std::find_if(candidates.begin(), candidates.end(), [&selected](const PlayerBotTraversalCandidate& value) {
		return value.id == selected->id;
	});
	return PlayerBotCombatDecision{PlayerBotCombatCommand::AttackTraversal, *selected,
	                               candidate == candidates.end() ? PlayerBotExpectedCorpse{} : candidate->expectedCorpse};
}

std::optional<PlayerBotCombatDecision> PlayerBotCombatRuntime::selectDefensiveAttack(
	std::vector<PlayerBotDefensiveTarget> candidates, const Position& currentPosition, GameClock::time_point now)
{
	const auto selected = session->value.selectDefensiveTarget(std::move(candidates), currentPosition, now);
	if (!selected) {
		return std::nullopt;
	}
	PlayerBotCombatDecision decision{PlayerBotCombatCommand::AttackDefensive,
	                                 {selected->id, selected->position, selected->name}, {}, {},
	                                 selected->routeCritical};
	decision.intendedStep = selected->intendedStep;
	decision.predictedFightDamage = selected->predictedFightDamage;
	decision.predictedFightSeconds = selected->predictedFightSeconds;
	return decision;
}

PlayerBotCombatDecision PlayerBotCombatRuntime::confirmAttack(const PlayerBotCombatDecision& command, bool accepted,
	GameClock::time_point now)
{
	PlayerBotCombatDecision result = command;
	if (!accepted) {
		result.result = "failed";
		result.reason = "target_rejected";
		result.command = PlayerBotCombatCommand::None;
		return result;
	}
	if (command.command == PlayerBotCombatCommand::AttackTraversal) {
		session->value.beginTraversalCombat(command.target, command.expectedCorpse, now);
		result.result = "started";
		return result;
	}
	if (command.command == PlayerBotCombatCommand::AttackDefensive) {
		PlayerBotDefensiveTarget target;
		target.id = command.target.id;
		target.position = command.target.position;
		target.name = command.target.name;
		target.routeCritical = command.routeCritical;
		target.intendedStep = command.intendedStep;
		target.predictedFightDamage = command.predictedFightDamage;
		target.predictedFightSeconds = command.predictedFightSeconds;
		session->value.beginDefensiveCombat(std::move(target), now);
		result.result = "started";
		return result;
	}
	result.command = PlayerBotCombatCommand::None;
	return result;
}

PlayerBotCombatDecision PlayerBotCombatRuntime::advance(const PlayerBotCombatSnapshot& snapshot)
{
	if (const auto defensive = session->value.defensiveTarget()) {
		const PlayerBotCombatTargetSnapshot& target = snapshot.defensive;
		if (const auto completion = playerBotDefensiveLifetimeCompletion(*defensive, target)) {
			return *completion;
		}
		if ((!defensive->routeCritical && !target.attacksPlayer) || !target.visible ||
		    !target.visibleCreature || !target.adjacent) {
			return {PlayerBotCombatCommand::CompleteDefensiveCombat, {defensive->id, defensive->position, defensive->name}, {}, {},
			        defensive->routeCritical, "skipped", "threat_disengaged"};
		}
		if (!target.attackedByPlayer) {
			return {PlayerBotCombatCommand::CompleteDefensiveCombat, {defensive->id, defensive->position, defensive->name}, {}, {},
			        defensive->routeCritical, "failed", "target_lost"};
		}
		if (target.health) {
			session->value.observeDefensiveTargetHealth(*target.health, snapshot.now);
			if (defensive->routeCritical &&
			    session->value.defensiveCombatNoProgressTimedOut(snapshot.now, config.defensiveNoProgressTimeout)) {
				session->value.suppressDefensiveTarget(defensive->id, snapshot.now + config.traversalSuppression);
				return {PlayerBotCombatCommand::CompleteDefensiveCombat, {defensive->id, defensive->position, defensive->name}, {}, {},
				        defensive->routeCritical, "failed", "defensive_no_progress"};
			}
		}
		// A movement fallback must not release and reacquire the same persistent
		// attacker merely because the generic defensive-combat timer elapsed.
		if (playerBotDefensiveCombatTimeoutApplies(
		        defensive->routeCritical,
		        session->value.defensiveCombatTimedOut(snapshot.now, config.combatTimeout))) {
			session->value.suppressDefensiveTarget(defensive->id, snapshot.now + config.traversalSuppression);
			return {PlayerBotCombatCommand::CompleteDefensiveCombat, {defensive->id, defensive->position, defensive->name}, {}, {},
			        defensive->routeCritical, "failed", "combat_timeout"};
		}
		session->value.updateDefensiveTargetPosition(target.target.position);
		return {};
	}

	const auto traversal = session->value.traversalTarget();
	if (!traversal) {
		return {};
	}
	const PlayerBotCombatTargetSnapshot& target = snapshot.traversal;
	if (!target.present || target.removed || target.dead) {
		const auto defeated = session->value.takeDefeatedTraversalTarget();
		return {PlayerBotCombatCommand::BeginLoot, defeated ? PlayerBotTarget{defeated->id, defeated->position, defeated->name} : PlayerBotTarget{},
		        defeated ? defeated->expectedCorpse : PlayerBotExpectedCorpse{}};
	}
	if (!target.visible || !target.visibleCreature || !target.attackedByPlayer) {
		session->value.suppressTraversalTarget(target.target.id, snapshot.now + config.traversalSuppression);
		return {PlayerBotCombatCommand::Abandon, {traversal->id, traversal->position, traversal->name}, traversal->expectedCorpse,
		        {}, false, "abandoned", "target_lost"};
	}
	if (session->value.traversalCombatTimedOut(snapshot.now, config.combatTimeout)) {
		session->value.suppressTraversalTarget(target.target.id, snapshot.now + config.traversalSuppression);
		return {PlayerBotCombatCommand::Abandon, {traversal->id, traversal->position, traversal->name}, traversal->expectedCorpse, {}, false,
		        "failed", "combat_timeout"};
	}
	session->value.updateTraversalTargetPosition(target.target.position);
	return {};
}

void PlayerBotCombatRuntime::suppressTraversalTarget(uint32_t id, GameClock::time_point now,
	                                                  GameClock::duration suppression)
{
	session->value.suppressTraversalTarget(id, now + suppression);
}

std::optional<PlayerBotTraversalTarget> PlayerBotCombatRuntime::clearTraversalTarget() { return session->value.clearTraversalTarget(); }
std::optional<PlayerBotDefensiveTarget> PlayerBotCombatRuntime::clearDefensiveTarget() { return session->value.clearDefensiveTarget(); }
bool PlayerBotCombatRuntime::hasDefensiveCombat() const { return session->value.defensiveTarget().has_value(); }
bool PlayerBotCombatRuntime::hasActiveCombat() const { return session->value.activeTarget().has_value(); }
std::optional<PlayerBotTarget> PlayerBotCombatRuntime::activeTarget() const { return session->value.activeTarget(); }
std::optional<PlayerBotTraversalTarget> PlayerBotCombatRuntime::traversalTarget() const { return session->value.traversalTarget(); }
std::optional<PlayerBotDefensiveTarget> PlayerBotCombatRuntime::defensiveTarget() const { return session->value.defensiveTarget(); }

} // namespace playerbot
