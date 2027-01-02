// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#include "otpch.h"

#include "databasetasks.h"

#include "configmanager.h"
#include "tasks.h"

extern Dispatcher g_dispatcher;

DatabaseTasks g_databaseTasks;

void DatabaseTasks::start()
{
	db.connect();
	ThreadHolder::start();
}

void DatabaseTasks::threadMain()
{
	std::unique_lock<std::mutex> taskLockUnique(taskLock, std::defer_lock);
	while (true) {
		taskLockUnique.lock();
		while (tasks.empty() && getState() != THREAD_STATE_TERMINATED) {
			taskSignal.wait(taskLockUnique);
		}

		if (tasks.empty()) {
			workerBusy = false;
			flushSignal.notify_all();
			taskLockUnique.unlock();
			break;
		}

		workerBusy = true;
		if (!tasks.front().batchQueries.empty()) {
			const size_t maxGroup =
			    static_cast<size_t>(std::max<int32_t>(1, getNumber(ConfigManager::DATABASE_GROUP_COMMIT_SIZE)));
			std::vector<DatabaseTask> group;
			group.reserve(maxGroup);
			while (!tasks.empty() && !tasks.front().batchQueries.empty() && group.size() < maxGroup) {
				group.push_back(std::move(tasks.front()));
				tasks.pop_front();
			}
			taskLockUnique.unlock();
			runGroup(group);
		} else {
			DatabaseTask task = std::move(tasks.front());
			tasks.pop_front();
			taskLockUnique.unlock();
			runTask(task);
		}

		taskLockUnique.lock();
		workerBusy = false;
		if (tasks.empty()) {
			flushSignal.notify_all();
		}
		taskLockUnique.unlock();
	}
}

void DatabaseTasks::addTask(std::string query,
                            std::function<void(std::shared_ptr<DBResult>, bool)> callback /* = nullptr*/,
                            bool store /* = false*/)
{
	bool signal = false;
	taskLock.lock();
	if (getState() == THREAD_STATE_RUNNING) {
		signal = tasks.empty();
		tasks.emplace_back(std::move(query), std::move(callback), store);
	}
	taskLock.unlock();

	if (signal) {
		taskSignal.notify_one();
	}
}

bool DatabaseTasks::addTransactionTask(std::vector<std::string> queries,
                                       std::function<void(bool)> callback /* = nullptr*/)
{
	bool signal = false;
	bool enqueued = false;
	taskLock.lock();
	if (getState() == THREAD_STATE_RUNNING) {
		signal = tasks.empty();
		tasks.emplace_back(std::move(queries), std::move(callback));
		enqueued = true;
	}
	taskLock.unlock();

	if (signal) {
		taskSignal.notify_one();
	}
	return enqueued;
}

bool DatabaseTasks::addWorkTask(std::function<void(Database&)> work)
{
	bool signal = false;
	bool enqueued = false;
	taskLock.lock();
	if (getState() == THREAD_STATE_RUNNING) {
		signal = tasks.empty();
		tasks.emplace_back(std::move(work));
		enqueued = true;
	}
	taskLock.unlock();

	if (signal) {
		taskSignal.notify_one();
	}
	return enqueued;
}

void DatabaseTasks::runGroup(const std::vector<DatabaseTask>& group)
{
	if (group.size() == 1) {
		runTask(group[0]);
		return;
	}
	bool ok = db.beginTransaction();
	if (ok) {
		for (const auto& task : group) {
			for (const auto& q : task.batchQueries) {
				if (!db.executeQuery(q)) {
					ok = false;
					break;
				}
			}
			if (!ok) {
				break;
			}
		}
		if (ok) {
			ok = db.commit();
		} else {
			db.rollback();
		}
	}
	if (ok) {
		for (const auto& task : group) {
			if (task.batchCallback) {
				g_dispatcher.addTask([cb = task.batchCallback]() { cb(true); });
			}
		}
		return;
	}
	// Fallback: execute each task in its own transaction so one error cannot affect others
	for (const auto& task : group) {
		runTask(task);
	}
}

void DatabaseTasks::runTask(const DatabaseTask& task)
{
	if (task.workFn) {
		task.workFn(db);
		return;
	}
	if (!task.batchQueries.empty()) {
		bool ok = db.beginTransaction();
		if (ok) {
			for (const auto& q : task.batchQueries) {
				if (!db.executeQuery(q)) {
					ok = false;
					break;
				}
			}
			if (ok) {
				ok = db.commit();
			} else {
				db.rollback();
			}
		}
		if (task.batchCallback) {
			g_dispatcher.addTask([ok, cb = task.batchCallback]() { cb(ok); });
		}
		return;
	}
	bool success;
	std::shared_ptr<DBResult> result;
	if (task.store) {
		result = db.storeQuery(task.query);
		success = true;
	} else {
		result = nullptr;
		success = db.executeQuery(task.query);
	}

	if (task.callback) {
		g_dispatcher.addTask([=, callback = task.callback]() { callback(result, success); });
	}
}

void DatabaseTasks::flush()
{
	std::unique_lock<std::mutex> guard{taskLock};
	if (getState() == THREAD_STATE_RUNNING) {
		taskSignal.notify_one();
		flushSignal.wait(guard, [this]() { return tasks.empty() && !workerBusy; });
		return;
	}
	// Worker is not running: drain synchronously on the calling thread.
	while (!tasks.empty()) {
		auto task = std::move(tasks.front());
		tasks.pop_front();
		guard.unlock();
		runTask(task);
		guard.lock();
	}
}

void DatabaseTasks::shutdown()
{
	// Wait for the single worker thread to drain all queued tasks in FIFO order
	// before terminating, avoiding concurrent access to `db`.
	flush();
	{
		std::lock_guard<std::mutex> guard{taskLock};
		setState(THREAD_STATE_TERMINATED);
	}
	taskSignal.notify_one();
}
