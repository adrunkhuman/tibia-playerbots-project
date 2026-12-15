#ifndef FS_PLAYERBOTSERVICEROUTERETRY_H
#define FS_PLAYERBOTSERVICEROUTERETRY_H

#include "playerbot/nav/navigation.h"

#include <optional>
#include <tuple>

namespace playerbot {

// A new frontier is not a new service request. Keep incomplete-search retries
// outside the sliced search so rebuilding it cannot renew the allowance.
class PlayerBotServiceRouteRetry {
public:
	enum class Decision { Proceed, TransientThreat, TemporaryExclusion, RetryIncomplete, IncompleteExhausted };
	static constexpr uint32_t MaximumRetries = 3;
	static constexpr uint32_t RetryDelayMs = 1000;
	// Exhausted retries prove only that planning did not finish: a busy shop
	// floor can keep invalidating the frontier. Rest a few times before the
	// controller treats the request as terminal.
	static constexpr uint32_t MaximumBackoffs = 3;
	static constexpr uint32_t BackoffDelayMs = 15000;

	Decision observe(uint32_t provider, Position origin, Position destination,
	                 PlayerBotNavigationResult result, bool transientRejected, bool temporarilyBlocked)
	{
		const Context next{provider, origin, destination};
		if (!context || *context != next) {
			context = next;
			retries = backoffs = 0;
		}
		if (result != PlayerBotNavigationResult::NodeLimit) retries = backoffs = 0;
		if (transientRejected) return Decision::TransientThreat;
		if ((result == PlayerBotNavigationResult::Unreachable || result == PlayerBotNavigationResult::NodeLimit) &&
		    temporarilyBlocked) {
			retries = 0;
			return Decision::TemporaryExclusion;
		}
		if (result != PlayerBotNavigationResult::NodeLimit) return Decision::Proceed;
		if (retries == MaximumRetries) return Decision::IncompleteExhausted;
		++retries;
		return Decision::RetryIncomplete;
	}

	// After IncompleteExhausted: renew the retry allowance for one more bounded
	// episode, or return false when the request should stop.
	bool backoff()
	{
		if (backoffs == MaximumBackoffs) return false;
		++backoffs;
		retries = 0;
		return true;
	}

	void reset() { context.reset(); retries = backoffs = 0; }
	uint32_t retryCount() const { return retries; }
	uint32_t backoffCount() const { return backoffs; }

private:
	using Context = std::tuple<uint32_t, Position, Position>;
	std::optional<Context> context;
	uint32_t retries = 0;
	uint32_t backoffs = 0;
};

} // namespace playerbot

#endif
