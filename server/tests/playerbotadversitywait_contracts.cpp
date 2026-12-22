#include "playerbot/core/adversity_wait.h"
#include "playerbot/core/turn_router.h"

#include <cassert>
#include <chrono>
#include <iostream>

using namespace playerbot;
using namespace std::chrono;
using Phase = PlayerBotAdversityWaitPhase;

int main()
{
	const GameClock::time_point start{hours(1)};
	PlayerBotAdversityWait wait;
	assert(!wait.active() && wait.count() == 0 && !wait.due(start + hours(10)));

	// Approach first; the 30-minute rest starts only at arrival.
	assert(wait.begin("hunt_scope_exhausted", start));
	assert(wait.active() && wait.phase() == Phase::Approach && wait.reason() == "hunt_scope_exhausted" && wait.count() == 1);
	assert(!wait.begin("no_feasible_goal", start)); // the first cause owns the wait
	assert(wait.reason() == "hunt_scope_exhausted" && wait.count() == 1);
	assert(!wait.due(start + hours(1))); // never resume from the approach phase
	assert(!wait.approachExpired(start + minutes(9)));
	const auto arrival = start + minutes(4);
	assert(wait.rest(arrival) && wait.phase() == Phase::Resting);
	assert(!wait.rest(arrival + minutes(5))); // a later arrival cannot extend the rest
	assert(wait.until() == arrival + minutes(30));
	assert(wait.remainingMs(arrival + minutes(10)) == duration_cast<milliseconds>(minutes(20)).count());
	assert(!wait.due(arrival + minutes(30) - milliseconds(1)));
	assert(wait.due(arrival + minutes(30)) && wait.remainingMs(arrival + hours(1)) == 0);
	assert(wait.finish() == "hunt_scope_exhausted");
	assert(!wait.active() && wait.reason().empty() && !wait.due(arrival + hours(1)));

	// A failing or overlong approach rests where the bot stands; no backoff.
	const auto second = start + hours(2);
	assert(wait.begin("recovery_income_no_progress", second) && wait.count() == 2);
	assert(!wait.approachExpired(second + PlayerBotAdversityWait::approachLimit - milliseconds(1)));
	assert(wait.approachExpired(second + PlayerBotAdversityWait::approachLimit));
	assert(wait.until() == second + PlayerBotAdversityWait::approachLimit + PlayerBotAdversityWait::restDuration);
	const auto stalled = second + PlayerBotAdversityWait::approachLimit;
	assert(wait.rest(stalled) && !wait.approachExpired(stalled + hours(1)));
	assert(wait.until() - stalled == PlayerBotAdversityWait::restDuration); // fixed, not escalating
	assert(wait.due(stalled + PlayerBotAdversityWait::restDuration));
	assert(wait.finish() == "recovery_income_no_progress" && wait.count() == 2);

	// The wait is a Running sub-state. Stopped stays terminal and Paused distinct:
	// neither routes a turn that could advance or resume the wait.
	PlayerBotTurnRouter router;
	PlayerBotTurnObservation turn;
	router.setCyclePhase(PlayerBotCyclePhase::Idle);
	assert(router.running());
	router.pause();
	assert(!router.running() && router.route(turn) == PlayerBotTurnCommand::None);
	router.start();
	router.stop();
	assert(router.lifecycle() == PlayerBotControllerLifecycle::Stopped && router.route(turn) == PlayerBotTurnCommand::None);

	assert(PlayerBotAdversityWait::restTurnIntervalMs >= 1000); // idle turns sleep for seconds, not ticks

	// Approach arrival branches (#373): distant depot keeps walking until reached,
	// timed out, forced onto a paid route, or route-exhausted.
	assert(std::string(playerBotAdversityWaitApproachArrival(false, false, false, false, 0, false, 0, 20)) == "no_reachable_depot");
	assert(std::string(playerBotAdversityWaitApproachArrival(true, true, false, false, 0, false, 0, 20)) == "approach_timeout");
	assert(std::string(playerBotAdversityWaitApproachArrival(true, false, true, false, 0, false, 0, 20)) == "destination_reached");
	assert(std::string(playerBotAdversityWaitApproachArrival(true, false, false, true, 60, false, 0, 20)) == "paid_route");
	assert(playerBotAdversityWaitApproachArrival(true, false, false, true, 0, false, 0, 20) == nullptr);
	assert(playerBotAdversityWaitApproachArrival(true, false, false, false, 0, true, 19, 20) == nullptr);
	assert(std::string(playerBotAdversityWaitApproachArrival(true, false, false, false, 0, true, 20, 20)) == "route_unavailable");

	std::cout << "playerbot adversity wait contracts passed\n";
	return 0;
}
