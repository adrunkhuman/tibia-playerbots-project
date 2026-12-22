#ifndef FS_PLAYERBOTADVERSITYWAIT_H
#define FS_PLAYERBOTADVERSITYWAIT_H

#include "gameclock.h"

#include <chrono>
#include <cstdint>
#include <string>
#include <utility>

namespace playerbot {

enum class PlayerBotAdversityWaitPhase : uint8_t { Inactive, Approach, Resting };

// A Running sub-state for ordinary adversity (no affordable hunt, unfinished
// planning, exhausted no-progress budgets). None of these prove that recovery is
// impossible, so the bot rests and retries rather than entering terminal Stopped.
// The rest is fixed, not escalating: the world (spawns, health, cooldowns, prices)
// is what changes between attempts, and a retry every 30 minutes is cheap.
class PlayerBotAdversityWait
{
public:
	static constexpr GameClock::duration restDuration = std::chrono::minutes(30);
	// A long or failing walk to the depot must not postpone the retry indefinitely.
	static constexpr GameClock::duration approachLimit = std::chrono::minutes(10);
	// Resting turns only defend, eat and heal; they do not need movement cadence.
	static constexpr uint32_t restTurnIntervalMs = 5000;

	bool active() const { return current != PlayerBotAdversityWaitPhase::Inactive; }
	PlayerBotAdversityWaitPhase phase() const { return current; }
	const std::string& reason() const { return cause; }
	uint32_t count() const { return waits; }

	// The first cause owns a running wait; later failures inside it are ignored.
	bool begin(std::string reason, GameClock::time_point now)
	{
		if (active()) return false;
		cause = std::move(reason);
		++waits;
		current = PlayerBotAdversityWaitPhase::Approach;
		approachDeadline = now + approachLimit;
		return true;
	}
	bool approachExpired(GameClock::time_point now) const
	{
		return current == PlayerBotAdversityWaitPhase::Approach && now >= approachDeadline;
	}
	// The rest period starts at arrival, or where the approach ended.
	bool rest(GameClock::time_point now)
	{
		if (current != PlayerBotAdversityWaitPhase::Approach) return false;
		current = PlayerBotAdversityWaitPhase::Resting;
		restUntil = now + restDuration;
		return true;
	}
	bool due(GameClock::time_point now) const
	{
		return current == PlayerBotAdversityWaitPhase::Resting && now >= restUntil;
	}
	GameClock::time_point until() const
	{
		return current == PlayerBotAdversityWaitPhase::Resting ? restUntil : approachDeadline + restDuration;
	}
	int64_t remainingMs(GameClock::time_point now) const
	{
		const auto remaining = until() - now;
		return remaining.count() <= 0 ? 0 : std::chrono::duration_cast<std::chrono::milliseconds>(remaining).count();
	}
	// Returns the cause; the wait count survives so repeated waits stay visible.
	std::string finish()
	{
		current = PlayerBotAdversityWaitPhase::Inactive;
		return std::exchange(cause, {});
	}

private:
	PlayerBotAdversityWaitPhase current = PlayerBotAdversityWaitPhase::Inactive;
	std::string cause;
	uint32_t waits = 0;
	GameClock::time_point approachDeadline{};
	GameClock::time_point restUntil{};
};

// Resolves whether an adversity-wait approach should transition to resting now,
// returning the telemetry arrival reason or nullptr to keep approaching.
inline const char* playerBotAdversityWaitApproachArrival(
    bool hasDestination, bool approachExpired, bool destinationReached,
    bool planAttempted, uint64_t planFare, bool routeUnavailable,
    uint32_t fixedTargetRouteFailures, uint32_t maximumFailures)
{
	if (!hasDestination) return "no_reachable_depot";
	if (approachExpired) return "approach_timeout";
	if (destinationReached) return "destination_reached";
	if (planAttempted && planFare > 0) return "paid_route";
	if (routeUnavailable && fixedTargetRouteFailures >= maximumFailures) return "route_unavailable";
	return nullptr;
}

} // namespace playerbot

#endif
