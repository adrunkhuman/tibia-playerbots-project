/**
 * The Forgotten Server - a free and open-source MMORPG server emulator
 * Copyright (C) 2019 Mark Samman <mark.samman@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef FS_PLAYERBOTLOCALBLOCKER_H
#define FS_PLAYERBOTLOCALBLOCKER_H

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <optional>
#include <ostream>
#include <set>
#include <tuple>
#include <vector>

#include "position.h"

namespace playerbot {
	// Moving creatures clear corridors quickly; keep their tile suppression
	// brief so a passing creature does not leave a 10 s ghost wall behind.
	inline constexpr std::chrono::seconds creatureBlockSuppression(2);
	inline constexpr uint32_t localBlockerYieldTicks = 2;
	inline constexpr uint32_t localBlockerMaxPushes = 2;
	inline constexpr uint32_t localBlockerMaxPullBacks = 2;

	inline bool isCreatureBlockCause(const char* cause)
	{
		return cause && (!std::strcmp(cause, "monster") || !std::strcmp(cause, "player") ||
		                 !std::strcmp(cause, "npc") || !std::strcmp(cause, "creature"));
	}

	// A local creature obstruction far from a depot locker must not reject that
	// distant locker or trigger a full-world depot_discovery rescan.
	inline bool depotFailureIsLocalCreatureBlock(const char* reason, const char* stepFailureCause,
	                                             bool nearApproach, bool boxedIn, bool localCreatureWait)
	{
		if (localCreatureWait || boxedIn) {
			return true;
		}
		if (nearApproach || !reason || !isCreatureBlockCause(stepFailureCause)) {
			return false;
		}
		return std::strcmp(reason, "route_unavailable") == 0 ||
		       std::strcmp(reason, "navigation_stalled") == 0;
	}

	// Larger areas let blockers wander off; a stationary one there is left to
	// the bounded depot-approach budget instead of forced combat.
	inline constexpr size_t maximumEnclosedPocketTiles = 24;

	enum class PlayerBotPocketTile : uint8_t {
		Blocked,  // Not enterable even without creatures.
		Open,     // Enterable now.
		Creature, // Enterable once its creature leaves.
		Exit,     // Leaves the area: floor change, teleport, ladder, rope spot, door.
	};

	// True when the bot is sealed in by creatures: the same-floor area it can
	// walk now is small and has no exit, while the area past its creature-held
	// border reaches an exit or open ground. Free tiles beside the bot do not
	// matter (#377); an attacker standing inside a closed dead end does not seal it.
	template <typename Classify>
	bool playerBotPocketSealedByCreatures(const Position& origin, Classify&& classify,
	                                      size_t maximumTiles = maximumEnclosedPocketTiles)
	{
		std::set<Position> seen{origin};
		// Returns false when the flood reaches an exit or grows past `limit` tiles.
		auto flood = [&](std::vector<Position> area, size_t limit, bool throughCreatures, std::vector<Position>* border) {
			for (size_t index = 0; index < area.size(); ++index) {
				const Position from = area[index];
				for (int dx = -1; dx <= 1; ++dx) {
					for (int dy = -1; dy <= 1; ++dy) {
						if ((!dx && !dy) || (!from.x && dx < 0) || (!from.y && dy < 0)) continue;
						const Position next(static_cast<uint16_t>(from.x + dx), static_cast<uint16_t>(from.y + dy), from.z);
						if (!seen.insert(next).second) continue;
						const PlayerBotPocketTile tile = classify(next);
						if (tile == PlayerBotPocketTile::Exit) return false;
						if (tile == PlayerBotPocketTile::Blocked) continue;
						if (tile == PlayerBotPocketTile::Creature && !throughCreatures) {
							border->push_back(next);
							continue;
						}
						if (area.size() >= limit) return false;
						area.push_back(next);
					}
				}
			}
			return true;
		};
		std::vector<Position> border;
		if (!flood({origin}, maximumTiles, false, &border) || border.empty()) return false;
		const size_t beyond = border.size() + maximumTiles;
		return !flood(std::move(border), beyond, true, nullptr);
	}
}

enum class PlayerBotLocalBlockerAction : uint8_t {
	Yield,    // Pause briefly (1-2 ticks) without bumping or dropping the route.
	Push,     // Push a pushable creature 1 tile aside via normal creature move.
	PullBack, // Step into wider safe space to lure a chaser or give an unpushable blocker room.
	Detour,   // Suppress the blocked tile briefly (2 s) and replan / fall back to combat.
	Breakout, // Boxed in (zero free adjacent tiles): trigger immediate combat breakout.
};

struct PlayerBotPushCandidate {
	Position position;
	uint32_t freeNeighbors = 0;
};

// Choose a legal adjacent tile to push a blocking passive creature aside (#268).
// Prefer tiles off the bot's next planned step, with more open room so the
// creature is less likely to step straight back into the doorway, and further
// from the bot's current position.
inline std::optional<Position> playerBotChoosePushDestination(
    const Position& playerPosition, const Position& blockerPosition,
    const std::optional<Position>& nextStepPosition,
    const std::vector<PlayerBotPushCandidate>& candidates)
{
	const PlayerBotPushCandidate* best = nullptr;
	auto rank = [&](const PlayerBotPushCandidate& candidate) {
		const bool avoidsNextStep = !nextStepPosition || candidate.position != *nextStepPosition;
		const uint32_t distanceFromPlayer = std::max(
		    Position::getDistanceX(playerPosition, candidate.position),
		    Position::getDistanceY(playerPosition, candidate.position));
		return std::make_tuple(avoidsNextStep ? 1 : 0, candidate.freeNeighbors, distanceFromPlayer);
	};
	for (const PlayerBotPushCandidate& candidate : candidates) {
		if (candidate.position == playerPosition || candidate.position == blockerPosition) {
			continue;
		}
		if (!best) {
			best = &candidate;
			continue;
		}
		const auto candRank = rank(candidate);
		const auto bestRank = rank(*best);
		if (candRank > bestRank ||
		    (candRank == bestRank &&
		     std::tie(candidate.position.z, candidate.position.y, candidate.position.x) <
		     std::tie(best->position.z, best->position.y, best->position.x))) {
			best = &candidate;
		}
	}
	return best ? std::optional<Position>(best->position) : std::nullopt;
}

struct PlayerBotLocalBlockerObservation {
	Position currentPosition;
	Position blockedTarget;
	bool hostileAttacker = false;
	bool hasFreeNeighbor = true;
	bool hasPullBackTile = false;
	uint32_t goalDistance = 0;
	bool canPushBlocker = false;
	bool passivePullBackAllowed = false;
	bool hostilePushAllowed = false;
};

// Pure local creature-blocker policy for organic corridor movement (#298, #268).
class PlayerBotLocalBlockerPolicy
{
	public:
		void reset()
		{
			tracked = false;
			yieldCount = 0;
			pushCount = 0;
			pullBackCount = 0;
			bestGoalDistance = std::numeric_limits<uint32_t>::max();
		}

		void observeProgress(uint32_t goalDistance)
		{
			yieldCount = 0;
			tracked = false;
			if (goalDistance < bestGoalDistance) {
				bestGoalDistance = goalDistance;
				pushCount = 0;
				pullBackCount = 0;
			}
		}

		PlayerBotLocalBlockerAction decide(const PlayerBotLocalBlockerObservation& observation)
		{
			if (observation.goalDistance < bestGoalDistance) {
				bestGoalDistance = observation.goalDistance;
				pushCount = 0;
				pullBackCount = 0;
			}
			const bool pushAllowed = (!observation.hostileAttacker || observation.hostilePushAllowed) &&
			                         observation.canPushBlocker &&
			                         pushCount < playerbot::localBlockerMaxPushes;
			if (!observation.hasFreeNeighbor) {
				yieldCount = 0;
				tracked = false;
				if (pushAllowed) {
					++pushCount;
					return PlayerBotLocalBlockerAction::Push;
				}
				return PlayerBotLocalBlockerAction::Breakout;
			}
			const bool sameBlock = tracked &&
			                       trackedPosition == observation.currentPosition &&
			                       trackedTarget == observation.blockedTarget;
			if (!sameBlock) {
				tracked = true;
				trackedPosition = observation.currentPosition;
				trackedTarget = observation.blockedTarget;
				yieldCount = 1;
				return PlayerBotLocalBlockerAction::Yield;
			}
			if (yieldCount < playerbot::localBlockerYieldTicks) {
				++yieldCount;
				return PlayerBotLocalBlockerAction::Yield;
			}
			yieldCount = 0;
			tracked = false;
			if (pushAllowed) {
				++pushCount;
				return PlayerBotLocalBlockerAction::Push;
			}
			if ((observation.hostileAttacker || observation.passivePullBackAllowed) &&
			    observation.hasPullBackTile &&
			    pullBackCount < playerbot::localBlockerMaxPullBacks) {
				++pullBackCount;
				return PlayerBotLocalBlockerAction::PullBack;
			}
			return PlayerBotLocalBlockerAction::Detour;
		}

		uint32_t currentYieldCount() const { return yieldCount; }
		uint32_t currentPushCount() const { return pushCount; }
		uint32_t currentPullBackCount() const { return pullBackCount; }

	private:
		bool tracked = false;
		Position trackedPosition;
		Position trackedTarget;
		uint32_t yieldCount = 0;
		uint32_t pushCount = 0;
		uint32_t pullBackCount = 0;
		uint32_t bestGoalDistance = std::numeric_limits<uint32_t>::max();
};

#endif
