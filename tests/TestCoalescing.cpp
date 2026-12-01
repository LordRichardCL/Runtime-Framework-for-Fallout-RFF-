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
