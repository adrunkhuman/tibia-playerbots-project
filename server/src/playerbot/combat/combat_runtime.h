/**
 * The Forgotten Server - a free and open-source MMORPG server emulator
 * Copyright (C) 2019 Mark Samman <mark.samman@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef FS_PLAYERBOTCOMBATRUNTIME_H
#define FS_PLAYERBOTCOMBATRUNTIME_H

#include <chrono>
#include <memory>
#include <optional>
#include <vector>

#include "gameclock.h"
#include "playerbot/combat/combat_target.h"

namespace playerbot {

enum class PlayerBotCombatCommand : uint8_t {
	None,
	AttackTraversal,
	AttackDefensive,
	Abandon,
	BeginLoot,
	CompleteDefensiveCombat,
};

struct PlayerBotCombatDecision {
	PlayerBotCombatCommand command = PlayerBotCombatCommand::None;
	PlayerBotTarget target;
	PlayerBotExpectedCorpse expectedCorpse;
	Position destination;
	bool routeCritical = false;
	const char* result = nullptr;
	const char* reason = nullptr;
	bool intendedStep = false;
	double predictedFightDamage = 0;
	double predictedFightSeconds = 0;
};

struct PlayerBotCombatTargetSnapshot {
	bool present = false;
	bool removed = false;
	bool dead = false;
	bool visible = false;
	bool visibleCreature = false;
	bool adjacent = false;
	bool attacksPlayer = false;
	bool attackedByPlayer = false;
	PlayerBotTarget target;
	std::optional<int32_t> health;
};

struct PlayerBotCombatSnapshot {
	Position currentPosition;
	GameClock::time_point now;
	PlayerBotCombatTargetSnapshot traversal;
	PlayerBotCombatTargetSnapshot defensive;
};

inline std::optional<PlayerBotCombatDecision> playerBotDefensiveLifetimeCompletion(
	const PlayerBotDefensiveTarget& active, const PlayerBotCombatTargetSnapshot& observed)
{
	if (observed.present && !observed.removed && !observed.dead) return std::nullopt;
	return PlayerBotCombatDecision{PlayerBotCombatCommand::CompleteDefensiveCombat,
	                               {active.id, active.position, active.name}, {}, {},
	                               active.routeCritical, "success", "target_defeated"};
}

struct PlayerBotCombatRuntimeConfig {
	GameClock::duration combatTimeout;
	GameClock::duration traversalSuppression;
	GameClock::duration defensiveNoProgressTimeout = std::chrono::seconds(20);
};

inline bool playerBotDefensiveCombatTimeoutApplies(bool movementFallback, bool timedOut)
{
	return !movementFallback && timedOut;
}

inline bool playerBotDefensiveCombatShouldAbortForExhaustedSupply(
    bool routeCritical, bool inHuntPhase, bool recoveryLoadoutActive, bool throwingWeaponExhausted, bool boxedIn)
{
	return !routeCritical && inHuntPhase && !recoveryLoadoutActive && throwingWeaponExhausted && !boxedIn;
}

// Owns combat transitions. The controller supplies already eligible world candidates and executes commands.
class PlayerBotCombatRuntime
{
	public:
		explicit PlayerBotCombatRuntime(PlayerBotCombatRuntimeConfig config);
		~PlayerBotCombatRuntime();

		std::optional<PlayerBotCombatDecision> selectTraversalAttack(std::vector<PlayerBotTraversalCandidate> candidates,
		                                                              const Position& currentPosition,
		                                                              GameClock::time_point now);
		std::optional<PlayerBotCombatDecision> selectDefensiveAttack(std::vector<PlayerBotDefensiveTarget> candidates,
		                                                              const Position& currentPosition,
		                                                              GameClock::time_point now);
		PlayerBotCombatDecision confirmAttack(const PlayerBotCombatDecision& command, bool accepted,
		                                     GameClock::time_point now);
		PlayerBotCombatDecision advance(const PlayerBotCombatSnapshot& snapshot);
		void suppressTraversalTarget(uint32_t id, GameClock::time_point now,
		                             GameClock::duration suppression);
		std::optional<PlayerBotTraversalTarget> clearTraversalTarget();
		std::optional<PlayerBotDefensiveTarget> clearDefensiveTarget();

		bool hasDefensiveCombat() const;
		bool hasActiveCombat() const;
		std::optional<PlayerBotTarget> activeTarget() const;
		std::optional<PlayerBotTraversalTarget> traversalTarget() const;
		std::optional<PlayerBotDefensiveTarget> defensiveTarget() const;

	private:
		PlayerBotCombatRuntimeConfig config;
		class PlayerBotTargetingSessionImpl;
		std::unique_ptr<PlayerBotTargetingSessionImpl> session;
};

} // namespace playerbot

#endif
