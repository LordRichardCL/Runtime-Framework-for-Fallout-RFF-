#pragma once
// Runtime configuration, loaded from Data/F4SE/Plugins/RuntimeFramework.ini.
// Every field has a safe default so a missing or partial INI is never fatal.

#include <cstdint>
#include <map>
#include <string>
#include <string_view>

#include "rff/Log.h"

namespace rff
{
	// Raw INI document: section -> key -> value (keys/sections lower-cased).
	class IniDocument
	{
	public:
		static IniDocument Parse(std::string_view text);
		static IniDocument LoadFile(const std::string& path, bool* found = nullptr);

		[[nodiscard]] const std::string* Find(std::string_view section, std::string_view key) const;
		[[nodiscard]] std::string GetString(std::string_view section, std::string_view key, std::string def) const;
		[[nodiscard]] std::int64_t GetInt(std::string_view section, std::string_view key, std::int64_t def) const;
		[[nodiscard]] double GetFloat(std::string_view section, std::string_view key, double def) const;
		[[nodiscard]] bool GetBool(std::string_view section, std::string_view key, bool def) const;

	private:
		std::map<std::string, std::map<std::string, std::string>> _sections;
	};

	struct Config
	{
		struct General
		{
			log::Level logLevel{ log::Level::Info };
			bool enableProfiling{ false };
			bool selfTestOnLoad{ false };  // run the self-test a few seconds after every new game / load
		} general;

		struct EventBus
		{
			std::uint32_t queueCapacity{ 16384 };        // events buffered between hooks and dispatcher
			std::uint32_t backlogCapacity{ 32768 };      // deliveries waiting for the main thread
			std::uint32_t maxDeliveriesPerPump{ 256 };   // Papyrus events sent per main-thread pump at Normal load
			std::uint32_t dispatchIntervalMs{ 5 };       // dispatcher wake-up cadence
			std::uint32_t auxSlots{ 8192 };              // ring size for aux payloads (max 65535)
			bool coalesce{ true };                       // merge bursts of identical-key events (e.g. AV changes)
		} eventBus;

		struct Tasks
		{
			std::int32_t workerThreads{ 0 };             // 0 = auto (hardware threads - 2, min 1, max 8)
			std::uint32_t resultTtlSeconds{ 120 };       // unreleased task results expire after this
			std::uint32_t maxResultSets{ 4096 };
		} tasks;

		struct Safety
		{
			float subscriberRate{ 200.0f };              // sustained events/second per subscriber
			float subscriberBurst{ 400.0f };             // burst allowance per subscriber
			std::uint32_t elevatedLatencyMs{ 40 };       // main-thread pump latency -> Elevated
			std::uint32_t criticalLatencyMs{ 200 };      // main-thread pump latency -> Critical
			std::uint32_t quarantineAfterFailures{ 16 }; // consecutive delivery failures before a subscriber is dropped
			std::uint32_t slowHandlerMs{ 50 };           // handler duration considered "slow" (when measurable)
		} safety;

		// On-screen status indicator (HUD corner label) and load notification.
		struct Indicator
		{
			bool enabled{ true };
			std::string position{ "TopRight" };  // TopRight | TopLeft | BottomRight | BottomLeft
			std::int32_t marginX{ 24 };          // HUD stage units (1280x720 baseline)
			std::int32_t marginY{ 24 };
			std::int32_t fontSize{ 14 };
			std::string font{ "$MAIN_Font_Bold" };
			bool embedFonts{ true };
			float opacity{ 0.85f };
			std::uint32_t colorOk{ 0x3CFF6E };
			std::uint32_t colorWarn{ 0xFFC23C };
			std::uint32_t colorError{ 0xFF4B3C };
			std::uint32_t updateMs{ 1000 };
			bool showLoad{ true };
			bool showEventRate{ true };
			bool showSelfTest{ true };
			bool showLastEvent{ true };          // "| last Hit": proves events are flowing
			bool notifyOnLoad{ true };           // one-time HUD notification after each load
		} indicator;

		// Troubleshooting switches: turn subsystems off individually to narrow a problem down.
		struct Debug
		{
			bool enableEventSinks{ true };       // engine event hooks (Hit, Death, ItemAdded, ...)
			bool enablePollers{ true };          // combat/weather/location sampling and watches
			bool enablePapyrusDelivery{ true };  // false: events still feed caches/rules, scripts get nothing
			std::string traceEvents;             // "" = off, "All", or a list: "Hit,Death,ItemAdded"
			std::uint32_t traceMaxPerSecond{ 20 };
		} debug;

		// Passive stabilization (docs/STABILIZATION.md). Phase 1: read-only Papyrus monitor.
		struct Stabilization
		{
			bool enableMonitor{ false };              // observe VM stats + error log (no hooks, read-only)
			// Defaults from a real 400+ plugin modlist: ~70 suspended stacks is normal there,
			// the stack dump hit at >1000. 100 flapped constantly; these mark real backlog.
			std::uint32_t elevatedSuspended{ 250 };   // smoothed suspended stacks -> Elevated
			std::uint32_t criticalSuspended{ 700 };   // ... -> Critical
			bool useGameLimits{ true };               // also Elevated while over the game's own 200 running / 100 suspended
			bool backlogCensus{ true };               // while backed up: count waiting calls per script (read-only)
			bool scriptProfile{ true };               // which scripts use the VM's time, and how long its update takes (read-only)
			std::uint32_t errorFloodPerSecond{ 100 }; // Papyrus errors/s that mean a script is stuck in an error loop
			bool feedBackpressure{ true };            // RFF throttles its own deliveries on real VM load
			std::uint32_t reportIntervalSeconds{ 300 };// log a summary when something happened (0 = never)
			std::uint32_t maxLogParsePerSecond{ 200 };// beyond this, log events are only counted
			bool stormDryRun{ true };                 // with the monitor: report event storms phase 2 would damp
			// Phase 2: OnMagicEffectApply coalescing. Off | DryRun | Enforce.
			std::string magicEffectCoalescing{ "Off" };
			std::uint32_t coalesceWindowMs{ 100 };
			std::string coalesceExcludeEffects;       // comma list of Plugin.esp|0xID
			// Phase 2, part 2: OnHit coalescing. Off | DryRun | Enforce.
			std::string hitCoalescing{ "Off" };
			std::string hitCoalesceExcludeSources;    // weapons/spells (Plugin.esp|0xID) always delivered
			// Phase 2, part 3: OnAnimationEvent coalescing. Off | DryRun | Enforce.
			std::string animationCoalescing{ "Off" };
			std::string animationCoalesceExcludeEvents;  // comma list of event names always delivered
			// Always | UnderLoad: coalesce on every repeat, or only while the VM is Elevated/Critical.
			std::string coalesceWhen{ "UnderLoad" };
			// Scripts whose errors are known and accepted (comma list; a trailing * matches a prefix).
			// Still reported, but they don't count toward an error flood.
			std::string ignoreErrorScripts;
			// Phase 2d: backlog relief. Off | DryRun | Enforce. Needs the monitor.
			std::string backlogRelief{ "Off" };
			float reliefUpdateBudgetMs{ 4.0f };
			float reliefTaskletBudgetMs{ 4.0f };
			std::uint32_t reliefMaxSeconds{ 60 };
			// Phase 2e: rate limits for runaway scripts. Off | DryRun | Enforce. Needs the monitor.
			std::string runawayThrottle{ "Off" };
			std::uint32_t runawayErrorsPerSecond{ 10 };
			std::uint32_t runawaySustainSeconds{ 10 };
			std::uint32_t runawayClearSeconds{ 30 };
			float runawayTargetRate{ 2.0f };
			bool runawayReflagKnown{ true };  // a script flagged once re-flags on its next busy second
			bool runawayRememberAcrossSessions{ true };  // keep known runaways in RuntimeFramework_Known.json
			std::uint32_t runawayRememberDays{ 30 };     // forget a known runaway not flagged for this long
			bool writeAnalysisFile{ true };              // RuntimeFramework_Analysis.json every 60 s
			std::string runawayExcludeScripts;
			std::uint32_t stormThreshold{ 30 };       // events/second on one target = storm
		} stabilization;

		struct Rules
		{
			std::string directory{ "Data/F4SE/Plugins/RuntimeFramework/Rules" };
			bool autoLoad{ true };
			bool enableEventTriggers{ true };
		} rules;

		static Config FromIni(const IniDocument& ini);
		static Config Load(const std::string& path);  // logs and falls back to defaults
	};
}
