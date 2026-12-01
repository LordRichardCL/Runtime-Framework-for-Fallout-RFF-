#include "Fakes.h"
#include "Test.h"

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
