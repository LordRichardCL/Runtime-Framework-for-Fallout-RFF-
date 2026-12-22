#include "Fakes.h"
#include "Test.h"

#include <format>

#include "rff/Analysis.h"
#include "rff/PapyrusMonitor.h"
#include "rff/Runtime.h"
#include "rff/RunawayThrottle.h"
#include "rff/Status.h"

using namespace rff;
using namespace rfftest;
using namespace std::chrono_literals;

namespace
{
	RunawayThrottle Throttle(CoalesceMode m, std::vector<std::string> exclude = {})
	{
		RunawayThrottleConfig c;
		c.mode = m;
		c.errorsPerSecond = 20;
		c.sustain = 10s;
		c.clear = 30s;
		c.perTargetPerSecond = 2.0;
		c.excludeScripts = std::move(exclude);
		return RunawayThrottle(c);
	}

	// N errors per second from `script`'s OnHit handler for `seconds`, starting at t.
	void Loop(RunawayThrottle& r, std::string_view script, int perSecond, int seconds, TimePoint t)
	{
		for (int s = 0; s < seconds; ++s) {
			for (int i = 0; i < perSecond; ++i) {
				r.OnHandlerError(script, GatedEvent::Hit, t + std::chrono::seconds(s) + std::chrono::milliseconds(i * 1000 / perSecond));
			}
		}
	}

	// The in-game error (fourth/fifth sessions): native frame first, then the OnHit handler.
	constexpr std::string_view kSS2Error =
		"error: None: is not a valid OnHit target.\nstack:\n"
		"\t[SS2_FollowerManager (110A541D)].simsettlementsv2:quests:followermanager.RegisterForHitEvent() - \"<native>\" Line ?\n"
		"\t[SS2_FollowerManager (110A541D)].simsettlementsv2:quests:followermanager.OnHit() - \"followersscript.psc\" Line 180";
}

TEST_CASE("Throttle: handler frame is found below a native frame and names the receiving script")
{
	std::string script;
	GatedEvent ev{};
	CHECK(RunawayThrottle::FindHandler(PapyrusMonitor::ParseStackFrames(kSS2Error), script, ev));
	CHECK(script == "simsettlementsv2:quests:followermanager");
	CHECK(ev == GatedEvent::Hit);
	CHECK(!RunawayThrottle::FindHandler(PapyrusMonitor::ParseStackFrames(
		"error: x\nstack:\n\t[Q (01000001)].MyMod:Quest.OnTimer() - \"a.psc\" Line 1"), script, ev));
	CHECK(RunawayThrottle::FindHandler(PapyrusMonitor::ParseStackFrames(
		"error: x\nstack:\n\t[Ref (01000002)].MyMod:Fx.OnMagicEffectApply() - \"a.psc\" Line 3"), script, ev));
	CHECK(ev == GatedEvent::MagicEffect);
}

TEST_CASE("Throttle: flags only after sustained errors, then limits deliveries per target")
{
	auto r = Throttle(CoalesceMode::Enforce);
	const auto t = Clock::now();
	Loop(r, "SS2:FollowerManager", 30, 5, t);  // 5 s: not yet
	CHECK(!r.Active(GatedEvent::Hit, t + 5s));
	CHECK(r.Admit(GatedEvent::Hit, 0xA1, true, t + 5s));
	Loop(r, "SS2:FollowerManager", 30, 7, t + 5s);  // 12 s total, >= 10 consecutive closed seconds
	const auto now = t + 12s;
	CHECK(r.Active(GatedEvent::Hit, now));
	CHECK(!r.Active(GatedEvent::MagicEffect, now));  // other event untouched
	// Burst of hits on one target: 2 pass (burst), the rest held back until tokens refill.
	CHECK(r.Admit(GatedEvent::Hit, 0xA1, true, now));
	CHECK(r.Admit(GatedEvent::Hit, 0xA1, true, now + 1ms));
	CHECK(!r.Admit(GatedEvent::Hit, 0xA1, true, now + 2ms));
	CHECK(r.Admit(GatedEvent::Hit, 0xA2, true, now + 3ms));       // other target has its own budget
	CHECK(r.Admit(GatedEvent::Hit, 0xA1, true, now + 600ms));     // refilled at 2/s
	CHECK(r.Admit(GatedEvent::Hit, 0xA3, false, now + 601ms));    // not deliverable: never limited
	const auto s = r.Stats();
	CHECK_EQ(s.flags, 1u);
	CHECK_EQ(s.limited, 1u);
	const auto rep = r.Report();
	CHECK(rep.find("ss2:followermanager") != std::string::npos);
	CHECK(rep.find("[active]") != std::string::npos);
	CHECK(rep.find("held back (each script still got the next one)") != std::string::npos);
}

TEST_CASE("Throttle: a short spell doesn't flag, a dip doesn't reset the window; quiet clears the flag")
{
	auto r = Throttle(CoalesceMode::Enforce);  // avg 20/s over 10 s
	const auto t = Clock::now();
	Loop(r, "A", 30, 6, t);  // 180 errors: the window isn't full yet
	CHECK(!r.Active(GatedEvent::Hit, t + 6s));
	r.Tick(t + 25s);         // quiet: the spell ages out of the window
	CHECK(!r.Active(GatedEvent::Hit, t + 25s));
	Loop(r, "A", 30, 6, t + 25s);
	Loop(r, "A", 5, 1, t + 31s);   // one low second: no longer a reset
	Loop(r, "A", 30, 4, t + 32s);  // window 30*9 + 5 = 275 >= 200
	CHECK(r.Active(GatedEvent::Hit, t + 37s));
	// Stops erroring: still flagged before the clear time, cleared after it.
	CHECK(r.Active(GatedEvent::Hit, t + 50s));
	r.Tick(t + 80s);
	CHECK(!r.Active(GatedEvent::Hit, t + 80s));
	CHECK(r.Admit(GatedEvent::Hit, 0xA1, true, t + 80s));
	CHECK(r.Report().find("[active]") == std::string::npos);
}

TEST_CASE("Throttle: DryRun never holds back; excluded scripts are never flagged; Off does nothing")
{
	auto d = Throttle(CoalesceMode::DryRun);
	const auto t = Clock::now();
	Loop(d, "A", 30, 12, t);
	for (int i = 0; i < 10; ++i) {
		CHECK(d.Admit(GatedEvent::Hit, 0xA1, true, t + 12s + std::chrono::milliseconds(i)));
	}
	CHECK_EQ(d.Stats().wouldLimit, 8u);
	CHECK(d.Report().find("8 would be held back") != std::string::npos);

	auto e = Throttle(CoalesceMode::Enforce, { "SimSettlementsV2:*" });
	Loop(e, "simsettlementsv2:quests:followermanager", 50, 15, t);
	CHECK(!e.Active(GatedEvent::Hit, t + 15s));

	auto off = Throttle(CoalesceMode::Off);
	Loop(off, "A", 50, 15, t);
	CHECK(!off.Active(GatedEvent::Hit, t + 15s));
	CHECK_EQ(off.Stats().flags, 0u);
}

TEST_CASE("Throttle: runtime learns from the VM error log (the in-game SS2 OnHit loop)")
{
	CHECK(Config{}.stabilization.runawayThrottle == "Off");
	const auto c = Config::FromIni(IniDocument::Parse(R"(
[Stabilization]
bEnablePapyrusMonitor = true
sRunawayThrottle = Enforce
iRunawayErrorsPerSecond = 15
iRunawaySustainSeconds = 1
fRunawayTargetRate = 1.5
)"));
	CHECK_EQ(c.stabilization.runawayErrorsPerSecond, 15u);
	CHECK(c.stabilization.runawayTargetRate == 1.5f);
	FakeSink sink;
	FakeScheduler sched;
	FakeForms forms;
	FakeWorld world;
	auto cfg = c;
	cfg.rules.autoLoad = false;
	Runtime rt(cfg);
	rt.Initialize({ &sink, &sched, &forms, &world });
	auto& th = rt.Throttle();
	CHECK(th.Mode() == CoalesceMode::Enforce);
	// Real wall clock: ~20 errors spread over ~2.1 s so at least one full second is high.
	const auto start = Clock::now();
	while (Clock::now() - start < 2100ms) {
		for (int i = 0; i < 20; ++i) {
			rt.OnVMLog(LogSeverity::Error, kSS2Error);
		}
		std::this_thread::sleep_for(50ms);
	}
	CHECK(th.Active(GatedEvent::Hit, Clock::now()));
	CHECK(rt.StabilizationReport().find("Runaway throttle (Enforce") != std::string::npos);
}

TEST_CASE("Throttle: report gives avg errors/s while flagged (the DryRun vs Enforce number)")
{
	auto r = Throttle(CoalesceMode::Enforce);
	const auto t = Clock::now();
	Loop(r, "A", 30, 12, t);       // flagged at ~11 s
	Loop(r, "A", 10, 20, t + 12s); // throttled: 10/s for 20 s while flagged
	CHECK_EQ(r.ActiveCount(), 1u);
	r.Tick(t + 70s);               // quiet: unflagged
	CHECK_EQ(r.ActiveCount(), 0u);
	const auto f = r.Flags().at(0);
	CHECK(!f.active);
	CHECK(f.errorsWhileFlagged >= 200u);
	const double rate = f.ErrorsPerSecond(t + 70s);
	CHECK(rate > 9.0 && rate < 16.0);  // ~10/s, not diluted by the 30 s quiet wait
	CHECK(r.Report().find("avg ") != std::string::npos);
}

TEST_CASE("Status: indicator shows a flagged runaway")
{
	const auto c = Config::FromIni(IniDocument::Parse(R"(
[Stabilization]
bEnablePapyrusMonitor = true
sRunawayThrottle = Enforce
iRunawaySustainSeconds = 1
)"));
	FakeSink sink;
	FakeScheduler sched;
	FakeForms forms;
	FakeWorld world;
	auto cfg = c;
	cfg.rules.autoLoad = false;
	Runtime rt(cfg);
	rt.Initialize({ &sink, &sched, &forms, &world });
	rt.OnVMStats(5, 10, 0, 0);
	const auto t = Clock::now();
	for (int s = 0; s < 3; ++s) {
		for (int i = 0; i < 25; ++i) {
			rt.Throttle().OnHandlerError("A", GatedEvent::Hit, t + std::chrono::seconds(s) + std::chrono::milliseconds(i * 30));
		}
	}
	rt.Throttle().OnHandlerError("A", GatedEvent::Hit, t + 3s);
	StatusTracker st(cfg.indicator);
	CHECK(st.Update(rt, Clock::now()).text.find("throttling 1") != std::string::npos);
}

TEST_CASE("Throttle: mode switch mid-session splits errors/s while flagged by mode")
{
	auto r = Throttle(CoalesceMode::DryRun);
	std::string msg;
	const auto t = Clock::now();
	Loop(r, "A", 30, 12, t);  // flagged under DryRun at ~11 s
	Loop(r, "A", 30, 10, t + 12s);
	CHECK(r.SetMode(CoalesceMode::Enforce, msg, t + 22s));
	CHECK(msg == "Runaway throttle: DryRun -> Enforce");
	CHECK(r.Mode() == CoalesceMode::Enforce);
	const auto t2 = t + 22s;
	Loop(r, "A", 8, 10, t2);
	r.OnHandlerError("A", GatedEvent::Hit, t2 + 10s);  // closes the last second
	const auto rep = r.Report();
	CHECK(rep.find("while flagged, by mode: DryRun") != std::string::npos);
	CHECK(rep.find("| Enforce") != std::string::npos);
	CHECK(!r.SetMode(CoalesceMode::Off, msg));
	auto off = Throttle(CoalesceMode::Off);
	CHECK(!off.SetMode(CoalesceMode::Enforce, msg));
	CHECK(msg.find("restart") != std::string::npos);
}

TEST_CASE("Throttle: a bursty loop (sixth session) flags on the window average")
{
	// SS2 followermanager at 2.4 ms budget: ~10 errors per hit, a hit every 1-2 s,
	// so per-second counts went 30, 0, 20, 10, 0, ... never 10 s in a row at 20/s.
	RunawayThrottleConfig c;
	c.mode = CoalesceMode::DryRun;  // the new defaults: avg 10/s over 10 s
	auto r = RunawayThrottle(c);
	const auto t = Clock::now();
	const int pattern[] = { 30, 0, 20, 10, 0, 20, 30, 0, 10, 20, 0, 20, 10 };
	int s = 0;
	for (int n : pattern) {
		Loop(r, "SS2:FollowerManager", n, 1, t + std::chrono::seconds(s++));
	}
	CHECK(r.Active(GatedEvent::Hit, t + std::chrono::seconds(s)));
	const auto flags = r.Flags();
	CHECK_EQ(flags.size(), 1u);
	CHECK_EQ(flags[0].peakErrorsPerSecond, 30u);
}

TEST_CASE("Throttle: one burst does not flag, however big")
{
	RunawayThrottleConfig c;
	c.mode = CoalesceMode::Enforce;
	auto r = RunawayThrottle(c);
	const auto t = Clock::now();
	Loop(r, "MyMod:Fx", 300, 2, t);  // 600 errors in 2 s (e.g. a load), then nothing
	CHECK(!r.Active(GatedEvent::Hit, t + 15s));
	CHECK_EQ(r.Stats().flags, 0u);
}

TEST_CASE("Throttle: Alternate switches DryRun / Enforce per flag episode; a console switch stops it")
{
	RunawayThrottleConfig c;
	c.mode = CoalesceMode::DryRun;
	c.alternate = true;
	c.errorsPerSecond = 20;
	c.sustain = 10s;
	c.clear = 30s;
	auto r = RunawayThrottle(c);
	CHECK(r.Alternating());
	auto t = Clock::now();
	const CoalesceMode expected[] = { CoalesceMode::DryRun, CoalesceMode::Enforce, CoalesceMode::DryRun };
	for (int ep = 0; ep < 3; ++ep) {
		Loop(r, "SS2:FollowerManager", 30, 12, t);
		CHECK(r.Active(GatedEvent::Hit, t + 12s));
		CHECK(r.Mode() == expected[ep]);
		// Held back only on the Enforce episode.
		bool all = true;
		for (int i = 0; i < 5; ++i) {
			all = r.Admit(GatedEvent::Hit, 0xA1, true, t + 12s + std::chrono::milliseconds(i)) && all;
		}
		CHECK(all == (expected[ep] == CoalesceMode::DryRun));
		r.Tick(t + 60s);  // quiet: unflag
		CHECK(!r.Active(GatedEvent::Hit, t + 60s));
		t += 100s;
	}
	const auto rep = r.Report();
	CHECK(rep.find("Alternate A/B") != std::string::npos);
	CHECK(rep.find("(2 episodes)") != std::string::npos);  // DryRun
	CHECK(rep.find("(1 episode)") != std::string::npos);   // Enforce
	std::string msg;
	CHECK(r.SetMode(CoalesceMode::Enforce, msg, t));
	CHECK(!r.Alternating());
	CHECK(msg.find("Alternate A/B stopped") != std::string::npos);
}

TEST_CASE("Throttle: sRunawayThrottle = Alternate reaches the runtime")
{
	auto cfg = Config::FromIni(IniDocument::Parse(R"(
[Stabilization]
bEnablePapyrusMonitor = true
sRunawayThrottle = Alternate
)"));
	cfg.rules.autoLoad = false;
	Runtime rt(cfg);
	CHECK(rt.Throttle().Alternating());
	CHECK(rt.Throttle().Mode() == CoalesceMode::DryRun);
}

TEST_CASE("Throttle: the report says how close an unflagged script came (seventh/eighth sessions)")
{
	RunawayThrottleConfig c;
	c.mode = CoalesceMode::DryRun;  // defaults: avg 10/s over 10 s
	auto r = RunawayThrottle(c);
	const auto t = Clock::now();
	// The eighth session: 90 + 20 errors in two seconds, then quiet. Must not flag.
	Loop(r, "simsettlementsv2:quests:followermanager", 90, 1, t);
	Loop(r, "simsettlementsv2:quests:followermanager", 20, 1, t + 1s);
	Loop(r, "Other", 3, 1, t + 2s);
	r.Tick(t + 20s);
	CHECK(!r.Active(GatedEvent::Hit, t + 20s));
	const auto rep = r.Report();
	CHECK(rep.find("no runaway scripts") != std::string::npos);
	CHECK(rep.find("closest to flagging: simsettlementsv2:quests:followermanager (OnHit) avg 11.0 errors/s over 10 s, errors in 2 of those seconds (flags at avg 10/s, errors in 3+)") != std::string::npos);
}

TEST_CASE("Throttle: a spell that ends in quiet still flags; a later hit flags without waiting for the tick (ninth session)")
{
	// Ninth session: 9 busy seconds averaging ~20/s, then the errors stopped.
	// The window was judged only when the last busy second closed, while it held
	// 9 seconds, and the quiet seconds were added after that check: never flagged.
	RunawayThrottleConfig c;
	c.mode = CoalesceMode::DryRun;  // avg 10/s over 10 s
	auto r = RunawayThrottle(c);
	const auto t = Clock::now();
	Loop(r, "simsettlementsv2:quests:followermanager", 20, 9, t);
	// No more errors: the next hit, 1 s later, closes the last second and flags
	// without waiting for the 10 s maintenance tick.
	CHECK(r.Admit(GatedEvent::Hit, 0xA1, true, t + 10s));  // DryRun: still delivered
	CHECK_EQ(r.Stats().flags, 1u);
	CHECK(r.Active(GatedEvent::Hit, t + 10s));
}

TEST_CASE("Throttle: A/B report gives errors per hit for each mode")
{
	RunawayThrottleConfig c;
	c.mode = CoalesceMode::DryRun;
	c.alternate = true;
	auto r = RunawayThrottle(c);
	auto t = Clock::now();
	// Episode 1 (DryRun): flag, then 10 hits on one target, 10 errors each.
	Loop(r, "A", 20, 10, t);
	t += 11s;
	for (int i = 0; i < 10; ++i) {
		const auto at = t + std::chrono::milliseconds(i * 100);
		CHECK(r.Admit(GatedEvent::Hit, 0xA1, true, at));
		for (int e = 0; e < 10; ++e) {
			r.OnHandlerError("A", GatedEvent::Hit, at);
		}
	}
	r.Tick(t + 60s);
	CHECK(!r.Active(GatedEvent::Hit, t + 60s));
	// Episode 2 (Enforce): same 10 hits in 1 s; only the delivered ones error.
	t += 100s;
	Loop(r, "A", 20, 10, t);
	t += 11s;
	CHECK(r.Mode() == CoalesceMode::Enforce);
	for (int i = 0; i < 10; ++i) {
		const auto at = t + std::chrono::milliseconds(i * 100);
		if (r.Admit(GatedEvent::Hit, 0xA1, true, at)) {
			for (int e = 0; e < 10; ++e) {
				r.OnHandlerError("A", GatedEvent::Hit, at);
			}
		}
	}
	const auto rep = r.Report();
	CHECK(rep.find("errors per hit (10 hits, 7 would be held back)") != std::string::npos);
	CHECK(rep.find("errors per hit (10 hits, 7 held back)") != std::string::npos);
	CHECK(rep.find("fewer errors per hit on Enforce") != std::string::npos);
}

TEST_CASE("Throttle: a known runaway re-flags on its next burst's first second (tenth session)")
{
	for (const bool reflag : { true, false }) {
		RunawayThrottleConfig c;
		c.mode = CoalesceMode::Enforce;  // avg 10/s over 10 s
		c.reflagKnown = reflag;
		auto r = RunawayThrottle(c);
		const auto t = Clock::now();
		// Burst 1 (22:45:41): 507 errors in 4 s, then one more second of errors.
		const int burst1[] = { 120, 169, 130, 88, 13 };
		int s = 0;
		for (int n : burst1) {
			Loop(r, "followersscript", n, 1, t + std::chrono::seconds(s++));
		}
		CHECK(r.Active(GatedEvent::Hit, t + 6s));
		r.Tick(t + 60s);
		CHECK(!r.Active(GatedEvent::Hit, t + 60s));
		// Burst 2 (22:47:43): ~13 errors per hit, one hit a second.
		const auto t2 = t + 120s;
		Loop(r, "followersscript", 13, 1, t2);
		const bool flaggedNow = !r.Admit(GatedEvent::Hit, 0xA1, true, t2 + 1100ms) || r.Active(GatedEvent::Hit, t2 + 1100ms);
		CHECK(flaggedNow == reflag);
		CHECK_EQ(r.Stats().flags, reflag ? 2u : 1u);
	}
}

TEST_CASE("Throttle: Alternate alternates per episode when two scripts flag together (tenth session)")
{
	RunawayThrottleConfig c;
	c.mode = CoalesceMode::DryRun;
	c.alternate = true;
	auto r = RunawayThrottle(c);
	auto t = Clock::now();
	// Each hit fails in both followersscript and SS2 followermanager.
	const CoalesceMode expected[] = { CoalesceMode::DryRun, CoalesceMode::Enforce, CoalesceMode::DryRun, CoalesceMode::Enforce };
	for (const auto want : expected) {
		for (int s = 0; s < 4; ++s) {
			const auto at = t + std::chrono::seconds(s);
			Loop(r, "followersscript", 40, 1, at);
			Loop(r, "simsettlementsv2:quests:followermanager", 20, 1, at);
		}
		CHECK(r.Active(GatedEvent::Hit, t + 5s));
		CHECK(r.Mode() == want);
		r.Tick(t + 60s);
		CHECK(!r.Active(GatedEvent::Hit, t + 60s));
		t += 100s;
	}
	const auto rep = r.Report();
	CHECK(rep.find("DryRun") != std::string::npos);
	CHECK(rep.find("(2 episodes)") != std::string::npos);
	CHECK(rep.find("Enforce") != std::string::npos);
}

TEST_CASE("Throttle: known runaways survive a session; the first burst of the next one is caught on its first second")
{
	const auto now = UnixNow();
	std::vector<KnownRunaway> known{ { "followersscript", GatedEvent::Hit, 4, now - 3600, false },
		{ "old:fixedmod", GatedEvent::MagicEffect, 1, now - 40 * 86400, false } };
	const auto text = KnownRunawaysToJson(known);
	const auto back = KnownRunawaysFromJson(text, now, 30);
	CHECK_EQ(back.size(), 1u);  // the 40-day-old entry expired
	CHECK(back[0].script == "followersscript");
	CHECK_EQ(back[0].flags, 4u);
	CHECK(back[0].fromEarlierSession);
	CHECK(KnownRunawaysFromJson("not json", now, 30).empty());
	CHECK(KnownRunawaysFromJson(R"({"schema":2,"known":[]})", now, 30).empty());

	// Next session: the 22:45:41 burst (120 errors in its first second) is flagged
	// on that second, not after 3+ busy seconds or never.
	RunawayThrottleConfig c;
	c.mode = CoalesceMode::Enforce;
	auto r = RunawayThrottle(c);
	r.Remember(back);
	CHECK(r.Report().find("remembered from earlier sessions, not seen yet: followersscript (OnHit)") != std::string::npos);
	const auto t = Clock::now();
	Loop(r, "FollowersScript", 120, 1, t);
	CHECK(r.Active(GatedEvent::Hit, t + 1100ms));
	CHECK_EQ(r.Stats().flags, 1u);
	const auto k = r.Known();
	CHECK_EQ(k.size(), 1u);
	CHECK(!k[0].fromEarlierSession);
	CHECK_EQ(k[0].flags, 5u);
}

TEST_CASE("Runtime: writes the analysis and known-runaway files, and the next session loads them")
{
	const auto dir = std::filesystem::temp_directory_path() / "rff_stabilization_files_test";
	std::filesystem::remove_all(dir);
	std::filesystem::create_directories(dir);
	const auto c = Config::FromIni(IniDocument::Parse(R"(
[Stabilization]
bEnablePapyrusMonitor = true
sRunawayThrottle = DryRun
)"));
	auto cfg = c;
	cfg.rules.autoLoad = false;
	FakeSink sink;
	FakeScheduler sched;
	FakeForms forms;
	forms.plugins = { "Fallout4.esm" };
	forms.plugins.resize(0x12);
	forms.plugins[0x11] = "SimSettlements2.esm";
	FakeWorld world;
	{
		Runtime rt(cfg);
		rt.Initialize({ &sink, &sched, &forms, &world });
		rt.SetOutputDirectory(dir);
		const std::string msg(kSS2Error);
		for (int s = 0; s < 4; ++s) {
			for (int i = 0; i < 30; ++i) {
				rt.OnVMLog(LogSeverity::Error, msg);
			}
			rt.Throttle().Tick(Clock::now() + std::chrono::seconds(s + 1));
		}
		// The VM-fed errors arrive in real time; flag deterministically for the file test.
		rt.Throttle().Remember({ { "simsettlementsv2:quests:followermanager", GatedEvent::Hit, 1, UnixNow(), false } });
		rt.WriteStabilizationFiles();
		const auto analysis = ReadTextFile(dir / "RuntimeFramework_Analysis.json");
		CHECK(analysis.has_value());
		json::Value v;
		json::ParseError err;
		CHECK(json::Parse(*analysis, v, err));
		CHECK_EQ(static_cast<int>(v["schema"].AsNumber()), kAnalysisSchema);
		CHECK(v["origin"].AsString() == "game");
		CHECK(v["vm"]["errors"].AsNumber() >= 120);
		const auto& scripts = v["scripts"].AsArray();
		CHECK(!scripts.empty());
		CHECK(scripts[0]["script"].AsString() == "simsettlementsv2:quests:followermanager");
		CHECK(scripts[0]["objectForm"].AsString() == "0x110A541D");
		CHECK(scripts[0]["objectFormPlugin"].AsString() == "SimSettlements2.esm");
		CHECK(v["plugins"].AsArray().size() == 1u);
		CHECK(v["plugins"].AsArray()[0]["plugin"].AsString() == "SimSettlements2.esm");
		CHECK(v["runaway"]["mode"].AsString() == "DryRun");
		CHECK(!v["runaway"]["known"].AsArray().empty());
		CHECK(std::filesystem::exists(dir / "RuntimeFramework_Known.json"));
		CHECK(!std::filesystem::exists(dir / "RuntimeFramework_Known.json.tmp"));
	}
	{
		Runtime next(cfg);
		next.Initialize({ &sink, &sched, &forms, &world });
		next.SetOutputDirectory(dir);
		const auto k = next.Throttle().Known();
		CHECK_EQ(k.size(), 1u);
		CHECK(k[0].fromEarlierSession);
		// The last session's analysis is kept aside, not overwritten.
		CHECK(std::filesystem::exists(dir / "RuntimeFramework_Analysis_Previous.json"));
		CHECK(!std::filesystem::exists(dir / "RuntimeFramework_Analysis.json"));
	}
	// Off when the INI says so.
	{
		auto off = cfg;
		off.stabilization.runawayRememberAcrossSessions = false;
		Runtime rt(off);
		rt.Initialize({ &sink, &sched, &forms, &world });
		rt.SetOutputDirectory(dir);
		CHECK(rt.Throttle().Known().empty());
	}
	std::filesystem::remove_all(dir);
}

TEST_CASE("Throttle: flags stay on their own script once the history is full")
{
	RunawayThrottleConfig c;
	c.mode = CoalesceMode::DryRun;
	RunawayThrottle r(c);
	r.Remember({ { "a", GatedEvent::Hit, 1, 0, false }, { "b", GatedEvent::Hit, 1, 0, false } });
	// 20 fights, two scripts flagging together in each: 40 flags, 16 kept.
	const auto t0 = Clock::now();
	for (int fight = 0; fight < 20; ++fight) {
		const auto t = t0 + std::chrono::seconds(fight * 60);
		for (int s = 0; s < 3; ++s) {
			Loop(r, "a", 40, 1, t + std::chrono::seconds(s));
			Loop(r, "b", 15, 1, t + std::chrono::seconds(s));
		}
		for (int s = 3; s < 60; ++s) {
			r.Tick(t + std::chrono::seconds(s));
		}
	}
	CHECK_EQ(r.Stats().flags, 40u);
	const auto flags = r.Flags();
	CHECK_EQ(flags.size(), 16u);  // a stale [active] entry at the front would stop the trimming
	for (const auto& f : flags) {
		CHECK(!f.active);
		CHECK_EQ(f.peakErrorsPerSecond, f.script == "a" ? 40u : 15u);
		CHECK_EQ(f.errorsWhileFlagged, f.script == "a" ? 80u : 30u);
	}
}

TEST_CASE("Throttle: the Alternate A/B adds up over sessions and gives a verdict when there's enough data")
{
	RunawayThrottleConfig c;
	c.mode = CoalesceMode::DryRun;
	c.alternate = true;
	// One session: `fights` fights, one flag each; hits every 100 ms on one target, 5 errors per delivered hit.
	const auto session = [&](RunawayThrottle& r, int fights) {
		const auto t0 = Clock::now();
		for (int fight = 0; fight < fights; ++fight) {
			const auto t = t0 + std::chrono::seconds(fight * 60);
			for (int i = 0; i < 40; ++i) {
				const auto at = t + std::chrono::milliseconds(i * 100);
				if (r.Admit(GatedEvent::Hit, 0x14, true, at)) {
					for (int e = 0; e < 5; ++e) {
						r.OnHandlerError("a", GatedEvent::Hit, at);
					}
				}
			}
			for (int s = 5; s < 60; ++s) {
				r.Tick(t + std::chrono::seconds(s));
			}
		}
	};
	RunawayThrottle one(c);
	one.Remember({ { "a", GatedEvent::Hit, 1, 0, false } });
	session(one, 3);  // DryRun, Enforce, DryRun
	auto ab = one.ABTotals();
	CHECK_EQ(ab.sessions, 1u);
	CHECK_EQ(ab.dryRun.episodes, 2u);
	CHECK_EQ(ab.enforce.episodes, 1u);
	CHECK(ab.Verdict() == ABVerdict::NotEnoughData);
	CHECK(one.Report().find("not enough data yet") != std::string::npos);

	const auto back = ABTotalsFromJson(KnownRunawaysToJson(one.Known(), ab));
	CHECK(back.settings == ab.settings);
	CHECK_EQ(back.dryRun.hits, ab.dryRun.hits);
	CHECK_EQ(back.enforce.errors, ab.enforce.errors);

	RunawayThrottle two(c);
	two.Remember({ { "a", GatedEvent::Hit, 1, 0, false } });
	CHECK(two.RememberAB(back));
	session(two, 1);  // DryRun is ahead, so this one goes to Enforce
	CHECK_EQ(two.ABTotals().enforce.episodes, 2u);
	CHECK_EQ(two.ABTotals().dryRun.episodes, 2u);

	RunawayThrottle three(c);
	three.Remember({ { "a", GatedEvent::Hit, 1, 0, false } });
	CHECK(three.RememberAB(two.ABTotals()));
	session(three, 8);
	ab = three.ABTotals();
	CHECK_EQ(ab.sessions, 3u);
	CHECK(ab.Verdict() == ABVerdict::EnforceHelps);
	CHECK(three.Report().find("A/B over 3 sessions") != std::string::npos);
	CHECK(three.Report().find("Enforce helps") != std::string::npos);

	// Other thresholds: not comparable, start over.
	auto other = c;
	other.errorsPerSecond = 20;
	RunawayThrottle fresh(other);
	CHECK(!fresh.RememberAB(ab));
	CHECK(fresh.ABTotals().Empty());
	// A session on a fixed mode carries the totals along without adding to them.
	auto fixed = c;
	fixed.alternate = false;
	fixed.mode = CoalesceMode::Enforce;
	RunawayThrottle plain(fixed);
	plain.Remember({ { "a", GatedEvent::Hit, 1, 0, false } });
	CHECK(plain.RememberAB(ab));
	session(plain, 2);
	CHECK_EQ(plain.ABTotals().enforce.hits, ab.enforce.hits);
	CHECK_EQ(plain.ABTotals().sessions, 3u);
	// A file from 0.13.0 has no totals.
	CHECK(ABTotalsFromJson(R"({"schema":1,"known":[]})").Empty());
}

TEST_CASE("Throttle: special hits always pass, and count as hits in errors per hit")
{
	RunawayThrottleConfig c;
	c.mode = CoalesceMode::Enforce;
	auto r = RunawayThrottle(c);
	auto t = Clock::now();
	Loop(r, "A", 20, 10, t);
	t += 11s;
	for (int i = 0; i < 10; ++i) {
		CHECK(r.Admit(GatedEvent::Hit, 0xA1, true, t, true));
	}
	// They used none of the target's allowance: normal hits still get theirs.
	CHECK(r.Admit(GatedEvent::Hit, 0xA1, true, t));
	CHECK(r.Report().find("errors per hit (11 hits, 0 held back)") != std::string::npos);
}
