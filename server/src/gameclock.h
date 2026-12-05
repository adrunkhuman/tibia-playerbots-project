#ifndef FS_GAMECLOCK_H
#define FS_GAMECLOCK_H

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>

// Game time, measured from the Unix epoch so persisted timestamps keep their
// meaning. At speed 1 it follows wall time; at speed N it runs N times faster;
// in unbounded mode (speed 0) it only moves when the dispatcher advances it to
// the next scheduled event, so the server runs as fast as the CPU allows.
//
// Use it for anything a player could observe as elapsed time. Measure CPU cost
// (planning budgets, *_us telemetry) with std::chrono::steady_clock instead:
// in unbounded mode game time does not advance while a task runs.
//
// configure() must run once at startup on the dispatcher, before network and
// database threads start.
class GameClock
{
	public:
		static constexpr uint32_t MAX_SIMULATION_SPEED = 1000;

		using duration = std::chrono::nanoseconds;
		using rep = duration::rep;
		using period = duration::period;
		using time_point = std::chrono::time_point<GameClock>;
		static constexpr bool is_steady = true;

		static time_point now() noexcept {
			if (unbounded()) {
				return time_point(duration(manualNs.load(std::memory_order_acquire)));
			}
			return time_point(duration(baseGameNs.load(std::memory_order_relaxed) +
				(steadyNowNs() - baseWallNs.load(std::memory_order_relaxed)) * speed.load(std::memory_order_relaxed)));
		}

		static int64_t milliseconds() noexcept {
			return std::chrono::duration_cast<std::chrono::milliseconds>(now().time_since_epoch()).count();
		}

		static int64_t seconds() noexcept {
			return std::chrono::duration_cast<std::chrono::seconds>(now().time_since_epoch()).count();
		}

		// Monotonic wall-clock milliseconds for network liveness (e.g. ping/pong)
		// that must stay in real time even when game time is scaled.
		static int64_t wallMilliseconds() noexcept {
			return std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now().time_since_epoch()).count();
		}

		static uint32_t getSpeed() noexcept { return speed.load(std::memory_order_relaxed); }
		static bool unbounded() noexcept { return getSpeed() == 0; }
		static bool realTime() noexcept { return getSpeed() == 1; }

		// Rebases on the current game time, so time never jumps when configured.
		// Not thread-safe against concurrent readers changing speed.
		static void configure(uint32_t newSpeed) noexcept {
			const int64_t currentNs = now().time_since_epoch().count();
			manualNs.store(currentNs, std::memory_order_release);
			baseGameNs.store(currentNs, std::memory_order_relaxed);
			baseWallNs.store(steadyNowNs(), std::memory_order_relaxed);
			speed.store(newSpeed, std::memory_order_relaxed);
		}

		// Unbounded mode only; never moves time backwards.
		static void advanceTo(int64_t gameMilliseconds) noexcept {
			const int64_t targetNs = gameMilliseconds * 1000000;
			if (targetNs > manualNs.load(std::memory_order_relaxed)) {
				manualNs.store(targetNs, std::memory_order_release);
			}
		}

		// Wall time until the given game time is reached; unbounded mode never waits.
		static std::chrono::nanoseconds wallDelayUntil(int64_t gameMilliseconds) noexcept {
			const uint32_t currentSpeed = getSpeed();
			const int64_t remainingNs = gameMilliseconds * 1000000 - now().time_since_epoch().count();
			if (currentSpeed == 0 || remainingNs <= 0) {
				return std::chrono::nanoseconds::zero();
			}
			return std::chrono::nanoseconds((remainingNs + currentSpeed - 1) / currentSpeed);
		}

		// The client has no game clock: it derives walk animation and key repeat
		// from the creature speed and server beat it receives, in wall time.
		// Scaling both keeps its steps in time with the server. Displayed speed
		// scales with them, because the protocol has no separate walk rate.
		static uint16_t clientSpeed(int32_t stepSpeed) noexcept {
			return static_cast<uint16_t>(std::clamp<int64_t>(int64_t{stepSpeed} * wallMultiplier(), 0, UINT16_MAX));
		}
		static uint16_t clientBeat(uint16_t beat) noexcept {
			const uint32_t multiplier = wallMultiplier();
			return static_cast<uint16_t>((beat + multiplier - 1) / multiplier);
		}

		// Client input follows the same scaled pace, so a per-wall-second packet
		// limit must scale with it or holding a walk key disconnects the player.
		static uint32_t wallRateLimit(uint32_t perSecond) noexcept {
			return static_cast<uint32_t>(std::min<uint64_t>(uint64_t{perSecond} * wallMultiplier(), UINT32_MAX));
		}

	private:
		// Unbounded mode has no wall rate, and the login server still runs there.
		static uint32_t wallMultiplier() noexcept { return std::max<uint32_t>(1, getSpeed()); }

		static int64_t systemNowNs() noexcept {
			return std::chrono::duration_cast<duration>(std::chrono::system_clock::now().time_since_epoch()).count();
		}
		static int64_t steadyNowNs() noexcept {
			return std::chrono::duration_cast<duration>(std::chrono::steady_clock::now().time_since_epoch()).count();
		}

		static inline std::atomic<uint32_t> speed{1};
		static inline std::atomic<int64_t> baseGameNs{systemNowNs()};
		static inline std::atomic<int64_t> baseWallNs{steadyNowNs()};
		static inline std::atomic<int64_t> manualNs{0};
};

#endif // FS_GAMECLOCK_H
