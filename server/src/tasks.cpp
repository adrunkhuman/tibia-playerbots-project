/**
 * The Forgotten Server - a free and open-source MMORPG server emulator
 * Copyright (C) 2019  Mark Samman <mark.samman@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#include "otpch.h"

#include "tasks.h"
#include "gameclock.h"
#include "scheduler.h"

#include <iomanip>
#include <iostream>

Task* createTaskWithStats(TaskFunc&& f, const std::string& description, const std::string& extraDescription)
{
	return new Task(std::move(f), description, extraDescription);
}

Task* createTaskWithStats(uint32_t expiration, TaskFunc&& f, const std::string& description, const std::string& extraDescription)
{
	return new Task(expiration, std::move(f), description, extraDescription);
}

void Dispatcher::threadMain()
{
	std::vector<Task*> tmpTaskList;
	// NOTE: second argument defer_lock is to prevent from immediate locking
	std::unique_lock<std::mutex> taskLockUnique(taskLock, std::defer_lock);

	#ifdef STATS_ENABLED
		std::chrono::high_resolution_clock::time_point time_point;
	#endif

	while (getState() != THREAD_STATE_TERMINATED) {
		// check if there are tasks waiting
		taskLockUnique.lock();
		#ifdef STATS_ENABLED
			time_point = std::chrono::high_resolution_clock::now();
			waitForWork(taskLockUnique);
			g_stats.dispatcherWaitTime(dispatcherId) += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::high_resolution_clock::now() - time_point).count();
		#else
			waitForWork(taskLockUnique);
		#endif
		tmpTaskList.swap(taskList);
		if (tmpTaskList.empty()) {
			if (Task* timer = takeDueTimer()) {
				tmpTaskList.push_back(timer);
			}
		}
		taskLockUnique.unlock();

		for (Task* task : tmpTaskList) {
			#ifdef STATS_ENABLED
				time_point = std::chrono::high_resolution_clock::now();
			#endif
			if (!task->hasExpired()) {
				++dispatcherCycle;
				// execute it
				(*task)();
			}
			#ifdef STATS_ENABLED
				task->executionTime = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::high_resolution_clock::now() - time_point).count();
				g_stats.addDispatcherTask(dispatcherId, task);
			#else
				delete task;
			#endif
		}
		tmpTaskList.clear();
		maybeLogSimulationRate();
	}
	clearTimers();
}

void Dispatcher::maybeLogSimulationRate()
{
	if (GameClock::realTime()) {
		return;
	}

	const auto wallNow = std::chrono::steady_clock::now();
	const int64_t gameNowMs = GameClock::milliseconds();
	if (!rateWindowInitialized) {
		rateWindowInitialized = true;
		rateWindowWall = wallNow;
		rateWindowGameMs = gameNowMs;
		return;
	}

	const auto wallElapsed = wallNow - rateWindowWall;
	if (wallElapsed < std::chrono::seconds(30)) {
		return;
	}

	const double wallSeconds = std::chrono::duration<double>(wallElapsed).count();
	const double gameSeconds = static_cast<double>(gameNowMs - rateWindowGameMs) / 1000.0;
	const auto savedFlags = std::cout.flags();
	const auto savedPrecision = std::cout.precision();
	std::cout << "[Info - GameClock] Simulation rate: " << std::fixed << std::setprecision(2)
	          << (gameSeconds / wallSeconds) << "x (" << std::setprecision(1) << gameSeconds
	          << " game s / " << wallSeconds << " wall s)" << std::endl;
	std::cout.flags(savedFlags);
	std::cout.precision(savedPrecision);
	rateWindowWall = wallNow;
	rateWindowGameMs = gameNowMs;
}

// Returns with the lock held once a task is queued or the earliest timer is due.
void Dispatcher::waitForWork(std::unique_lock<std::mutex>& lock)
{
	while (taskList.empty() && getState() != THREAD_STATE_TERMINATED) {
		// a closing dispatcher accepts no new work, so its timers no longer fire
		if (timers.empty() || getState() != THREAD_STATE_RUNNING) {
			taskSignal.wait(lock);
			continue;
		}

		const int64_t due = timers.begin()->first.first;
		if (GameClock::unbounded()) {
			if (due <= GameClock::milliseconds()) {
				return;
			}
			if (pendingExternalWork != 0 ||
			    (!externalWorkBarriers.empty() && due > *externalWorkBarriers.begin())) {
				taskSignal.wait(lock);
				continue;
			}
			GameClock::advanceTo(due);
			return;
		}

		const auto delay = GameClock::wallDelayUntil(due);
		if (delay <= std::chrono::nanoseconds::zero()) {
			return;
		}
		taskSignal.wait_for(lock, delay);
	}
}

// Pop one due timer at a time so stopEvent() from an earlier task or co-due
// timer still cancels later timers due on the same game millisecond.
Task* Dispatcher::takeDueTimer()
{
	if (getState() != THREAD_STATE_RUNNING || timers.empty()) {
		return nullptr;
	}

	auto it = timers.begin();
	if (it->first.first > GameClock::milliseconds()) {
		return nullptr;
	}

	Task* task = it->second;
	timerDue.erase(it->first.second);
	timers.erase(it);
	return task;
}

void Dispatcher::addTimer(SchedulerTask* task)
{
	const uint32_t eventId = task->getEventId();
	bool signal = false;
	{
		std::lock_guard<std::mutex> lockClass(taskLock);
		if (getState() != THREAD_STATE_RUNNING) {
			delete task;
			return;
		}

		auto previous = timerDue.find(eventId);
		if (previous != timerDue.end()) {
			auto key = std::make_pair(previous->second, eventId);
			delete timers[key];
			timers.erase(key);
		}

		const int64_t due = GameClock::milliseconds() + task->getDelay();
		timers.emplace(std::make_pair(due, eventId), task);
		timerDue[eventId] = due;
		// a new earliest timer shortens the dispatcher's wait
		signal = taskList.empty() && timers.begin()->first.second == eventId;
	}

	if (signal) {
		taskSignal.notify_one();
	}
}

void Dispatcher::stopTimer(uint32_t eventId)
{
	std::lock_guard<std::mutex> lockClass(taskLock);
	auto it = timerDue.find(eventId);
	if (it == timerDue.end()) {
		return;
	}

	auto key = std::make_pair(it->second, eventId);
	delete timers[key];
	timers.erase(key);
	timerDue.erase(it);
}

void Dispatcher::clearTimers()
{
	std::lock_guard<std::mutex> lockClass(taskLock);
	for (auto& it : timers) {
		delete it.second;
	}
	timers.clear();
	timerDue.clear();
}

void Dispatcher::beginExternalWork()
{
	std::lock_guard<std::mutex> lockClass(taskLock);
	++pendingExternalWork;
}

void Dispatcher::endExternalWork()
{
	{
		std::lock_guard<std::mutex> lockClass(taskLock);
		--pendingExternalWork;
	}
	taskSignal.notify_one();
}

void Dispatcher::beginBoundedExternalWork(int64_t barrierGameMs)
{
	std::lock_guard<std::mutex> lockClass(taskLock);
	externalWorkBarriers.insert(barrierGameMs);
}

void Dispatcher::endBoundedExternalWork(int64_t barrierGameMs)
{
	{
		std::lock_guard<std::mutex> lockClass(taskLock);
		auto it = externalWorkBarriers.find(barrierGameMs);
		if (it != externalWorkBarriers.end()) {
			externalWorkBarriers.erase(it);
		}
	}
	taskSignal.notify_one();
}

void Dispatcher::addTask(Task* task)
{
	bool do_signal = false;

	taskLock.lock();

	if (getState() == THREAD_STATE_RUNNING) {
		do_signal = taskList.empty();
		taskList.push_back(task);
	} else {
		delete task;
	}

	taskLock.unlock();

	// send a signal if the list was empty
	if (do_signal) {
		taskSignal.notify_one();
	}
}

void Dispatcher::shutdown()
{
	Task* task = createTask([this]() {
		setState(THREAD_STATE_TERMINATED);
		taskSignal.notify_one();
	});

	std::lock_guard<std::mutex> lockClass(taskLock);
	taskList.push_back(task);

	taskSignal.notify_one();
}
