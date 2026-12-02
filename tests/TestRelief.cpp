#include "Fakes.h"
#include "Test.h"

#include "rff/BacklogRelief.h"
#include "rff/Runtime.h"

using namespace rff;
using namespace rfftest;
using namespace std::chrono_literals;

namespace
{
	BacklogRelief Relief(CoalesceMode m, Duration cap = 60s)
	{
		BacklogReliefConfig c;
		c.mode = m;
		c.maxBoost = cap;
		return BacklogRelief(c);
	}

	struct FakeTuning final : IVMTuning
	{
		bool RaisePapyrusBudget(float u, float t, std::string& err) override
		{
			if (!available) {
				err = "missing";
				return false;
			}
			raised = true;
			update = u;
			tasklet = t;
			++raises;
			return true;
		}
		void RestorePapyrusBudget() override
		{
			raised = false;
			++restores;
		}
		bool available{ true };
		bool raised{ false };
		float update{ 0 }, tasklet{ 0 };
		int raises{ 0 }, restores{ 0 };
	};
}

TEST_CASE("Relief: Off does nothing")
{
	auto r = Relief(CoalesceMode::Off);
	CHECK(r.Observe(LoadLevel::Critical, 2000, Clock::now()) == ReliefAction::None);
	CHECK_EQ(r.Stats().episodes, 0u);
}

TEST_CASE("Relief: Enforce boosts on backlog, restores when Normal, records the episode")
{
	auto r = Relief(CoalesceMode::Enforce);
	const auto t = Clock::now();
	CHECK(r.Observe(LoadLevel::Normal, 70, t) == ReliefAction::None);
	CHECK(r.Observe(LoadLevel::Elevated, 400, t + 1s) == ReliefAction::Boost);
	CHECK(r.Boosted());
	CHECK(r.Observe(LoadLevel::Critical, 1309, t + 3s) == ReliefAction::None);  // already boosted
	CHECK(r.Observe(LoadLevel::Elevated, 600, t + 8s) == ReliefAction::None);
	CHECK(r.Observe(LoadLevel::Normal, 100, t + 13s) == ReliefAction::Restore);
	CHECK(!r.Boosted());
	const auto s = r.Stats();
	CHECK_EQ(s.episodes, 1u);
	CHECK_EQ(s.boosts, 1u);
	CHECK_EQ(s.peakSuspended, 1309u);
	CHECK(s.longestSeconds > 11.9 && s.longestSeconds < 12.1);
	CHECK(s.boostedSeconds > 11.9 && s.boostedSeconds < 12.1);
	CHECK_EQ(s.drainSamples, 1u);  // (1309 - 100) / 10 s
	CHECK(s.drainRateSum > 120.8 && s.drainRateSum < 121.0);
	const auto rep = r.Report();
	CHECK(rep.find("1 backlog episodes") != std::string::npos);
	CHECK(rep.find("peak 1309") != std::string::npos);
	CHECK(rep.find("(Critical)") != std::string::npos);
	CHECK(rep.find("average drain rate 121 stacks/s") != std::string::npos);
}

TEST_CASE("Relief: DryRun measures the same episode but never asks for a change")
{
	auto r = Relief(CoalesceMode::DryRun);
	const auto t = Clock::now();
	CHECK(r.Observe(LoadLevel::Elevated, 400, t) == ReliefAction::None);
	CHECK(r.Observe(LoadLevel::Normal, 50, t + 5s) == ReliefAction::None);
	CHECK_EQ(r.Stats().boosts, 1u);
	CHECK(r.Report().find("would have been raised for 5.0 s") != std::string::npos);
}

TEST_CASE("Relief: a backlog that outlasts the cap gets the original budget back")
{
	auto r = Relief(CoalesceMode::Enforce, 30s);
	const auto t = Clock::now();
	CHECK(r.Observe(LoadLevel::Elevated, 400, t) == ReliefAction::Boost);
	CHECK(r.Observe(LoadLevel::Elevated, 400, t + 29s) == ReliefAction::None);
	CHECK(r.Observe(LoadLevel::Elevated, 400, t + 31s) == ReliefAction::Restore);
	CHECK(r.Observe(LoadLevel::Elevated, 400, t + 40s) == ReliefAction::None);  // not again this episode
	CHECK(r.Observe(LoadLevel::Normal, 90, t + 50s) == ReliefAction::None);
	CHECK(r.Observe(LoadLevel::Elevated, 300, t + 60s) == ReliefAction::Boost);  // new episode
	CHECK_EQ(r.Stats().capped, 1u);
	CHECK(r.Report().find("(capped)") != std::string::npos);
}

TEST_CASE("Relief: runtime applies boost/restore on the main thread; unavailable falls back to measuring")
{
	const auto c = Config::FromIni(IniDocument::Parse(R"(
[Stabilization]
bEnablePapyrusMonitor = true
sBacklogRelief = Enforce
fReliefUpdateBudgetMs = 3.5
fReliefTaskletBudgetMs = 99
iReliefMaxSeconds = 2
)"));
	CHECK(c.stabilization.reliefTaskletBudgetMs == 16.0f);  // clamped
	CHECK_EQ(c.stabilization.reliefMaxSeconds, 5u);          // clamped
	CHECK(Config{}.stabilization.backlogRelief == "Off");
	{
		FakeSink sink;
		FakeScheduler sched;
		FakeForms forms;
		FakeWorld world;
		FakeTuning tuning;
		auto cfg = c;
		cfg.rules.autoLoad = false;
		cfg.stabilization.elevatedSuspended = 250;
		cfg.stabilization.criticalSuspended = 700;
		Runtime rt(cfg);
		PlatformServices svc{ &sink, &sched, &forms, &world };
		svc.vmTuning = &tuning;
		rt.Initialize(svc);
		rt.OnVMStats(5, 900, 0, 0);  // first sample sets the average: Critical
		sched.RunFrame();
		CHECK(tuning.raised);
		CHECK(tuning.update == 3.5f);
		for (int i = 0; i < 60; ++i) {
			rt.OnVMStats(5, 10, 0, 0);  // smoothed average falls below 75% of Elevated
		}
		sched.RunFrame();
		CHECK(!tuning.raised);
		CHECK_EQ(tuning.raises, 1);
		CHECK_EQ(tuning.restores, 1);
		CHECK(rt.StabilizationReport().find("Backlog relief (Enforce") != std::string::npos);
	}
	{
		FakeSink sink;
		FakeScheduler sched;
		FakeForms forms;
		FakeWorld world;
		FakeTuning tuning;
		tuning.available = false;
		auto cfg = c;
		cfg.rules.autoLoad = false;
		Runtime rt(cfg);
		PlatformServices svc{ &sink, &sched, &forms, &world };
		svc.vmTuning = &tuning;
		rt.Initialize(svc);
		rt.OnVMStats(5, 900, 0, 0);
		sched.RunFrame();
		CHECK(!tuning.raised);
		CHECK(rt.StabilizationReport().find("UNAVAILABLE (missing)") != std::string::npos);
	}
}
