#include "Fakes.h"
#include "Test.h"

#include <format>

#include <thread>

#include "rff/PapyrusMonitor.h"
#include "rff/Runtime.h"
#include "rff/Status.h"

using namespace rff;
using namespace rfftest;
using namespace std::chrono_literals;

namespace
{
	// Shapes taken from real Fallout 4 Papyrus logs.
	constexpr std::string_view kNoneError =
		"Cannot call GetActorBase() on a None object, aborting function call\n"
		"stack:\n"
		"\t[Alias Companion on quest MyModQuest (0F001234)].MyMod:CompanionAliasScript.OnHit() - \"MyMod\\CompanionAliasScript.psc\" Line 88\n"
		"\t[MyModQuest (0F001234)].MyMod:QuestScript.Tick() - \"MyMod\\QuestScript.psc\" Line 12";
	constexpr std::string_view kDumpHeader = "Suspended stack count is over our warning threshold, dumping stacks:";
	constexpr std::string_view kDumpedStack =
		"\t[ (FF00A1B2)].CloakSpamScript.OnEffectStart() - \"CloakSpamScript.psc\" Line 20\n"
		"\t[ (FF00A1B2)].CloakSpamScript.ScanArea() - \"CloakSpamScript.psc\" Line 31";
}

TEST_CASE("Monitor: stack frame parsing")
{
	auto frames = PapyrusMonitor::ParseStackFrames(kNoneError);
	CHECK_EQ(frames.size(), 2u);
	CHECK(frames[0].first == "MyMod:CompanionAliasScript" && frames[0].second == "OnHit");
	CHECK(frames[1].first == "MyMod:QuestScript" && frames[1].second == "Tick");
	frames = PapyrusMonitor::ParseStackFrames("\t[None].Utility.Wait() - \"<native>\" Line ?");
	CHECK(frames.size() == 1 && frames[0].first == "Utility" && frames[0].second == "Wait");
	frames = PapyrusMonitor::ParseStackFrames("[Ref (00012345)].MyScript.Busy.OnUpdate() - \"x.psc\" Line 1");  // state
	CHECK(frames.size() == 1 && frames[0].first == "MyScript" && frames[0].second == "OnUpdate");
	CHECK(PapyrusMonitor::ParseStackFrames("no frames here [ but brackets ].").empty());
	CHECK(PapyrusMonitor::IsStackDumpMessage(kDumpHeader));
	CHECK(!PapyrusMonitor::IsStackDumpMessage(kNoneError));
}

TEST_CASE("Monitor: errors attributed to the innermost script, dumps to every dumped stack")
{
	PapyrusMonitor m;
	const auto t = Clock::now();
	for (int i = 0; i < 5; ++i) {
		m.OnLog(LogSeverity::Error, kNoneError, t);
	}
	m.OnLog(LogSeverity::Warning, "Property X not found\nstack:\n\t[Q (01000001)].OtherScript.OnInit() - \"o.psc\" Line 1", t);
	m.OnLog(LogSeverity::Info, "plain info line", t);
	m.OnLog(LogSeverity::Warning, kDumpHeader, t + 1s);
	m.OnLog(LogSeverity::Info, kDumpedStack, t + 1s);
	m.OnLog(LogSeverity::Info, kDumpedStack, t + 1500ms);
	m.OnLog(LogSeverity::Info, kDumpedStack, t + 10s);  // outside the dump window: not attributed

	const auto s = m.Stats();
	CHECK_EQ(s.errors, 5u);
	CHECK_EQ(s.warnings, 2u);
	CHECK_EQ(s.stackDumps, 1u);
	const auto top = m.TopScripts(10);
	CHECK(top.at(0).script == "MyMod:CompanionAliasScript");
	CHECK_EQ(top.at(0).errors, 5u);
	CHECK(top.at(0).function == "OnHit");
	CHECK(top.at(0).lastMessage == "Cannot call GetActorBase() on a None object, aborting function call");
	const auto cloak = std::find_if(top.begin(), top.end(), [](const ScriptIssue& i) { return i.script == "CloakSpamScript"; });
	CHECK(cloak != top.end());
	CHECK_EQ(cloak->inStackDumps, 4u);  // 2 frames x 2 messages inside the window
	CHECK(m.Report().find("stack dumps 1") != std::string::npos);
	CHECK(m.ConsumeActivity());
	CHECK(!m.ConsumeActivity());
}

TEST_CASE("Monitor: VM load levels from suspended stacks with hysteresis")
{
	PapyrusMonitor m({ 100, 400 });
	const auto t = Clock::now();
	for (int i = 0; i < 50; ++i) {
		m.OnStats(10, 5, 0, 0, t);
	}
	CHECK(m.Level() == LoadLevel::Normal);
	for (int i = 0; i < 50; ++i) {
		m.OnStats(40, 200, 3, 1, t);
	}
	CHECK(m.Level() == LoadLevel::Elevated);
	for (int i = 0; i < 80; ++i) {
		m.OnStats(40, 900, 3, 1, t);
	}
	CHECK(m.Level() == LoadLevel::Critical);
	CHECK_EQ(m.Stats().peakSuspended, 900u);
	for (int i = 0; i < 200; ++i) {
		m.OnStats(5, 0, 0, 0, t);
	}
	CHECK(m.Level() == LoadLevel::Normal);
}

TEST_CASE("Monitor: over the game's own limit counts as load, with debounce")
{
	const auto run = [](PapyrusMonitor& m, TimePoint& t, std::uint32_t running, std::uint32_t suspended, Duration d) {
		for (const auto end = t + d; t < end;) {
			t += 50ms;
			m.OnStats(running, suspended, 0, 0, t);
		}
	};
	PapyrusMonitor m({ 250, 700 });
	auto t = Clock::now();
	run(m, t, 200, 100, 3s);  // exactly at both limits: not over
	CHECK(!m.Stats().overGameLimit);
	run(m, t, 13318, 14, 900ms);  // a short spike is not load yet
	CHECK(m.Level() == LoadLevel::Normal);
	run(m, t, 13318, 14, 300ms);
	CHECK(m.Stats().overGameLimit);
	CHECK(m.Level() == LoadLevel::Elevated);
	run(m, t, 50, 14, 1s);  // brief dip: still loaded
	CHECK(m.Level() == LoadLevel::Elevated);
	run(m, t, 50, 14, 1200ms);
	CHECK(m.Level() == LoadLevel::Normal);
	run(m, t, 150, 120, 1200ms);  // the suspended limit works too
	CHECK(m.Level() == LoadLevel::Elevated);
	run(m, t, 10, 5, 3s);
	const auto s = m.Stats();
	CHECK_EQ(s.gameLimitEpisodes, 2u);
	CHECK_EQ(s.peakRunning, 13318u);
	CHECK(s.longestOverGameLimitSeconds > 1.1 && s.longestOverGameLimitSeconds < 1.3);
	CHECK(s.overGameLimitSeconds > 2.3 && s.overGameLimitSeconds < 2.5);

	// A gap without samples (a loading screen) is not time over the limit.
	PapyrusMonitor gap({ 250, 700 });
	gap.OnStats(500, 5, 0, 0, t);
	gap.OnStats(500, 5, 0, 0, t + 30s);
	CHECK(gap.Level() == LoadLevel::Normal);

	// Switched off: still measured, but the level only follows the suspended count.
	const auto c = Config::FromIni(IniDocument::Parse("[Stabilization]\nbVMUseGameLimits = false\n"));
	CHECK(Config{}.stabilization.useGameLimits);
	PapyrusMonitor off(MonitorConfigFrom(c.stabilization));
	auto t2 = t;
	run(off, t2, 500, 5, 2s);
	CHECK(off.Stats().overGameLimit);
	CHECK(off.Level() == LoadLevel::Normal);
}

TEST_CASE("Monitor: tracked scripts are bounded")
{
	PapyrusMonitorConfig cfg;
	cfg.maxTrackedScripts = 16;
	PapyrusMonitor m(cfg);
	auto t = Clock::now();
	for (int i = 0; i < 100; ++i) {
		m.OnLog(LogSeverity::Error, std::format("err\n\t[x].Script{}.F() - ", i), t + std::chrono::milliseconds(i));
	}
	CHECK(m.TopScripts(1000).size() <= 16u);
}

TEST_CASE("Monitor: concurrent feeding from several VM threads")
{
	PapyrusMonitor m;
	std::vector<std::thread> ts;
	for (int t = 0; t < 4; ++t) {
		ts.emplace_back([&, t] {
			for (int i = 0; i < 2000; ++i) {
				if (i % 2) {
					m.OnStats(10, static_cast<std::uint32_t>(i % 300), 0, 0, Clock::now());
				} else {
					m.OnLog(LogSeverity::Error, kNoneError, Clock::now());
				}
				if (t == 0 && i % 100 == 0) {
					(void)m.Report();
				}
			}
		});
	}
	for (auto& t : ts) {
		t.join();
	}
	CHECK_EQ(m.Stats().errors, 4000u);
}

TEST_CASE("Monitor: runtime integration - backpressure, stack dump log, indicator")
{
	Config c;
	c.eventBus.dispatchIntervalMs = 1;
	c.tasks.workerThreads = 1;
	c.rules.autoLoad = false;
	c.stabilization.enableMonitor = true;
	FakeSink sink;
	FakeScheduler sched;
	FakeForms forms;
	FakeWorld world;
	Runtime rt(c);
	PlatformServices svc{ &sink, &sched, &forms, &world };
	rt.Initialize(svc);
	rt.OnDataLoaded();

	for (int i = 0; i < 100; ++i) {
		rt.OnVMStats(30, 800, 2, 0);
	}
	CHECK(rt.Monitor().Level() == LoadLevel::Critical);
	CHECK(rt.Backpressure().Level() == LoadLevel::Critical);       // VM load reaches RFF's own throttling
	CHECK(rt.Backpressure().LatencyLevel() == LoadLevel::Normal);  // the frame-latency signal alone is calm
	CHECK_NEAR(rt.Backpressure().BudgetScale(), 0.1, 1e-6);

	for (int i = 0; i < 300; ++i) {
		rt.OnVMStats(5, 0, 0, 0);
	}
	CHECK(rt.Backpressure().Level() == LoadLevel::Normal);

	rt.OnVMLog(LogSeverity::Warning, kDumpHeader);
	rt.OnVMLog(LogSeverity::Info, kDumpedStack);
	StatusTracker tracker(c.indicator);
	const auto st = tracker.Update(rt, Clock::now());
	CHECK(st.text.find("STACK DUMP") != std::string::npos);
	CHECK(st.text.find("| VM 5/0 dumps 1") != std::string::npos);
	CHECK(st.level == HealthLevel::Warn);
	CHECK(rt.DiagnosticsReport().find("CloakSpamScript") != std::string::npos);
}

TEST_CASE("Monitor: disabled by default; config parsing")
{
	CHECK(!Config{}.stabilization.enableMonitor);
	const auto c = Config::FromIni(IniDocument::Parse(R"(
[Stabilization]
bEnablePapyrusMonitor = true
iVMElevatedSuspended = 50
iVMCriticalSuspended = 10
bFeedBackpressure = false
iReportIntervalSeconds = 0
)"));
	CHECK(c.stabilization.enableMonitor && !c.stabilization.feedBackpressure);
	CHECK_EQ(c.stabilization.elevatedSuspended, 50u);
	CHECK_EQ(c.stabilization.criticalSuspended, 51u);  // must exceed elevated
	CHECK_EQ(c.stabilization.reportIntervalSeconds, 0u);

	// feedBackpressure = false: monitor sees load, RFF's throttling ignores it.
	Config off;
	off.stabilization.enableMonitor = true;
	off.stabilization.feedBackpressure = false;
	Runtime rt(off);
	for (int i = 0; i < 100; ++i) {
		rt.OnVMStats(30, 5000, 0, 0);
	}
	CHECK(rt.Monitor().Level() == LoadLevel::Critical);
	CHECK(rt.Backpressure().Level() == LoadLevel::Normal);
}

#include "rff/CApi.h"
#include "rff/StormDetector.h"

namespace
{
	Event Ev(EventType t, FormID src, FormID tgt, FormID obj = 0, TimePoint ts = {})
	{
		Event e;
		e.type = t;
		e.source = src;
		e.target = tgt;
		e.object = obj;
		e.timestamp = ts;
		return e;
	}
}

TEST_CASE("Storms: a hit burst on one target is a storm; coalescing estimate per 100 ms window")
{
	StormDetector d({ 30 });
	const auto t0 = Clock::now();
	// 300 hits in one second from the same attacker + weapon on actor 0xA1.
	for (int i = 0; i < 300; ++i) {
		d.Observe(Ev(EventType::Hit, 0x14, 0xA1, 0xBEEF), t0 + std::chrono::microseconds(i * 3300));
	}
	// 10 hits on another actor: below threshold, not a storm.
	for (int i = 0; i < 10; ++i) {
		d.Observe(Ev(EventType::Hit, 0x14, 0xB2, 0xBEEF), t0 + std::chrono::milliseconds(i * 50));
	}
	// Non-candidate events are ignored entirely.
	d.Observe(Ev(EventType::Death, 0x14, 0xA1), t0);
	d.Flush(t0 + 1s);
	const auto top = d.Top(10);
	CHECK_EQ(top.size(), 1u);
	CHECK(top[0].type == EventType::Hit && top[0].target == 0xA1u);
	CHECK_EQ(top[0].events, 300u);
	CHECK_EQ(top[0].peakPerSecond, 300u);
	CHECK_EQ(top[0].wouldDeliver, 10u);  // one merged delivery per 100 ms window
	CHECK(top[0].Reduction() > 0.95);
	CHECK(d.Report().find("phase 2 dry run, nothing changed") != std::string::npos);
	CHECK(d.ConsumeActivity());
}

TEST_CASE("Storms: distinct attackers are not merged; inventory and equips key on the right ref")
{
	StormDetector d({ 30 });
	const auto t0 = Clock::now();
	for (int i = 0; i < 60; ++i) {  // 60 different attackers, same moment
		d.Observe(Ev(EventType::Hit, 0x1000 + i, 0xA1, 0xBEEF), t0);
	}
	for (int i = 0; i < 50; ++i) {  // container 0xC0 loses junk to the player
		d.Observe(Ev(EventType::ItemRemoved, 0xC0, 0x14, 0xF00D), t0);
	}
	d.Flush(t0 + 1s);
	const auto top = d.Top(10);
	CHECK_EQ(top.size(), 2u);
	const auto hit = std::find_if(top.begin(), top.end(), [](const StormRecord& r) { return r.type == EventType::Hit; });
	CHECK_EQ(hit->wouldDeliver, 60u);  // nothing to merge: every attacker matters
	const auto inv = std::find_if(top.begin(), top.end(), [](const StormRecord& r) { return r.type == EventType::ItemRemoved; });
	CHECK(inv->target == 0xC0u);       // the container the script is attached to
	CHECK_EQ(inv->wouldDeliver, 1u);
}

TEST_CASE("Storms: Tick closes a stale window")
{
	StormDetector d({ 5 });
	const auto t0 = Clock::now();
	for (int i = 0; i < 20; ++i) {
		d.Observe(Ev(EventType::MagicEffectApply, 0x14, 0xA1, 0xE1), t0);
	}
	d.Tick(t0 + 500ms);
	CHECK_EQ(d.StormWindows(), 0u);
	d.Tick(t0 + 2s);
	CHECK_EQ(d.StormWindows(), 1u);
}

TEST_CASE("Storms: runtime integration via the bus, report section")
{
	Config c;
	c.eventBus.dispatchIntervalMs = 1;
	c.tasks.workerThreads = 1;
	c.rules.autoLoad = false;
	c.stabilization.enableMonitor = true;
	FakeSink sink;
	FakeScheduler sched;
	FakeForms forms;
	FakeWorld world;
	Runtime rt(c);
	rt.Initialize({ &sink, &sched, &forms, &world });
	rt.Start();
	const auto t0 = Clock::now();
	for (int i = 0; i < 100; ++i) {
		rt.Events().Publish(Ev(EventType::Hit, 0x14, 0xA1, 0xBEEF, t0));
	}
	CHECK(sched.RunUntil([&] { return rt.LastEvent().name == "Hit"; }));
	std::this_thread::sleep_for(20ms);
	rt.Storms().Flush(t0 + 1s);
	const auto report = rt.StabilizationReport();
	CHECK(report.find("Papyrus VM:") != std::string::npos);
	CHECK(report.find("Event storms") != std::string::npos);
	CHECK(report.find("Hit") != std::string::npos);
	rt.Shutdown();

	Config off;
	Runtime quiet(off);
	CHECK(quiet.StabilizationReport().empty());
}

TEST_CASE("Events 0.6: names, C API values are stable, FormDeleted purges caches")
{
	CHECK(ParseEventType("OnActivate") == EventType::Activate);
	CHECK(ParseEventType("EnterSneaking") == EventType::SneakStart);
	CHECK(ParseEventType("OnMagicEffectApply") == EventType::MagicEffectApply);
	CHECK(GetEventTypeInfo(EventType::MagicEffectApply).coalescable);
	// Existing values must never move (other plugins compile against them).
	CHECK_EQ(static_cast<int>(RFF_EVENT_HIT), 0);
	CHECK_EQ(static_cast<int>(RFF_EVENT_CUSTOM), 18);
	CHECK_EQ(static_cast<int>(EventType::Custom), 18);
	CHECK_EQ(static_cast<int>(RFF_EVENT_ACTIVATE), static_cast<int>(EventType::Activate));
	CHECK_EQ(static_cast<int>(RFF_EVENT_FORM_DELETED), static_cast<int>(EventType::FormDeleted));

	Config c;
	c.eventBus.dispatchIntervalMs = 1;
	c.tasks.workerThreads = 1;
	FakeSink sink;
	FakeScheduler sched;
	FakeForms forms;
	FakeWorld world;
	Runtime rt(c);
	rt.Initialize({ &sink, &sched, &forms, &world });
	rt.Start();
	rt.Inventory().Seed(0xC0, { { 0xF, 3 } });
	rt.Events().Publish(Ev(EventType::Hit, 0x14, 0xA1));
	CHECK(sched.RunUntil([&] { return rt.ActorCache().Get(0xA1).has_value(); }));
	rt.Events().Publish(Ev(EventType::FormDeleted, 0, 0, 0xA1));
	rt.Events().Publish(Ev(EventType::FormDeleted, 0, 0, 0xC0));
	CHECK(sched.RunUntil([&] { return !rt.ActorCache().Get(0xA1).has_value() && !rt.Inventory().IsTracked(0xC0); }));
	rt.Shutdown();
}

TEST_CASE("Monitor (from first in-game session): dump detection needs the dump phrase")
{
	PapyrusMonitor m;
	const auto t = Clock::now();
	m.OnLog(LogSeverity::Warning, "Some script value is over our warning threshold", t);  // no longer a dump
	CHECK_EQ(m.Stats().stackDumps, 0u);
	m.OnLog(LogSeverity::Warning, kDumpHeader, t);
	CHECK_EQ(m.Stats().stackDumps, 1u);
	CHECK(m.Stats().lastDumpMessage == "Suspended stack count is over our warning threshold, dumping stacks:");
	CHECK(m.Report().find("last stack dump message") != std::string::npos);
}

TEST_CASE("Monitor (from first in-game session): error flood detected, attributed with share, cleared when quiet")
{
	PapyrusMonitorConfig cfg;
	cfg.errorFloodPerSecond = 100;
	PapyrusMonitor m(cfg);
	const auto t0 = Clock::now();
	constexpr std::string_view ss2 =
		"Cannot access an element of a None array\nstack:\n\t[SS2_Quest (17001234)].simsettlementsv2:quests:settlementmanager.ConfigureSettlementDataStore() - \"x.psc\" Line 1";
	// 3 seconds at ~6,000 errors/s, like the recorded session; most only counted (parse cap).
	for (int sec = 0; sec < 3; ++sec) {
		for (int i = 0; i < 6000; ++i) {
			const auto when = t0 + std::chrono::seconds(sec) + std::chrono::microseconds(i * 100);
			m.OnLog(LogSeverity::Error, i < 190 ? ss2 : std::string_view{}, when);
		}
		for (int i = 0; i < 10; ++i) {
			m.OnLog(LogSeverity::Error, kNoneError, t0 + std::chrono::seconds(sec) + std::chrono::milliseconds(700 + i));
		}
	}
	m.OnLog(LogSeverity::Info, "tick", t0 + std::chrono::seconds(3));  // closes the last window
	auto s = m.Stats();
	CHECK(s.errorFlood);
	CHECK(s.errorsPerSecond >= 6000u);
	CHECK(s.peakErrorsPerSecond >= 6000u);
	CHECK(s.parsed < s.errors);  // the cap is visible in the numbers
	CHECK_EQ(s.messages, 3u * 6010u + 1u);  // every message, info included
	CHECK(s.parsed <= s.messages);
	const auto report = m.Report();
	CHECK(report.find("ERROR FLOOD") != std::string::npos);
	CHECK(report.find("simsettlementsv2:quests:settlementmanager") != std::string::npos);
	CHECK(report.find("(95.0%)") != std::string::npos);  // 570 of 600 parsed errors
	CHECK(m.TopScripts(1).at(0).function == "ConfigureSettlementDataStore");
	m.Tick(t0 + std::chrono::seconds(10));
	s = m.Stats();
	CHECK(!s.errorFlood && s.errorsPerSecond == 0u);
}

TEST_CASE("Storms (from first in-game session): report names the effect, source and plugins")
{
	StormDetector d({ 30 });
	const auto t0 = Clock::now();
	// A cloak-style effect re-applied on refs from plugin index 0x03 (ModB.esp in FakeForms).
	for (int i = 0; i < 64; ++i) {
		d.Observe(Ev(EventType::MagicEffectApply, 0x02000AAA, 0x030B9FD0, 0x02000E1F), t0 + std::chrono::milliseconds(i * 15));
	}
	d.Observe(Ev(EventType::MagicEffectApply, 0x14, 0x030B9FD0, 0x00000123), t0 + std::chrono::milliseconds(990));
	d.Flush(t0 + 1s);
	const auto r = d.Top(1).at(0);
	CHECK(r.topObject == 0x02000E1Fu);
	CHECK(r.topSource == 0x02000AAAu);
	FakeForms forms;
	const auto report = d.Report(5, [&](FormID id) { return forms.PluginNameOf(id).value_or(std::string()); });
	CHECK(report.find("0x030b9fd0 [ModB.esp]") != std::string::npos);
	CHECK(report.find("mostly 0x02000e1f [ModA.esp] from 0x02000aaa [ModA.esp]") != std::string::npos);
}

TEST_CASE("Status (from first in-game session): ERROR FLOOD state and error rate on the indicator")
{
	Config c;
	c.rules.autoLoad = false;
	c.stabilization.enableMonitor = true;
	Runtime rt(c);
	rt.OnDataLoaded();
	const auto t0 = Clock::now();
	rt.OnVMStats(12, 3, 0, 0);
	for (int sec = 0; sec < 2; ++sec) {
		for (int i = 0; i < 6300; ++i) {
			rt.Monitor().OnLog(LogSeverity::Error, {}, t0 + std::chrono::seconds(sec) + std::chrono::microseconds(i * 150));
		}
	}
	rt.Monitor().OnLog(LogSeverity::Info, {}, t0 + std::chrono::seconds(2));
	StatusTracker tracker(c.indicator);
	const auto st = tracker.Update(rt, Clock::now());
	CHECK(st.text.find("ERROR FLOOD") != std::string::npos);
	CHECK(st.text.find("err 6.3k/s") != std::string::npos);
	CHECK(st.level == HealthLevel::Warn);
	// New defaults derived from the session (baseline ~70 suspended was normal there).
	CHECK_EQ(Config{}.stabilization.elevatedSuspended, 250u);
	CHECK_EQ(Config{}.stabilization.criticalSuspended, 700u);
}

TEST_CASE("Monitor: ignored scripts don't count toward an error flood but are still reported")
{
	PapyrusMonitorConfig cfg;
	cfg.errorFloodPerSecond = 100;
	cfg.ignoredScripts = { "SimSettlementsV2:Quests:*" };
	PapyrusMonitor m(cfg);
	CHECK(m.IsIgnored("simsettlementsv2:quests:settlementmanager"));
	CHECK(!m.IsIgnored("simsettlementsv2:miscobjects:stageitem"));
	const auto t0 = Clock::now();
	constexpr std::string_view ss2 =
		"Cannot access an element of a None array\nstack:\n\t[SS2_Quest (17001234)].simsettlementsv2:quests:settlementmanager.ConfigureSettlementDataStore() - \"x.psc\" Line 1";
	constexpr std::string_view other =
		"Cannot call X() on a None object\nstack:\n\t[Alias (0F001234)].OtherMod:Script.OnHit() - \"y.psc\" Line 2";
	// 5,000 errors/s: the ignored loop plus 1 in 500 from another mod, interleaved.
	// Only the first 200 each second carry text (the parse cap), as in game.
	for (int sec = 0; sec < 3; ++sec) {
		for (int i = 0; i < 5000; ++i) {
			const auto text = i >= 200 ? std::string_view{} : (i % 500 == 0 ? other : ss2);
			m.OnLog(LogSeverity::Error, text, t0 + std::chrono::seconds(sec) + std::chrono::microseconds(i * 100));
		}
	}
	m.OnLog(LogSeverity::Info, "tick", t0 + std::chrono::seconds(3));
	const auto s = m.Stats();
	CHECK(!s.errorFlood);
	CHECK(s.ignoredErrorsPerSecond > 4900u);
	CHECK(s.errorsPerSecond > 0u);   // the other mod's share is still counted
	CHECK(s.errorsPerSecond < 100u);
	const auto r = m.Report();
	CHECK(r.find("from ignored scripts") != std::string::npos);
	CHECK(r.find("[ignored]") != std::string::npos);
	CHECK(r.find("ERROR FLOOD") == std::string::npos);
}

TEST_CASE("Monitor (from third in-game session): one dump with many 'Dumping stack N:' lines counts once")
{
	PapyrusMonitor m;
	const auto t = Clock::now();
	m.OnLog(LogSeverity::Warning, kDumpHeader, t);
	for (int i = 0; i < 37; ++i) {  // as logged in game: 37 messages within 2 ms
		const auto line = std::format("Dumping stack {}:\n\t[Ref (D2037783)].workshopnpcscript.OnInit() - \"x.psc\" Line 1", 5000 + i);
		m.OnLog(LogSeverity::Warning, line, t + std::chrono::microseconds(50 * i));
	}
	CHECK_EQ(m.Stats().stackDumps, 1u);
	CHECK(m.TopScripts(1).at(0).inStackDumps == 37u);
	// Without a header (only "Dumping stack N:" lines), still one dump.
	PapyrusMonitor m2;
	for (int i = 0; i < 10; ++i) {
		m2.OnLog(LogSeverity::Warning, std::format("Dumping stack {}:", i), t + std::chrono::microseconds(100 * i));
	}
	CHECK_EQ(m2.Stats().stackDumps, 1u);
	// A later, separate dump counts again.
	m2.OnLog(LogSeverity::Warning, "Dumping stack 99:", t + std::chrono::seconds(60));
	CHECK_EQ(m2.Stats().stackDumps, 2u);
}
