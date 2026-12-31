#pragma once
// The Runtime: composition root of the framework and the single façade used by
// the Papyrus bindings, the C API and the F4SE plugin entry points.
//
// Thread model
//   hook threads  : Publish events (engine event sinks)
//   dispatcher    : EventBus thread (observers, coalescing, fan-out)
//   workers       : TaskManager pool (async jobs, timers)
//   main thread   : Pump() — Papyrus delivery, world snapshots, rule actions
//   VM threads    : Papyrus natives call into the façade methods below

#include <array>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "rff/Caches.h"
#include "rff/BacklogCensus.h"
#include "rff/BacklogRelief.h"
#include "rff/RunawayThrottle.h"
#include "rff/AnimationGate.h"
#include "rff/CoalescingGate.h"
#include "rff/Config.h"
#include "rff/DataStore.h"
#include "rff/EventBus.h"
#include "rff/PapyrusMonitor.h"
#include "rff/Platform.h"
#include "rff/Rules.h"
#include "rff/Safety.h"
#include "rff/ScriptProfile.h"
#include "rff/Serialization.h"
#include "rff/StormDetector.h"
#include "rff/TaskManager.h"
#include "rff/Version.h"

namespace rff
{
	// Serialized co-save record types (F4SE uses 4-char codes).
	constexpr std::uint32_t MakeTag(const char (&s)[5]) noexcept
	{
		return (static_cast<std::uint32_t>(s[0]) << 24) | (static_cast<std::uint32_t>(s[1]) << 16) |
		       (static_cast<std::uint32_t>(s[2]) << 8) | static_cast<std::uint32_t>(s[3]);
	}
	inline constexpr std::uint32_t kRecordSubscriptions = MakeTag("SUBS");
	inline constexpr std::uint32_t kRecordData = MakeTag("DATA");
	inline constexpr std::uint32_t kRecordRuleCallbacks = MakeTag("RCBK");
	inline constexpr std::uint32_t kRecordVersion = 1;

	struct ScanOptions
	{
		float maxDistance{ 0.0f };     // 0 = unlimited
		FormID requiredKeyword{ 0 };   // 0 = any
		FormID requiredFaction{ 0 };
		bool includeDead{ false };
		bool onlyHostile{ false };
		bool onlyInCombat{ false };
		std::int32_t maxResults{ 128 };
	};

	// The stabilization components as the game builds them from the INI; the
	// replay tool (tools/replay) uses the same, so offline results match in-game.
	[[nodiscard]] RunawayThrottleConfig ThrottleConfigFrom(const Config::Stabilization& st);
	[[nodiscard]] PapyrusMonitorConfig MonitorConfigFrom(const Config::Stabilization& st);

	class Runtime
	{
	public:
		explicit Runtime(Config config);
		~Runtime();
		Runtime(const Runtime&) = delete;
		Runtime& operator=(const Runtime&) = delete;

		// ---------------------------------------------------------- lifecycle
		void Initialize(const PlatformServices& services);  // once, after F4SE load
		void Start();                                       // spins up threads
		void Shutdown();
		void OnDataLoaded();     // all plugins loaded: load rules, sanity checks
		void OnNewGame();        // fresh game: clear per-save state
		void OnRevert();         // before loading a save: clear per-save state
		void OnPostLoadGame();   // save fully loaded: announce RFF_GameLoaded
		[[nodiscard]] bool IsReady() const noexcept { return _ready; }

		// Main thread: drains deliveries, runs main-thread jobs.
		void Pump();
		// Queue work that must touch the game; runs on the next pump.
		void RunOnMainThread(std::function<void()> fn);
		// Same, unless a job with this key is still waiting (returns false then). For
		// polling: a busy main thread gets one poll, not a pile of them.
		bool RunOnMainThreadOnce(const void* key, std::function<void()> fn);

		// --------------------------------------------------------- components
		[[nodiscard]] const Config& GetConfig() const noexcept { return _config; }
		EventBus& Events() noexcept { return *_bus; }
		TaskManager& Tasks() noexcept { return *_tasks; }
		ResultStore& Results() noexcept { return *_results; }
		DataStore& Data() noexcept { return _data; }
		RuleEngine& Rules() noexcept { return _rules; }
		ActionRegistry& Actions() noexcept { return _actions; }
		AuxStore& Aux() noexcept { return *_aux; }
		ActorStateCache& ActorCache() noexcept { return _actorCache; }
		InventoryCache& Inventory() noexcept { return _inventory; }
		FormListCache& KeywordCache() noexcept { return _keywords; }
		Profiler& GetProfiler() noexcept { return _profiler; }
		BackpressureMonitor& Backpressure() noexcept { return *_backpressure; }
		const PlatformServices& Services() const noexcept { return _services; }
		PapyrusMonitor& Monitor() noexcept { return _monitor; }
		StormDetector& Storms() noexcept { return _storms; }
		BacklogRelief& Relief() noexcept { return _relief; }
		BacklogCensus& Census() noexcept { return _census; }
		ScriptProfile& ScriptTime() noexcept { return _scriptTime; }
		VMUpdateTimer& UpdateTimer() noexcept { return _updateTimer; }
		RunawayThrottle& Throttle() noexcept { return _throttle; }
		// Phase 2 OnMagicEffectApply gate (mode from [Stabilization] sMagicEffectCoalescing;
		// exclusions are resolved in OnDataLoaded).
		CoalescingGate& MagicEffectGate() noexcept { return *_magicGate; }
		CoalescingGate& HitGate() noexcept { return *_hitGate; }
		AnimationGate& AnimationEventGate() noexcept { return *_animationGate; }
		// True while the Papyrus monitor sees the VM as Elevated or Critical.
		[[nodiscard]] bool VMUnderLoad() const noexcept;
		// Papyrus monitor + storm dry-run report ("" when stabilization is off).
		[[nodiscard]] std::string StabilizationReport() const;
		// The same measurements as JSON (docs/ANALYSIS.md).
		[[nodiscard]] std::string AnalysisJson() const;
		// Where RuntimeFramework_Analysis.json and RuntimeFramework_Known.json go
		// (the log folder in game). Loads known runaways from earlier sessions.
		void SetOutputDirectory(const std::filesystem::path& dir);
		// Write the analysis file and, if it changed, the known-runaways file now.
		void WriteStabilizationFiles(bool analysis = true);

		// ------------------------------------------------- passive stabilization
		// The VM is about to start its update for this frame (same thread as OnVMStats, which ends it).
		void OnVMUpdateStart(const VMRegistrations& r);
		// Feed from the VM's StatsEvent / LogEvent (any thread).
		void OnVMStats(std::uint32_t running, std::uint32_t suspended, std::uint32_t pendingMessages, std::uint32_t detachedObjects);
		void OnVMLog(LogSeverity severity, std::string_view message);

		// --------------------------------------------------------------- events
		bool PostCustomEvent(std::string_view name, FormID source, FormID target, FormID object, float value, std::int32_t count);

		// ---------------------------------------------------------------- tasks
		// Real-time timers delivered as OnRuntimeTimer(timerId). Re-arming an
		// existing (receiver, timerId) pair replaces it.
		bool StartTimer(Receiver r, float seconds, std::int32_t timerId, bool periodic);
		bool CancelTimer(Receiver r, std::int32_t timerId);
		std::size_t CancelTimersFor(Receiver r);

		// Async jobs: return a task id immediately; OnRuntimeTaskComplete(taskId,
		// resultHandle) follows. resultHandle reads via Results().
		TaskId ScanActorsAsync(Receiver r, ScanOptions opts);
		TaskId FilterByKeywordAsync(Receiver r, std::vector<FormID> forms, FormID keyword, bool keepMatches);
		TaskId EvaluateRulesAsync(Receiver r, std::string domain, FormID subject, FormID other, bool execute);

		// Synchronous rule evaluation from the main thread (or a VM thread that
		// accepts the snapshot cost). Returns matched rule count, -1 on error.
		std::int32_t EvaluateRulesNow(std::string_view domain, FormID subject, FormID other, bool execute);

		// ---------------------------------------------------------------- rules
		RuleLoadReport LoadRulesJson(std::string_view json, std::string_view origin, std::string_view plugin = {});
		RuleLoadReport ReloadRuleFiles();
		void RegisterRuleCallback(Receiver r, std::string_view domain);
		void UnregisterRuleCallback(Receiver r, std::string_view domain);

		// ---------------------------------------------------------- diagnostics
		struct SelfTestResult
		{
			std::uint32_t passed{ 0 };
			std::uint32_t total{ 0 };  // 0 = never run
		};
		void RecordSelfTest(std::uint32_t passed, std::uint32_t total) noexcept { _selfTest.store((std::uint64_t(passed) << 32) | total); }
		// Most recent event seen by the bus (any type), for the status indicator.
		struct LastEventInfo
		{
			std::string name;  // empty if none yet
			TimePoint when{};
		};
		[[nodiscard]] LastEventInfo LastEvent() const;
		// Event types selected by [Debug] sTraceEvents (empty = tracing off).
		[[nodiscard]] static std::array<bool, kEventTypeCount> ParseTraceList(std::string_view list, std::vector<std::string>* unknown = nullptr);

		[[nodiscard]] SelfTestResult LastSelfTest() const noexcept
		{
			const auto v = _selfTest.load();
			return { static_cast<std::uint32_t>(v >> 32), static_cast<std::uint32_t>(v & 0xFFFFFFFFu) };
		}

		[[nodiscard]] std::string DiagnosticsReport() const;
		void LogDiagnostics() const;

		// ---------------------------------------------------------- persistence
		[[nodiscard]] std::vector<std::uint8_t> SaveRecord(std::uint32_t type) const;
		using HandleRemap = std::function<std::optional<VMHandle>(VMHandle)>;
		bool LoadRecord(std::uint32_t type, std::uint32_t version, std::span<const std::uint8_t> data,
			const BinaryReader::FormRemap& remapForm, const HandleRemap& remapHandle);

	private:
		void RegisterCoreActions();
		void InstallObservers();
		void OnEventForTriggers(const Event& e);
		void RunMainThreadJobs();
		void Complete(Receiver r, TaskId id, std::vector<Value> results);
		FactSet GatherFacts(FormID subject, FormID other, const Event* e);
		std::vector<FormID> KeywordsOf(FormID form);  // main thread, cached

		Config _config;
		PlatformServices _services;

		Profiler _profiler;
		std::unique_ptr<BackpressureMonitor> _backpressure;
		std::unique_ptr<AuxStore> _aux;
		std::unique_ptr<EventBus> _bus;
		std::unique_ptr<TaskManager> _tasks;
		std::unique_ptr<ResultStore> _results;
		DataStore _data;
		RuleEngine _rules;
		ActionRegistry _actions;
		PapyrusMonitor _monitor;
		StormDetector _storms;
		BacklogRelief _relief;
		BacklogCensus _census;
		ScriptProfile _scriptTime;
		VMUpdateTimer _updateTimer;
		RunawayThrottle _throttle;
		void TakeCensus(LoadLevel level, std::uint32_t waiting);
		void TakeScriptProfile(LoadLevel level);
		void ApplyRelief(ReliefAction action);
		void HoldRelief();  // re-applies a raised budget that another mod changed
		std::atomic<bool> _reliefHoldPending{ false };
		std::atomic<std::int64_t> _budgetSampleSecond{ 0 };
		std::unique_ptr<CoalescingGate> _magicGate;
		std::unique_ptr<CoalescingGate> _hitGate;
		std::unique_ptr<AnimationGate> _animationGate;
		CoalescingGateConfig MagicGateConfig(bool resolveExclusions);
		CoalescingGateConfig HitGateConfig(bool resolveExclusions);
		std::vector<FormID> ResolveFormList(std::string_view list, std::string_view key);
		ActorStateCache _actorCache;
		InventoryCache _inventory;
		FormListCache _keywords;

		// Main-thread job queue: work posted from VM/worker threads that must touch the game.
		std::mutex _mainMutex;
		struct MainJob
		{
			const void* key{ nullptr };  // RunOnMainThreadOnce; nullptr = never merged
			std::function<void()> fn;
		};
		std::vector<MainJob> _mainJobs;
		std::atomic<bool> _mainWakePending{ false };
		std::atomic<bool> _dumpReportPending{ false };
		std::filesystem::path _outputDir;
		std::mutex _filesMutex;
		std::string _savedReliefAB;  // RuntimeFramework_Relief.json, same
		std::string _savedKnown;  // RuntimeFramework_Known.json as last read or written
		std::int64_t _sessionStartUnix{ 0 };

		// Timers: (handle, script) -> timerId -> task id
		std::mutex _timerMutex;
		std::map<std::pair<VMHandle, std::uint32_t>, std::unordered_map<std::int32_t, TaskId>> _timers;

		// Rule callbacks: lower-case domain -> receivers
		mutable std::mutex _ruleCbMutex;
		std::unordered_map<std::string, std::vector<Receiver>> _ruleCallbacks;

		// Event-triggered rules: per-type budget (dispatcher thread only).
		std::array<TokenBucket, kEventTypeCount> _triggerBuckets{};
		std::atomic<std::uint64_t> _triggerThrottled{ 0 };
		std::atomic<std::uint64_t> _triggerRuns{ 0 };

		std::atomic<std::uint64_t> _selfTest{ 0 };
		std::atomic<std::uint32_t> _lastEventType{ 0 };    // EventType + 1; 0 = none
		std::atomic<std::uint32_t> _lastEventCustom{ 0 };
		std::atomic<std::int64_t> _lastEventTicks{ 0 };
		void TraceEvent(const Event& e);
		std::array<bool, kEventTypeCount> _trace{};
		bool _tracing{ false };
		TokenBucket _traceBucket;                         // dispatcher thread only
		std::uint64_t _traceSuppressed{ 0 };
		TaskId _maintenanceTask{ 0 };
		std::atomic<bool> _ready{ false };
		std::atomic<bool> _started{ false };
	};
}
