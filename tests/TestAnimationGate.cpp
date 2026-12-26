#include "Test.h"

#include "rff/AnimationGate.h"
#include "rff/Config.h"
#include "rff/Runtime.h"

using namespace rff;
using namespace std::chrono_literals;
using L = AnimationGate::Listeners;

namespace
{
	constexpr FormID kPlayer = 0x14;

	AnimationGate Gate(CoalesceMode m, std::vector<std::string> excluded = {})
	{
		AnimationGateConfig c;
		c.mode = m;
		c.excludedEvents = std::move(excluded);
		return AnimationGate(c);
	}
}

TEST_CASE("AnimationGate: automatic fire is thinned to one per window")
{
	auto g = Gate(CoalesceMode::Enforce);
	const auto t = Clock::now();
	int delivered = 0;
	for (int i = 0; i < 400; ++i) {  // 80/s for 5 s, like the Mosin dump
		delivered += g.Admit(kPlayer, "WeaponFire", L::Registered, t + i * 12500us, true);
	}
	CHECK_EQ(delivered, 50);
	const auto s = g.Stats();
	CHECK_EQ(s.deliverable, 400u);
	CHECK_EQ(s.suppressed, 350u);
	CHECK_EQ(s.repeats, 350u);
	const auto top = g.Top(3);
	CHECK_EQ(top.size(), 1u);
	CHECK(top[0].event == "WeaponFire" && top[0].actor == kPlayer);
	CHECK(g.Report().find("WeaponFire on 0x00000014: 350 repeats") != std::string::npos);
}

TEST_CASE("AnimationGate: another event in between keeps both")
{
	auto g = Gate(CoalesceMode::Enforce);
	const auto t = Clock::now();
	CHECK(g.Admit(kPlayer, "weaponDraw", L::Registered, t, true));
	CHECK(g.Admit(kPlayer, "weaponSheathe", L::Registered, t + 10ms, true));
	CHECK(g.Admit(kPlayer, "weaponDraw", L::Registered, t + 20ms, true));  // the state changed back
	CHECK(!g.Admit(kPlayer, "WEAPONDRAW", L::Registered, t + 30ms, true));  // names ignore case
	CHECK_EQ(g.Stats().interleaved, 1u);
	// An event nobody listens to doesn't count as "in between".
	CHECK(g.Admit(kPlayer, "FootLeft", L::None, t + 40ms, true));
	CHECK(!g.Admit(kPlayer, "weaponDraw", L::Registered, t + 50ms, true));
	// Other actors are separate, and the window starts at the delivered one.
	CHECK(g.Admit(0x1234, "weaponDraw", L::Registered, t + 50ms, true));
	CHECK(g.Admit(kPlayer, "weaponDraw", L::Registered, t + 120ms, true));
	CHECK_EQ(g.Stats().interleaved, 1u);
}

TEST_CASE("AnimationGate: never drops what a paused script or the engine needs")
{
	auto g = Gate(CoalesceMode::Enforce, { "reloadcomplete" });
	const auto t = Clock::now();
	for (int i = 0; i < 5; ++i) {
		CHECK(g.Admit(kPlayer, "WeaponFire", L::Waiting, t + i * 1ms, true));
		CHECK(g.Admit(0x20, "GraphDeleting", L::Registered, t + i * 1ms, true));
		CHECK(g.Admit(0x21, "ReloadComplete", L::Registered, t + i * 1ms, true));
	}
	CHECK_EQ(g.Stats().waitedFor, 5u);
	CHECK_EQ(g.Stats().excluded, 4u);
	CHECK_EQ(g.Stats().suppressed, 0u);
}

TEST_CASE("AnimationGate: load and dry run")
{
	const auto t = Clock::now();
	auto g = Gate(CoalesceMode::Enforce);
	CHECK(g.Admit(kPlayer, "WeaponFire", L::Registered, t, false));
	CHECK(g.Admit(kPlayer, "WeaponFire", L::Registered, t + 5ms, false));  // the VM keeps up
	CHECK(!g.Admit(kPlayer, "WeaponFire", L::Registered, t + 10ms, true));
	CHECK_EQ(g.Stats().passedNoLoad, 1u);

	auto dry = Gate(CoalesceMode::DryRun);
	CHECK(dry.Admit(kPlayer, "WeaponFire", L::Registered, t, true));
	CHECK(dry.Admit(kPlayer, "WeaponFire", L::Registered, t + 5ms, true));
	CHECK_EQ(dry.Stats().wouldSuppress, 1u);
	CHECK(dry.Report().find("1 would be suppressed") != std::string::npos);

	auto off = Gate(CoalesceMode::Off);
	CHECK(off.Admit(kPlayer, "WeaponFire", L::Registered, t, true));
	CHECK_EQ(off.Stats().seen, 0u);
}

TEST_CASE("AnimationGate: settings")
{
	CHECK(Config{}.stabilization.animationCoalescing == "Off");
	const auto c = Config::FromIni(IniDocument::Parse("[Stabilization]\nsAnimationCoalescing = DryRun\nsAnimationCoalesceExcludeEvents = reloadComplete, WeaponFire\n"));
	CHECK(c.stabilization.animationCoalescing == "DryRun");
	CHECK(c.stabilization.animationCoalesceExcludeEvents == "reloadComplete, WeaponFire");

	Runtime rt(c);
	auto& gate = rt.AnimationEventGate();
	CHECK(gate.Mode() == CoalesceMode::DryRun);
	CHECK(gate.OnlyUnderLoad());
	const auto t = Clock::now();
	CHECK(gate.Admit(kPlayer, "RELOADCOMPLETE", L::Registered, t, true));
	CHECK(gate.Admit(kPlayer, "reloadComplete", L::Registered, t + 1ms, true));
	CHECK_EQ(gate.Stats().excluded, 1u);  // the list is trimmed and ignores case
	CHECK(rt.StabilizationReport().find("OnAnimationEvent coalescing (DryRun, only under VM load, 100 ms window)") != std::string::npos);
	CHECK(Runtime(Config{}).StabilizationReport().find("OnAnimationEvent") == std::string::npos);
}
