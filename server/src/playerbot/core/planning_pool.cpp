#include "otpch.h"

#include "playerbot/core/planning_pool.h"
#include "gameclock.h"
#include "playerbot/core/manager.h"
#include "tasks.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>

extern Dispatcher g_dispatcher;

namespace playerbot {

namespace {
	// Reaches the callers' 200-2000 ms caps between 11 and 101 registered bots.
	constexpr size_t planningOverlapPerBotMs = 20;
}

PlayerBotPlanningPool& PlayerBotPlanningPool::instance()
{
	static PlayerBotPlanningPool pool;
	return pool;
}

PlayerBotPlanningPool::~PlayerBotPlanningPool()
{
	shutdown();
}

void PlayerBotPlanningPool::ensureStartedLocked()
{
	if (initialized || stopping) return;
	initialized = true;

	size_t count = 0;
	if (const char* env = std::getenv("PLAYERBOT_PLANNER_THREADS"); env && env[0] != '\0') {
		const int parsed = std::atoi(env);
		count = parsed > 0 ? static_cast<size_t>(std::min(parsed, 32)) : 0;
	} else {
		const unsigned hw = std::thread::hardware_concurrency();
		if (hw >= 2) {
			count = std::clamp<size_t>(hw - 1, 2, 12);
		}
	}
	configuredWorkers = count;
	if (configuredWorkers == 0) return;

	workers.reserve(configuredWorkers);
	for (size_t i = 0; i < configuredWorkers; ++i) {
		workers.emplace_back(&PlayerBotPlanningPool::workerMain, this);
	}
	std::cout << "[Info - PlayerBotPlanningPool] Started " << configuredWorkers
	          << " planning worker threads." << std::endl;
}

bool PlayerBotPlanningPool::enabled()
{
	std::lock_guard<std::mutex> lock(mutex);
	ensureStartedLocked();
	return !stopping && configuredWorkers > 0;
}

size_t PlayerBotPlanningPool::workerCount()
{
	std::lock_guard<std::mutex> lock(mutex);
	ensureStartedLocked();
	return configuredWorkers;
}

size_t PlayerBotPlanningPool::maxInFlight()
{
	const size_t w = workerCount();
	return w == 0 ? 0 : w * 16;
}

bool PlayerBotPlanningPool::submit(uint32_t maximumOverlapMs, std::function<void()> work,
                                   std::function<void()> onDispatcherComplete)
{
	std::unique_lock<std::mutex> lock(mutex);
	ensureStartedLocked();
	if (stopping || configuredWorkers == 0) return false;
	if (inFlightCount.load(std::memory_order_acquire) >= configuredWorkers * 16) return false;

	const size_t otherBots = std::max<size_t>(g_playerBots.rosterSize(), 1) - 1;
	const int64_t barrierGameMs = GameClock::milliseconds() +
	    static_cast<int64_t>(std::min<size_t>(maximumOverlapMs, otherBots * planningOverlapPerBotMs));
	inFlightCount.fetch_add(1, std::memory_order_acq_rel);
	g_dispatcher.beginBoundedExternalWork(barrierGameMs);
	queue.push_back(Job{barrierGameMs, std::move(work), std::move(onDispatcherComplete)});
	lock.unlock();
	cv.notify_one();
	return true;
}

void PlayerBotPlanningPool::shutdown()
{
	std::vector<std::thread> toJoin;
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (stopping) return;
		stopping = true;
		// Drain any unstarted jobs so dispatcher barriers never leak.
		while (!queue.empty()) {
			const int64_t barrier = queue.front().barrierGameMs;
			queue.pop_front();
			inFlightCount.fetch_sub(1, std::memory_order_acq_rel);
			g_dispatcher.endBoundedExternalWork(barrier);
		}
		toJoin.swap(workers);
	}
	cv.notify_all();
	for (std::thread& worker : toJoin) {
		if (worker.joinable()) worker.join();
	}
}

void PlayerBotPlanningPool::workerMain()
{
	while (true) {
		Job job;
		{
			std::unique_lock<std::mutex> lock(mutex);
			cv.wait(lock, [this]() { return stopping || !queue.empty(); });
			if (stopping && queue.empty()) return;
			job = std::move(queue.front());
			queue.pop_front();
		}

		if (job.work) {
			job.work();
		}

		// Queue completion task BEFORE releasing the GameClock barrier so
		// Dispatcher never advances time past barrierGameMs ahead of completion.
		if (job.onDispatcherComplete) {
			g_dispatcher.addTask(createTask(std::move(job.onDispatcherComplete)));
		}
		inFlightCount.fetch_sub(1, std::memory_order_acq_rel);
		g_dispatcher.endBoundedExternalWork(job.barrierGameMs);
	}
}

} // namespace playerbot
