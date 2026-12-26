#include "Fakes.h"
#include "Test.h"

#include <filesystem>
#include <fstream>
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
		void SamplePapyrusBudget() override { ++samples; }
		int samples{ 0 };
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

namespace
{
	// One backlog: rises to `peak`, halves `half` later, then clears. Returns whether it was relieved.
	bool Backlog(BacklogRelief& r, TimePoint& t, std::uint32_t peak, Duration half)
	{
		t += 60s;
		const bool raised = r.Observe(LoadLevel::Elevated, peak, t) == ReliefAction::Boost;
		CHECK_EQ(r.Boosted(), raised);
		r.Observe(LoadLevel::Elevated, peak / 2 + 1, t + half / 2);
		r.Observe(LoadLevel::Elevated, peak / 2, t + half);
		const auto end = r.Observe(LoadLevel::Normal, 10, t + half + 2s);  // the slow tail doesn't count
		CHECK(end == (raised ? ReliefAction::Restore : ReliefAction::None));
		return raised;
	}

	BacklogRelief Alternating()
	{
		BacklogReliefConfig c;
		c.mode = CoalesceMode::Enforce;
		c.alternate = true;
		return BacklogRelief(c);
	}
}

TEST_CASE("Relief: Alternate leaves every other backlog alone and compares them")
{
	auto r = Alternating();
	auto t = Clock::now();
	for (int i = 0; i < 10; ++i) {
		CHECK(r.ABTotals().Verdict().find("not enough data") != std::string::npos);
		const bool raised = Backlog(r, t, 1000, i % 2 == 0 ? 5s : 10s);
		CHECK_EQ(raised, i % 2 == 0);
	}
	const auto ab = r.ABTotals();
	CHECK_EQ(ab.raised.episodes, 5u);
	CHECK_EQ(ab.notRaised.episodes, 5u);
	CHECK(ab.raised.Rate() > 99.9 && ab.raised.Rate() < 100.1);  // 500 stacks in 5 s
	CHECK(ab.notRaised.Rate() > 49.9 && ab.notRaised.Rate() < 50.1);
	CHECK(ab.Verdict() == "RELIEF HELPS: backlogs clear 100% faster");
	CHECK(r.Report().find("Alternate A/B") != std::string::npos);
	CHECK(r.Report().find("[left alone]") != std::string::npos);

	// Totals survive a session; other settings don't mix.
	const auto loaded = ReliefABTotals::FromJson(ab.ToJson());
	auto next = Alternating();
	CHECK(next.RememberAB(loaded));
	CHECK_EQ(next.ABTotals().sessions, 1u);
	CHECK(next.ABTotals().Verdict() == ab.Verdict());
	auto t2 = t;
	CHECK(Backlog(next, t2, 1000, 5s));
	CHECK(!Backlog(next, t2, 1000, 5s));  // the side with fewer goes next
	CHECK_EQ(next.ABTotals().sessions, 2u);
	BacklogReliefConfig other;
	other.mode = CoalesceMode::Enforce;
	other.alternate = true;
	other.updateBudgetMs = 6.0f;
	CHECK(!BacklogRelief(other).RememberAB(loaded));
	// Damaged files give nothing rather than nonsense.
	CHECK(ReliefABTotals::FromJson("{ broken").Empty());
	CHECK(ReliefABTotals::FromJson(R"({"raised":{"episodes":5,"stacks":-1,"seconds":0,"peaks":1}})").Empty());
}

TEST_CASE("Relief: the A/B gives no verdict on unlike backlogs, and skips capped or unavailable ones")
{
	ReliefABTotals t;
	t.raised = { 5, 50000.0, 50.0, 50000.0 };
	t.notRaised = { 5, 1000.0, 10.0, 1500.0 };
	CHECK(t.Verdict().find("too different in size") != std::string::npos);
	t.notRaised = { 5, 45000.0, 50.0, 48000.0 };
	CHECK(t.Verdict().find("no clear difference") != std::string::npos);
	t.notRaised = { 5, 90000.0, 50.0, 48000.0 };
	CHECK(t.Verdict().find("worse") != std::string::npos);

	auto r = Alternating();
	auto now = Clock::now();
	CHECK(r.Observe(LoadLevel::Elevated, 1000, now) == ReliefAction::Boost);
	CHECK(r.Observe(LoadLevel::Elevated, 900, now + 61s) == ReliefAction::Restore);  // cap
	r.Observe(LoadLevel::Elevated, 400, now + 65s);
	r.Observe(LoadLevel::Normal, 10, now + 70s);
	CHECK(r.ABTotals().Empty());
	now += 100s;
	CHECK(r.Observe(LoadLevel::Elevated, 1000, now) == ReliefAction::Boost);
	r.NoteUnavailable("missing");
	CHECK(!r.Boosted());
	r.Observe(LoadLevel::Elevated, 400, now + 5s);
	CHECK(r.Observe(LoadLevel::Normal, 10, now + 8s) == ReliefAction::None);
	CHECK(r.ABTotals().Empty());
}

TEST_CASE("Relief: the runtime loads and saves the Alternate totals")
{
	const auto dir = std::filesystem::temp_directory_path() / "rff_relief_ab_test";
	std::filesystem::remove_all(dir);
	std::filesystem::create_directories(dir);
	Config cfg;
	cfg.rules.autoLoad = false;
	cfg.stabilization.enableMonitor = true;
	cfg.stabilization.backlogRelief = "Alternate";
	{
		Runtime rt(cfg);
		CHECK(rt.Relief().Alternating());
		CHECK(rt.Relief().Mode() == CoalesceMode::Enforce);
		rt.SetOutputDirectory(dir);
		auto t = Clock::now();
		Backlog(rt.Relief(), t, 1000, 5s);
		rt.WriteStabilizationFiles(false);
	}
	CHECK(std::filesystem::exists(dir / "RuntimeFramework_Relief.json"));
	{
		Runtime rt(cfg);
		rt.SetOutputDirectory(dir);
		CHECK_EQ(rt.Relief().ABTotals().raised.episodes, 1u);
		auto t = Clock::now();
		CHECK(!Backlog(rt.Relief(), t, 1000, 5s));  // carries on with the other side
	}
	std::filesystem::remove_all(dir);
}
