#include <atomic>
#include <cassert>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

#include "gameclock.h"
#include "playerbot/core/planning_budget.h"
#include "scheduler.h"
#include "tasks.h"

Dispatcher g_dispatcher;
Scheduler g_scheduler;

namespace {

// Same rounding as Creature::getStepDuration and the client's formula.
int64_t stepDuration(int64_t groundSpeed, int64_t speed, int64_t beat)
{
	return ((1000 * groundSpeed / speed + beat - 1) / beat) * beat;
}

void checkClientTiming()
{
	GameClock::configure(1);
	assert(GameClock::clientSpeed(220) == 220);
	assert(GameClock::clientBeat(50) == 50);
	assert(GameClock::wallRateLimit(25) == 25);
	assert(GameClock::clientSpeed(-40) == 0);

	GameClock::configure(4);
	assert(GameClock::clientSpeed(220) == 880);
	assert(GameClock::clientBeat(50) == 13);
	assert(GameClock::wallRateLimit(25) == 100);

	GameClock::configure(1000);
	assert(GameClock::clientSpeed(1500) == UINT16_MAX);
	assert(GameClock::clientBeat(50) == 1);

	// The login server still runs in unbounded mode, so its limit must not drop to 0.
	GameClock::configure(0);
	assert(GameClock::clientSpeed(220) == 220);
	assert(GameClock::clientBeat(50) == 50);
	assert(GameClock::wallRateLimit(25) == 25);

	// The client's wall-clock step matches the server's game step divided by N, to
	// within its beat plus the whole millisecond its division truncates to.
	for (uint32_t speed : {2u, 3u, 4u, 8u, 16u, 64u}) {
		GameClock::configure(speed);
		for (int64_t ground : {70, 100, 150, 500}) {
			for (int32_t creature : {50, 110, 220, 438, 1500}) {
				const double server = stepDuration(ground, creature, 50) / double(speed);
				const int64_t beat = GameClock::clientBeat(50);
				const int64_t client = stepDuration(ground, GameClock::clientSpeed(creature), beat);
				assert(std::abs(client - server) <= beat + 1);
			}
		}
	}
	GameClock::configure(1);
}

void checkCoreClock()
{
	GameClock::configure(1);
	const int64_t startMs = GameClock::milliseconds();
	const int64_t wallStart = GameClock::wallMilliseconds();

	// Rebase into unbounded mode without moving backwards.
	GameClock::configure(0);
	assert(GameClock::unbounded());
	assert(!GameClock::realTime());
	assert(GameClock::milliseconds() >= startMs);

	// advanceTo moves forward and ignores backwards targets.
	const int64_t jumpedMs = GameClock::milliseconds() + 60000;
	GameClock::advanceTo(jumpedMs);
	assert(GameClock::milliseconds() == jumpedMs);
	GameClock::advanceTo(jumpedMs - 5000);
	assert(GameClock::milliseconds() == jumpedMs);

	// Wall time stays unaffected by unbounded game-time jumps.
	assert(GameClock::wallMilliseconds() >= wallStart);
	assert(GameClock::wallMilliseconds() - wallStart < 5000);

	// wallDelayUntil returns zero in unbounded mode and positive for future scaled targets.
	assert(GameClock::wallDelayUntil(jumpedMs + 5000) == std::chrono::nanoseconds::zero());
	GameClock::configure(4);
	assert(GameClock::milliseconds() >= jumpedMs);
	assert(GameClock::wallDelayUntil(GameClock::milliseconds() - 1) == std::chrono::nanoseconds::zero());
	const auto scaledDelay = GameClock::wallDelayUntil(GameClock::milliseconds() + 400);
	assert(scaledDelay > std::chrono::nanoseconds::zero());
	assert(scaledDelay <= std::chrono::milliseconds(100));

	// Global hunt planning budget tracks GameClock::realTime() dynamically.
	const auto now = playerbot::PlayerBotPlanningBudget::Clock::now();
	GameClock::configure(1);
	auto& meteredBudget = playerbot::playerBotHuntPlanningBudget();
	assert(meteredBudget.request(1, now).admitted);
	assert(meteredBudget.finish(1, now + std::chrono::microseconds(50000)));
	assert(!meteredBudget.request(2, now + std::chrono::microseconds(50000)).admitted);
	meteredBudget.cancel(2, now + std::chrono::microseconds(50000));

	GameClock::configure(0);
	auto& unmeteredBudget = playerbot::playerBotHuntPlanningBudget();
	assert(unmeteredBudget.request(2, now + std::chrono::microseconds(50000)).admitted);
	assert(unmeteredBudget.finish(2, now + std::chrono::microseconds(50000)));

	GameClock::configure(1);
}

void checkDispatcherTimers()
{
	GameClock::configure(0);
	g_dispatcher.start();

	std::mutex mutex;
	std::condition_variable cv;
	std::vector<int> order;
	bool done = false;
	bool cancelledRan = false;
	bool externalCallbackRan = false;
	bool timerAfterExternalRan = false;

	// 1. FIFO ordering on equal due times and exact co-due stopEvent cancellation.
	uint32_t cancelledId = 0;
	int64_t t0 = 0;
	int64_t t50 = 0;
	int64_t t120 = 0;

	g_dispatcher.addTask(createTask([&]() {
		t0 = GameClock::milliseconds();
		g_scheduler.addEvent(createSchedulerTask(50, [&]() {
			t50 = GameClock::milliseconds();
			order.push_back(1);
			g_scheduler.stopEvent(cancelledId);
		}));
		cancelledId = g_scheduler.addEvent(createSchedulerTask(50, [&]() {
			cancelledRan = true;
			order.push_back(99);
		}));
		g_scheduler.addEvent(createSchedulerTask(50, [&]() {
			order.push_back(2);
		}));
		g_scheduler.addEvent(createSchedulerTask(120, [&]() {
			t120 = GameClock::milliseconds();
			order.push_back(3);
			std::lock_guard<std::mutex> lock(mutex);
			done = true;
			cv.notify_one();
		}));
	}));

	{
		std::unique_lock<std::mutex> lock(mutex);
		assert(cv.wait_for(lock, std::chrono::seconds(2), [&]() { return done; }));
	}
	assert(!cancelledRan);
	assert((order == std::vector<int>{1, 2, 3}));
	assert(t50 == t0 + 50);
	assert(t120 == t0 + 120);

	// 2. pendingExternalWork blocks unbounded clock advance until external work finishes.
	std::atomic<bool> externalArmed{false};
	int64_t beforeExternalMs = 0;
	int64_t externalCallbackMs = 0;
	int64_t afterExternalTimerMs = 0;
	done = false;

	g_dispatcher.addTask(createTask([&]() {
		beforeExternalMs = GameClock::milliseconds();
		g_dispatcher.beginExternalWork();
		g_scheduler.addEvent(createSchedulerTask(60000, [&]() {
			afterExternalTimerMs = GameClock::milliseconds();
			timerAfterExternalRan = true;
			std::lock_guard<std::mutex> lock(mutex);
			done = true;
			cv.notify_one();
		}));
		externalArmed.store(true, std::memory_order_release);
	}));

	while (!externalArmed.load(std::memory_order_acquire)) {
		std::this_thread::yield();
	}
	std::this_thread::sleep_for(std::chrono::milliseconds(25));
	assert(!timerAfterExternalRan);
	assert(GameClock::milliseconds() == beforeExternalMs);

	g_dispatcher.addTask(createTask([&]() {
		externalCallbackMs = GameClock::milliseconds();
		externalCallbackRan = true;
	}));
	g_dispatcher.endExternalWork();

	{
		std::unique_lock<std::mutex> lock(mutex);
		assert(cv.wait_for(lock, std::chrono::seconds(2), [&]() { return done; }));
	}
	assert(externalCallbackRan);
	assert(timerAfterExternalRan);
	assert(externalCallbackMs == beforeExternalMs);
	assert(afterExternalTimerMs == beforeExternalMs + 60000);

	// 3. shutdown clears remaining pending timers cleanly.
	// Hold external work so unbounded mode cannot fire the timer before shutdown() runs.
	bool clearedTimerRan = false;
	g_dispatcher.beginExternalWork();
	g_scheduler.addEvent(createSchedulerTask(10000, [&]() {
		clearedTimerRan = true;
	}));
	g_scheduler.shutdown();
	g_dispatcher.endExternalWork();
	g_dispatcher.shutdown();
	g_dispatcher.join();
	assert(!clearedTimerRan);

	GameClock::configure(1);
}

} // namespace

int main()
{
	checkClientTiming();
	checkCoreClock();
	checkDispatcherTimers();
	std::cout << "gameclock and dispatcher contracts passed\n";
	return 0;
}
