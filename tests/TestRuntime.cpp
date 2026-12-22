#include "Fakes.h"
#include "Test.h"

#include <atomic>
#include <thread>

#include "rff/CApi.h"
#include "rff/Runtime.h"
#include "rff/SelfTest.h"
#include "rff/Status.h"

using namespace rff;
using namespace rfftest;
using namespace std::chrono_literals;

namespace
{
	struct Harness
	{
		Harness(Config c = MakeConfig()) :
			runtime(std::move(c))
		{
			PlatformServices s;
			s.papyrus = &sink;
			s.scheduler = &sched;
			s.forms = &forms;
			s.world = &world;
			runtime.Initialize(s);
			runtime.Start();
		}
		~Harness() { runtime.Shutdown(); }

		static Config MakeConfig()
		{
			Config c;
			c.eventBus.dispatchIntervalMs = 1;
			c.tasks.workerThreads = 2;
			c.rules.autoLoad = false;
			return c;
		}

		template <class P>
		bool Until(P p) { return sched.RunUntil(p, 3000); }

		FakeSink sink;
		FakeScheduler sched;
		FakeForms forms;
		FakeWorld world;
		Runtime runtime;
	};
}

TEST_CASE("Runtime: end-to-end event delivery through threads and main-thread pump")
{
	Harness h;
	h.runtime.Events().Subscribe({ 7, 1 }, EventType::Hit);
	Event e;
	e.type = EventType::Hit;
	e.source = 0x14;
	e.target = 0xBAD;
	e.value = 42.0f;
	h.runtime.Events().Publish(e);
	CHECK(h.Until([&] { return h.sink.Count(DeliveryKind::Event) == 1; }));
	CHECK(h.sink.Snapshot()[0].event.value == 42.0f);
	// Cache observed it too.
	CHECK(h.runtime.ActorCache().Get(0xBAD).value().lastAttacker == 0x14);
	CHECK(h.runtime.Backpressure().SmoothedLatencyMs() >= 0.0f);
}

TEST_CASE("Runtime: one-shot and periodic timers, replace and cancel")
{
	Harness h;
	const Receiver r{ 9, 1 };
	CHECK(h.runtime.StartTimer(r, 0.02f, 1, false));
	CHECK(h.runtime.StartTimer(r, 0.01f, 2, true));
	CHECK(!h.runtime.StartTimer(r, -1.0f, 3, false));
	CHECK(h.Until([&] {
		std::size_t periodic = 0, oneShot = 0;
		for (const auto& d : h.sink.Snapshot()) {
			if (d.kind == DeliveryKind::Timer) {
				(d.id == 2 ? periodic : oneShot)++;
			}
		}
		return periodic >= 3 && oneShot == 1;
	}));
	CHECK(h.runtime.CancelTimer(r, 2));
	CHECK(!h.runtime.CancelTimer(r, 1));  // one-shot already fired and cleaned up
	std::this_thread::sleep_for(30ms);
	h.sched.RunFrame();
	const auto before = h.sink.Count(DeliveryKind::Timer);
	std::this_thread::sleep_for(50ms);
	h.sched.RunFrame();
	CHECK_EQ(h.sink.Count(DeliveryKind::Timer), before);
}

TEST_CASE("Runtime: async actor scan snapshots on main thread and filters on workers")
{
	Harness h;
	h.world.actors = {
		MakeActor(0xA1, 500, 5, true, { 0x100 }),
		MakeActor(0xA2, 100, 8, true, { 0x100, 0x200 }),
		MakeActor(0xA3, 5000, 9, true, { 0x100 }),
		MakeActor(0xA4, 50, 3, false, { 0x100 }),
	};
	h.world.actors[0].dead = true;
	ScanOptions o;
	o.maxDistance = 2000;
	o.requiredKeyword = 0x100;
	o.onlyHostile = true;
	o.includeDead = true;
	const Receiver r{ 5, 1 };
	const auto id = h.runtime.ScanActorsAsync(r, o);
	CHECK(id > 0);
	CHECK(h.Until([&] { return h.sink.Count(DeliveryKind::TaskComplete) == 1; }));
	const auto d = h.sink.Snapshot().back();
	CHECK_EQ(d.id, id);
	const auto res = h.runtime.Results().Get(d.result).value();
	CHECK_EQ(res.size(), 2u);
	CHECK(res[0].AsForm() == 0xA2u);  // nearest first
	CHECK(res[1].AsForm() == 0xA1u);
	CHECK_EQ(h.world.captures, 1);
}

TEST_CASE("Runtime: async keyword filter uses and warms the keyword cache")
{
	Harness h;
	h.world.keywords = { { 1, { 0x50 } }, { 2, { 0x60 } }, { 3, { 0x50, 0x60 } } };
	const Receiver r{ 5, 1 };
	h.runtime.FilterByKeywordAsync(r, { 1, 2, 3 }, 0x50, true);
	CHECK(h.Until([&] { return h.sink.Count(DeliveryKind::TaskComplete) == 1; }));
	auto res = h.runtime.Results().Get(h.sink.Snapshot().back().result).value();
	CHECK_EQ(res.size(), 2u);
	h.runtime.FilterByKeywordAsync(r, { 1, 2, 3 }, 0x50, false);
	CHECK(h.Until([&] { return h.sink.Count(DeliveryKind::TaskComplete) == 2; }));
	res = h.runtime.Results().Get(h.sink.Snapshot().back().result).value();
	CHECK_EQ(res.size(), 1u);
	CHECK_EQ(h.world.keywordLoads, 3);  // second pass fully cached
}

TEST_CASE("Runtime: event-triggered rules gather facts and run actions on main thread")
{
	Harness h;
	h.world.actors = { MakeActor(0xD1, 10, 15, true, { 0x777 }) };
	std::atomic<int> granted{ 0 };
	std::atomic<FormID> grantedTo{ 0 };
	const auto mainThread = std::this_thread::get_id();
	std::atomic<bool> ranOnMain{ false };
	h.runtime.Actions().Register("Grant", [&](const RuleActionContext& c) {
		ranOnMain = std::this_thread::get_id() == mainThread;
		grantedTo = c.subject;
		granted.fetch_add(c.action.Param("n", c.facts).AsInt());
		return true;
	});
	const auto rep = h.runtime.LoadRulesJson(R"([{
		"id": "death.bonus", "trigger": "Death",
		"when": [ { "fact": "subject.level", "op": ">=", "value": 10 },
		          { "fact": "subject.keywords", "op": "contains", "value": "Fallout4.esm|0x000777" },
		          { "fact": "player.level", "op": ">", "value": 1 } ],
		"then": [ { "action": "Grant", "n": 2 }, { "action": "AddData", "namespace": "Stats", "map": "Kills", "key": "elite" } ]
	}])", "test");
	CHECK_EQ(rep.added, 1u);
	Event e;
	e.type = EventType::Death;
	e.source = 0x14;
	e.target = 0xD1;
	h.runtime.Events().Publish(e);
	CHECK(h.Until([&] { return granted.load() == 2; }));
	CHECK(ranOnMain.load());
	CHECK(grantedTo.load() == 0xD1u);
	CHECK(h.runtime.Data().MapGet("Stats", "Kills", "elite") == Value(1));
}

TEST_CASE("Runtime: rule Callback action and synchronous evaluation")
{
	Harness h;
	h.runtime.LoadRulesJson(R"([{ "id": "cb", "domain": "quests", "then": [ { "action": "Callback", "tag": "hello", "count": 4 } ] }])", "t");
	const Receiver r{ 77, 1 };
	h.runtime.RegisterRuleCallback(r, "Quests");
	CHECK_EQ(h.runtime.EvaluateRulesNow("quests", 0x14, 0, true), 1);
	CHECK(h.Until([&] { return h.sink.Count(DeliveryKind::Rule) == 1; }));
	const auto d = h.sink.Snapshot().back();
	CHECK(d.tag == "hello" && d.event.count == 4 && d.event.source == 0x14u);
}

TEST_CASE("Runtime: save, revert and load restore per-save state")
{
	Harness h;
	h.runtime.Events().Subscribe({ 0x10, 1 }, EventType::Hit);
	h.runtime.Data().MapSet("Mod", "M", "k", Value(5));
	h.runtime.RegisterRuleCallback({ 0x20, 1 }, "loot");
	const auto subs = h.runtime.SaveRecord(kRecordSubscriptions);
	const auto data = h.runtime.SaveRecord(kRecordData);
	const auto cbs = h.runtime.SaveRecord(kRecordRuleCallbacks);

	h.runtime.OnRevert();
	CHECK_EQ(h.runtime.Events().SubscriptionCount(), 0u);
	CHECK_EQ(h.runtime.Data().ContainerCount(), 0u);

	auto same = [](FormID id) -> std::optional<FormID> { return id; };
	auto sameH = [](VMHandle v) -> std::optional<VMHandle> { return v; };
	CHECK(h.runtime.LoadRecord(kRecordSubscriptions, kRecordVersion, subs, same, sameH));
	CHECK(h.runtime.LoadRecord(kRecordData, kRecordVersion, data, same, sameH));
	CHECK(h.runtime.LoadRecord(kRecordRuleCallbacks, kRecordVersion, cbs, same, sameH));
	CHECK(!h.runtime.LoadRecord(kRecordData, 99, data, same, sameH));
	CHECK_EQ(h.runtime.Events().SubscriptionCount(), 1u);
	CHECK(h.runtime.Data().MapGet("Mod", "M", "k") == Value(5));

	// Game-loaded announcement reaches custom-event subscribers.
	EventFilter f;
	f.customName = "RFF_GameLoaded";
	h.runtime.Events().Subscribe({ 0x30, 1 }, EventType::Custom, f);
	h.runtime.OnPostLoadGame();
	CHECK(h.Until([&] { return h.sink.Count(DeliveryKind::Event) == 1; }));
	CHECK(h.runtime.DiagnosticsReport().find("subscriptions: 2") != std::string::npos);
}

TEST_CASE("C API: events, observers, tasks, rules, data")
{
	Harness h;
	SetApiRuntime(&h.runtime);
	const RFF_API_V1* api = GetApi();
	CHECK_EQ(api->apiVersion, static_cast<uint32_t>(RFF_API_VERSION));
	CHECK(api->size == sizeof(RFF_API_V1));

	static std::atomic<int> seen{ 0 };
	const auto obs = api->AddObserver([](const RFF_Event* e, void*) {
		if (e->type == RFF_EVENT_CUSTOM && e->custom && std::string(e->custom) == "MX_Merge") {
			seen.fetch_add(e->count);
		}
	}, nullptr);
	CHECK(obs != 0);
	CHECK(api->PublishCustomEvent("MX_Merge", 0, 0, 0, 0, 3));
	CHECK(!api->PublishEvent(999, 0, 0, 0, 0, 0));

	static std::atomic<int> taskRuns{ 0 };
	api->SubmitTask([](RFF_TaskId, void*) { taskRuns.fetch_add(1); }, nullptr, 1);

	static std::atomic<int> actionRuns{ 0 };
	api->RegisterAction("MxAction", [](const RFF_ActionCall* call, void*) -> int {
		char buf[32];
		const auto len = GetApi()->ActionParamString(call->opaque, "label", buf, sizeof buf);
		if (len == 5 && std::string(buf) == "hello" && GetApi()->ActionParamInt(call->opaque, "n", 0) == 7) {
			actionRuns.fetch_add(1);
		}
		return 1;
	}, nullptr);
	CHECK_EQ(api->LoadRulesJson(R"([{ "id": "mx", "domain": "mx", "then": [ { "action": "MxAction", "label": "hello", "n": 7 } ] }])", "mx", nullptr), 1);
	CHECK_EQ(api->LoadRulesJson("{ broken", "mx2", nullptr), -1);
	h.runtime.EvaluateRulesNow("mx", 0, 0, true);

	api->MapSetInt("MX", "Cfg", "x", 11);
	CHECK_EQ(api->MapGetInt("MX", "Cfg", "x", 0), 11);
	CHECK(api->SetAddForm("MX", "S", 0x14));
	CHECK(api->SetHasForm("MX", "S", 0x14));
	CHECK_EQ(api->IsActorInCombat(0x999), -1);

	CHECK(h.Until([&] { return seen.load() == 3 && taskRuns.load() == 1; }));
	CHECK_EQ(actionRuns.load(), 1);
	api->RemoveObserver(obs);
	SetApiRuntime(nullptr);
	CHECK(!api->PublishCustomEvent("x", 0, 0, 0, 0, 0));
}

TEST_CASE("SelfTest: passes against a healthy (fake) game and reports host checks")
{
	Harness h;
	auto player = MakeActor(0x14, 0, 12, false, { 0x13794 });
	player.isPlayer = true;
	player.race = 0x13746;
	h.world.actors = { player, MakeActor(0xA1, 300, 4, true) };
	h.world.inventories[0x14] = { { 0xF, 120 } };
	h.runtime.OnDataLoaded();  // marks ready (autoLoad is off in the harness)

	std::optional<SelfTestReport> report;
	std::vector<SelfTestCheck> extra{
		{ "host check ok", [](std::string& d) { d = "fine"; return true; } },
		{ "host check throws", [](std::string&) -> bool { throw std::runtime_error("boom"); } },
	};
	RunSelfTest(h.runtime, extra, [&](const SelfTestReport& r) { report = r; });
	CHECK(h.Until([&] { return report.has_value(); }));
	for (const auto& i : report->items) {
		if (!i.ok && i.name != "host check throws") {
			std::cout << "         unexpected FAIL: " << i.name << ": " << i.detail << "\n";
		}
	}
	CHECK_EQ(report->items.size() - report->Passed(), 1u);  // only the throwing host check fails
	CHECK(report->Format().find("[FAIL] host check throws: threw: boom") != std::string::npos);
	CHECK(report->Summary().find("passed") != std::string::npos);
	// The self-test cleans up after itself.
	CHECK(h.runtime.Rules().Find("rff.selftest") == nullptr);
}

TEST_CASE("SelfTest: reports failures when the game side is broken")
{
	Harness h;  // no actors at all: player snapshot and scan must fail
	h.forms.plugins = { "SomethingElse.esm" };
	std::optional<SelfTestReport> report;
	RunSelfTest(h.runtime, {}, [&](const SelfTestReport& r) { report = r; });
	CHECK(h.Until([&] { return report.has_value(); }));
	CHECK(!report->AllPassed());
	const auto text = report->Format();
	CHECK(text.find("[FAIL] runtime ready") != std::string::npos);
	CHECK(text.find("[FAIL] player snapshot") != std::string::npos);
	CHECK(text.find("[FAIL] load order lookup") != std::string::npos);
	CHECK(text.find("[PASS] event bus round trip") != std::string::npos);
}

TEST_CASE("SelfTest: no loaded actors is a pass before the player is in a cell (new game intro)")
{
	Harness h;
	h.runtime.OnDataLoaded();
	for (const rff::FormID cell : { rff::FormID{ 0 }, rff::FormID{ 0x1F2A3 } }) {
		h.world.cell = cell;
		h.world.actors.clear();  // the scan finds nothing either way
		std::optional<SelfTestReport> report;
		RunSelfTest(h.runtime, {}, [&](const SelfTestReport& r) { report = r; });
		CHECK(h.Until([&] { return report.has_value(); }));
		const auto text = report->Format();
		if (cell == 0) {
			CHECK(text.find("[PASS] loaded actor scan: 0 loaded actors (player not in a cell yet") != std::string::npos);
		} else {
			CHECK(text.find("[FAIL] loaded actor scan: 0 loaded actors") != std::string::npos);
		}
	}
}

TEST_CASE("Status: indicator text and health levels")
{
	Harness h;
	Config::Indicator cfg;
	StatusTracker tracker(cfg);
	auto t0 = Clock::now();
	auto s = tracker.Update(h.runtime, t0);
	CHECK(s.level == HealthLevel::Warn);  // not ready yet
	CHECK(s.text.starts_with(std::string("RFF ") + kVersionString + " | STARTING"));

	h.runtime.OnDataLoaded();
	for (int i = 0; i < 50; ++i) {
		h.runtime.PostCustomEvent("tick", 0, 0, 0, 0, 0);
	}
	CHECK(h.Until([&] { return h.runtime.LastEvent().name == "tick"; }));  // observed on the dispatcher thread
	s = tracker.Update(h.runtime, t0 + std::chrono::seconds(1));
	CHECK(s.level == HealthLevel::Ok);
	CHECK(s.color == cfg.colorOk);
	CHECK(s.text.find("| OK | Normal | 50 ev/s") != std::string::npos);
	CHECK(s.text.find("test") == std::string::npos);  // self-test never ran

	h.runtime.RecordSelfTest(13, 14);
	s = tracker.Update(h.runtime, t0 + std::chrono::seconds(2));
	CHECK(s.level == HealthLevel::Warn && s.color == cfg.colorWarn);
	CHECK(s.text.find("CHECK LOG") != std::string::npos && s.text.find("test 13/14") != std::string::npos);

	h.runtime.RecordSelfTest(14, 14);
	h.runtime.Backpressure().ForceLevel(LoadLevel::Critical);
	s = tracker.Update(h.runtime, t0 + std::chrono::seconds(3));
	CHECK(s.level == HealthLevel::Error && s.color == cfg.colorError);
	CHECK(s.text.find("OVERLOADED | Critical") != std::string::npos);
	h.runtime.Backpressure().ForceLevel(std::nullopt);

	CHECK(s.text.find("| last tick") != std::string::npos);  // the 50 posted events

	cfg.showLoad = cfg.showEventRate = cfg.showSelfTest = cfg.showLastEvent = false;
	StatusTracker minimal(cfg);
	CHECK(minimal.Update(h.runtime, t0).text == std::string("RFF ") + kVersionString + " | OK");
}

TEST_CASE("Config: indicator section parses, clamps and validates")
{
	const auto c = Config::FromIni(IniDocument::Parse(R"(
[Indicator]
bEnabled = false
sPosition = BottomLeft
iFontSize = 200
iColorOk = 0x00FF00
fOpacity = 3
iUpdateMs = 5
bNotifyOnLoad = false
)"));
	CHECK(!c.indicator.enabled);
	CHECK(c.indicator.position == "BottomLeft");
	CHECK_EQ(c.indicator.fontSize, 72);
	CHECK_EQ(c.indicator.colorOk, 0x00FF00u);
	CHECK_NEAR(c.indicator.opacity, 1.0, 1e-6);
	CHECK_EQ(c.indicator.updateMs, 100u);
	CHECK(!c.indicator.notifyOnLoad);
	const auto bad = Config::FromIni(IniDocument::Parse("[Indicator]\nsPosition = Middle\n"));
	CHECK(bad.indicator.position == "TopRight");
	// The shipped INI must parse to the documented defaults.
	const auto shipped = Config::Load(std::string(RFF_SOURCE_DIR) + "/config/RuntimeFramework.ini");
	CHECK(shipped.indicator.enabled && shipped.indicator.position == "TopRight");
	CHECK(shipped.general.selfTestOnLoad);
}

TEST_CASE("Debug: trace list parsing")
{
	std::vector<std::string> unknown;
	auto t = Runtime::ParseTraceList(" Hit , OnDeath,bogus,", &unknown);
	CHECK(t[static_cast<std::size_t>(EventType::Hit)] && t[static_cast<std::size_t>(EventType::Death)]);
	CHECK(!t[static_cast<std::size_t>(EventType::Equip)]);
	CHECK(unknown == std::vector<std::string>{ "bogus" });
	t = Runtime::ParseTraceList("all");
	CHECK(std::all_of(t.begin(), t.end(), [](bool b) { return b; }));
}

TEST_CASE("Debug: event trace writes rate-limited log lines")
{
	std::mutex m;
	std::vector<std::string> lines;
	log::SetSink([&](log::Level, std::string_view msg) {
		std::lock_guard l(m);
		lines.emplace_back(msg);
	});
	{
		auto c = Harness::MakeConfig();
		c.debug.traceEvents = "Hit";
		c.debug.traceMaxPerSecond = 3;
		Harness h(c);
		for (int i = 0; i < 10; ++i) {
			Event e;
			e.type = EventType::Hit;
			e.source = 0x14;
			e.target = static_cast<FormID>(i + 1);
			h.runtime.Events().Publish(e);
		}
		Event d;
		d.type = EventType::Death;  // not traced
		h.runtime.Events().Publish(d);
		CHECK(h.Until([&] { return h.runtime.LastEvent().name == "Death"; }));
	}
	log::SetSink([](log::Level, std::string_view) {});
	std::size_t traced = 0;
	for (const auto& l : lines) {
		if (l.starts_with("Trace: Hit")) {
			++traced;
			CHECK(l.find("source=0x00000014") != std::string::npos);
		}
		CHECK(!l.starts_with("Trace: Death"));
	}
	CHECK_EQ(traced, 3u);  // burst capped at iTraceMaxPerSecond
}

TEST_CASE("Debug: disabling Papyrus delivery keeps caches fed and registrations alive")
{
	auto c = Harness::MakeConfig();
	c.debug.enablePapyrusDelivery = false;
	Harness h(c);
	h.runtime.Events().Subscribe({ 7, 1 }, EventType::Hit);
	Event e;
	e.type = EventType::Hit;
	e.source = 0x14;
	e.target = 0xBAD;
	h.runtime.Events().Publish(e);
	CHECK(h.Until([&] { return h.runtime.ActorCache().Get(0xBAD).has_value() && h.runtime.Events().GetStats().outbound == 0; }));
	for (int i = 0; i < 20; ++i) {
		h.sched.RunFrame();
	}
	CHECK_EQ(h.sink.Snapshot().size(), 0u);
	CHECK_EQ(h.runtime.Events().SubscriptionCount(), 1u);
	CHECK_EQ(h.runtime.Events().GetStats().quarantined, 0u);
}

TEST_CASE("Config: debug section")
{
	const auto c = Config::FromIni(IniDocument::Parse(R"(
[Debug]
bEnableEventSinks = false
bEnablePollers = 0
bEnablePapyrusDelivery = off
sTraceEvents = Hit, Death
iTraceMaxPerSecond = 0
[Indicator]
bShowLastEvent = false
)"));
	CHECK(!c.debug.enableEventSinks && !c.debug.enablePollers && !c.debug.enablePapyrusDelivery);
	CHECK(c.debug.traceEvents == "Hit, Death");
	CHECK_EQ(c.debug.traceMaxPerSecond, 1u);
	CHECK(!c.indicator.showLastEvent);
	const auto d = Config::FromIni(IniDocument::Parse(""));
	CHECK(d.debug.enableEventSinks && d.debug.enablePollers && d.debug.enablePapyrusDelivery && d.debug.traceEvents.empty());
}

TEST_CASE("Runtime: a keyed main-thread job is queued once, and again after a revert drops it (pollers)")
{
	Harness h;
	static const int key = 0;
	std::atomic<int> ran{ 0 };
	const auto poll = [&ran] { ++ran; };
	CHECK(h.runtime.RunOnMainThreadOnce(&key, poll));
	CHECK(!h.runtime.RunOnMainThreadOnce(&key, poll));  // still waiting
	h.runtime.OnRevert();                               // loading a save clears the queue
	h.sched.RunFrame();
	CHECK_EQ(ran.load(), 0);
	CHECK(h.runtime.RunOnMainThreadOnce(&key, poll));  // stuck for the session before 0.15.0
	CHECK(h.Until([&] { return ran.load() == 1; }));
	CHECK(h.runtime.RunOnMainThreadOnce(&key, poll));
	CHECK(h.Until([&] { return ran.load() == 2; }));
}

TEST_CASE("Runtime: a main-thread job that throws doesn't stop the ones after it")
{
	Harness h;
	std::atomic<bool> after{ false };
	h.runtime.RunOnMainThread([] { throw std::runtime_error("x"); });
	h.runtime.RunOnMainThread([] { throw 1; });
	h.runtime.RunOnMainThread([&] { after = true; });
	CHECK(h.Until([&] { return after.load(); }));
}

TEST_CASE("Runtime: a stack dump is reported once however many threads log it")
{
	std::atomic<int> dumps{ 0 };
	auto c = Harness::MakeConfig();
	c.stabilization.enableMonitor = true;
	Harness h(c);
	log::SetSink([&](log::Level, std::string_view msg) {
		if (msg.find("Papyrus stack dump detected") != std::string_view::npos) {
			++dumps;
		}
	});
	std::vector<std::thread> threads;
	for (int i = 0; i < 8; ++i) {
		threads.emplace_back([&] {
			for (int k = 0; k < 50; ++k) {
				h.runtime.OnVMLog(LogSeverity::Warning, "Count of running stacks is over our warning threshold, dumping stacks:");
			}
		});
	}
	for (auto& t : threads) {
		t.join();
	}
	log::SetSink([](log::Level, std::string_view) {});
	CHECK_EQ(dumps.load(), 1);
}

TEST_CASE("Runtime: a one-shot timer restarted as it fires can still be cancelled")
{
	Harness h;
	const Receiver r{ 7, 1 };
	int lost = 0;
	for (int round = 0; round < 40; ++round) {
		// 300 timers come due together (10 ms is the shortest delay), then all are
		// restarted while the workers are busy firing them.
		for (int id = 0; id < 300; ++id) {
			h.runtime.StartTimer(r, 0.01f, id, false);
		}
		std::this_thread::sleep_for(std::chrono::microseconds(9700));
		for (int id = 0; id < 300; ++id) {
			h.runtime.StartTimer(r, 30.0f, id, false);
		}
		std::this_thread::sleep_for(2ms);
		for (int id = 0; id < 300; ++id) {
			lost += h.runtime.CancelTimer(r, id) ? 0 : 1;
		}
	}
	CHECK_EQ(lost, 0);
}

TEST_CASE("Config: BOM, empty values, report interval and typos in modes")
{
	std::vector<std::string> warnings;
	log::SetSink([&](log::Level l, std::string_view msg) {
		if (l == log::Level::Warn) {
			warnings.emplace_back(msg);
		}
	});
	const auto c = Config::FromIni(IniDocument::Parse("\xEF\xBB\xBF[Stabilization]\nbEnablePapyrusMonitor = treu\niReportIntervalSeconds = 5\n"
													  "sRunawayThrottle = Alternat\nsHitCoalescing = DryRun\nsRunawayExcludeScripts = ; none\n"));
	log::SetSink([](log::Level, std::string_view) {});
	CHECK_EQ(c.stabilization.reportIntervalSeconds, 10u);  // the section after a BOM is read; 1-9 used to mean never
	CHECK(c.stabilization.runawayExcludeScripts.empty());
	CHECK_EQ(warnings.size(), 2u);
	CHECK(warnings.size() == 2 && warnings[0].find("treu") != std::string::npos && warnings[1].find("Alternat") != std::string::npos);
}
