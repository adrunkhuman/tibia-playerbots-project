#ifndef FS_PLAYERBOTSERVICEROUTERETRY_H
#define FS_PLAYERBOTSERVICEROUTERETRY_H

#include "playerbot/nav/navigation.h"

#include <algorithm>
#include <limits>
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
	// An unchanged obstruction does not clear sooner for being asked more
	// often. Repeats wait 1, 2, 4, 8, 16, then 30 s. A successfully planned
	// route is not progress: only a shorter distance to the destination, a
	// different obstruction, or reaching the provider starts over.
	static constexpr uint32_t MaximumCongestionDelayMs = 30000;

	// `obstruction` identifies what stands on the excluded tiles; 0 when nothing does.
	Decision observe(uint32_t provider, Position origin, Position destination,
	                 PlayerBotNavigationResult result, bool transientRejected, bool temporarilyBlocked,
	                 uint64_t obstruction = 0)
	{
		observeDistance(provider, origin, destination);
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
			const bool repeated = congestionFailures != 0 && obstruction == lastObstruction;
			congestionLevel = repeated ? std::min(congestionLevel + 1, MaximumCongestionLevel) : 0;
			lastObstruction = obstruction;
			++congestionFailures;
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

	// Clears the incomplete-search allowance only; congestion history survives replans.
	void reset() { context.reset(); retries = backoffs = 0; }
	// The provider was reached, or the service ended.
	void resetCongestion() { congestionProvider.reset(); congestionFailures = congestionLevel = 0; lastObstruction = 0; }
	uint32_t retryCount() const { return retries; }
	uint32_t backoffCount() const { return backoffs; }
	uint32_t congestionCount() const { return congestionFailures; }
	// Delay before retrying after the latest TemporaryExclusion.
	uint32_t congestionDelayMs() const
	{
		return std::min(RetryDelayMs << congestionLevel, MaximumCongestionDelayMs);
	}

private:
	static constexpr uint32_t MaximumCongestionLevel = 5;

	void observeDistance(uint32_t provider, const Position& origin, const Position& destination)
	{
		const uint32_t distance = origin.z != destination.z ? std::numeric_limits<uint32_t>::max() :
		    static_cast<uint32_t>(std::max(Position::getDistanceX(origin, destination),
		                                   Position::getDistanceY(origin, destination)));
		if (congestionProvider != provider) {
			resetCongestion();
			congestionProvider = provider;
		} else if (congestionDestination != destination) {
			// Distances to another approach tile are not comparable.
		} else if (distance >= bestDistance) {
			return;
		} else {
			congestionFailures = congestionLevel = 0;
			lastObstruction = 0;
		}
		congestionDestination = destination;
		bestDistance = distance;
	}

	using Context = std::tuple<uint32_t, Position, Position>;
	std::optional<Context> context;
	uint32_t retries = 0;
	uint32_t backoffs = 0;
	std::optional<uint32_t> congestionProvider;
	Position congestionDestination;
	uint32_t bestDistance = std::numeric_limits<uint32_t>::max();
	uint32_t congestionFailures = 0;
	uint32_t congestionLevel = 0;
	uint64_t lastObstruction = 0;
};

} // namespace playerbot

#endif
