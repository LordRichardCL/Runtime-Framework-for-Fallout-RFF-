#pragma once
// Async Task Manager: a native worker pool with delayed and periodic scheduling.
//
// Papyrus can never run on these threads; instead Papyrus asks for named native
// jobs (actor scans, filtering, rule evaluation, ...) whose inputs are snapshot on
// the main thread, whose work runs here, and whose results come back to Papyrus as
// OnRuntimeTaskComplete(taskId, resultHandle) through the Event Bus pump.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <queue>
#include <thread>
#include <unordered_map>
#include <vector>

#include "rff/Types.h"

namespace rff
{
	using TaskId = std::int32_t;  // fits a Papyrus int; > 0 when valid

	enum class TaskPriority : std::uint8_t
	{
		High = 0,
		Normal = 1,
		Low = 2
	};

	class TaskContext
	{
	public:
		explicit TaskContext(TaskId id, std::shared_ptr<std::atomic<bool>> cancelled) :
			_id(id), _cancelled(std::move(cancelled))
		{}
		[[nodiscard]] TaskId Id() const noexcept { return _id; }
		// Long-running tasks should poll this and return early.
		[[nodiscard]] bool Cancelled() const noexcept { return _cancelled->load(std::memory_order_relaxed); }

	private:
		TaskId _id;
		std::shared_ptr<std::atomic<bool>> _cancelled;
	};

	using TaskFn = std::function<void(TaskContext&)>;

	class TaskManager
	{
	public:
		explicit TaskManager(std::int32_t workerThreads);  // 0 = auto
		~TaskManager();
		TaskManager(const TaskManager&) = delete;
		TaskManager& operator=(const TaskManager&) = delete;

		void Start();
		// Cancels pending work, finishes running tasks, joins all threads.
		void Stop();

		TaskId Submit(TaskFn fn, TaskPriority prio = TaskPriority::Normal);
		TaskId Schedule(Duration delay, TaskFn fn, TaskPriority prio = TaskPriority::Normal);
		// Runs every `interval` until cancelled. A periodic run never overlaps itself:
		// if a run is still executing when the next is due, that tick is skipped.
		TaskId SchedulePeriodic(Duration interval, TaskFn fn, TaskPriority prio = TaskPriority::Normal, Duration initialDelay = Duration::zero());
		bool Cancel(TaskId id);
		// An id for multi-stage jobs that report completion themselves.
		TaskId ReserveId() { return NextId(); }
		void CancelAll();

		// Blocks until the queue is empty and no task is running (tests, shutdown).
		void WaitIdle();

		[[nodiscard]] std::size_t WorkerCount() const noexcept { return _workerCount; }

		struct Stats
		{
			std::uint64_t submitted{ 0 };
			std::uint64_t completed{ 0 };
			std::uint64_t failed{ 0 };
			std::uint64_t cancelled{ 0 };
			std::uint64_t skippedOverlaps{ 0 };
			std::size_t queued{ 0 };
			std::size_t scheduled{ 0 };
			std::size_t running{ 0 };
		};
		[[nodiscard]] Stats GetStats() const;

	private:
		struct Task
		{
			TaskId id;
			TaskPriority prio;
			std::uint64_t order;  // FIFO within a priority
			std::shared_ptr<TaskFn> fn;
			std::shared_ptr<std::atomic<bool>> cancelled;
			std::shared_ptr<std::atomic<bool>> running;  // periodic overlap guard
			Duration period{ Duration::zero() };
		};
		struct TaskOrder
		{
			bool operator()(const Task& a, const Task& b) const noexcept
			{
				if (a.prio != b.prio) {
					return a.prio > b.prio;
				}
				return a.order > b.order;
			}
		};

		TaskId NextId();
		void Enqueue(Task t);
		void WorkerMain();
		void TimerMain();
		void RunTask(Task& t);
		void FinishOneShot();

		std::size_t _workerCount;
		std::vector<std::thread> _workers;
		std::thread _timer;

		mutable std::mutex _mutex;
		std::condition_variable _workCv;
		std::condition_variable _idleCv;
		std::priority_queue<Task, std::vector<Task>, TaskOrder> _ready;
		std::size_t _running{ 0 };
		std::size_t _outstanding{ 0 };  // one-shot tasks not yet finished (guarded by _mutex)

		mutable std::mutex _timerMutex;
		std::condition_variable _timerCv;
		std::multimap<TimePoint, Task> _timers;

		std::mutex _cancelMutex;
		std::unordered_map<TaskId, std::shared_ptr<std::atomic<bool>>> _live;  // id -> cancel flag

		std::atomic<TaskId> _nextId{ 1 };
		std::atomic<std::uint64_t> _order{ 0 };
		std::atomic<bool> _stopping{ false };
		bool _started{ false };

		std::atomic<std::uint64_t> _submitted{ 0 }, _completed{ 0 }, _failed{ 0 }, _cancelled{ 0 }, _skipped{ 0 };
	};

	// Results produced by async jobs, handed to Papyrus as an int handle.
	// Results expire if Papyrus never releases them.
	class ResultStore
	{
	public:
		using Handle = std::int32_t;
		ResultStore(std::size_t capacity, Duration ttl);

		Handle Put(std::vector<Value> values);
		[[nodiscard]] std::optional<std::vector<Value>> Get(Handle h) const;
		[[nodiscard]] std::int32_t Count(Handle h) const;  // -1 if invalid
		[[nodiscard]] Value At(Handle h, std::int32_t index) const;
		bool Release(Handle h);
		std::size_t Expire();  // returns removed count
		void Clear();
		[[nodiscard]] std::size_t Size() const;

	private:
		struct Entry
		{
			std::vector<Value> values;
			TimePoint created;
		};
		mutable std::mutex _mutex;
		std::unordered_map<Handle, Entry> _entries;
		std::size_t _capacity;
		Duration _ttl;
		Handle _next{ 1 };
	};
}
