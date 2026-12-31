#include "rff/Runtime.h"

#include <algorithm>
#include <cmath>
#include <format>

#include "rff/Analysis.h"
#include "rff/Log.h"
#include "rff/Serialization.h"

namespace rff
{
	namespace
	{
		constexpr float kTriggerRatePerType = 60.0f;  // rule trigger evaluations / second / event type
		constexpr float kTriggerBurst = 120.0f;

		std::pair<VMHandle, std::uint32_t> TimerKey(const Receiver& r) { return { r.handle, r.script }; }

		std::vector<std::string> IgnoreList(std::string_view list)
		{
			std::vector<std::string> out;
			for (auto part : Split(list, ',')) {
				part = Trim(part);
				if (!part.empty()) {
					out.emplace_back(part);
				}
			}
			return out;
		}

	}

	RunawayThrottleConfig ThrottleConfigFrom(const Config::Stabilization& st)
	{
		RunawayThrottleConfig c;
		c.alternate = IEquals(Trim(st.runawayThrottle), "Alternate");
		c.mode = c.alternate ? CoalesceMode::DryRun : ParseCoalesceMode(st.runawayThrottle, CoalesceMode::Off);
		c.errorsPerSecond = st.runawayErrorsPerSecond;
		c.sustain = std::chrono::seconds(st.runawaySustainSeconds);
		c.clear = std::chrono::seconds(st.runawayClearSeconds);
		c.perTargetPerSecond = st.runawayTargetRate;
		c.reflagKnown = st.runawayReflagKnown;
		c.excludeScripts = IgnoreList(st.runawayExcludeScripts);
		return c;
	}

	PapyrusMonitorConfig MonitorConfigFrom(const Config::Stabilization& st)
	{
		return PapyrusMonitorConfig{ st.elevatedSuspended, st.criticalSuspended, 512, st.errorFloodPerSecond, IgnoreList(st.ignoreErrorScripts),
			st.useGameLimits };
	}

	static BacklogReliefConfig ReliefConfigFrom(const Config::Stabilization& st)
	{
		BacklogReliefConfig c;
		c.alternate = IEquals(Trim(st.backlogRelief), "Alternate");
		c.mode = c.alternate ? CoalesceMode::Enforce : ParseCoalesceMode(st.backlogRelief, CoalesceMode::Off);
		c.updateBudgetMs = st.reliefUpdateBudgetMs;
		c.taskletBudgetMs = st.reliefTaskletBudgetMs;
		c.maxBoost = std::chrono::seconds(st.reliefMaxSeconds);
		return c;
	}

	Runtime::Runtime(Config config) :
		_config(std::move(config)),
		_monitor(MonitorConfigFrom(_config.stabilization)),
		_storms(StormDetectorConfig{ _config.stabilization.stormThreshold }),
		_relief(ReliefConfigFrom(_config.stabilization)),
		_throttle(ThrottleConfigFrom(_config.stabilization))
	{
		_backpressure = std::make_unique<BackpressureMonitor>(_config.safety.elevatedLatencyMs, _config.safety.criticalLatencyMs);
		_aux = std::make_unique<AuxStore>(_config.eventBus.auxSlots);
		_bus = std::make_unique<EventBus>(_config, _profiler, *_backpressure);
		_tasks = std::make_unique<TaskManager>(_config.tasks.workerThreads);
		_results = std::make_unique<ResultStore>(_config.tasks.maxResultSets, std::chrono::seconds(_config.tasks.resultTtlSeconds));
		for (auto& b : _triggerBuckets) {
			b.Configure(kTriggerRatePerType, kTriggerBurst);
		}
		_magicGate = std::make_unique<CoalescingGate>(MagicGateConfig(false));
		_hitGate = std::make_unique<CoalescingGate>(HitGateConfig(false));
		{
			const auto& st = _config.stabilization;
			AnimationGateConfig g;
			g.mode = ParseCoalesceMode(st.animationCoalescing, CoalesceMode::Off);
			g.window = std::chrono::milliseconds(st.coalesceWindowMs);
			g.onlyUnderLoad = !IEquals(Trim(st.coalesceWhen), "Always");
			for (const auto part : Split(st.animationCoalesceExcludeEvents, ',')) {
				if (const auto name = Trim(part); !name.empty()) {
					g.excludedEvents.emplace_back(name);
				}
			}
			_animationGate = std::make_unique<AnimationGate>(std::move(g));
		}
	}

	bool Runtime::VMUnderLoad() const noexcept { return _monitor.Level() != LoadLevel::Normal; }

	std::vector<FormID> Runtime::ResolveFormList(std::string_view list, std::string_view key)
	{
		std::vector<FormID> out;
		RuleLoader parser(_rules, _services.forms);
		for (auto part : Split(list, ',')) {
			part = Trim(part);
			if (part.empty()) {
				continue;
			}
			std::string err;
			const auto v = parser.ParseScalar(part, &err);
			if (v && v->GetKind() == Value::Kind::Form) {
				out.push_back(v->AsForm());
			} else {
				log::warn("Config: [Stabilization] {}: '{}' is not a loaded form ({})", key, part, err);
			}
		}
		return out;
	}

	CoalescingGateConfig Runtime::HitGateConfig(bool resolveExclusions)
	{
		CoalescingGateConfig g;
		const auto& st = _config.stabilization;
		g.mode = ParseCoalesceMode(st.hitCoalescing, CoalesceMode::Off);
		g.window = std::chrono::milliseconds(st.coalesceWindowMs);
		g.onlyUnderLoad = !IEquals(Trim(st.coalesceWhen), "Always");
		g.label = "OnHit";
		g.keyNoun = "source";
		if (resolveExclusions && !st.hitCoalesceExcludeSources.empty()) {
			g.excludedEffects = ResolveFormList(st.hitCoalesceExcludeSources, "sHitCoalesceExcludeSources");
		}
		return g;
	}

	CoalescingGateConfig Runtime::MagicGateConfig(bool resolveExclusions)
	{
		CoalescingGateConfig g;
		const auto& st = _config.stabilization;
		g.mode = ParseCoalesceMode(st.magicEffectCoalescing, CoalesceMode::Off);
		g.window = std::chrono::milliseconds(st.coalesceWindowMs);
		g.onlyUnderLoad = !IEquals(Trim(st.coalesceWhen), "Always");
		if (resolveExclusions && !st.coalesceExcludeEffects.empty()) {
			g.excludedEffects = ResolveFormList(st.coalesceExcludeEffects, "sCoalesceExcludeEffects");
		}
		return g;
	}

	Runtime::~Runtime() { Shutdown(); }

	// ============================================================== lifecycle

	void Runtime::Initialize(const PlatformServices& services)
	{
		_services = services;
		log::SetLevel(_config.general.logLevel);
		log::info("Runtime Framework {} initializing (API v{})", kVersionString, kApiVersion);
		if (!_services.papyrus || !_services.scheduler) {
			log::error("Runtime: platform is missing the Papyrus sink or main-thread scheduler; events will not be delivered");
		}
		RegisterCoreActions();
		InstallObservers();
	}

	void Runtime::Start()
	{
		if (_started) {
			return;
		}
		_started = true;
		_tasks->Start();
		_bus->Start([this] {
			if (_services.scheduler) {
				_services.scheduler->Post([this] {
					_bus->NotePumpStarted();
					Pump();
				});
			}
		});
		_maintenanceTask = _tasks->SchedulePeriodic(std::chrono::seconds(10), [this](TaskContext&) {
			// The writer flushes on warnings, or on the next line after 5 s. A burst of
			// info lines followed by silence (a report, then a crash) stayed buffered:
			// in-game, a crash lost the last 5 minutes. Flush here too.
			log::Flush();
			if (const auto n = _results->Expire()) {
				log::debug("Runtime: expired {} unreleased task results", n);
			}
			static int ticks = 0;
			++ticks;
			if (_config.general.enableProfiling && ticks % 6 == 0) {
				LogDiagnostics();
			}
			if (_config.stabilization.enableMonitor) {
				_storms.Tick(Clock::now());
				_monitor.Tick(Clock::now());
				// Stats events may stop while the VM is idle; make sure a boost still ends.
				ApplyRelief(_relief.Observe(_monitor.Level(), _monitor.Stats().running, Clock::now()));
				_throttle.Tick(Clock::now());
			}
			if (_config.stabilization.enableMonitor) {
				// Known runaways as soon as they change (a crash must not lose one); analysis every 60 s.
				WriteStabilizationFiles(ticks % 6 == 0);
			}
			// The profiling report already includes the stabilization section; don't log it twice.
			const bool profilingNow = _config.general.enableProfiling && ticks % 6 == 0;
			const auto every = _config.stabilization.reportIntervalSeconds / 10;
			if (_config.stabilization.enableMonitor && every > 0 && ticks % static_cast<int>(every) == 0 && !profilingNow &&
				(_monitor.ConsumeActivity() | _storms.ConsumeActivity())) {
				const auto report = StabilizationReport();
				for (auto line : Split(report, '\n')) {
					if (!line.empty()) {
						log::info("Stabilization: {}", line);
					}
				}
			}
		}, TaskPriority::Low);
		log::info("Runtime: started");
	}

	void Runtime::Shutdown()
	{
		if (!_started) {
			return;
		}
		_started = false;
		_ready = false;
		_bus->Stop();
		_tasks->Stop();
		if (_config.stabilization.enableMonitor) {
			WriteStabilizationFiles();
		}
		log::info("Runtime: shut down");
		log::Flush();
	}

	void Runtime::OnDataLoaded()
	{
		// Exclusions name forms, which only resolve once plugins are loaded.
		_magicGate = std::make_unique<CoalescingGate>(MagicGateConfig(true));
		_hitGate = std::make_unique<CoalescingGate>(HitGateConfig(true));
		{
			const auto& st = _config.stabilization;
			const bool anyGate = _magicGate->Mode() != CoalesceMode::Off || _hitGate->Mode() != CoalesceMode::Off ||
								 _animationGate->Mode() != CoalesceMode::Off;
			if (anyGate && _magicGate->OnlyUnderLoad() && !st.enableMonitor) {
				log::warn("Config: [Stabilization] sCoalesceWhen = UnderLoad needs bEnablePapyrusMonitor = true to know the VM load; "
						  "without it coalescing never acts (DryRun still counts repeats)");
			}
		}
		if (_config.rules.autoLoad) {
			const auto r = ReloadRuleFiles();
			log::info("Runtime: rule files loaded: {}", r.Summary());
		}
		log::info("Runtime: {} rule actions available: {}", _actions.Names().size(), [&] {
			std::string s;
			for (const auto& n : _actions.Names()) {
				s += (s.empty() ? "" : ", ") + n;
			}
			return s;
		}());
		_ready = true;
	}

	void Runtime::OnNewGame()
	{
		OnRevert();
		log::info("Runtime: new game");
	}

	void Runtime::OnRevert()
	{
		// Per-save state only: rule files, caches of immutable base data survive.
		_bus->ResetInFlight();
		_bus->ClearSubscriptions();
		{
			std::lock_guard lock(_timerMutex);
			for (auto& [h, timers] : _timers) {
				for (auto& [id, task] : timers) {
					_tasks->Cancel(task);
				}
			}
			_timers.clear();
		}
		{
			std::lock_guard lock(_ruleCbMutex);
			_ruleCallbacks.clear();
		}
		_data.Reset();
		_results->Clear();
		_actorCache.Clear();
		_inventory.Clear();
		{
			std::lock_guard lock(_mainMutex);
			_mainJobs.clear();
		}
	}

	void Runtime::OnPostLoadGame()
	{
		// Lets scripts re-arm timers (which are intentionally not saved) in one place.
		PostCustomEvent("RFF_GameLoaded", 0, 0, 0, 0.0f, kVersionInt);
		log::info("Runtime: game loaded ({} subscriptions, {} containers)", _bus->SubscriptionCount(), _data.ContainerCount());
	}

	// ============================================================ main thread

	void Runtime::RunOnMainThread(std::function<void()> fn) { RunOnMainThreadOnce(nullptr, std::move(fn)); }

	bool Runtime::RunOnMainThreadOnce(const void* key, std::function<void()> fn)
	{
		{
			std::lock_guard lock(_mainMutex);
			// Ask the queue itself, not a separate flag: OnRevert clears the queue, and
			// a flag left set by a cleared job blocked the pollers for the whole session.
			if (key && std::any_of(_mainJobs.begin(), _mainJobs.end(), [key](const MainJob& j) { return j.key == key; })) {
				return false;
			}
			_mainJobs.push_back({ key, std::move(fn) });
		}
		if (_services.scheduler && !_mainWakePending.exchange(true)) {
			_services.scheduler->Post([this] { Pump(); });
		}
		return true;
	}

	void Runtime::RunMainThreadJobs()
	{
		_mainWakePending.store(false);
		std::vector<MainJob> jobs;
		{
			std::lock_guard lock(_mainMutex);
			jobs.swap(_mainJobs);
		}
		for (auto& j : jobs) {
			try {
				j.fn();
			} catch (const std::exception& ex) {
				log::error("Runtime: main-thread job threw: {}", ex.what());
			} catch (...) {
				log::error("Runtime: main-thread job threw a non-standard exception");
			}
		}
	}

	namespace
	{
		// [Debug] bEnablePapyrusDelivery = false: deliveries are drained but never
		// reach the VM. Skipped (not Failed), so no registration is quarantined.
		struct NullSink final : IPapyrusSink
		{
			DeliveryResult Deliver(const Delivery&) override { return DeliveryResult::Skipped; }
		};
	}

	void Runtime::Pump()
	{
		RunMainThreadJobs();
		if (!_config.debug.enablePapyrusDelivery) {
			static NullSink null;
			_bus->Pump(null);
		} else if (_services.papyrus) {
			_bus->Pump(*_services.papyrus);
		}
	}

	// ============================================================= observers

	std::array<bool, kEventTypeCount> Runtime::ParseTraceList(std::string_view list, std::vector<std::string>* unknown)
	{
		std::array<bool, kEventTypeCount> out{};
		for (auto part : Split(list, ',')) {
			part = Trim(part);
			if (part.empty()) {
				continue;
			}
			if (IEquals(part, "All")) {
				out.fill(true);
			} else if (const auto t = ParseEventType(part)) {
				out[static_cast<std::size_t>(*t)] = true;
			} else if (unknown) {
				unknown->emplace_back(part);
			}
		}
		return out;
	}

	Runtime::LastEventInfo Runtime::LastEvent() const
	{
		LastEventInfo info;
		const auto t = _lastEventType.load(std::memory_order_relaxed);
		if (t == 0) {
			return info;
		}
		const auto type = static_cast<EventType>(t - 1);
		info.name = type == EventType::Custom ? _bus->CustomName(_lastEventCustom.load(std::memory_order_relaxed))
		                                      : std::string(EventTypeName(type));
		info.when = TimePoint(Duration(_lastEventTicks.load(std::memory_order_relaxed)));
		return info;
	}

	void Runtime::TraceEvent(const Event& e)
	{
		// Dispatcher thread only.
		if (!_trace[static_cast<std::size_t>(e.type)]) {
			return;
		}
		if (!_traceBucket.TryConsume(Clock::now())) {
			++_traceSuppressed;
			return;
		}
		std::string suppressed;
		if (_traceSuppressed) {
			suppressed = std::format(" (+{} not shown, iTraceMaxPerSecond)", _traceSuppressed);
			_traceSuppressed = 0;
		}
		const auto name = e.type == EventType::Custom ? _bus->CustomName(e.custom) : std::string(EventTypeName(e.type));
		log::info("Trace: {} source={:#010x} target={:#010x} object={:#010x} value={} count={}{}", name, e.source, e.target, e.object,
			e.value, e.count, suppressed);
	}

	void Runtime::InstallObservers()
	{
		_bus->AddObserver([this](const Event& e) {
			if (e.type == EventType::FormDeleted) {
				// A deleted reference must never be served from a cache again.
				_actorCache.Forget(e.object);
				_inventory.Untrack(e.object);
			}
			_actorCache.Observe(e);
			_inventory.Observe(e);
			_lastEventCustom.store(e.custom, std::memory_order_relaxed);
			_lastEventTicks.store((e.timestamp == TimePoint{} ? Clock::now() : e.timestamp).time_since_epoch().count(), std::memory_order_relaxed);
			_lastEventType.store(static_cast<std::uint32_t>(e.type) + 1, std::memory_order_relaxed);
		});
		if (_config.stabilization.enableMonitor && _config.stabilization.stormDryRun) {
			_bus->AddObserver([this](const Event& e) {
				_storms.Observe(e, e.timestamp == TimePoint{} ? Clock::now() : e.timestamp);
			});
		}
		if (!_config.debug.traceEvents.empty()) {
			std::vector<std::string> unknown;
			_trace = ParseTraceList(_config.debug.traceEvents, &unknown);
			for (const auto& u : unknown) {
				log::warn("Config: [Debug] sTraceEvents: unknown event type '{}'", u);
			}
			_tracing = std::any_of(_trace.begin(), _trace.end(), [](bool b) { return b; });
			if (_tracing) {
				const auto rate = static_cast<float>(_config.debug.traceMaxPerSecond);
				_traceBucket.Configure(rate, rate);
				_bus->AddObserver([this](const Event& e) { TraceEvent(e); });
				log::info("Trace: logging events '{}' (max {}/s)", _config.debug.traceEvents, _config.debug.traceMaxPerSecond);
			}
		}
		if (_config.rules.enableEventTriggers) {
			_bus->AddObserver([this](const Event& e) { OnEventForTriggers(e); });
		}
	}

	void Runtime::OnEventForTriggers(const Event& e)
	{
		// Dispatcher thread. Cheap check first: most events have no trigger rules.
		if (!_rules.HasTrigger(e.type) || !_services.world) {
			return;
		}
		if (!_triggerBuckets[static_cast<std::size_t>(e.type)].TryConsume(Clock::now())) {
			_triggerThrottled.fetch_add(1, std::memory_order_relaxed);
			return;
		}
		RunOnMainThread([this, e] {
			const FormID subject = e.target ? e.target : e.source;
			const FormID other = e.target ? e.source : e.target;
			auto facts = GatherFacts(subject, other, &e);
			thread_local std::mt19937 rng{ std::random_device{}() };
			const auto matched = _rules.EvaluateTrigger(e.type, facts, rng);
			if (!matched.empty()) {
				_triggerRuns.fetch_add(1, std::memory_order_relaxed);
				_rules.Execute(matched, facts, _actions, subject, other);
			}
		});
	}

	FactSet Runtime::GatherFacts(FormID subject, FormID other, const Event* e)
	{
		FactSet f;
		if (_services.world) {
			_services.world->CaptureWorldFacts(f);
			if (subject) {
				if (auto a = _services.world->CaptureActor(subject)) {
					f.AddActor("subject", *a);
				} else {
					f.Set("subject.ref", FormRef{ subject });
					for (auto k : KeywordsOf(subject)) {
						f.Add("subject.keywords", FormRef{ k });
					}
				}
			}
			if (other) {
				if (auto a = _services.world->CaptureActor(other)) {
					f.AddActor("other", *a);
				} else {
					f.Set("other.ref", FormRef{ other });
				}
			}
		}
		if (e) {
			f.Set("event.type", std::string(EventTypeName(e->type)));
			f.Set("event.source", FormRef{ e->source });
			f.Set("event.target", FormRef{ e->target });
			f.Set("event.object", FormRef{ e->object });
			f.Set("event.value", e->value);
			f.Set("event.count", e->count);
			if (e->object) {
				for (auto k : KeywordsOf(e->object)) {
					f.Add("event.object.keywords", FormRef{ k });
				}
			}
		}
		return f;
	}

	std::vector<FormID> Runtime::KeywordsOf(FormID form)
	{
		if (!form || !_services.world) {
			return {};
		}
		return _keywords.GetOrLoad(form, [this](FormID id) { return _services.world->GetKeywords(id); });
	}

	// ================================================= passive stabilization

	std::string Runtime::StabilizationReport() const
	{
		std::string r;
		if (_magicGate->Mode() != CoalesceMode::Off) {
			r += _magicGate->Report();
		}
		if (_hitGate->Mode() != CoalesceMode::Off) {
			r += _hitGate->Report();
		}
		if (_animationGate->Mode() != CoalesceMode::Off) {
			r += _animationGate->Report();
		}
		if (!_config.stabilization.enableMonitor) {
			if (_throttle.Mode() != CoalesceMode::Off) {
				r += "Runaway throttle: needs bEnablePapyrusMonitor = true (it learns from the VM's error log); inactive\n";
			}
			if (_relief.Mode() != CoalesceMode::Off) {
				r += "Backlog relief: needs bEnablePapyrusMonitor = true (it acts on the monitor's VM load); inactive\n";
			}
			return r;
		}
		r += _monitor.Report(15);
		if (const auto budget = _services.vmTuning ? _services.vmTuning->PapyrusBudget() : std::string(); !budget.empty()) {
			r += std::format("Papyrus VM: budget now {}\n", budget);
		}
		r += _updateTimer.Report();
		r += _scriptTime.Report(10);
		BacklogCensus::NameFn pluginOf;
		if (_services.forms) {
			pluginOf = [forms = _services.forms](FormID id) { return forms->PluginNameOf(id).value_or(std::string()); };
		}
		r += _census.Report(10, pluginOf);
		if (_relief.Mode() != CoalesceMode::Off) {
			r += _relief.Report();
		}
		if (_throttle.Mode() != CoalesceMode::Off) {
			r += _throttle.Report();
		}
		if (_config.stabilization.stormDryRun) {
			StormDetector::NameFn nameOf;
			if (_services.forms) {
				nameOf = [forms = _services.forms](FormID id) { return forms->PluginNameOf(id).value_or(std::string()); };
			}
			r += _storms.Report(10, nameOf);
		}
		return r;
	}

	std::string Runtime::AnalysisJson() const
	{
		AnalysisSources src;
		src.origin = "game";
		src.monitor = &_monitor;
		src.storms = _config.stabilization.stormDryRun ? &_storms : nullptr;
		src.throttle = &_throttle;
		src.census = &_census;
		src.scriptTime = &_scriptTime;
		src.updateTimer = &_updateTimer;
		if (_services.forms) {
			src.pluginOf = [forms = _services.forms](FormID id) { return forms->PluginNameOf(id).value_or(std::string()); };
		}
		src.sessionStartUnix = _sessionStartUnix;
		src.nowUnix = UnixNow();
		return json::Write(BuildAnalysis(src), 2) + "\n";
	}

	void Runtime::SetOutputDirectory(const std::filesystem::path& dir)
	{
		std::lock_guard lock(_filesMutex);
		_outputDir = dir;
		_sessionStartUnix = UnixNow();
		const auto& st = _config.stabilization;
		if (!dir.empty() && st.enableMonitor && st.writeAnalysisFile) {
			// Keep the last session's analysis: after a crash, the restart would
			// otherwise overwrite it within a minute.
			std::error_code ec;
			std::filesystem::rename(dir / "RuntimeFramework_Analysis.json", dir / "RuntimeFramework_Analysis_Previous.json", ec);
		}
		if (!dir.empty() && st.enableMonitor && _relief.Alternating()) {
			if (const auto text = ReadTextFile(dir / "RuntimeFramework_Relief.json")) {
				if (const auto ab = ReliefABTotals::FromJson(*text); !ab.Empty()) {
					log::info("Stabilization: backlog relief A/B totals from {} earlier session(s) {}", ab.sessions,
						_relief.RememberAB(ab) ? "loaded" : std::format("dropped: measured with other settings ({})", ab.settings));
				}
			}
			_savedReliefAB = _relief.ABTotals().ToJson();
		}
		if (dir.empty() || !st.enableMonitor || _throttle.Mode() == CoalesceMode::Off || !st.runawayReflagKnown || !st.runawayRememberAcrossSessions) {
			return;
		}
		if (const auto text = ReadTextFile(dir / "RuntimeFramework_Known.json")) {
			const auto known = KnownRunawaysFromJson(*text, UnixNow(), st.runawayRememberDays);
			_throttle.Remember(known);
			if (const auto ab = ABTotalsFromJson(*text); !ab.Empty()) {
				if (_throttle.RememberAB(ab)) {
					log::info("Stabilization: A/B totals from {} earlier session(s) loaded", ab.sessions);
				} else {
					log::info("Stabilization: A/B totals from earlier sessions dropped: measured with other thresholds or counted differently ({})", ab.settings);
				}
			}
			_savedKnown = KnownRunawaysToJson(_throttle.Known(), _throttle.ABTotals());
			if (!known.empty()) {
				std::string names;
				for (const auto& k : known) {
					names += std::format("{}{} ({})", names.empty() ? "" : ", ", k.script, GatedEventName(k.event));
				}
				log::info("Stabilization: remembered {} runaway script(s) from earlier sessions; they re-flag on their first busy second: {}",
					known.size(), names);
			}
		}
	}

	void Runtime::WriteStabilizationFiles(bool analysis)
	{
		std::lock_guard lock(_filesMutex);
		if (_outputDir.empty()) {
			return;
		}
		const auto& st = _config.stabilization;
		if (analysis && st.writeAnalysisFile && !WriteTextFileAtomic(_outputDir / "RuntimeFramework_Analysis.json", AnalysisJson())) {
			log::debug("Stabilization: could not write RuntimeFramework_Analysis.json");
		}
		if (st.enableMonitor && _relief.Alternating()) {
			if (const auto ab = _relief.ABTotals(); !ab.Empty()) {
				if (auto text = ab.ToJson(); text != _savedReliefAB) {
					if (WriteTextFileAtomic(_outputDir / "RuntimeFramework_Relief.json", text)) {
						_savedReliefAB = std::move(text);
					} else {
						log::warn("Stabilization: could not write RuntimeFramework_Relief.json");
					}
				}
			}
		}
		if (st.runawayRememberAcrossSessions && st.runawayReflagKnown && _throttle.Mode() != CoalesceMode::Off) {
			const auto known = _throttle.Known();
			auto text = KnownRunawaysToJson(known, _throttle.ABTotals());
			if (!known.empty() && text != _savedKnown) {
				if (WriteTextFileAtomic(_outputDir / "RuntimeFramework_Known.json", text)) {
					_savedKnown = std::move(text);
				} else {
					log::warn("Stabilization: could not write RuntimeFramework_Known.json");
				}
			}
		}
	}

	void Runtime::OnVMStats(std::uint32_t running, std::uint32_t suspended, std::uint32_t pendingMessages, std::uint32_t detachedObjects)
	{
		const auto before = _monitor.Level();
		_updateTimer.End(before == LoadLevel::Normal ? UpdateKind::Normal : _relief.Boosted() ? UpdateKind::Raised : UpdateKind::BackedUp, Clock::now());
		_monitor.OnStats(running, suspended, pendingMessages, detachedObjects, Clock::now());
		const auto after = _monitor.Level();
		if (_config.stabilization.feedBackpressure) {
			_backpressure->SetExternalLevel(after);
		}
		if (after != before) {
			log::info("Stabilization: Papyrus VM load {} -> {} ({} running / {} suspended stacks{})", LoadLevelName(before), LoadLevelName(after), running, suspended,
				_monitor.Stats().overGameLimit ? ", over the game's own limit" : "");
		}
		ApplyRelief(_relief.Observe(after, running, Clock::now()));
		HoldRelief();
		TakeCensus(after, pendingMessages + suspended);
		TakeScriptProfile(after);
		if (_services.vmTuning) {
			const auto second = std::chrono::duration_cast<std::chrono::seconds>(Clock::now().time_since_epoch()).count();
			if (_budgetSampleSecond.exchange(second) != second) {
				_services.vmTuning->SamplePapyrusBudget();
			}
		}
	}

	void Runtime::TakeCensus(LoadLevel level, std::uint32_t waiting)
	{
		if (!_config.stabilization.backlogCensus || !_services.vmInspector || !_census.Claim(level, waiting, Clock::now())) {
			return;
		}
		// Here on the VM's own thread, right after its update: nothing it queued can move meanwhile.
		WaitingCallSample sample;
		std::string err;
		switch (_services.vmInspector->ReadWaitingCalls(sample, err)) {
		case VMInspectResult::Ok:
			_census.Add(sample, Clock::now());
			break;
		case VMInspectResult::Busy:
			break;
		case VMInspectResult::Unavailable:
			log::info("Stabilization: backlog census not available ({})", err);
			_census.NoteUnavailable(std::move(err));
			break;
		}
	}

	void Runtime::TakeScriptProfile(LoadLevel level)
	{
		if (!_config.stabilization.scriptProfile || !_services.vmInspector || !_scriptTime.Claim(Clock::now())) {
			return;
		}
		ActiveScriptSample sample;
		std::string err;
		switch (_services.vmInspector->ReadActiveScripts(sample, err)) {
		case VMInspectResult::Ok:
			_scriptTime.Add(sample, level != LoadLevel::Normal, Clock::now());
			break;
		case VMInspectResult::Busy:
			break;
		case VMInspectResult::Unavailable:
			log::info("Stabilization: script profile not available ({})", err);
			_scriptTime.NoteUnavailable(std::move(err));
			break;
		}
	}

	void Runtime::OnVMUpdateStart(const VMRegistrations& r)
	{
		if (_config.stabilization.scriptProfile) {
			_updateTimer.Begin(r, Clock::now());  // last: only the VM's own work is timed
		}
	}

	void Runtime::HoldRelief()
	{
		if (_relief.Mode() != CoalesceMode::Enforce || !_services.vmTuning || !_services.scheduler || !_relief.Boosted() ||
			_reliefHoldPending.exchange(true)) {
			return;
		}
		// Queued behind the raise, at most one per frame. After a restore it does nothing.
		_services.scheduler->Post([this] {
			_reliefHoldPending.store(false);
			if (_relief.Boosted() && _relief.NoteHold(_services.vmTuning->HoldPapyrusBudget())) {
				log::info("Stabilization: another mod changed the Papyrus budget while it was raised; raising it again whenever that happens");
			}
		});
	}

	void Runtime::ApplyRelief(ReliefAction action)
	{
		if (action == ReliefAction::None) {
			return;
		}
		if (!_services.vmTuning || !_services.scheduler) {
			_relief.NoteUnavailable("this platform cannot change the Papyrus budget");
			return;
		}
		// Posted jobs run in order on the main thread, so Boost/Restore stay paired.
		_services.scheduler->Post([this, action] {
			const auto& cfg = _relief.Config();
			if (action == ReliefAction::Boost) {
				std::string err;
				if (_services.vmTuning->RaisePapyrusBudget(cfg.updateBudgetMs, cfg.taskletBudgetMs, err)) {
					log::info("Stabilization: VM backed up ({} running / {} suspended stacks); Papyrus budget raised to {:.1f}/{:.1f} ms",
						_monitor.Stats().running, _monitor.Stats().suspended, cfg.updateBudgetMs, cfg.taskletBudgetMs);
				} else {
					log::info("Stabilization: backlog relief not acting ({}); measuring only", err);
					_relief.NoteUnavailable(err);
				}
			} else {
				_services.vmTuning->RestorePapyrusBudget();
				log::info("Stabilization: Papyrus budget restored ({} running / {} suspended stacks)", _monitor.Stats().running, _monitor.Stats().suspended);
			}
		});
	}

	void Runtime::OnVMLog(LogSeverity severity, std::string_view message)
	{
		const auto now = Clock::now();
		std::vector<std::pair<std::string, std::string>> frames;
		const bool newDump = _monitor.OnLog(severity, message, now, &frames);
		// Phase 2e: errors raised inside an OnHit / OnMagicEffectApply handler feed
		// runaway detection, attributed to the handler's script.
		if (_throttle.Mode() != CoalesceMode::Off && !frames.empty() && (severity == LogSeverity::Error || severity == LogSeverity::Fatal)) {
			std::string script;
			GatedEvent ev{};
			if (RunawayThrottle::FindHandler(frames, script, ev)) {
				_throttle.OnHandlerError(script, ev, now);
			}
		}
		if (newDump) {
			log::warn("Stabilization: Papyrus stack dump detected ({} running / {} suspended stacks); full report follows in ~3 s",
				_monitor.Stats().running, _monitor.Stats().suspended);
			// Give the VM time to log the dumped stacks, then write the full report.
			// One report per dump, however many messages it spans.
			if (_started && !_dumpReportPending.exchange(true)) {
				_tasks->Schedule(std::chrono::seconds(3), [this](TaskContext&) {
					_dumpReportPending.store(false);
					_storms.Tick(Clock::now());
					const auto report = StabilizationReport();
					for (auto line : Split(report, '\n')) {
						if (!line.empty()) {
							log::warn("Stabilization (stack dump): {}", line);
						}
					}
				}, TaskPriority::Low);
			}
		}
	}

	// ================================================================ events

	bool Runtime::PostCustomEvent(std::string_view name, FormID source, FormID target, FormID object, float value, std::int32_t count)
	{
		Event e;
		e.source = source;
		e.target = target;
		e.object = object;
		e.value = value;
		e.count = count;
		return _bus->PublishCustom(name, e);
	}

	// ================================================================= tasks

	void Runtime::Complete(Receiver r, TaskId id, std::vector<Value> results)
	{
		Delivery d;
		d.receiver = r;
		d.kind = DeliveryKind::TaskComplete;
		d.id = id;
		d.result = _results->Put(std::move(results));
		_bus->EnqueueDirect(std::move(d));
	}

	bool Runtime::StartTimer(Receiver r, float seconds, std::int32_t timerId, bool periodic)
	{
		if (!r.Valid() || !(seconds > 0.0f) || !std::isfinite(seconds)) {
			return false;
		}
		seconds = std::max(seconds, 0.01f);
		const auto delay = std::chrono::duration_cast<Duration>(std::chrono::duration<float>(seconds));
		auto fire = [this, r, timerId, periodic](TaskContext& ctx) {
			if (!periodic) {
				std::lock_guard lock(_timerMutex);
				if (auto it = _timers.find(TimerKey(r)); it != _timers.end()) {
					// Only its own entry: the script may have restarted this timer id just
					// now, and erasing the new one would make it impossible to cancel.
					if (auto t = it->second.find(timerId); t != it->second.end() && t->second == ctx.Id()) {
						it->second.erase(t);
						if (it->second.empty()) {
							_timers.erase(it);
						}
					}
				}
			}
			Delivery d;
			d.receiver = r;
			d.kind = DeliveryKind::Timer;
			d.id = timerId;
			_bus->EnqueueDirect(std::move(d));
		};
		std::lock_guard lock(_timerMutex);
		auto& slot = _timers[TimerKey(r)];
		if (auto it = slot.find(timerId); it != slot.end()) {
			_tasks->Cancel(it->second);
		}
		slot[timerId] = periodic ? _tasks->SchedulePeriodic(delay, fire, TaskPriority::High) : _tasks->Schedule(delay, fire, TaskPriority::High);
		return true;
	}

	bool Runtime::CancelTimer(Receiver r, std::int32_t timerId)
	{
		std::lock_guard lock(_timerMutex);
		auto it = _timers.find(TimerKey(r));
		if (it == _timers.end()) {
			return false;
		}
		auto t = it->second.find(timerId);
		if (t == it->second.end()) {
			return false;
		}
		_tasks->Cancel(t->second);
		it->second.erase(t);
		if (it->second.empty()) {
			_timers.erase(it);
		}
		return true;
	}

	std::size_t Runtime::CancelTimersFor(Receiver r)
	{
		std::lock_guard lock(_timerMutex);
		auto it = _timers.find(TimerKey(r));
		if (it == _timers.end()) {
			return 0;
		}
		const auto n = it->second.size();
		for (auto& [id, task] : it->second) {
			_tasks->Cancel(task);
		}
		_timers.erase(it);
		return n;
	}

	TaskId Runtime::ScanActorsAsync(Receiver r, ScanOptions opts)
	{
		if (!_services.world) {
			return 0;
		}
		// Reserve an id now so Papyrus can match the callback; the real work hops
		// main thread (snapshot) -> worker (filter/sort) -> pump (callback).
		const TaskId id = _tasks->ReserveId();
		RunOnMainThread([this, r, opts, id] {
			auto snapshot = std::make_shared<std::vector<ActorSnapshot>>(_services.world->CaptureLoadedActors());
			_tasks->Submit([this, r, opts, id, snapshot](TaskContext& ctx) {
				std::vector<const ActorSnapshot*> hits;
				for (const auto& a : *snapshot) {
					if (ctx.Cancelled()) {
						return;
					}
					if (a.isPlayer || (a.dead && !opts.includeDead)) {
						continue;
					}
					if (opts.maxDistance > 0 && a.distanceToPlayer > opts.maxDistance) {
						continue;
					}
					if (opts.onlyHostile && !a.hostileToPlayer) {
						continue;
					}
					if (opts.onlyInCombat && !a.inCombat) {
						continue;
					}
					if (opts.requiredKeyword && !std::binary_search(a.keywords.begin(), a.keywords.end(), opts.requiredKeyword)) {
						continue;
					}
					if (opts.requiredFaction && !std::binary_search(a.factions.begin(), a.factions.end(), opts.requiredFaction)) {
						continue;
					}
					hits.push_back(&a);
				}
				std::sort(hits.begin(), hits.end(), [](auto* x, auto* y) { return x->distanceToPlayer < y->distanceToPlayer; });
				std::vector<Value> out;
				const auto limit = static_cast<std::size_t>(std::max(opts.maxResults, 1));
				for (std::size_t i = 0; i < hits.size() && i < limit; ++i) {
					out.emplace_back(FormRef{ hits[i]->ref });
				}
				Complete(r, id, std::move(out));
			});
		});
		return id;
	}

	TaskId Runtime::FilterByKeywordAsync(Receiver r, std::vector<FormID> forms, FormID keyword, bool keepMatches)
	{
		const TaskId id = _tasks->ReserveId();
		RunOnMainThread([this, r, forms = std::move(forms), keyword, keepMatches, id]() mutable {
			// Warm the keyword cache on the main thread; the worker only reads it.
			for (auto f : forms) {
				KeywordsOf(f);
			}
			_tasks->Submit([this, r, forms = std::move(forms), keyword, keepMatches, id](TaskContext&) {
				std::vector<Value> out;
				for (auto f : forms) {
					const bool has = _keywords.Contains(f, keyword).value_or(false);
					if (has == keepMatches) {
						out.emplace_back(FormRef{ f });
					}
				}
				Complete(r, id, std::move(out));
			});
		});
		return id;
	}

	TaskId Runtime::EvaluateRulesAsync(Receiver r, std::string domain, FormID subject, FormID other, bool execute)
	{
		const TaskId id = _tasks->ReserveId();
		RunOnMainThread([this, r, domain = std::move(domain), subject, other, execute, id] {
			auto facts = std::make_shared<FactSet>(GatherFacts(subject, other, nullptr));
			_tasks->Submit([this, r, domain, subject, other, execute, id, facts](TaskContext&) {
				auto matched = _rules.Evaluate(domain, *facts);
				std::vector<Value> ids;
				for (const auto& m : matched) {
					ids.emplace_back(m->id);
				}
				if (execute && !matched.empty()) {
					RunOnMainThread([this, matched = std::move(matched), facts, subject, other] {
						_rules.Execute(matched, *facts, _actions, subject, other);
					});
				}
				Complete(r, id, std::move(ids));
			});
		});
		return id;
	}

	std::int32_t Runtime::EvaluateRulesNow(std::string_view domain, FormID subject, FormID other, bool execute)
	{
		const auto facts = GatherFacts(subject, other, nullptr);
		const auto matched = _rules.Evaluate(domain, facts);
		if (execute && !matched.empty()) {
			_rules.Execute(matched, facts, _actions, subject, other);
		}
		return static_cast<std::int32_t>(matched.size());
	}

	// ================================================================= rules

	RuleLoadReport Runtime::LoadRulesJson(std::string_view json, std::string_view origin, std::string_view plugin)
	{
		RuleLoader loader(_rules, _services.forms);
		auto r = loader.LoadJson(json, origin, plugin);
		for (const auto& e : r.errors) {
			log::warn("Rules: {}", e);
		}
		return r;
	}

	RuleLoadReport Runtime::ReloadRuleFiles()
	{
		// Drop every file-originated rule, then load the directory fresh so that
		// override resolution sees all files again.
		for (const auto& r : _rules.All()) {
			if (r->origin.ends_with(".json") || r->origin.ends_with(".csv")) {
				_rules.Remove(r->id);
			}
		}
		RuleLoader loader(_rules, _services.forms);
		return loader.LoadDirectory(_config.rules.directory);
	}

	void Runtime::RegisterRuleCallback(Receiver r, std::string_view domain)
	{
		std::lock_guard lock(_ruleCbMutex);
		auto& list = _ruleCallbacks[ToLower(domain)];
		if (std::find(list.begin(), list.end(), r) == list.end()) {
			list.push_back(r);
		}
	}

	void Runtime::UnregisterRuleCallback(Receiver r, std::string_view domain)
	{
		std::lock_guard lock(_ruleCbMutex);
		if (auto it = _ruleCallbacks.find(ToLower(domain)); it != _ruleCallbacks.end()) {
			std::erase(it->second, r);
		}
	}

	void Runtime::RegisterCoreActions()
	{
		// Engine-independent actions. The F4SE layer adds AddItem, CastSpell, etc.
		_actions.Register("SetData", [this](const RuleActionContext& c) {
			const auto& a = c.action;
			_data.MapSet(a.Param("namespace", c.facts).AsString(), a.Param("map", c.facts).AsString(),
				a.Param("key", c.facts).AsString(), a.Param("value", c.facts));
			return true;
		});
		_actions.Register("AddData", [this](const RuleActionContext& c) {
			const auto& a = c.action;
			_data.MapAdd(a.Param("namespace", c.facts).AsString(), a.Param("map", c.facts).AsString(),
				a.Param("key", c.facts).AsString(), a.Param("amount", c.facts, Value(1)));
			return true;
		});
		_actions.Register("AddToSet", [this](const RuleActionContext& c) {
			const auto& a = c.action;
			_data.SetAdd(a.Param("namespace", c.facts).AsString(), a.Param("set", c.facts).AsString(),
				a.Param("value", c.facts, Value(FormRef{ c.subject })));
			return true;
		});
		_actions.Register("PostEvent", [this](const RuleActionContext& c) {
			const auto& a = c.action;
			return PostCustomEvent(a.Param("name", c.facts, Value(c.rule.id)).AsString(), c.subject, c.target,
				a.Param("object", c.facts).AsForm(), a.Param("value", c.facts).AsFloat(), a.Param("count", c.facts).AsInt());
		});
		_actions.Register("Log", [](const RuleActionContext& c) {
			log::info("Rule '{}': {}", c.rule.id, c.action.Param("text", c.facts).AsString());
			return true;
		});
		_actions.Register("Callback", [this](const RuleActionContext& c) {
			std::vector<Receiver> receivers;
			{
				std::lock_guard lock(_ruleCbMutex);
				if (auto it = _ruleCallbacks.find(ToLower(c.rule.domain)); it != _ruleCallbacks.end()) {
					receivers = it->second;
				}
			}
			for (const auto& r : receivers) {
				Delivery d;
				d.receiver = r;
				d.kind = DeliveryKind::Rule;
				d.tag = c.action.Param("tag", c.facts, Value(c.rule.id)).AsString();
				d.event.source = c.subject;
				d.event.target = c.target;
				d.event.value = c.action.Param("value", c.facts).AsFloat();
				d.event.count = c.action.Param("count", c.facts).AsInt();
				_bus->EnqueueDirect(std::move(d));
			}
			return true;
		});
	}

	// =========================================================== diagnostics

	std::string Runtime::DiagnosticsReport() const
	{
		const auto bs = _bus->GetStats();
		const auto ts = _tasks->GetStats();
		const auto ks = _keywords.GetStats();
		std::string s = std::format("==== Runtime Framework {} diagnostics ====\n", kVersionString);
		s += std::format("load: {} (pump latency {:.1f} ms)\n", LoadLevelName(_backpressure->Level()), _backpressure->SmoothedLatencyMs());
		s += std::format("event queue: depth {} / {} (high water {}), pushed {}, overflowed {}\n", bs.queue.depth, bs.queue.capacity,
			bs.queue.highWater, bs.queue.pushed, bs.queue.overflowed);
		s += std::format("dispatcher: pending {}, outbound {}, pumps {}, quarantined {}, receivers gone {}\n", bs.pending, bs.outbound,
			bs.pumps, bs.quarantined, bs.receiversGone);
		s += std::format("subscriptions: {}\n", _bus->SubscriptionCount());
		s += std::format("tasks: {} workers, submitted {}, completed {}, failed {}, cancelled {}, queued {}, scheduled {}, running {}\n",
			_tasks->WorkerCount(), ts.submitted, ts.completed, ts.failed, ts.cancelled, ts.queued, ts.scheduled, ts.running);
		s += std::format("data: {} containers, {} live results\n", _data.ContainerCount(), _results->Size());
		s += std::format("caches: {} actors, keyword cache {} forms ({} hits / {} misses)\n", _actorCache.Size(), _keywords.Size(), ks.hits, ks.misses);
		s += std::format("rules: {} active, {} overrides, trigger runs {}, trigger throttled {}\n", _rules.Count(), _rules.OverrideCount(),
			_triggerRuns.load(), _triggerThrottled.load());
		s += _profiler.Report();
		s += StabilizationReport();
		return s;
	}

	void Runtime::LogDiagnostics() const
	{
		const auto report = DiagnosticsReport();  // keep alive: Split returns views into it
		for (auto line : Split(report, '\n')) {
			if (!line.empty()) {
				log::info("{}", line);
			}
		}
	}

	// =========================================================== persistence

	std::vector<std::uint8_t> Runtime::SaveRecord(std::uint32_t type) const
	{
		BinaryWriter w;
		switch (type) {
		case kRecordSubscriptions:
			_bus->Serialize(w);
			break;
		case kRecordData:
			_data.Serialize(w);
			break;
		case kRecordRuleCallbacks:
			{
				std::lock_guard lock(_ruleCbMutex);
				std::uint32_t n = 0;
				for (const auto& [d, list] : _ruleCallbacks) {
					n += static_cast<std::uint32_t>(list.size());
				}
				w.U32(n);
				for (const auto& [d, list] : _ruleCallbacks) {
					for (const auto& r : list) {
						w.Str(d);
						w.U64(r.handle);
						w.Str(ScriptNames::Name(r.script));
					}
				}
				break;
			}
		default:
			break;
		}
		return w.Take();
	}

	bool Runtime::LoadRecord(std::uint32_t type, std::uint32_t version, std::span<const std::uint8_t> data,
		const BinaryReader::FormRemap& remapForm, const HandleRemap& remapHandle)
	{
		if (version != kRecordVersion) {
			log::error("Runtime: record {:08X} has unsupported version {}", type, version);
			return false;
		}
		BinaryReader r(data, remapForm);
		switch (type) {
		case kRecordSubscriptions:
			return _bus->Deserialize(r, remapHandle);
		case kRecordData:
			return _data.Deserialize(r);
		case kRecordRuleCallbacks:
			{
				std::uint32_t n;
				if (!r.U32(n)) {
					return false;
				}
				for (std::uint32_t i = 0; i < n; ++i) {
					std::string domain, script;
					Receiver rec;
					if (!r.Str(domain) || !r.U64(rec.handle) || !r.Str(script)) {
						return false;
					}
					rec.script = ScriptNames::Intern(script);
					if (auto h = remapHandle ? remapHandle(rec.handle) : std::optional<VMHandle>(rec.handle)) {
						rec.handle = *h;
						RegisterRuleCallback(rec, domain);
					}
				}
				return true;
			}
		default:
			log::warn("Runtime: unknown record type {:08X}", type);
			return false;
		}
	}
}
