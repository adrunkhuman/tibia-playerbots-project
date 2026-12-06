// Pure local creature-blocker policy and depot local-obstruction contracts (#298).
#include "playerbotlocalblocker.h"
#include "playerbotapproach.h"

#include <cassert>
#include <iostream>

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
} // namespace

int main()
{
	yieldThenPullBackThenDetour();
	passiveOrDeadEndSkipsPullBack();
	boxedInImmediateBreakout();
	depotLocalCreatureClassification();
	std::cout << "playerbot local blocker contracts passed\n";
}
