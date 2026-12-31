// Script profile: which scripts use the VM's time, and how long its update takes.

#include "Fakes.h"
#include "Test.h"

#include <cmath>
#include <string_view>
#include <thread>

#include "rff/Runtime.h"
#include "rff/ScriptProfile.h"

using namespace rff;
using namespace rfftest;
using namespace std::chrono_literals;

namespace
{
	ActiveScriptSample Look(std::vector<ActiveScript> scripts, std::uint32_t unnamed = 0)
	{
		ActiveScriptSample s;
		s.scripts = std::move(scripts);
		s.unnamed = unnamed;
		s.total = unnamed;
		for (const auto& a : s.scripts) {
			s.total += a.count;
		}
		return s;
	}

	struct ProfileInspector final : IVMInspector
	{
		VMInspectResult ReadWaitingCalls(WaitingCallSample&, std::string&) override { return VMInspectResult::Busy; }
		VMInspectResult ReadActiveScripts(ActiveScriptSample& out, std::string& error) override
		{
			++reads;
			out = next;
			error = "wrong version";
			return result;
		}
		ActiveScriptSample next;
		VMInspectResult result{ VMInspectResult::Ok };
		int reads{ 0 };
	};

	bool Near(double a, double b) { return std::fabs(a - b) < 0.001; }
	bool Has(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }
}

TEST_CASE("ScriptProfile: shares, peaks and scripts cut off mid-work")
{
	ScriptProfile p;
	CHECK(p.Report().empty());
	const auto t = Clock::now();
	p.Add(Look({ { "Busy", "Loop", 1, 1 }, { "Event", "OnHit", 3, 0 } }), false, t);
	p.Add(Look({ { "Busy", "Loop", 1, 1 } }), false, t);
	p.Add(Look({}), false, t);  // nothing to do that frame: still a look
	p.Add(Look({ { "Busy", "Loop", 2, 1 }, { "Start", "OnInit", 10, 0 } }, 3), true, t);

	const auto s = p.Stats();
	CHECK_EQ(s.looks, 4u);
	CHECK_EQ(s.slices, 20u);
	CHECK_EQ(s.cutOff, 3u);
	CHECK_EQ(s.backedUp, 15u);
	CHECK_EQ(s.unnamed, 3u);
	CHECK_EQ(s.peak, 15u);
	CHECK(Near(s.Average(), 5.0));

	const auto top = p.Top(10);
	CHECK_EQ(top.size(), 3u);
	CHECK(top[0].script == "Start" && top[0].slices == 10u && top[0].looks == 1u);
	CHECK(top[1].script == "Busy" && top[1].slices == 4u && top[1].cutOff == 3u && top[1].peak == 2u && top[1].looks == 3u);
	const auto loaded = p.Top(10, true);
	CHECK_EQ(loaded.size(), 2u);  // Event.OnHit never ran while backed up
	CHECK(loaded[0].script == "Start" && loaded[1].script == "Busy");
	CHECK_EQ(p.Top(1).size(), 1u);

	const auto r = p.Report();
	CHECK(Has(r, "4 looks; 5.0 scripts had work to do per frame on average, most 15"));
	CHECK(Has(r, " 20.0%  Busy.Loop  (busy in 75% of looks, at most 2 at once; 75% cut off mid-work)"));
	CHECK(Has(r, "while the VM was backed up: Start.OnInit 67%, Busy.Loop 13%"));
	CHECK(Has(r, "not named: 15.0%"));
}

TEST_CASE("ScriptProfile: looks ten times a second at most, less if the list was slow to read")
{
	ScriptProfile p;
	const auto t = Clock::now();
	CHECK(p.Claim(t));
	CHECK(!p.Claim(t + 50ms));
	CHECK(p.Claim(t + 100ms));
	auto s = Look({ { "A", "B", 1, 0 } });
	s.lockedMs = 2.0;  // 2 ms held: wait 2 s
	p.Add(s, false, t + 100ms);
	CHECK(!p.Claim(t + 2s));
	CHECK(p.Claim(t + 2200ms));
	p.NoteUnavailable("test");
	CHECK(!p.Claim(t + 1h));
	CHECK(Has(p.Report(), "Script time: not available (test)"));
}

TEST_CASE("ScriptProfile: functions beyond the tracking limit still count")
{
	ScriptProfile p;
	std::vector<ActiveScript> many;
	for (std::size_t i = 0; i < ScriptProfile::kMaxTracked + 5; ++i) {
		many.push_back({ "S" + std::to_string(i), "F", 1, 0 });
	}
	p.Add(Look(std::move(many)), false, Clock::now());
	CHECK_EQ(p.Top(10000).size(), ScriptProfile::kMaxTracked);
	CHECK_EQ(p.Stats().unnamed, 5u);
	CHECK_EQ(p.Stats().slices, ScriptProfile::kMaxTracked + 5);
}

TEST_CASE("VMUpdateTimer: times each kind of frame, and leaves loading screens out")
{
	VMUpdateTimer u;
	CHECK(u.Report().empty());
	const auto t = Clock::now();
	u.End(UpdateKind::Normal, t);  // no Begin: ignored
	CHECK_EQ(u.Stats().Of(UpdateKind::Normal).frames, 0u);

	const auto frame = [&](UpdateKind k, std::chrono::microseconds took, VMRegistrations r = {}) {
		u.Begin(r, t);
		u.End(k, t + took);
		u.End(k, t + 1s);  // a second End doesn't count twice
	};
	for (int i = 0; i < 95; ++i) {
		frame(UpdateKind::Normal, 200us, { 300, 2, 40, 100 * 1024 });
	}
	for (int i = 0; i < 5; ++i) {
		frame(UpdateKind::Normal, 5ms, { 250, 1, 90, 50 * 1024 });
	}
	frame(UpdateKind::BackedUp, 2ms);
	frame(UpdateKind::Raised, 3500us, { 210, 0, 30, 64 * 1024 });
	CHECK(Has(u.Report(), "(most 100 KB)"));  // limit not known
	u.Begin({ 210, 0, 30, 64 * 1024, 512 * 1024 }, t);
	u.End(UpdateKind::Raised, t + 1800ms);  // a loading screen

	const auto s = u.Stats();
	const auto& n = s.Of(UpdateKind::Normal);
	CHECK_EQ(n.frames, 100u);
	CHECK(Near(n.Average(), 0.44));
	CHECK(Near(n.Within(0.95), 0.25));
	CHECK(Near(n.Within(0.99), 5.0));  // never above the longest seen
	CHECK(Near(n.maxMs, 5.0));
	CHECK_EQ(s.Of(UpdateKind::BackedUp).frames, 1u);
	CHECK_EQ(s.Of(UpdateKind::Raised).frames, 1u);
	CHECK_EQ(s.longUpdates, 1u);
	CHECK(Near(s.longestMs, 1800.0));
	CHECK_EQ(s.now.timers, 210u);
	CHECK_EQ(s.peak.timers, 300u);
	CHECK_EQ(s.peak.distance, 90u);

	const auto r = u.Report();
	CHECK(Has(r, "its update takes 0.44 ms per frame on average, 95% within 0.25 ms, longest 5.00 ms (100 frames)"));
	CHECK(Has(r, "while backed up, 2.00 ms"));
	CHECK(Has(r, "with the budget raised, 3.50 ms"));
	CHECK(Has(r, "1 update(s) over 100 ms left out, longest 1800 ms"));
	CHECK(Has(r, "210 script timers (most 300), 30 distance (most 90) and 0 line-of-sight (most 2) registrations; stack memory 64 KB (most 100 KB, limit 512 KB)"));
}

TEST_CASE("VMUpdateTimer: an update longer than every bucket is still counted")
{
	UpdateTimes t;
	CHECK(Near(t.Within(0.95), 0.0));
	t.Add(80.0);
	CHECK(Near(t.Within(0.95), 80.0));
	t.Add(0.05);  // exactly on an edge
	CHECK_EQ(t.buckets.front(), 1u);
	CHECK_EQ(t.buckets.back(), 1u);
}

TEST_CASE("ScriptProfile: runtime samples, reports and writes it")
{
	FakeSink sink;
	FakeScheduler sched;
	FakeForms forms;
	FakeWorld world;
	ProfileInspector inspector;
	inspector.next = Look({ { "SomeMod:Poll", "OnTimer", 2, 1 } });
	Config cfg;
	cfg.rules.autoLoad = false;
	cfg.stabilization.enableMonitor = true;
	CHECK(cfg.stabilization.scriptProfile);
	Runtime rt(cfg);
	PlatformServices svc{ &sink, &sched, &forms, &world };
	svc.vmInspector = &inspector;
	rt.Initialize(svc);
	CHECK(!Has(rt.AnalysisJson(), "\"vmUpdate\""));
	const auto until = Clock::now() + 5s;
	while (inspector.reads < 2 && Clock::now() < until) {
		rt.OnVMUpdateStart({ 12, 3, 4, 2048, 4096 });
		rt.OnVMStats(5, 2, 0, 0);
		std::this_thread::sleep_for(5ms);
	}
	CHECK(inspector.reads >= 2);
	const auto report = rt.StabilizationReport();
	CHECK(Has(report, "100.0%  SomeMod:Poll.OnTimer"));
	CHECK(Has(report, "12 script timers"));
	const auto json = rt.AnalysisJson();
	CHECK(Has(json, "\"scriptTime\""));
	CHECK(Has(json, "\"SomeMod:Poll\""));
	CHECK(Has(json, "\"vmUpdate\""));
	CHECK(Has(json, "\"timers\": 12"));
	CHECK(Has(json, "\"stackMemoryLimitBytes\": 4096"));
}

TEST_CASE("ScriptProfile: off, or not possible on this version")
{
	for (const bool enabled : { false, true }) {
		FakeSink sink;
		FakeScheduler sched;
		FakeForms forms;
		FakeWorld world;
		ProfileInspector inspector;
		inspector.result = VMInspectResult::Unavailable;
		auto cfg = Config::FromIni(IniDocument::Parse(std::string("[Stabilization]\nbEnablePapyrusMonitor = true\nbScriptProfile = ") + (enabled ? "true" : "false") + "\n"));
		cfg.rules.autoLoad = false;
		CHECK_EQ(cfg.stabilization.scriptProfile, enabled);
		Runtime rt(cfg);
		PlatformServices svc{ &sink, &sched, &forms, &world };
		svc.vmInspector = &inspector;
		rt.Initialize(svc);
		for (int i = 0; i < 3; ++i) {
			rt.OnVMUpdateStart({ 1, 1, 1, 1 });
			rt.OnVMStats(5, 2, 0, 0);
		}
		CHECK_EQ(inspector.reads, enabled ? 1 : 0);
		const auto report = rt.StabilizationReport();
		CHECK_EQ(Has(report, "Script time: not available (wrong version)"), enabled);
		CHECK_EQ(Has(report, "its update takes"), enabled);
	}
}
