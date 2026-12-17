#ifndef FS_PLAYERBOTPLANNINGPOOL_H
#define FS_PLAYERBOTPLANNINGPOOL_H

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace playerbot {

// Dedicated multi-core worker pool for read-only playerbot route planning.
// Workers must never touch live TFS world state (Map, Tile, Item, Creature,
// Player, PlayerBotRouteChanges). Every in-flight job brackets Dispatcher
// bounded external work so SIMULATION_SPEED=0 never advances past its horizon.
class PlayerBotPlanningPool {
public:
	static PlayerBotPlanningPool& instance();

	bool enabled();
	size_t workerCount();
	size_t inFlight() const { return inFlightCount.load(std::memory_order_acquire); }
	size_t maxInFlight();

	// Submit read-only `work` to run on a worker thread, followed by
	// `onDispatcherComplete` queued back onto g_dispatcher.
	// At SIMULATION_SPEED=0, game time may run up to `maximumOverlapMs` ahead while
	// the job is in flight so other bots can act. The allowance scales with the
	// roster: a lone bot gets none, which keeps its planning instant in game time
	// and single-bot fixtures deterministic.
	// Returns false if the pool is disabled, full, or shutting down.
	bool submit(uint32_t maximumOverlapMs, std::function<void()> work, std::function<void()> onDispatcherComplete);

	// Stop accepting jobs and join all worker threads. Call before g_dispatcher.shutdown().
	void shutdown();

private:
	PlayerBotPlanningPool() = default;
	~PlayerBotPlanningPool();

	struct Job {
		int64_t barrierGameMs = 0;
		std::function<void()> work;
		std::function<void()> onDispatcherComplete;
	};

	void ensureStartedLocked();
	void workerMain();

	std::mutex mutex;
	std::condition_variable cv;
	std::deque<Job> queue;
	std::vector<std::thread> workers;
	size_t configuredWorkers = 0;
	bool initialized = false;
	bool stopping = false;
	std::atomic<size_t> inFlightCount{0};
};

} // namespace playerbot

#endif
