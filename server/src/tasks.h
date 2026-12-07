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

#ifndef FS_TASKS_H
#define FS_TASKS_H

#include <condition_variable>
#include <map>
#include <set>
#include <unordered_map>
#include "thread_holder_base.h"
#include "enums.h"
#include "stats.h"

using TaskFunc = std::function<void(void)>;
const int DISPATCHER_TASK_EXPIRATION = 2000;
const auto SYSTEM_TIME_ZERO = std::chrono::system_clock::time_point(std::chrono::milliseconds(0));

class Task
{
	public:
		// DO NOT allocate this class on the stack
		explicit Task(TaskFunc&& f, const std::string& _description, const std::string& _extraDescription) :
		func(std::move(f)), description(_description), extraDescription(_extraDescription) {}
		Task(uint32_t ms, TaskFunc&& f, const std::string& _description, const std::string& _extraDescription) :
		expiration(std::chrono::system_clock::now() + std::chrono::milliseconds(ms)), func(std::move(f)), description(_description), extraDescription(_extraDescription) {}

		virtual ~Task() = default;
		void operator()() {
			func();
		}

		void setDontExpire() {
			expiration = SYSTEM_TIME_ZERO;
		}

		bool hasExpired() const {
			if (expiration == SYSTEM_TIME_ZERO) {
				return false;
			}
			return expiration < std::chrono::system_clock::now();
		}

		const std::string description;
		const std::string extraDescription;
		uint64_t executionTime = 0;

	protected:
		std::chrono::system_clock::time_point expiration = SYSTEM_TIME_ZERO;

	private:
		// Expiration has another meaning for scheduler tasks,
		// then it is the time the task should be added to the
		// dispatcher
		TaskFunc func;
};

class SchedulerTask;

Task* createTaskWithStats(TaskFunc&& f, const std::string& description, const std::string& extraDescription);
Task* createTaskWithStats(uint32_t expiration, TaskFunc&& f, const std::string& description, const std::string& extraDescription);

class Dispatcher : public ThreadHolder<Dispatcher> {
	public:
		Dispatcher() : ThreadHolder() {
			static int id = 0;
			dispatcherId = id;
			id += 1;
		}
		void addTask(Task* task);

		// Scheduler timers, keyed by game-time due date. Thread-safe.
		void addTimer(SchedulerTask* task);
		void stopTimer(uint32_t eventId);
		void clearTimers();

		// Unbounded game time must not skip ahead while another thread is
		// still producing a task for the dispatcher (e.g. a DB callback).
		void beginExternalWork();
		void endExternalWork();

		// Bounded external work (e.g. async planning workers) allows unbounded
		// game time to advance up to barrierGameMs so multiple bots can overlap
		// work across worker cores, while never advancing past any worker's horizon.
		void beginBoundedExternalWork(int64_t barrierGameMs);
		void endBoundedExternalWork(int64_t barrierGameMs);

		void shutdown();

		uint64_t getDispatcherCycle() const {
			return dispatcherCycle;
		}

		void threadMain();

	private:
		void waitForWork(std::unique_lock<std::mutex>& lock);
		Task* takeDueTimer();
		void maybeLogSimulationRate();

		std::mutex taskLock;
		std::condition_variable taskSignal;

		std::vector<Task*> taskList;
		// (due game ms, event id): equal due dates run in creation order
		std::map<std::pair<int64_t, uint32_t>, SchedulerTask*> timers;
		std::unordered_map<uint32_t, int64_t> timerDue;
		uint32_t pendingExternalWork = 0;
		std::multiset<int64_t> externalWorkBarriers;
		uint64_t dispatcherCycle = 0;
		int dispatcherId = 0;
		bool rateWindowInitialized = false;
		std::chrono::steady_clock::time_point rateWindowWall{};
		int64_t rateWindowGameMs = 0;
};

extern Dispatcher g_dispatcher;

#endif // FS_TASKS_H
