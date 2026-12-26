#include "Fakes.h"
#include "Test.h"

#include <thread>

#include "rff/BacklogCensus.h"
#include "rff/Runtime.h"

using namespace rff;
using namespace rfftest;
using namespace std::chrono_literals;

namespace
{
	WaitingCallSample Sample(std::uint32_t queued, std::uint32_t overflow, std::vector<WaitingCall> calls)
	{
		WaitingCallSample s;
		s.queued = queued;
		s.overflow = overflow;
		s.calls = std::move(calls);
		return s;
	}

	struct FakeInspector final : IVMInspector
	{
		VMInspectResult ReadWaitingCalls(WaitingCallSample& out, std::string& error) override
		{
			++reads;
			out = next;
			error = result == VMInspectResult::Unavailable ? "wrong version" : "";
			return result;
		}
		WaitingCallSample next;
		VMInspectResult result{ VMInspectResult::Ok };
		int reads{ 0 };
	};
}

TEST_CASE("Census: only looks while backed up, every few seconds")
{
	BacklogCensus c;
	const auto t = Clock::now();
	CHECK(!c.Claim(LoadLevel::Normal, 5000, t));
	CHECK(!c.Claim(LoadLevel::Elevated, BacklogCensus::kMinWaiting - 1, t));
	CHECK(c.Claim(LoadLevel::Elevated, 5000, t));
	CHECK(!c.Claim(LoadLevel::Critical, 5000, t + 1s));
	CHECK(c.Claim(LoadLevel::Critical, 5000, t + 2s));
	CHECK(c.Report().empty());
	// An empty look (the backlog drained first) is not a sample.
	c.Add(WaitingCallSample{}, t);
	CHECK_EQ(c.Stats().samples, 0u);
}

TEST_CASE("Census: a slow look makes the next one wait longer")
{
	BacklogCensus c;
	const auto t = Clock::now();
	CHECK(c.Claim(LoadLevel::Elevated, 5000, t));
	auto s = Sample(100, 0, { { "A", "OnHit", 100 } });
	s.lockedMs = 5.0;  // -> 5 s
	c.Add(s, t);
	CHECK(!c.Claim(LoadLevel::Elevated, 5000, t + 4s));
	CHECK(c.Claim(LoadLevel::Elevated, 5000, t + 5s));
}

TEST_CASE("Census: adds up per script and per function")
{
	BacklogCensus c;
	const auto t = Clock::now();
	CHECK(c.TopFunctions(5).empty());
	auto a = Sample(1024, 2976, { { "ScriptA", "OnHit", 3000 }, { "ScriptB", "OnTimer", 500 }, { "ScriptB", "OnHit", 200 } });
	a.returns = 200;
	a.unnamed = 100;
	c.Add(a, t);
	c.Add(Sample(1000, 0, { { "ScriptB", "OnTimer", 1000 } }), t + 2s);

	const auto st = c.Stats();
	CHECK_EQ(st.samples, 2u);
	CHECK_EQ(st.waiting, 5000u);
	CHECK_EQ(st.peakTotal, 4000u);
	CHECK_EQ(st.peakOverflow, 2976u);
	CHECK_EQ(st.samplesWithOverflow, 1u);

	const auto top = c.Top(2);
	CHECK_EQ(top.size(), 2u);
	CHECK(top[0].script == "ScriptA");
	CHECK_EQ(top[0].waiting, 3000u);
	CHECK(top[1].script == "ScriptB" && top[1].function == "OnTimer");
	CHECK_EQ(top[1].waiting, 1500u);
	CHECK_EQ(top[1].peak, 1000u);
	CHECK_EQ(top[1].samples, 2u);

	const auto fn = c.TopFunctions(5);
	CHECK(fn[0].function == "OnHit");
	CHECK_EQ(fn[0].waiting, 3200u);

	const auto r = c.Report();
	CHECK(r.find("2 look(s)") != std::string::npos);
	CHECK(r.find("most at once: 4000 waiting calls, 0 suspended stacks") != std::string::npos);
	CHECK(r.find("up to 2976 were past the game's 1024-call queue (in 1 of 2 looks)") != std::string::npos);
	CHECK(r.find("what waits: OnHit 64%, OnTimer 30%, results on their way back to a script 4%, not named 2%") != std::string::npos);
	CHECK(r.find(" 60.0%  ScriptA.OnHit  (at most 3000 at once, in 1 look(s))") != std::string::npos);
}

TEST_CASE("Census: scripts beyond the tracking limit still count")
{
	BacklogCensus c;
	WaitingCallSample s;
	for (std::size_t i = 0; i < BacklogCensus::kMaxTracked + 10; ++i) {
		s.calls.push_back({ "S" + std::to_string(i), "OnHit", 1 });
	}
	s.overflow = static_cast<std::uint32_t>(s.calls.size());
	c.Add(s, Clock::now());
	CHECK_EQ(c.Top(5000).size(), BacklogCensus::kMaxTracked);
	CHECK_EQ(c.Stats().unnamed, 10u);
}

TEST_CASE("Census: names the busy objects suspended stacks wait for")
{
	BacklogCensus c;
	const auto t = Clock::now();
	WaitingCallSample s;  // nothing waiting in the queue: still worth a sample
	s.suspended = 500;
	s.blocked = { { "ReloadQuest (420E26BF)", "reloadscript", "OnAnimationEvent", 300 }, { "ReloadQuest (420E26BF)", "reloadscript", "Finish", 50 },
		{ "Other (0A001234)", "other", "OnTimer", 100 } };
	c.Add(s, t);
	s.suspended = 100;
	s.blocked = { { "Other (0A001234)", "other", "OnTimer", 60 } };
	c.Add(s, t);

	const auto top = c.TopBusyObjects(5);
	CHECK_EQ(top.size(), 2u);
	CHECK(top[0].object == "ReloadQuest (420E26BF)" && top[0].function == "OnAnimationEvent");
	CHECK_EQ(top[0].waiting, 350u);
	CHECK_EQ(top[0].peak, 350u);  // both functions, same object
	CHECK_EQ(top[1].waiting, 160u);
	CHECK_EQ(top[1].samples, 2u);
	CHECK_EQ(c.Stats().peakSuspended, 500u);

	const auto r = c.Report(10, [](FormID id) { return id == 0x420E26BF ? std::string("Reload.esp") : std::string(); });
	CHECK(r.find(" 58.3%  ReloadQuest (420E26BF) [Reload.esp]  reloadscript.OnAnimationEvent  (at most 350 at once, in 1 look(s))") != std::string::npos);
	CHECK(r.find(" 26.7%  Other (0A001234)  other.OnTimer") != std::string::npos);
	CHECK(r.find("stack memory") == std::string::npos);
	s.suspendedOnMemory = 100;
	c.Add(s, t);
	CHECK(c.Report().find("14% of the suspended stacks waited for stack memory") != std::string::npos);
}

TEST_CASE("Census: runtime samples, reports and writes it")
{
	FakeSink sink;
	FakeScheduler sched;
	FakeForms forms;
	FakeWorld world;
	FakeInspector inspector;
	inspector.next = Sample(1024, 11000, { { "SomeMod:Loop", "OnHit", 12024 } });
	inspector.next.suspended = 20;
	inspector.next.blocked = { { "BusyQuest (0A001234)", "busy", "OnTimer", 20 } };
	Config cfg;
	cfg.rules.autoLoad = false;
	cfg.stabilization.enableMonitor = true;
	CHECK(cfg.stabilization.backlogCensus);
	Runtime rt(cfg);
	PlatformServices svc{ &sink, &sched, &forms, &world };
	svc.vmInspector = &inspector;
	rt.Initialize(svc);
	const auto until = Clock::now() + 5s;
	while (inspector.reads == 0 && Clock::now() < until) {
		rt.OnVMStats(12000, 20, 12024, 0);
		sched.RunFrame();
		std::this_thread::sleep_for(10ms);
	}
	CHECK_EQ(inspector.reads, 1);
	CHECK(rt.StabilizationReport().find("100.0%  SomeMod:Loop.OnHit") != std::string::npos);
	const auto json = rt.AnalysisJson();
	CHECK(json.find("\"backlog\"") != std::string::npos);
	CHECK(json.find("\"busyObjects\"") != std::string::npos);
	CHECK(json.find("\"0x0A001234\"") != std::string::npos);
	CHECK(json.find("\"peakOverflow\": 11000") != std::string::npos);
}

TEST_CASE("Census: off, or not possible on this version")
{
	for (const bool enabled : { false, true }) {
		FakeSink sink;
		FakeScheduler sched;
		FakeForms forms;
		FakeWorld world;
		FakeInspector inspector;
		inspector.result = VMInspectResult::Unavailable;
		Config cfg;
		cfg.rules.autoLoad = false;
		cfg.stabilization.enableMonitor = true;
		cfg.stabilization.backlogCensus = enabled;
		Runtime rt(cfg);
		PlatformServices svc{ &sink, &sched, &forms, &world };
		svc.vmInspector = &inspector;
		rt.Initialize(svc);
		const auto until = Clock::now() + 1500ms;
		while (inspector.reads == 0 && Clock::now() < until) {
			rt.OnVMStats(12000, 20, 12024, 0);
			sched.RunFrame();
			std::this_thread::sleep_for(10ms);
		}
		CHECK_EQ(inspector.reads, enabled ? 1 : 0);
		const bool noted = rt.StabilizationReport().find("Backlog census: not available (wrong version)") != std::string::npos;
		CHECK_EQ(noted, enabled);
		CHECK(!rt.Census().Claim(LoadLevel::Critical, 5000, Clock::now() + 1h) == enabled);
	}
}
