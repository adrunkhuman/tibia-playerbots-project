/* Run from the repository root:
c++ -std=c++17 -Iserver/src $(pkg-config --cflags luajit) \
  server/tests/playerbotdepotworkflow_test.cpp server/src/playerbotdepotworkflow.cpp \
  server/src/playerbotdepotsession.cpp -o /tmp/playerbotdepotworkflow_test && /tmp/playerbotdepotworkflow_test
*/
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include "playerbot/economy/depot_workflow.h"
#include "playerbot/nav/navigation.h"

#include <cassert>

using namespace playerbot;

namespace {
const Position origin(32345, 32225, 7);
const PlayerBotDepotCandidate nearest{2, 2591, {32352, 32225, 7}, {32352, 32226, 7}, 0};
const PlayerBotDepotCandidate upstairs{2, 2591, {32344, 32225, 6}, {32344, 32226, 6}, 0};

PlayerBotDepotCommand scan(PlayerBotDepotWorkflow& workflow, std::vector<PlayerBotDepotCandidate> candidates,
                           const Position& currentPosition = origin)
{
	PlayerBotDepotObservation observation;
	observation.currentPosition = currentPosition;
	observation.scan.observed = true;
	observation.scan.candidates = std::move(candidates);
	return workflow.advance(observation, 2, 4, std::chrono::seconds(2));
}

void expectFirst(std::vector<PlayerBotDepotCandidate> candidates, const PlayerBotDepotCandidate& expected)
{
	for (int order = 0; order < 2; ++order) {
		PlayerBotDepotWorkflow workflow;
		const auto command = scan(workflow, candidates);
		assert(command.type == PlayerBotDepotCommandType::ValidateRoute);
		assert(!command.snapshot.hasSelectedDepot);
		assert(command.snapshot.routeCandidate.depotId == expected.depotId);
		assert(command.snapshot.routeCandidate.lockerPosition == expected.lockerPosition);
		assert(command.snapshot.routeCandidate.approachPosition == expected.approachPosition);
		std::reverse(candidates.begin(), candidates.end());
	}
}
}

int main()
{
	assert(playerBotDepotRouteSafetyAccepted(true, false, PlayerBotRouteIntent::Optional));
	assert(!playerBotDepotRouteSafetyAccepted(false, false, PlayerBotRouteIntent::Optional));
	assert(playerBotDepotRouteSafetyAccepted(false, false, PlayerBotRouteIntent::ForcedReturn));
	assert(!playerBotDepotRouteSafetyAccepted(false, true, PlayerBotRouteIntent::ForcedReturn));

	// Actual real_depot origin and endpoints: the upstairs route took 16 steps,
	// but both topology costs were zero. The old floor-first tie chose upstairs.
	assert(playerBotNavigationDistance(origin, nearest.approachPosition) == 8);
	assert(playerBotNavigationDistance(origin, upstairs.approachPosition) == 22);
	expectFirst({upstairs, nearest}, nearest);

	auto cheaperTopology = upstairs;
	auto closerSpatially = nearest;
	cheaperTopology.distance = 2;
	closerSpatially.distance = 3;
	expectFirst({closerSpatially, cheaperTopology}, cheaperTopology);

	auto lowerId = nearest;
	lowerId.depotId = 1;
	expectFirst({nearest, lowerId}, lowerId);
	auto lowerLocker = nearest;
	lowerLocker.lockerPosition.x = 32351;
	expectFirst({nearest, lowerLocker}, lowerLocker);
	auto lowerApproach = nearest;
	lowerApproach.approachPosition = Position(32353, 32225, 7);
	expectFirst({nearest, lowerApproach}, lowerApproach);

	// Another player on the nearest approach: take a free locker in the same
	// depot, even on a costlier floor, but never trade the depot for another town.
	auto occupiedNearest = nearest;
	occupiedNearest.occupied = true;
	auto freeUpstairs = upstairs;
	freeUpstairs.distance = 1;
	expectFirst({occupiedNearest, freeUpstairs}, freeUpstairs);
	auto freeRemote = upstairs;
	freeRemote.depotId = 3;
	freeRemote.distance = 1;
	expectFirst({occupiedNearest, freeRemote}, occupiedNearest);

	// Post-hunt discovery ranks from the current hunting area, not the
	// departure city. A Darashia-area bot therefore selects its viable local
	// depot even if the candidate list still contains Carlin.
	const Position darashiaHunt(33200, 32400, 7);
	PlayerBotDepotCandidate carlinDepot{2, 2591, {32352, 32225, 7}, {32352, 32226, 7}, 12};
	PlayerBotDepotCandidate darashiaDepot{7, 2591, {33210, 32400, 7}, {33209, 32400, 7}, 1};
	PlayerBotDepotWorkflow remoteWorkflow;
	auto remoteCommand = scan(remoteWorkflow, {carlinDepot, darashiaDepot}, darashiaHunt);
	assert(remoteCommand.type == PlayerBotDepotCommandType::ValidateRoute);
	assert(remoteCommand.snapshot.routeCandidate.depotId == darashiaDepot.depotId);

	// Fallback is revalidated rather than selected directly when all
	// candidates are unsafe.
	PlayerBotDepotWorkflow workflow;
	scan(workflow, {upstairs, nearest});
	PlayerBotDepotObservation observation;
	observation.currentPosition = origin;
	observation.routeResult = PlayerBotDepotRouteResult::Unsafe;
	observation.dangerCost = 10;
	auto command = workflow.advance(observation, 2, 4, std::chrono::seconds(2));
	assert(command.snapshot.routeCandidate.lockerPosition == upstairs.lockerPosition);
	observation.dangerCost = 20;
	command = workflow.advance(observation, 2, 4, std::chrono::seconds(2));
	assert(command.type == PlayerBotDepotCommandType::ValidateRoute);
	assert(command.snapshot.validatingRiskFallback);
	assert(command.snapshot.routeCandidate.lockerPosition == nearest.lockerPosition);
	observation.routeResult = PlayerBotDepotRouteResult::Reached;
	command = workflow.advance(observation, 2, 4, std::chrono::seconds(2));
	assert(command.type == PlayerBotDepotCommandType::Navigate);
	assert(command.telemetry.riskFallback);
	// An unsafe-only hunt exit must revalidate the least-risk fallback,
	// rather than rescan the same lockers indefinitely.
	PlayerBotDepotWorkflow huntExit;
	scan(huntExit, {nearest});
	observation.dangerCost = 550;
	observation.maximumHealthLossPerSecond = 0.09;
	observation.routeResult = PlayerBotDepotRouteResult::Unsafe;
	command = huntExit.advance(observation, 2, 4, std::chrono::seconds(2));
	assert(command.type == PlayerBotDepotCommandType::ValidateRoute);
	assert(command.snapshot.validatingRiskFallback);
	observation.routeResult = PlayerBotDepotRouteResult::Reached;
	command = huntExit.advance(observation, 2, 4, std::chrono::seconds(2));
	assert(command.type == PlayerBotDepotCommandType::Navigate);
	assert(command.telemetry.riskFallback);
	// A coarse NPC exit is unknown, not unsafe. Keep it for forced-return
	// revalidation without treating its estimated danger as detailed evidence.
	PlayerBotDepotWorkflow npcOnlyReturn;
	scan(npcOnlyReturn, {nearest});
	observation.routeResult = PlayerBotDepotRouteResult::Unknown;
	observation.allowUnknownFallback = true;
	command = npcOnlyReturn.advance(observation, 2, 4, std::chrono::seconds(2));
	assert(command.type == PlayerBotDepotCommandType::ValidateRoute);
	assert(command.snapshot.validatingRiskFallback);
	observation.routeResult = PlayerBotDepotRouteResult::Reached;
	command = npcOnlyReturn.advance(observation, 2, 4, std::chrono::seconds(2));
	assert(command.type == PlayerBotDepotCommandType::Navigate);
	PlayerBotDepotWorkflow optionalNpc;
	scan(optionalNpc, {nearest});
	observation.routeResult = PlayerBotDepotRouteResult::Unknown;
	observation.allowUnknownFallback = false;
	command = optionalNpc.advance(observation, 2, 4, std::chrono::seconds(2));
	assert(!command.snapshot.validatingRiskFallback);
	// Damage during a forced return must not leave the bot in place while the
	// remaining, potentially large locker list is validated.
	PlayerBotDepotWorkflow emergency;
	scan(emergency, {nearest, upstairs});
	observation.routeResult = PlayerBotDepotRouteResult::Unsafe;
	observation.emergencyReturn = true;
	command = emergency.advance(observation, 2, 4, std::chrono::seconds(2));
	assert(command.type == PlayerBotDepotCommandType::ValidateRoute);
	assert(command.snapshot.validatingRiskFallback);
	assert(command.snapshot.routeCandidate.lockerPosition == nearest.lockerPosition);
	observation.routeResult = PlayerBotDepotRouteResult::Reached;
	command = emergency.advance(observation, 2, 4, std::chrono::seconds(2));
	assert(command.type == PlayerBotDepotCommandType::Navigate);
	assert(command.telemetry.riskFallback);

	// #319: 174 gp against a 170 gp boat leaves no return fare while a local
	// zero-fare depot exists. Depot-less islands keep full-funds passage.
	assert(playerBotDepotForcedPaidFallbackAllowed(174, 0, true, 500));
	assert(!playerBotDepotForcedPaidFallbackAllowed(174, 170, true, 0));
	assert(playerBotDepotForcedPaidFallbackAllowed(340, 170, true, 0));
	assert(!playerBotDepotForcedPaidFallbackAllowed(340, 170, true, 300));
	assert(playerBotDepotForcedPaidFallbackAllowed(174, 170, false, 300));
	assert(!playerBotDepotForcedPaidFallbackAllowed(169, 170, false, 0));

	// A zero-fare fallback outranks a paid one with less coarse danger.
	PlayerBotDepotWorkflow fareRanking;
	scan(fareRanking, {nearest, upstairs});
	observation = {};
	observation.currentPosition = origin;
	observation.allowUnknownFallback = true;
	observation.routeResult = PlayerBotDepotRouteResult::Unknown;
	const Position firstValidated = fareRanking.snapshot().routeCandidate.lockerPosition;
	observation.fare = 170;
	observation.dangerCost = 10;
	command = fareRanking.advance(observation, 2, 4, std::chrono::seconds(2));
	observation.fare = 0;
	observation.dangerCost = 50;
	command = fareRanking.advance(observation, 2, 4, std::chrono::seconds(2));
	assert(command.type == PlayerBotDepotCommandType::ValidateRoute);
	assert(command.snapshot.validatingRiskFallback);
	assert(command.snapshot.routeCandidate.lockerPosition != firstValidated);

	// #332: an isolated origin with no locker inside its component fails
	// within the attempt bound instead of validating unreachable lockers.
	PlayerBotDepotWorkflow isolated;
	isolated.advance({}, 2, 4, std::chrono::seconds(2));
	PlayerBotDepotObservation isolatedScan;
	isolatedScan.currentPosition = origin;
	isolatedScan.scan.observed = true;
	isolatedScan.scan.originIsolated = true;
	isolatedScan.scan.indexedCandidates = isolatedScan.scan.inScopeCandidates = 417;
	isolatedScan.scan.standableCandidates = 417;
	command = isolated.advance(isolatedScan, 2, 4, std::chrono::seconds(2));
	uint32_t isolatedDecisions = 1;
	while (command.type == PlayerBotDepotCommandType::Wait || command.type == PlayerBotDepotCommandType::Scan) {
		assert(command.snapshot.originIsolated);
		assert(command.type != PlayerBotDepotCommandType::ValidateRoute);
		command = isolated.advance(isolatedScan, 2, 4, std::chrono::seconds(2));
		assert(++isolatedDecisions <= 4);
	}
	assert(command.type == PlayerBotDepotCommandType::Fail);
	assert(command.snapshot.originIsolated && command.snapshot.candidateCount == 0);

	// A clean failure is final at once.
	assert(!isolated.retryBlockedFailure(false));
	// A failure seen behind blockers retries while they last, then earns one
	// clean discovery; failing that is final.
	assert(isolated.retryBlockedFailure(true));
	assert(isolated.retryBlockedFailure(true));
	assert(isolated.retryBlockedFailure(false));
	assert(isolated.advance({}, 2, 4, std::chrono::seconds(2)).type == PlayerBotDepotCommandType::Scan);
	assert(!isolated.retryBlockedFailure(false));
	std::cout << "depot workflow regression tests passed\n";
}
