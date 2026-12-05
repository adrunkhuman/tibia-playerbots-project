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

#include "scheduler.h"

uint32_t Scheduler::addEvent(SchedulerTask* task)
{
	// check if the event has a valid id
	if (task->getEventId() == 0) {
		uint32_t nextEventId = ++lastEventId;
		if (nextEventId == 0) {
			nextEventId = ++lastEventId;
		}
		task->setEventId(nextEventId);
	}

	// the dispatcher may run and delete the task as soon as it is added
	const uint32_t eventId = task->getEventId();
	if (terminated.load(std::memory_order_relaxed)) {
		delete task;
		return eventId;
	}

	g_dispatcher.addTimer(task);
	return eventId;
}

void Scheduler::stopEvent(uint32_t eventId)
{
	if (eventId != 0) {
		g_dispatcher.stopTimer(eventId);
	}
}

void Scheduler::shutdown()
{
	terminated.store(true, std::memory_order_relaxed);
	g_dispatcher.clearTimers();
}

SchedulerTask* createSchedulerTaskWithStats(uint32_t delay, TaskFunc&& f, const std::string& description, const std::string& extraDescription)
{
	return new SchedulerTask(delay, std::move(f), description, extraDescription);
}
