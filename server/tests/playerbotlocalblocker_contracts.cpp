// Pure local creature-blocker policy and depot local-obstruction contracts (#298).
#include "playerbot/nav/local_blocker.h"
#include "playerbot/nav/approach.h"

#include <cassert>
#include <initializer_list>
#include <string>
#include <vector>
#include <iostream>

using namespace playerbot;

namespace {
using Action = PlayerBotLocalBlockerAction;
using Verdict = PlayerBotApproachVerdict;

void yieldThenPullBackThenDetour()
{
	PlayerBotLocalBlockerPolicy policy;
	const Position pos(33053, 31835, 8);
	const Position blocker(33053, 31836, 8);
	PlayerBotLocalBlockerObservation obs{pos, blocker, true, true, true, 120};

	// Two ticks of patience before pulling back in a 1-tile choke.
	assert(policy.decide(obs) == Action::Yield);
	assert(policy.currentYieldCount() == 1);
	assert(policy.decide(obs) == Action::Yield);
	assert(policy.currentYieldCount() == 2);

	// Still blocked by a hostile chaser with wider space behind -> PullBack #1.
	assert(policy.decide(obs) == Action::PullBack);
	assert(policy.currentPullBackCount() == 1);

	// Next choke encounter without forward progress: yields twice, PullBack #2.
	assert(policy.decide(obs) == Action::Yield);
	assert(policy.decide(obs) == Action::Yield);
	assert(policy.decide(obs) == Action::PullBack);
	assert(policy.currentPullBackCount() == 2);

	// Pull-back budget exhausted without forward progress -> Detour (bounded).
	assert(policy.decide(obs) == Action::Yield);
	assert(policy.decide(obs) == Action::Yield);
	assert(policy.decide(obs) == Action::Detour);

	// Genuine forward progress resets the pull-back budget.
	policy.observeProgress(115);
	assert(policy.currentPullBackCount() == 0);
	assert(policy.decide(obs) == Action::Yield);
	assert(policy.decide(obs) == Action::Yield);
	assert(policy.decide(obs) == Action::PullBack);
}

void passiveOrDeadEndSkipsPullBack()
{
	PlayerBotLocalBlockerPolicy passive;
	const Position pos(32350, 32220, 7);
	const Position dog(32351, 32220, 7);
	// Passive creature: yield twice, then Detour (never pull-back to lure a non-chaser).
	PlayerBotLocalBlockerObservation obs{pos, dog, false, true, true, 30};
	assert(passive.decide(obs) == Action::Yield);
	assert(passive.decide(obs) == Action::Yield);
	assert(passive.decide(obs) == Action::Detour);

	// Hostile monster with no pull-back room: yield twice, then Detour.
	PlayerBotLocalBlockerPolicy deadEnd;
	PlayerBotLocalBlockerObservation noRoom{pos, dog, true, true, false, 30};
	assert(deadEnd.decide(noRoom) == Action::Yield);
	assert(deadEnd.decide(noRoom) == Action::Yield);
	assert(deadEnd.decide(noRoom) == Action::Detour);
}

void boxedInImmediateBreakout()
{
	PlayerBotLocalBlockerPolicy policy;
	const Position pos(32607, 31697, 8);
	const Position wasp(32608, 31697, 8);
	// Zero free adjacent tiles -> immediate Breakout without yielding.
	PlayerBotLocalBlockerObservation boxed{pos, wasp, true, false, false, 80};
	assert(policy.decide(boxed) == Action::Breakout);
	assert(policy.currentYieldCount() == 0);
}

void passivePushThenDetourAndProgressReset()
{
	PlayerBotLocalBlockerPolicy policy;
	const Position pos(32336, 31798, 7);
	const Position doorwayCat(32337, 31798, 7);
	PlayerBotLocalBlockerObservation pushable{pos, doorwayCat, false, true, false, 15, true, false};

	// Two ticks of patience, then push #1.
	assert(policy.decide(pushable) == Action::Yield);
	assert(policy.decide(pushable) == Action::Yield);
	assert(policy.decide(pushable) == Action::Push);
	assert(policy.currentPushCount() == 1);

	// Still blocked without forward progress -> yield twice, push #2.
	assert(policy.decide(pushable) == Action::Yield);
	assert(policy.decide(pushable) == Action::Yield);
	assert(policy.decide(pushable) == Action::Push);
	assert(policy.currentPushCount() == 2);

	// Push budget exhausted -> escalate to Detour (combat/replan fallback).
	assert(policy.decide(pushable) == Action::Yield);
	assert(policy.decide(pushable) == Action::Yield);
	assert(policy.decide(pushable) == Action::Detour);

	// Genuine forward progress resets the push budget.
	policy.observeProgress(10);
	assert(policy.currentPushCount() == 0);
	assert(policy.decide(pushable) == Action::Yield);
	assert(policy.decide(pushable) == Action::Yield);
	assert(policy.decide(pushable) == Action::Push);
	assert(policy.currentPushCount() == 1);
}

void boxedInPassivePushesBeforeBreakout()
{
	PlayerBotLocalBlockerPolicy policy;
	const Position pos(32336, 31798, 7);
	const Position doorwayCat(32337, 31798, 7);
	PlayerBotLocalBlockerObservation boxedPassive{pos, doorwayCat, false, false, false, 15, true, false};

	// Boxed in behind a pushable passive creature: push immediately (no yield), bounded to 2, then Breakout.
	assert(policy.decide(boxedPassive) == Action::Push);
	assert(policy.decide(boxedPassive) == Action::Push);
	assert(policy.decide(boxedPassive) == Action::Breakout);

	// Hostile attacker without hostilePushAllowed never triggers Push even if canPushBlocker is set.
	PlayerBotLocalBlockerPolicy hostilePolicy;
	PlayerBotLocalBlockerObservation boxedHostile{pos, doorwayCat, true, false, false, 15, true, false, false};
	assert(hostilePolicy.decide(boxedHostile) == Action::Breakout);

	// Boxed-in hostile attacker with hostilePushAllowed pushes immediately (up to 2), then Breakout.
	PlayerBotLocalBlockerPolicy hostilePushBoxed;
	PlayerBotLocalBlockerObservation boxedHostilePush{pos, doorwayCat, true, false, false, 15, true, false, true};
	assert(hostilePushBoxed.decide(boxedHostilePush) == Action::Push);
	assert(hostilePushBoxed.decide(boxedHostilePush) == Action::Push);
	assert(hostilePushBoxed.decide(boxedHostilePush) == Action::Breakout);

	// Corridor hostile attacker with hostilePushAllowed (e.g. mana/spear exhausted): yields twice, pushes up to 2, then Detour.
	PlayerBotLocalBlockerPolicy hostilePushCorridor;
	PlayerBotLocalBlockerObservation corridorHostilePush{pos, doorwayCat, true, true, false, 15, true, false, true};
	assert(hostilePushCorridor.decide(corridorHostilePush) == Action::Yield);
	assert(hostilePushCorridor.decide(corridorHostilePush) == Action::Yield);
	assert(hostilePushCorridor.decide(corridorHostilePush) == Action::Push);
	assert(hostilePushCorridor.decide(corridorHostilePush) == Action::Yield);
	assert(hostilePushCorridor.decide(corridorHostilePush) == Action::Yield);
	assert(hostilePushCorridor.decide(corridorHostilePush) == Action::Push);
	assert(hostilePushCorridor.decide(corridorHostilePush) == Action::Yield);
	assert(hostilePushCorridor.decide(corridorHostilePush) == Action::Yield);
	assert(hostilePushCorridor.decide(corridorHostilePush) == Action::Detour);
}

void passiveUnattackableUsesPullBackWhenAllowed()
{
	PlayerBotLocalBlockerPolicy policy;
	const Position pos(32336, 31798, 7);
	const Position npc(32337, 31798, 7);
	PlayerBotLocalBlockerObservation obs{pos, npc, false, true, true, 20, false, true};

	assert(policy.decide(obs) == Action::Yield);
	assert(policy.decide(obs) == Action::Yield);
	assert(policy.decide(obs) == Action::PullBack);
	assert(policy.currentPullBackCount() == 1);

	assert(policy.decide(obs) == Action::Yield);
	assert(policy.decide(obs) == Action::Yield);
	assert(policy.decide(obs) == Action::PullBack);
	assert(policy.currentPullBackCount() == 2);

	assert(policy.decide(obs) == Action::Yield);
	assert(policy.decide(obs) == Action::Yield);
	assert(policy.decide(obs) == Action::Detour);
}

void pushDestinationPreferenceRanking()
{
	const Position player(32336, 31798, 7);
	const Position blocker(32337, 31798, 7);
	const Position nextStep(32338, 31798, 7);

	// Excludes player and blocker positions; prefers off-path tiles over nextStep even if nextStep has more room.
	const std::vector<PlayerBotPushCandidate> candidates{
	    {player, 8},
	    {blocker, 8},
	    {nextStep, 7},
	    {Position(32337, 31797, 7), 3},
	    {Position(32338, 31797, 7), 3},
	    {Position(32338, 31799, 7), 5},
	};
	const auto best = playerBotChoosePushDestination(player, blocker, nextStep, candidates);
	assert(best.has_value());
	assert(*best == Position(32338, 31799, 7));

	// Equal freeNeighbors off-path prefers further from player (Chebyshev 2 vs 1).
	const std::vector<PlayerBotPushCandidate> tieRoom{
	    {Position(32337, 31797, 7), 4},
	    {Position(32338, 31797, 7), 4},
	};
	const auto further = playerBotChoosePushDestination(player, blocker, nextStep, tieRoom);
	assert(further.has_value());
	assert(*further == Position(32338, 31797, 7));

	// Falls back to nextStep if it is the only valid tile.
	const auto onlyNext = playerBotChoosePushDestination(player, blocker, nextStep, {{nextStep, 2}});
	assert(onlyNext.has_value());
	assert(*onlyNext == nextStep);

	// Empty or invalid-only candidate list returns nullopt.
	assert(!playerBotChoosePushDestination(player, blocker, nextStep, {{player, 5}, {blocker, 5}}).has_value());
}

void depotLocalCreatureClassification()
{
	// Remote-from-depot route_unavailable / navigation_stalled caused by a creature
	// must NOT reject the distant depot locker (#298).
	assert(playerbot::depotFailureIsLocalCreatureBlock("route_unavailable", "monster", false, false, false));
	assert(playerbot::depotFailureIsLocalCreatureBlock("navigation_stalled", "monster", false, false, false));
	assert(playerbot::depotFailureIsLocalCreatureBlock("route_unavailable", "npc", false, false, false));
	assert(playerbot::depotFailureIsLocalCreatureBlock("route_unavailable", "player", false, false, false));

	// Boxed-in or active local creature wait always holds the locker.
	assert(playerbot::depotFailureIsLocalCreatureBlock("route_unavailable", "none", false, true, false));
	assert(playerbot::depotFailureIsLocalCreatureBlock(nullptr, "none", false, false, true));

	// Near the depot approach itself, or for non-creature causes, allow normal locker rejection.
	assert(!playerbot::depotFailureIsLocalCreatureBlock("route_unavailable", "monster", true, false, false));
	assert(!playerbot::depotFailureIsLocalCreatureBlock("approach_occupied", "player", true, false, false));
	assert(!playerbot::depotFailureIsLocalCreatureBlock("route_unavailable", "tile_blocked", false, false, false));
	assert(!playerbot::depotFailureIsLocalCreatureBlock("route_unavailable", "cleared", false, false, false));

	// Bounded wait via PlayerBotApproach prevents infinite stalls if a corridor stays permanently sealed.
	PlayerBotApproach approach;
	for (uint32_t i = 0; i < PlayerBotApproachLimits::blockedWaits; ++i) {
		assert(approach.blocked() == Verdict::Wait);
	}
	assert(approach.blocked() == Verdict::Exhausted);
}

// Rows are y, columns x, origin at '@': '.' open, '#' blocked, 'M' creature,
// 'S' stairs, 'L' ladder, 'R' rope spot (all three are exits to the controller).
bool sealedPocket(std::initializer_list<const char*> rows, size_t maximumTiles = maximumEnclosedPocketTiles)
{
	std::vector<std::string> grid(rows.begin(), rows.end());
	Position origin;
	for (size_t y = 0; y < grid.size(); ++y) {
		for (size_t x = 0; x < grid[y].size(); ++x) {
			if (grid[y][x] == '@') origin = Position(static_cast<uint16_t>(100 + x), static_cast<uint16_t>(100 + y), 7);
		}
	}
	return playerBotPocketSealedByCreatures(origin, [&grid](const Position& position) {
		const int x = position.x - 100;
		const int y = position.y - 100;
		if (y < 0 || x < 0 || y >= static_cast<int>(grid.size()) || x >= static_cast<int>(grid[y].size())) {
			return PlayerBotPocketTile::Blocked;
		}
		switch (grid[y][x]) {
			case '.': case '@': return PlayerBotPocketTile::Open;
			case 'M': return PlayerBotPocketTile::Creature;
			case 'S': case 'L': case 'R': return PlayerBotPocketTile::Exit;
			default: return PlayerBotPocketTile::Blocked;
		}
	}, maximumTiles);
}

void creatureSealedPocket()
{
	// #377: free tiles beside the bot, but creatures hold the neck to open ground.
	const auto neckToOpenGround = {
		"#.......#",
		"#.......#",
		"###MM####",
		"###.@.###",
		"#########",
	};
	assert(sealedPocket(neckToOpenGround, 6));
	// The area past the neck reaches an exit before the bound.
	assert(sealedPocket({
		"##S##",
		"##M##",
		"#.@.#",
		"#####",
	}));
	// An attacker standing inside a closed dead end does not seal it.
	assert(!sealedPocket({
		"#####",
		"#.@M#",
		"#####",
	}));
	assert(!sealedPocket({
		"#####",
		"#MM##",
		"#.@.#",
		"#####",
	}));
	// Dead ends whose real exit is a ladder or rope spot are not sealed.
	assert(!sealedPocket({
		"##S##",
		"##M##",
		"#L@.#",
		"#####",
	}));
	assert(!sealedPocket({
		"##S##",
		"##M##",
		"#.@R#",
		"#####",
	}));
	// Walled in without any creature is terrain, not a blocker to fight.
	assert(!sealedPocket({
		"#####",
		"#.@.#",
		"#####",
	}));
	// Diagonal steps count, both for a neck and for an exit beside the bot.
	assert(sealedPocket({
		"###S",
		"##M#",
		"#@##",
		"####",
	}));
	assert(!sealedPocket({
		"###S",
		"L#M#",
		"#@##",
		"####",
	}));
	// Pockets larger than the bound are not treated as enclosed.
	assert(sealedPocket({
		"##S##",
		"##M##",
		"#.@.#",
		"#...#",
		"#####",
	}, 6));
	assert(!sealedPocket({
		"##S##",
		"##M##",
		"#.@.#",
		"#...#",
		"#####",
	}, 5));
}
} // namespace

int main()
{
	yieldThenPullBackThenDetour();
	passiveOrDeadEndSkipsPullBack();
	boxedInImmediateBreakout();
	passivePushThenDetourAndProgressReset();
	boxedInPassivePushesBeforeBreakout();
	passiveUnattackableUsesPullBackWhenAllowed();
	pushDestinationPreferenceRanking();
	depotLocalCreatureClassification();
	creatureSealedPocket();
	std::cout << "playerbot local blocker contracts passed\n";
}
