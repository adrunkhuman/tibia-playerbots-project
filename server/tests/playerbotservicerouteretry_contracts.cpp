#include "otpch.h"
#include "playerbot/economy/service_route_retry.h"
#include "playerbot/economy/service_workflow.h"
#include "playerbot/nav/navigation_runtime.h"
#include "playerbot/nav/navigation_session.h"

#include <cassert>

using namespace playerbot;

namespace {
using Retry = PlayerBotServiceRouteRetry;
using Decision = Retry::Decision;
using Result = PlayerBotNavigationResult;
using Command = PlayerBotServiceCommandType;
using namespace std::chrono_literals;
const Position origin(32352, 32227, 7), destination(32399, 32219, 7), exitTile(32351, 32228, 7);
constexpr uint32_t provider = 7;

struct Service {
	PlayerBotServiceWorkflow workflow;
	PlayerBotServiceObservation observation;
	PlayerBotEconomyCatalog catalog;
	PlayerBotDispositionPolicy disposition;

	Service() {
		workflow.reset(PlayerBotServiceIntent::ResupplyWithLocalSale);
		workflow.setLiquidationPlan({provider, {{7634, 10, 5, 0}}});
		observation.currentPosition = origin;
		observation.shops.push_back({provider, Position(32399, 32222, 7), {{7634, 0, 5, 0}}});
		observation.providers[provider] = {true, false, false, true, {{destination, 1, false}}};
		observation.maximumAttempts = 3;
	}

	void pending() {
		const auto command = workflow.advance(observation, catalog, disposition);
		assert(command.type == Command::ValidateProviderRoute);
		assert(command.providerId == provider && command.destination == destination);
		assert(workflow.unavailableProviders().empty());
	}

	void reached() {
		observation.approachRoute = {provider, destination, PlayerBotServiceRouteResult::Reached, 10};
		assert(workflow.advance(observation, catalog, disposition).outcome == PlayerBotServiceOutcome::Success);
		const auto command = workflow.advance(observation, catalog, disposition);
		assert(command.type == Command::NavigateProvider && command.destination == destination);
		assert(workflow.unavailableProviders().empty());
	}

	void reject() {
		observation.approachRoute = {provider, destination, PlayerBotServiceRouteResult::Unreachable};
		const auto command = workflow.advance(observation, catalog, disposition);
		assert(command.type == Command::Wait && command.outcome == PlayerBotServiceOutcome::Retry);
		assert(workflow.unavailableProviders().count(provider) == 1);
	}
};

uint32_t exposure(const PlayerBotNavigationStep&) { return 1000; }

void transientDeferrals()
{
	Service service;
	Retry retry;
	PlayerBotNavigationCostPolicy policy;
	policy.transientHealthLossPerSecond = [](Position) { return 0.4; };
	PlayerBotNavigationRoutePlan rejected;
	rejected.metrics.result = Result::RiskRejected;
	rejected.metrics.transientRiskRejected = true;
	rejected.metrics.maximumHealthLossPerSecond = 0.4;
	for (int turn = 0; turn < 60; ++turn) {
		service.pending();
		const auto threat = playerBotNavigationTransientRejection(rejected, policy, exposure);
		assert(threat == 0.4);
		assert(retry.observe(provider, origin, destination, rejected.metrics.result, threat.has_value(), false) ==
		       Decision::TransientThreat);
		assert(retry.retryCount() == 0);
		// Production deferral leaves the route observation absent, not Unreachable.
	}
	PlayerBotNavigationRoutePlan safe;
	safe.metrics.result = Result::Reached;
	assert(!playerBotNavigationTransientRejection(safe, policy, exposure));
	assert(retry.observe(provider, origin, destination, Result::Reached, false, false) == Decision::Proceed);
	service.reached();
	// Revalidation of an already-selected approach must preserve it too.
	for (int turn = 0; turn < 30; ++turn) {
		assert(retry.observe(provider, origin, destination, Result::RiskRejected, true, false) == Decision::TransientThreat);
		const auto command = service.workflow.advance(service.observation, service.catalog, service.disposition);
		assert(command.type == Command::NavigateProvider && command.destination == destination);
		assert(service.workflow.unavailableProviders().empty());
	}

	// A fresh preparation policy must retain zero-risk acceptance even for
	// below-normal-ceiling exposure on an otherwise accepted route.
	PlayerBotNavigationStep step;
	step.target = step.expectedPosition = destination;
	safe.steps.push_back(step);
	policy.transientHealthLossPerSecond = [](Position) { return 0.001; };
	assert(!playerBotNavigationTransientRejection(safe, policy, exposure));
	policy.risk.maximumHealthLossPerSecond = policy.risk.maximumRouteHealthLoss = 0;
	assert(playerBotNavigationTransientRejection(safe, policy, exposure) == 0.001);

	// An unrelated warning cannot turn a static failure into a transient wait.
	rejected.metrics.transientRiskRejected = false;
	assert(!playerBotNavigationTransientRejection(rejected, policy, exposure));
	assert(retry.observe(provider, origin, destination, Result::RiskRejected, false, false) == Decision::Proceed);
}

void blockedExitExpires()
{
	Service service;
	Retry retry;
	PlayerBotNavigationSession navigation;
	const auto epoch = GameClock::time_point{} + 100s;
	navigation.suppress(exitTile, epoch + 30s);
	for (int second = 0; second < 30; ++second) {
		service.pending();
		const auto blocked = navigation.activeBlockedPositions(epoch + std::chrono::seconds(second));
		assert(blocked.count(exitTile) == 1);
		assert(retry.observe(provider, origin, destination, Result::Unreachable, false, !blocked.empty()) ==
		       Decision::TemporaryExclusion);
		assert(retry.observe(provider, origin, destination, Result::NodeLimit, false, !blocked.empty()) ==
		       Decision::TemporaryExclusion);
		assert(retry.retryCount() == 0);
	}
	assert(navigation.activeBlockedPositions(epoch + 30s).empty());
	assert(retry.observe(provider, origin, destination, Result::Reached, false, false) == Decision::Proceed);
	service.reached();

	// Expiry does not convert a genuinely disconnected or budget-exhausted route into success.
	Service disconnected;
	disconnected.pending();
	assert(retry.observe(provider, origin, destination, Result::Unreachable, false, false) == Decision::Proceed);
	disconnected.reject();
	for (uint32_t attempt = 1; attempt <= Retry::MaximumRetries; ++attempt) {
		assert(retry.observe(provider, origin, destination, Result::NodeLimit, false, false) == Decision::RetryIncomplete);
		assert(retry.retryCount() == attempt);
	}
	assert(retry.observe(provider, origin, destination, Result::NodeLimit, false, false) == Decision::IncompleteExhausted);
}

void incompleteIsBounded()
{
	Service service;
	Retry retry;
	service.pending();
	for (uint32_t attempt = 1; attempt <= Retry::MaximumRetries; ++attempt) {
		assert(retry.observe(provider, origin, destination, Result::NodeLimit, false, false) == Decision::RetryIncomplete);
		assert(retry.retryCount() == attempt);
		service.pending(); // A freshly rebuilt frontier does not renew retries.
	}
	assert(retry.observe(provider, origin, destination, Result::NodeLimit, false, false) == Decision::IncompleteExhausted);
	assert(retry.retryCount() == 3 && service.workflow.unavailableProviders().empty());
	service.pending(); // Exhaustion stops the controller, not the provider workflow.
	assert(retry.observe(provider, origin, destination, Result::NodeLimit, false, false) == Decision::IncompleteExhausted);

	// #333: exhaustion first earns a bounded number of rested episodes.
	for (uint32_t episode = 1; episode <= Retry::MaximumBackoffs; ++episode) {
		assert(retry.backoff());
		assert(retry.backoffCount() == episode && retry.retryCount() == 0);
		for (uint32_t attempt = 1; attempt <= Retry::MaximumRetries; ++attempt) {
			assert(retry.observe(provider, origin, destination, Result::NodeLimit, false, false) == Decision::RetryIncomplete);
		}
		assert(retry.observe(provider, origin, destination, Result::NodeLimit, false, false) == Decision::IncompleteExhausted);
		assert(service.workflow.unavailableProviders().empty());
	}
	assert(!retry.backoff());
	assert(Retry::BackoffDelayMs > Retry::RetryDelayMs);
	// A completed search ends the incomplete chain.
	assert(retry.observe(provider, origin, destination, Result::Reached, false, false) == Decision::Proceed);
	assert(retry.backoffCount() == 0);
	assert(retry.observe(provider, origin, destination, Result::NodeLimit, false, false) == Decision::RetryIncomplete);

	// All three identity fields renew the allowance; no frontier ID is used.
	for (const auto& context : {
	    std::make_tuple(provider + 1, origin, destination),
	    std::make_tuple(provider + 1, exitTile, destination),
	    std::make_tuple(provider + 1, exitTile, origin)}) {
		const auto [npc, from, to] = context;
		assert(retry.observe(npc, from, to, Result::NodeLimit, false, false) == Decision::RetryIncomplete);
		assert(retry.retryCount() == 1);
	}
	for (const auto completed : {Result::Reached, Result::Unreachable, Result::RiskRejected}) {
		assert(retry.observe(provider, origin, destination, completed, false, false) == Decision::Proceed);
		assert(retry.retryCount() == 0);
		assert(retry.observe(provider, origin, destination, Result::NodeLimit, false, false) == Decision::RetryIncomplete);
		assert(retry.retryCount() == 1);
	}
	retry.reset();
	assert(retry.retryCount() == 0);
	assert(Retry::RetryDelayMs >= 500 && Retry::RetryDelayMs <= 1000);
}

void incompleteFallsBackToAlternativeApproach()
{
	const Position customerSide(32401, 32219, 7);
	Service service;
	service.observation.providers[provider] = {true, false, false, true, {{destination, 1, false}, {customerSide, 2, false}}};
	Retry retry;
	service.pending();
	for (uint32_t attempt = 1; attempt <= Retry::MaximumRetries; ++attempt) {
		assert(retry.observe(provider, origin, destination, Result::NodeLimit, false, false) == Decision::RetryIncomplete);
	}
	assert(retry.observe(provider, origin, destination, Result::NodeLimit, false, false) == Decision::IncompleteExhausted);
	// With another approach tile available, reject only the bad tile and try the next
	// without blacklisting the provider.
	assert(service.workflow.rejectIncompleteApproach(destination));
	assert(service.workflow.unavailableProviders().empty());
	retry.reset();
	const auto nextCommand = service.workflow.advance(service.observation, service.catalog, service.disposition);
	assert(nextCommand.type == Command::ValidateProviderRoute && nextCommand.destination == customerSide);
	// Exhausting the final tile must not reject it or blacklist the provider.
	assert(!service.workflow.rejectIncompleteApproach(customerSide));
	assert(service.workflow.unavailableProviders().empty());
	// A reachable second tile proceeds cleanly.
	service.observation.approachRoute = {provider, customerSide, PlayerBotServiceRouteResult::Reached, 10};
	assert(service.workflow.advance(service.observation, service.catalog, service.disposition).outcome ==
	       PlayerBotServiceOutcome::Success);
	const auto nav = service.workflow.advance(service.observation, service.catalog, service.disposition);
	assert(nav.type == Command::NavigateProvider && nav.destination == customerSide);
}

// #363: congestion waits longer each time, keeps its history across replans
// and successful plans, and starts over only on physical progress, a different
// obstruction, a different provider, or reaching the provider.
void congestionBacksOff()
{
	Retry retry;
	const Position farther(32351, 32227, 7), closer(32360, 32224, 7);
	auto blocked = [&](const Position& from, uint64_t obstruction) {
		assert(retry.observe(provider, from, destination, Result::NodeLimit, false, true, obstruction) ==
		       Decision::TemporaryExclusion);
		return retry.congestionDelayMs();
	};
	for (const uint32_t expected : {1000u, 2000u, 4000u, 8000u, 16000u, 30000u, 30000u}) {
		assert(blocked(origin, 42) == expected);
		// A route that plans successfully between failures is not progress.
		assert(retry.observe(provider, origin, destination, Result::Reached, false, false) == Decision::Proceed);
	}
	assert(retry.congestionCount() == 7 && retry.retryCount() == 0);
	// Backing off a step (for example to give way) keeps the history.
	assert(blocked(farther, 42) == 30000);
	// Incomplete-search resets leave congestion history alone.
	retry.reset();
	assert(blocked(origin, 42) == 30000);
	// A moved blocker is new evidence.
	assert(blocked(origin, 43) == 1000);
	assert(blocked(origin, 43) == 2000);
	// Getting closer to the destination is progress.
	assert(blocked(closer, 43) == 1000 && retry.congestionCount() == 1);
	assert(blocked(closer, 43) == 2000);
	// Another approach tile of the same provider keeps the history.
	assert(retry.observe(provider, closer, exitTile, Result::Unreachable, false, true, 43) == Decision::TemporaryExclusion);
	assert(retry.congestionDelayMs() == 4000);
	// Another provider or reaching this one starts over.
	assert(retry.observe(provider + 1, closer, destination, Result::Unreachable, false, true, 43) ==
	       Decision::TemporaryExclusion);
	assert(retry.congestionDelayMs() == 1000 && retry.congestionCount() == 1);
	assert(retry.observe(provider + 1, closer, destination, Result::Unreachable, false, true, 43) ==
	       Decision::TemporaryExclusion);
	assert(retry.congestionDelayMs() == 2000);
	retry.resetCongestion();
	assert(blocked(closer, 43) == 1000);
	// Sixty failed searches against one unchanged blocker spend most of the
	// time waiting: well under two searches per minute after the first few.
	Retry steady;
	uint64_t waited = 0;
	for (int i = 0; i < 60; ++i) {
		assert(steady.observe(provider, origin, destination, Result::Unreachable, false, true, 7) ==
		       Decision::TemporaryExclusion);
		waited += steady.congestionDelayMs();
	}
	assert(waited >= 55 * 30000ull);
	// Exclusion-free failures still reach the workflow.
	assert(steady.observe(provider, origin, destination, Result::Unreachable, false, false) == Decision::Proceed);
}

// A congested provider is a soft preference: another qualifying provider wins,
// and a sole provider is still chosen instead of being blacklisted.
void congestedProviderIsAvoided()
{
	constexpr uint32_t nearBanker = 21, farBanker = 22;
	PlayerBotServiceObservation observation;
	observation.currentPosition = origin;
	observation.money = 500;
	observation.maximumAttempts = 3;
	observation.bankers.push_back({nearBanker, Position(32360, 32227, 7), {}});
	observation.bankers.push_back({farBanker, Position(32390, 32227, 7), {}});
	observation.providers[nearBanker] = {true, false, false, true, {{Position(32361, 32227, 7), 1, false}}};
	observation.providers[farBanker] = {true, false, false, true, {{Position(32391, 32227, 7), 1, false}}};
	PlayerBotEconomyCatalog catalog;
	PlayerBotDispositionPolicy disposition;
	auto target = [&](const std::set<uint32_t>& congested) {
		PlayerBotServiceWorkflow workflow;
		workflow.reset(PlayerBotServiceIntent::Resupply);
		observation.congestedProviders = congested;
		const auto command = workflow.advance(observation, catalog, disposition);
		assert(command.type == Command::ValidateProviderRoute);
		assert(workflow.unavailableProviders().empty());
		return command.providerId;
	};
	assert(target({}) == nearBanker);
	assert(target({nearBanker}) == farBanker);
	assert(target({nearBanker, farBanker}) == nearBanker);
	observation.bankers.pop_back();
	assert(target({nearBanker}) == nearBanker);
}
}

int main()
{
	transientDeferrals();
	blockedExitExpires();
	incompleteIsBounded();
	incompleteFallsBackToAlternativeApproach();
	congestionBacksOff();
	congestedProviderIsAvoided();
	std::cout << "service route retry contracts passed\n";
}
