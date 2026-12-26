#include "Fakes.h"
#include "Test.h"

#include <thread>

#include "rff/CoalescingGate.h"
#include "rff/Runtime.h"

using namespace rff;
using namespace rfftest;
using namespace std::chrono_literals;

namespace
{
	CoalescingGate Gate(CoalesceMode m, std::vector<FormID> excluded = {})
	{
		CoalescingGateConfig c;
		c.mode = m;
		c.window = 100ms;
		c.excludedEffects = std::move(excluded);
		return CoalescingGate(c);
	}
}

TEST_CASE("Gate: Off admits everything and records nothing")
{
	auto g = Gate(CoalesceMode::Off);
	const auto t = Clock::now();
	for (int i = 0; i < 10; ++i) {
		CHECK(g.Admit(1, 2, 3, true, t));
	}
	CHECK_EQ(g.Stats().seen, 0u);
}

TEST_CASE("Gate: Enforce passes the first per window, suppresses repeats, passes again next window")
{
	auto g = Gate(CoalesceMode::Enforce);
	const auto t = Clock::now();
	CHECK(g.Admit(0xA1, 0xE1, 0x14, true, t));          // first: always delivered
	CHECK(!g.Admit(0xA1, 0xE1, 0x14, true, t + 10ms));  // repeat inside the window
	CHECK(!g.Admit(0xA1, 0xE1, 0x14, true, t + 90ms));
	CHECK(g.Admit(0xA1, 0xE1, 0x14, true, t + 100ms));  // new window
	CHECK(!g.Admit(0xA1, 0xE1, 0x14, true, t + 150ms));
	const auto s = g.Stats();
	CHECK_EQ(s.deliverable, 5u);
	CHECK_EQ(s.passed, 2u);
	CHECK_EQ(s.repeats, 3u);
	CHECK_EQ(s.suppressed, 3u);
	CHECK(g.Report().find("3 suppressed") != std::string::npos);
}

TEST_CASE("Gate: distinct target, effect or caster are never merged")
{
	auto g = Gate(CoalesceMode::Enforce);
	const auto t = Clock::now();
	CHECK(g.Admit(0xA1, 0xE1, 0x14, true, t));
	CHECK(g.Admit(0xA2, 0xE1, 0x14, true, t));  // other target
	CHECK(g.Admit(0xA1, 0xE2, 0x14, true, t));  // other effect
	CHECK(g.Admit(0xA1, 0xE1, 0x15, true, t));  // other caster
	CHECK_EQ(g.Stats().suppressed, 0u);
}

TEST_CASE("Gate: DryRun never suppresses but counts what Enforce would")
{
	auto g = Gate(CoalesceMode::DryRun);
	const auto t = Clock::now();
	for (int i = 0; i < 64; ++i) {  // the session's ~64/s cloak pattern, compressed into one window
		CHECK(g.Admit(0xA1, 0xE1, 0x14, true, t + std::chrono::milliseconds(i)));
	}
	const auto s = g.Stats();
	CHECK_EQ(s.passed, 64u);
	CHECK_EQ(s.repeats, 63u);
	CHECK_EQ(s.suppressed, 0u);
	CHECK(g.Report().find("63 would be suppressed") != std::string::npos);
	CHECK(g.TopEffects(1).at(0) == std::make_pair(FormID{ 0xE1 }, std::uint64_t{ 63 }));
}

TEST_CASE("Gate: events that would not reach Papyrus are only counted")
{
	auto g = Gate(CoalesceMode::Enforce);
	const auto t = Clock::now();
	for (int i = 0; i < 100; ++i) {
		CHECK(g.Admit(0xA1, 0xE1, 0x14, false, t));
	}
	const auto s = g.Stats();
	CHECK_EQ(s.seen, 100u);
	CHECK_EQ(s.deliverable, 0u);
	CHECK_EQ(s.suppressed, 0u);
	CHECK(g.Report().find("0 reached Papyrus") != std::string::npos);
}

TEST_CASE("Gate: excluded effects always pass")
{
	auto g = Gate(CoalesceMode::Enforce, { 0xE1 });
	const auto t = Clock::now();
	CHECK(g.Admit(0xA1, 0xE1, 0x14, true, t));
	CHECK(g.Admit(0xA1, 0xE1, 0x14, true, t + 1ms));
	CHECK(!g.Admit(0xA1, 0xE2, 0x14, true, t + 1ms) == false);  // first for E2 passes
	CHECK(!g.Admit(0xA1, 0xE2, 0x14, true, t + 2ms));           // repeat of a non-excluded effect
	const auto s = g.Stats();
	CHECK_EQ(s.excluded, 1u);
	CHECK_EQ(s.suppressed, 1u);
}

TEST_CASE("Gate: memory bounded under key churn, still correct")
{
	CoalescingGateConfig c;
	c.mode = CoalesceMode::Enforce;
	c.maxKeys = 1000;
	CoalescingGate g(c);
	const auto t = Clock::now();
	for (FormID i = 1; i <= 5000; ++i) {
		CHECK(g.Admit(i, 0xE1, 0x14, true, t));  // all distinct: all first-in-window
	}
	CHECK_EQ(g.Stats().suppressed, 0u);  // churn never suppresses a first-in-window event
	// Overflow makes the gate forget (more permissive, never stricter); afterwards it
	// coalesces normally again.
	CHECK(g.Admit(0xFFFF, 0xE1, 0x14, true, t + 1ms));
	CHECK(!g.Admit(0xFFFF, 0xE1, 0x14, true, t + 2ms));
}

TEST_CASE("Gate: concurrent admits from several threads")
{
	auto g = Gate(CoalesceMode::Enforce);
	std::vector<std::thread> ts;
	for (int k = 0; k < 4; ++k) {
		ts.emplace_back([&, k] {
			for (int i = 0; i < 5000; ++i) {
				(void)g.Admit(static_cast<FormID>(i % 50), static_cast<FormID>(k), 0x14, i % 3 != 0, Clock::now());
			}
		});
	}
	for (auto& t : ts) {
		t.join();
	}
	const auto s = g.Stats();
	CHECK_EQ(s.seen, 20000u);
	CHECK_EQ(s.passed + s.suppressed, s.deliverable);
}

TEST_CASE("Gate: runtime config, modes, exclusions resolved from Plugin|0xID")
{
	CHECK(ParseCoalesceMode("dryrun") == CoalesceMode::DryRun);
	CHECK(ParseCoalesceMode("ENFORCE") == CoalesceMode::Enforce);
	CHECK(ParseCoalesceMode("bogus", CoalesceMode::Off) == CoalesceMode::Off);
	const auto c = Config::FromIni(IniDocument::Parse(R"(
[Stabilization]
sMagicEffectCoalescing = Enforce
iCoalesceWindowMs = 5000
sCoalesceExcludeEffects = Fallout4.esm|0x0000E1, NotLoaded.esp|0x123
)"));
	CHECK(c.stabilization.magicEffectCoalescing == "Enforce");
	CHECK_EQ(c.stabilization.coalesceWindowMs, 2000u);
	CHECK(Config{}.stabilization.magicEffectCoalescing == "Off");  // off unless chosen

	FakeSink sink;
	FakeScheduler sched;
	FakeForms forms;
	FakeWorld world;
	auto cfg = c;
	cfg.rules.autoLoad = false;
	Runtime rt(cfg);
	rt.Initialize({ &sink, &sched, &forms, &world });
	rt.OnDataLoaded();
	auto& gate = rt.MagicEffectGate();
	CHECK(gate.Mode() == CoalesceMode::Enforce);
	const auto t = Clock::now();
	CHECK(gate.Admit(0xA1, 0x0000E1, 0x14, true, t));
	CHECK(gate.Admit(0xA1, 0x0000E1, 0x14, true, t + 1ms));  // excluded via Fallout4.esm|0x0000E1
	CHECK(gate.Admit(0xA1, 0x0000E2, 0x14, true, t));
	CHECK(!gate.Admit(0xA1, 0x0000E2, 0x14, true, t + 1ms));
	CHECK(rt.StabilizationReport().find("OnMagicEffectApply coalescing (Enforce") != std::string::npos);
}

#include <filesystem>
#include <fstream>
#include <regex>

#include "rff/Log.h"
#include "rff/PapyrusMonitor.h"

TEST_CASE("Gate (from second in-game session): verdict for the recorded numbers is 'little to gain'")
{
	auto g = Gate(CoalesceMode::DryRun);
	const auto t0 = Clock::now();
	// 24 minutes, ~354 applications/s, 0.8% deliverable, ~46% of those repeats:
	// the session's 509,810 / 3,983 / 1,828, scaled 1:10 to keep the test fast.
	const int applications = 50981, deliverable = 398;
	const std::chrono::milliseconds span = std::chrono::minutes(24);
	int d = 0;
	for (int i = 0; i < applications; ++i) {
		const auto when = t0 + span * i / applications;
		const bool isDeliverable = (i % 128) == 0 && d < deliverable;
		const FormID target = isDeliverable ? static_cast<FormID>(0xA0000 + (d / 2)) : 0xB1;  // pairs => ~50% repeats
		if (isDeliverable) {
			++d;
		}
		g.Admit(target, 0xFE2A1717, 0x14, isDeliverable, when);
	}
	const auto r = g.Report();
	CHECK(r.find("over 24.0 min") != std::string::npos);
	CHECK(r.find("verdict: little to gain") != std::string::npos);
}

TEST_CASE("Gate: verdict 'worthwhile' when repeats reach Papyrus often")
{
	auto g = Gate(CoalesceMode::DryRun);
	const auto t0 = Clock::now();
	for (int i = 0; i < 6 * 60 * 20; ++i) {  // 6 minutes, 20 deliverable applications/s, all the same key
		g.Admit(0xA1, 0xE1, 0x14, true, t0 + std::chrono::milliseconds(i * 50));
	}
	CHECK(g.Report().find("verdict: worthwhile") != std::string::npos);
}

TEST_CASE("Monitor (from second in-game session): error attribution names the object it ran on")
{
	PapyrusMonitor m;
	constexpr std::string_view msg =
		"Cannot access an element of a None array\nstack:\n"
		"\t[SS2_Main (17000F99)].simsettlementsv2:quests:settlementmanager.ConfigureSettlementDataStore() - \"x.psc\" Line 812\n"
		"\t[SS2_Main (17000F99)].simsettlementsv2:quests:settlementmanager.OnTimer() - \"x.psc\" Line 90";
	CHECK(PapyrusMonitor::FirstFrameObject(msg) == "SS2_Main (17000F99)");
	CHECK(PapyrusMonitor::FirstFrameObject("no frames").empty());
	m.OnLog(LogSeverity::Error, msg, Clock::now());
	CHECK(m.TopScripts(1).at(0).lastObject == "SS2_Main (17000F99)");
	CHECK(m.Report().find("on [SS2_Main (17000F99)]") != std::string::npos);
}

TEST_CASE("Log: local-time timestamps with milliseconds, flushed without a warning")
{
	const auto path = (std::filesystem::temp_directory_path() / "rff_log_format_test.log").string();
	log::SetSink(nullptr);
	CHECK(log::OpenFile(path));
	log::info("hello {}", 42);  // info: flushed by the time-based flush or OpenFile's next call
	log::Flush();
	std::string line;
	{
		std::ifstream f(path);
		std::getline(f, line);
	}
	log::CloseFile();  // Windows can't delete a file that is still open
	log::SetSink([](log::Level, std::string_view) {});
	CHECK(std::regex_search(line, std::regex(R"(^\[\d\d:\d\d:\d\d\.\d\d\d\] \[info\] \[tid \d+\] hello 42$)")));
	std::filesystem::remove(path);
}

TEST_CASE("Gate: onlyUnderLoad passes repeats while the VM is Normal, coalesces under load")
{
	CoalescingGateConfig c;
	c.mode = CoalesceMode::Enforce;
	c.window = 100ms;
	c.onlyUnderLoad = true;
	CoalescingGate g(c);
	const auto t = Clock::now();
	CHECK(g.Admit(0xA1, 0xE1, 0x14, true, t, false));
	CHECK(g.Admit(0xA1, 0xE1, 0x14, true, t + 10ms, false));   // Normal: repeat delivered
	CHECK(!g.Admit(0xA1, 0xE1, 0x14, true, t + 20ms, true));   // under load: suppressed
	const auto s = g.Stats();
	CHECK_EQ(s.repeats, 2u);
	CHECK_EQ(s.passedNoLoad, 1u);
	CHECK_EQ(s.suppressed, 1u);
	const auto r = g.Report();
	CHECK(r.find("only under VM load") != std::string::npos);
	CHECK(r.find("1 passed while the VM was Normal") != std::string::npos);
}

TEST_CASE("Gate: DryRun with onlyUnderLoad counts only what Enforce would suppress")
{
	CoalescingGateConfig c;
	c.mode = CoalesceMode::DryRun;
	c.onlyUnderLoad = true;
	CoalescingGate g(c);
	const auto t = Clock::now();
	g.Admit(1, 2, 3, true, t, false);
	CHECK(g.Admit(1, 2, 3, true, t + 1ms, false));
	CHECK(g.Admit(1, 2, 3, true, t + 2ms, true));
	CHECK(g.Admit(1, 2, 3, true, t + 3ms, true));
	CHECK_EQ(g.Stats().wouldSuppress, 2u);
	CHECK(g.Report().find("2 would be suppressed") != std::string::npos);
}

TEST_CASE("Gate: bypassed (special) events always pass and are reported")
{
	CoalescingGateConfig c;
	c.mode = CoalesceMode::Enforce;
	c.label = "OnHit";
	c.keyNoun = "source";
	CoalescingGate g(c);
	g.Bypass();
	g.Bypass();
	const auto t = Clock::now();
	g.Admit(1, 0x5EED, 3, true, t);
	CHECK(!g.Admit(1, 0x5EED, 3, true, t + 1ms));
	const auto s = g.Stats();
	CHECK_EQ(s.bypassed, 2u);
	CHECK_EQ(s.seen, 4u);
	const auto r = g.Report();
	CHECK(r.find("OnHit coalescing (Enforce") != std::string::npos);
	CHECK(r.find("2 never coalesced (special)") != std::string::npos);
	CHECK(r.find("source 0x00005eed: 1 repeats") != std::string::npos);
}

TEST_CASE("Gate: runtime builds the OnHit gate; UnderLoad is the default, Always opts out")
{
	CHECK(Config{}.stabilization.hitCoalescing == "Off");
	CHECK(Config{}.stabilization.coalesceWhen == "UnderLoad");
	const auto c = Config::FromIni(IniDocument::Parse(R"(
[Stabilization]
sHitCoalescing = DryRun
sCoalesceWhen = Always
sHitCoalesceExcludeSources = Fallout4.esm|0x0000E1
)"));
	FakeSink sink;
	FakeScheduler sched;
	FakeForms forms;
	FakeWorld world;
	auto cfg = c;
	cfg.rules.autoLoad = false;
	Runtime rt(cfg);
	rt.Initialize({ &sink, &sched, &forms, &world });
	rt.OnDataLoaded();
	auto& hit = rt.HitGate();
	CHECK(hit.Mode() == CoalesceMode::DryRun);
	CHECK(!hit.OnlyUnderLoad());
	CHECK(rt.MagicEffectGate().Mode() == CoalesceMode::Off);
	CHECK(!rt.VMUnderLoad());  // monitor off: never under load
	const auto t = Clock::now();
	hit.Admit(0xA1, 0x0000E1, 0x14, true, t);
	hit.Admit(0xA1, 0x0000E1, 0x14, true, t + 1ms);  // excluded source
	hit.Admit(0xA1, 0x0000E2, 0x14, true, t);
	hit.Admit(0xA1, 0x0000E2, 0x14, true, t + 1ms);
	CHECK_EQ(hit.Stats().excluded, 1u);
	CHECK_EQ(hit.Stats().wouldSuppress, 1u);
	CHECK(rt.StabilizationReport().find("OnHit coalescing (DryRun") != std::string::npos);
}

TEST_CASE("Gate: events that reach scripts only through a quest alias are counted and coalesced")
{
	CoalescingGateConfig c;
	c.mode = CoalesceMode::Enforce;
	CoalescingGate g(c);
	const auto t = Clock::now();
	g.NoteViaAlias();
	CHECK(g.Admit(1, 2, 3, true, t));
	g.NoteViaAlias();
	CHECK(!g.Admit(1, 2, 3, true, t));
	CHECK_EQ(g.Stats().viaAlias, 2u);
	CHECK(g.Report().find("2 reached scripts only through a quest alias") != std::string::npos);
	CoalescingGate off(CoalescingGateConfig{});
	off.NoteViaAlias();
	CHECK_EQ(off.Stats().viaAlias, 0u);
}
