#include "rff/TaskManager.h"

#include <algorithm>

#include "rff/Log.h"

namespace rff
{
	namespace
	{
		std::size_t ResolveWorkerCount(std::int32_t requested)
		{
			if (requested > 0) {
				return static_cast<std::size_t>(requested);
			}
			const auto hw = std::thread::hardware_concurrency();
			// Leave room for the game's main and render threads; old-gen quad cores get 2 workers.
			return std::clamp<std::size_t>(hw > 2 ? hw - 2 : 1, 1, 8);
		}
	}

	TaskManager::TaskManager(std::int32_t workerThreads) :
		_workerCount(ResolveWorkerCount(workerThreads))
	{}

	TaskManager::~TaskManager() { Stop(); }

	void TaskManager::Start()
	{
		std::lock_guard lock(_mutex);
		if (_started) {
			return;
		}
		_started = true;
		_stopping = false;
		for (std::size_t i = 0; i < _workerCount; ++i) {
			_workers.emplace_back([this] { WorkerMain(); });
		}
		_timer = std::thread([this] { TimerMain(); });
		log::info("TaskManager: started {} worker threads", _workerCount);
	}

	void TaskManager::Stop()
	{
		{
			std::lock_guard lock(_mutex);
			if (!_started) {
				return;
			}
			_started = false;
		}
		CancelAll();
		// Set the flag while holding each waiter's mutex: a worker that has just
		// evaluated its wait predicate (still false) but not yet blocked would
		// otherwise miss the notification and sleep forever (lost wakeup), hanging
		// the join below -- i.e. the game on exit.
		{
			std::lock_guard lock(_mutex);
			_stopping = true;
		}
		{
			std::lock_guard lock(_timerMutex);
		}
		_workCv.notify_all();
		_timerCv.notify_all();
		for (auto& t : _workers) {
			if (t.joinable()) {
				t.join();
			}
		}
		_workers.clear();
		if (_timer.joinable()) {
			_timer.join();
		}
		{
			std::lock_guard lock(_mutex);
			_ready = {};
			_outstanding = 0;
		}
		_idleCv.notify_all();
		{
			std::lock_guard lock(_timerMutex);
			_timers.clear();
		}
		log::info("TaskManager: stopped");
	}

	TaskId TaskManager::NextId()
	{
		TaskId id = _nextId.fetch_add(1);
		if (id <= 0) {  // wrapped: Papyrus ints are signed
			_nextId.store(2);
			id = 1;
		}
		return id;
	}

	TaskId TaskManager::Submit(TaskFn fn, TaskPriority prio)
	{
		return Schedule(Duration::zero(), std::move(fn), prio);
	}

	TaskId TaskManager::Schedule(Duration delay, TaskFn fn, TaskPriority prio)
	{
		Task t;
		t.id = NextId();
		t.prio = prio;
		t.order = _order.fetch_add(1);
		t.fn = std::make_shared<TaskFn>(std::move(fn));
		t.cancelled = std::make_shared<std::atomic<bool>>(false);
		{
			std::lock_guard lock(_cancelMutex);
			_live[t.id] = t.cancelled;
		}
		_submitted.fetch_add(1, std::memory_order_relaxed);
		{
			std::lock_guard lock(_mutex);
			++_outstanding;
		}
		const auto id = t.id;
		if (delay <= Duration::zero()) {
			Enqueue(std::move(t));
		} else {
			std::lock_guard lock(_timerMutex);
			_timers.emplace(Clock::now() + delay, std::move(t));
			_timerCv.notify_one();
		}
		return id;
	}

	TaskId TaskManager::SchedulePeriodic(Duration interval, TaskFn fn, TaskPriority prio, Duration initialDelay)
	{
		interval = std::max<Duration>(interval, std::chrono::milliseconds(1));
		Task t;
		t.id = NextId();
		t.prio = prio;
		t.order = _order.fetch_add(1);
		t.fn = std::make_shared<TaskFn>(std::move(fn));
		t.cancelled = std::make_shared<std::atomic<bool>>(false);
		t.running = std::make_shared<std::atomic<bool>>(false);
		t.period = interval;
		{
			std::lock_guard lock(_cancelMutex);
			_live[t.id] = t.cancelled;
		}
		_submitted.fetch_add(1, std::memory_order_relaxed);
		const auto id = t.id;
		std::lock_guard lock(_timerMutex);
		_timers.emplace(Clock::now() + (initialDelay > Duration::zero() ? initialDelay : interval), std::move(t));
		_timerCv.notify_one();
		return id;
	}

	bool TaskManager::Cancel(TaskId id)
	{
		std::lock_guard lock(_cancelMutex);
		const auto it = _live.find(id);
		if (it == _live.end()) {
			return false;
		}
		it->second->store(true);
		_live.erase(it);
		_cancelled.fetch_add(1, std::memory_order_relaxed);
		return true;
	}

	void TaskManager::CancelAll()
	{
		std::lock_guard lock(_cancelMutex);
		for (auto& [id, flag] : _live) {
			flag->store(true);
			_cancelled.fetch_add(1, std::memory_order_relaxed);
		}
		_live.clear();
	}

	void TaskManager::Enqueue(Task t)
	{
		{
			std::lock_guard lock(_mutex);
			_ready.push(std::move(t));
		}
		_workCv.notify_one();
	}

	void TaskManager::WaitIdle()
	{
		std::unique_lock lock(_mutex);
		_idleCv.wait(lock, [this] { return _outstanding == 0 || !_started; });
	}

	void TaskManager::FinishOneShot()
	{
		{
			std::lock_guard lock(_mutex);
			if (_outstanding > 0) {
				--_outstanding;
			}
		}
		_idleCv.notify_all();
	}

	void TaskManager::WorkerMain()
	{
		for (;;) {
			Task t;
			{
				std::unique_lock lock(_mutex);
				_workCv.wait(lock, [this] { return _stopping || !_ready.empty(); });
				if (_stopping) {
					return;
				}
				t = _ready.top();
				_ready.pop();
				++_running;
			}
			RunTask(t);
			{
				std::lock_guard lock(_mutex);
				--_running;
			}
			_idleCv.notify_all();
		}
	}

	void TaskManager::RunTask(Task& t)
	{
		const bool oneShot = !t.running;
		if (t.cancelled->load()) {
			if (oneShot) {
				FinishOneShot();
			}
			return;
		}
		if (t.running && t.running->exchange(true)) {
			_skipped.fetch_add(1, std::memory_order_relaxed);
			return;
		}
		TaskContext ctx(t.id, t.cancelled);
		try {
			(*t.fn)(ctx);
			_completed.fetch_add(1, std::memory_order_relaxed);
		} catch (const std::exception& ex) {
			_failed.fetch_add(1, std::memory_order_relaxed);
			log::error("TaskManager: task {} threw: {}", t.id, ex.what());
		} catch (...) {
			_failed.fetch_add(1, std::memory_order_relaxed);
			log::error("TaskManager: task {} threw a non-standard exception", t.id);
		}
		if (!oneShot) {
			t.running->store(false);
		} else {
			{
				std::lock_guard lock(_cancelMutex);
				_live.erase(t.id);
			}
			FinishOneShot();
		}
	}

	void TaskManager::TimerMain()
	{
		std::unique_lock lock(_timerMutex);
		while (!_stopping) {
			if (_timers.empty()) {
				_timerCv.wait(lock, [this] { return _stopping || !_timers.empty(); });
				continue;
			}
			const auto due = _timers.begin()->first;
			if (Clock::now() < due) {
				_timerCv.wait_until(lock, due);
				continue;
			}
			auto node = _timers.extract(_timers.begin());
			Task t = std::move(node.mapped());
			if (t.cancelled->load()) {
				if (!t.running) {
					lock.unlock();
					FinishOneShot();
					lock.lock();
				}
				continue;
			}
			if (t.period > Duration::zero()) {
				// Re-arm relative to the scheduled time so the cadence doesn't drift,
				// but never schedule into the past after a long stall.
				auto next = due + t.period;
				const auto now = Clock::now();
				if (next < now) {
					next = now + t.period;
				}
				Task copy = t;
				copy.order = _order.fetch_add(1);
				_timers.emplace(next, std::move(copy));
			}
			lock.unlock();
			Enqueue(std::move(t));
			lock.lock();
		}
	}

	TaskManager::Stats TaskManager::GetStats() const
	{
		Stats s;
		s.submitted = _submitted.load();
		s.completed = _completed.load();
		s.failed = _failed.load();
		s.cancelled = _cancelled.load();
		s.skippedOverlaps = _skipped.load();
		{
			std::lock_guard lock(_mutex);
			s.queued = _ready.size();
			s.running = _running;
		}
		{
			std::lock_guard lock(_timerMutex);
			s.scheduled = _timers.size();
		}
		return s;
	}

	// ----------------------------------------------------------- ResultStore

	ResultStore::ResultStore(std::size_t capacity, Duration ttl) :
		_capacity(capacity), _ttl(ttl)
	{}

	ResultStore::Handle ResultStore::Put(std::vector<Value> values)
	{
		std::lock_guard lock(_mutex);
		if (_entries.size() >= _capacity) {
			// Evict the oldest entry: Papyrus forgot to release something.
			auto oldest = std::min_element(_entries.begin(), _entries.end(),
				[](const auto& a, const auto& b) { return a.second.created < b.second.created; });
			log::warn("ResultStore: full ({}), evicting result {}", _capacity, oldest->first);
			_entries.erase(oldest);
		}
		Handle h;
		do {
			h = _next++;
			if (_next <= 0) {
				_next = 1;
			}
		} while (_entries.contains(h));
		_entries.emplace(h, Entry{ std::move(values), Clock::now() });
		return h;
	}

	std::optional<std::vector<Value>> ResultStore::Get(Handle h) const
	{
		std::lock_guard lock(_mutex);
		const auto it = _entries.find(h);
		if (it == _entries.end()) {
			return std::nullopt;
		}
		return it->second.values;
	}

	std::int32_t ResultStore::Count(Handle h) const
	{
		std::lock_guard lock(_mutex);
		const auto it = _entries.find(h);
		return it == _entries.end() ? -1 : static_cast<std::int32_t>(it->second.values.size());
	}

	Value ResultStore::At(Handle h, std::int32_t index) const
	{
		std::lock_guard lock(_mutex);
		const auto it = _entries.find(h);
		if (it == _entries.end() || index < 0 || static_cast<std::size_t>(index) >= it->second.values.size()) {
			return {};
		}
		return it->second.values[static_cast<std::size_t>(index)];
	}

	bool ResultStore::Release(Handle h)
	{
		std::lock_guard lock(_mutex);
		return _entries.erase(h) != 0;
	}

	std::size_t ResultStore::Expire()
	{
		std::lock_guard lock(_mutex);
		const auto cutoff = Clock::now() - _ttl;
		return std::erase_if(_entries, [&](const auto& kv) { return kv.second.created < cutoff; });
	}

	void ResultStore::Clear()
	{
		std::lock_guard lock(_mutex);
		_entries.clear();
	}

	std::size_t ResultStore::Size() const
	{
		std::lock_guard lock(_mutex);
		return _entries.size();
	}
}
