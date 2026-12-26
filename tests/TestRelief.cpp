#include "Fakes.h"
#include "Test.h"

#include <thread>
#include <utility>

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
		bool HoldPapyrusBudget() override
		{
			if (!raised) {
				return false;
			}
			++holds;
			return std::exchange(otherModWrote, false);
		}
		std::string PapyrusBudget() override { return raised ? "raised" : "normal"; }
		bool otherModWrote{ false };
		int holds{ 0 };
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
	CHECK_EQ(s.peakStacks, 1309u);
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
		CHECK(rt.StabilizationReport().find("NOT ACTING (missing)") != std::string::npos);
	}
}

TEST_CASE("Relief: BudgetSlot restores the latest value another mod wrote, never a stale one")
{
	BudgetSlot s;
	CHECK(!s.Hold(1.0f).has_value());     // not raised: nothing to do
	CHECK(!s.Restore(1.0f).has_value());
	// Nobody interferes: the original comes back.
	CHECK(s.Raise(1.2f, 4.0f) == 4.0f);
	CHECK(!s.Hold(4.0f).has_value());
	CHECK(s.Restore(4.0f) == std::optional(1.2f));
	CHECK(!s.Active());
	// A later raise starts from the value at that time.
	CHECK(s.Raise(0.9f, 4.0f) == 4.0f);
	CHECK(s.Hold(0.7f) == std::optional(4.0f));  // another mod wrote 0.7: raise again, remember 0.7
	CHECK(s.Restore(4.0f) == std::optional(0.7f));
	// It wrote just before the restore: leave its value alone.
	s.Raise(0.9f, 4.0f);
	CHECK(!s.Restore(0.8f).has_value());
	// Never lowers a higher value.
	CHECK(s.Raise(8.0f, 4.0f) == 8.0f);
	CHECK(s.Hold(6.0f) == std::optional(6.0f));
	CHECK(s.Restore(6.0f) == std::optional(6.0f));
}

TEST_CASE("Relief: runtime relieves a running-stack backlog and holds the budget against another mod")
{
	FakeSink sink;
	FakeScheduler sched;
	FakeForms forms;
	FakeWorld world;
	FakeTuning tuning;
	Config cfg;
	cfg.rules.autoLoad = false;
	cfg.stabilization.enableMonitor = true;
	cfg.stabilization.backlogRelief = "Enforce";
	Runtime rt(cfg);
	PlatformServices svc{ &sink, &sched, &forms, &world };
	svc.vmTuning = &tuning;
	rt.Initialize(svc);
	// 5,000 running stacks but few suspended: this used to count as Normal.
	const auto until = Clock::now() + 5s;
	while (!tuning.raised && Clock::now() < until) {
		rt.OnVMStats(5000, 20, 4800, 0);
		sched.RunFrame();
		std::this_thread::sleep_for(10ms);
	}
	CHECK(tuning.raised);
	CHECK(rt.VMUnderLoad());
	tuning.otherModWrote = true;
	const int holds = tuning.holds;
	rt.OnVMStats(5000, 20, 4800, 0);
	rt.OnVMStats(5000, 20, 4800, 0);  // same frame: only one check is queued
	sched.RunFrame();
	CHECK_EQ(tuning.holds, holds + 1);
	CHECK_EQ(rt.Relief().Stats().holdOverwritten, 1u);
	const auto rep = rt.StabilizationReport();
	CHECK(rep.find("another mod changed the budget while it was raised, in 1 of") != std::string::npos);
	CHECK(rep.find("peak 5000 stacks") != std::string::npos);
	CHECK(rep.find("budget now raised") != std::string::npos);
	CHECK(rep.find("over the game's own limit (200 running / 100 suspended stacks) 1 time(s)") != std::string::npos);
}
