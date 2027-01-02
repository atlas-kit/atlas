// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_DATABASETASKS_H
#define FS_DATABASETASKS_H

#include "database.h"
#include "thread_holder_base.h"

struct DatabaseTask
{
	DatabaseTask(std::string&& query, std::function<void(std::shared_ptr<DBResult>, bool)>&& callback, bool store) :
	    query(std::move(query)), callback(std::move(callback)), store(store)
	{}

	DatabaseTask(std::vector<std::string>&& batch, std::function<void(bool)>&& batchCallback) :
	    batchQueries(std::move(batch)), batchCallback(std::move(batchCallback)), store(false)
	{}

	explicit DatabaseTask(std::function<void(Database&)>&& work) : workFn(std::move(work)), store(false) {}

	std::string query;
	std::vector<std::string> batchQueries;
	std::function<void(std::shared_ptr<DBResult>, bool)> callback;
	std::function<void(bool)> batchCallback;
	std::function<void(Database&)> workFn;
	bool store;
};

class DatabaseTasks : public ThreadHolder<DatabaseTasks>
{
public:
	DatabaseTasks() = default;
	void start();
	void flush();
	void shutdown();

	void addTask(std::string query, std::function<void(std::shared_ptr<DBResult>, bool)> callback = nullptr,
	             bool store = false);
	void addTransactionTask(std::vector<std::string> queries, std::function<void(bool)> callback = nullptr);
	void addWorkTask(std::function<void(Database&)> work);

	void threadMain();

private:
	void runTask(const DatabaseTask& task);
	void runGroup(const std::vector<DatabaseTask>& group);

	Database db;
	std::list<DatabaseTask> tasks;
	std::mutex taskLock;
	std::condition_variable taskSignal;
	std::condition_variable flushSignal;
	bool workerBusy = false;
};

#endif // FS_DATABASETASKS_H
