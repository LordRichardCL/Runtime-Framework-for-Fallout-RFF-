#include "Test.h"

#include <atomic>
#include <thread>

#include "rff/TaskManager.h"

using namespace rff;
using namespace std::chrono_literals;

TEST_CASE("Tasks: submit runs on worker threads")
{
	TaskManager tm(3);
	tm.Start();
	std::atomic<int> n{ 0 };
	const auto mainId = std::this_thread::get_id();
	std::atomic<bool> offMain{ true };
	for (int i = 0; i < 100; ++i) {
		tm.Submit([&](TaskContext&) {
			if (std::this_thread::get_id() == mainId) {
				offMain = false;
			}
			n.fetch_add(1);
		});
	}
	tm.WaitIdle();
	CHECK_EQ(n.load(), 100);
	CHECK(offMain.load());
	CHECK_EQ(tm.GetStats().completed, 100u);
	tm.Stop();
}

TEST_CASE("Tasks: delayed task waits; cancel prevents execution")
{
	TaskManager tm(2);
	tm.Start();
	std::atomic<bool> ran{ false }, cancelledRan{ false };
	const auto t0 = Clock::now();
	std::atomic<std::int64_t> elapsedMs{ 0 };
	tm.Schedule(50ms, [&](TaskContext&) {
		elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
		ran = true;
	});
	const auto id = tm.Schedule(50ms, [&](TaskContext&) { cancelledRan = true; });
	CHECK(tm.Cancel(id));
	CHECK(!tm.Cancel(id));
	tm.WaitIdle();
	CHECK(ran.load());
	CHECK(!cancelledRan.load());
	CHECK(elapsedMs.load() >= 45);
	tm.Stop();
}

TEST_CASE("Tasks: periodic tasks repeat and never overlap themselves")
{
	TaskManager tm(4);
	tm.Start();
	std::atomic<int> runs{ 0 }, concurrent{ 0 }, maxConcurrent{ 0 };
	const auto id = tm.SchedulePeriodic(5ms, [&](TaskContext&) {
		const int c = concurrent.fetch_add(1) + 1;
		int m = maxConcurrent.load();
		while (c > m && !maxConcurrent.compare_exchange_weak(m, c)) {
		}
		std::this_thread::sleep_for(12ms);  // longer than the period
		concurrent.fetch_sub(1);
		runs.fetch_add(1);
	});
	std::this_thread::sleep_for(150ms);
	tm.Cancel(id);
	tm.Stop();
	CHECK(runs.load() >= 4);
	CHECK_EQ(maxConcurrent.load(), 1);
}

TEST_CASE("Tasks: priorities order the ready queue")
{
	TaskManager tm(1);
	tm.Start();
	std::mutex m;
	std::vector<int> order;
	std::atomic<bool> gate{ false };
	tm.Submit([&](TaskContext&) {
		while (!gate) {
			std::this_thread::sleep_for(1ms);
		}
	});
	std::this_thread::sleep_for(10ms);  // the single worker is now blocked
	tm.Submit([&](TaskContext&) { std::lock_guard l(m); order.push_back(3); }, TaskPriority::Low);
	tm.Submit([&](TaskContext&) { std::lock_guard l(m); order.push_back(2); }, TaskPriority::Normal);
	tm.Submit([&](TaskContext&) { std::lock_guard l(m); order.push_back(1); }, TaskPriority::High);
	gate = true;
	tm.WaitIdle();
	tm.Stop();
	CHECK(order == (std::vector<int>{ 1, 2, 3 }));
}

TEST_CASE("Tasks: exceptions are contained and counted")
{
	TaskManager tm(1);
	tm.Start();
	std::atomic<bool> after{ false };
	tm.Submit([](TaskContext&) { throw std::runtime_error("boom"); });
	tm.Submit([&](TaskContext&) { after = true; });
	tm.WaitIdle();
	CHECK(after.load());
	CHECK_EQ(tm.GetStats().failed, 1u);
	tm.Stop();
}

TEST_CASE("ResultStore: put/get/release/expire and capacity eviction")
{
	ResultStore rs(2, 50ms);
	const auto a = rs.Put({ Value(1), Value(2) });
	CHECK_EQ(rs.Count(a), 2);
	CHECK(rs.At(a, 1) == Value(2));
	CHECK(rs.At(a, 5).IsNone());
	const auto b = rs.Put({});
	const auto c = rs.Put({ Value(3) });  // evicts a
	CHECK_EQ(rs.Count(a), -1);
	CHECK(rs.Release(b));
	CHECK(!rs.Release(b));
	std::this_thread::sleep_for(60ms);
	CHECK_EQ(rs.Expire(), 1u);
	CHECK_EQ(rs.Count(c), -1);
}

TEST_CASE("Tasks: rapid start/stop never hangs (lost-wakeup regression)")
{
	// Before the fix, Stop() set its flag without the workers' mutex; a worker
	// between its predicate check and blocking could miss the notify forever.
	for (int i = 0; i < 300; ++i) {
		TaskManager tm(4);
		tm.Start();
		if (i % 3 == 0) {
			tm.Submit([](TaskContext&) {});
		}
		tm.Stop();
	}
	CHECK(true);
}
