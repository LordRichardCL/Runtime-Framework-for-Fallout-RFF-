#pragma once
// Passive stabilization, phase 1: Papyrus Health Monitor.
//
// Read-only observation of the Papyrus VM through its own published events
// (no hooks): VM statistics (running / suspended stacks) and the VM's error log.
// It answers "how stressed is the VM right now" and "which scripts are causing
// trouble", detects stack dumps as they happen, and lets RFF's backpressure react
// to real VM load. It never changes what any script does. See docs/STABILIZATION.md.
//
// Thread-safety: the VM raises its events on its own threads; every method is
// safe to call concurrently.

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "rff/Safety.h"
#include "rff/Types.h"

namespace rff
{
	struct PapyrusMonitorConfig
	{
		std::uint32_t elevatedSuspended{ 100 };  // suspended stacks -> Elevated
		std::uint32_t criticalSuspended{ 400 };  // suspended stacks -> Critical
		std::size_t maxTrackedScripts{ 512 };
		std::uint32_t errorFloodPerSecond{ 100 };  // sustained errors/s that count as an error flood
		// Scripts whose errors are known and accepted: still reported, but excluded
		// from the error rate that decides a flood. Case-insensitive; "Prefix*" matches a prefix.
		std::vector<std::string> ignoredScripts;
		// The game's own limits (docs/ENGINE_NOTES.md): above either one the engine treats
		// its VM as overstressed, and dumps stacks after 5 s. Being over for limitEnter in a
		// row makes the level at least Elevated, until it has been under for limitExit.
		bool useGameLimits{ true };
		std::uint32_t limitRunning{ 200 };
		std::uint32_t limitSuspended{ 100 };
		Duration limitEnter{ std::chrono::seconds(1) };
		Duration limitExit{ std::chrono::seconds(2) };
	};

	struct VMStatsSnapshot
	{
		std::uint32_t running{ 0 };         // every live stack, suspended ones included
		std::uint32_t suspended{ 0 };
		std::uint32_t pendingMessages{ 0 };
		std::uint32_t detachedObjects{ 0 };
		std::uint32_t peakSuspended{ 0 };   // since start / reset
		std::uint32_t peakRunning{ 0 };
		float avgSuspended{ 0.0f };         // smoothed
		bool overGameLimit{ false };        // over the game's own limit (debounced)
		std::uint64_t gameLimitEpisodes{ 0 };
		double overGameLimitSeconds{ 0.0 };         // total time over it
		double longestOverGameLimitSeconds{ 0.0 };  // longest unbroken stretch (the game dumps after 5 s)
		std::uint64_t samples{ 0 };
		std::uint64_t stackDumps{ 0 };
		std::uint64_t errors{ 0 };
		std::uint64_t warnings{ 0 };
		std::uint64_t messages{ 0 };        // every message logged (any severity)
		std::uint64_t parsed{ 0 };          // messages whose text was analysed (rest only counted)
		std::uint32_t errorsPerSecond{ 0 }; // last complete second, excluding ignored scripts
		std::uint32_t ignoredErrorsPerSecond{ 0 };  // estimated share of ignored scripts in the last second
		std::uint64_t ignoredErrors{ 0 };   // analysed errors from ignored scripts
		std::uint32_t peakErrorsPerSecond{ 0 };
		bool errorFlood{ false };
		std::string lastDumpMessage;        // first line of the message that signalled the last dump
		TimePoint lastStackDump{};
		LoadLevel level{ LoadLevel::Normal };
	};

	struct ScriptIssue
	{
		std::string script;    // e.g. "MyMod:CombatScript"
		std::string function;  // last function seen in an error, e.g. "OnHit"
		std::uint64_t errors{ 0 };
		std::uint64_t warnings{ 0 };
		std::uint64_t inStackDumps{ 0 };  // times seen on a stack during a dump
		std::string lastMessage;          // first line of the last error
		std::string lastObject;           // object the innermost frame ran on, e.g. "SS2_SettlementManager (17001234)"
		bool ignored{ false };            // matched [Stabilization] sIgnoreErrorScripts
		TimePoint lastSeen{};
	};

	enum class LogSeverity : std::uint8_t
	{
		Info,
		Warning,
		Error,
		Fatal
	};

	class PapyrusMonitor
	{
	public:
		explicit PapyrusMonitor(PapyrusMonitorConfig cfg = {}) : _cfg(cfg) {}

		// From the VM's StatsEvent.
		void OnStats(std::uint32_t running, std::uint32_t suspended, std::uint32_t pendingMessages, std::uint32_t detachedObjects,
			TimePoint now);
		// From the VM's LogEvent. `message` may span several lines (error + stack).
		// True if this message started a new stack dump. frames (optional) receives the
		// parsed stack, so callers don't parse the message a second time.
		bool OnLog(LogSeverity severity, std::string_view message, TimePoint now, std::vector<std::pair<std::string, std::string>>* frames = nullptr);

		[[nodiscard]] VMStatsSnapshot Stats() const;
		[[nodiscard]] LoadLevel Level() const noexcept;
		// Worst offenders first (errors + warnings + dump appearances).
		[[nodiscard]] std::vector<ScriptIssue> TopScripts(std::size_t n) const;
		[[nodiscard]] std::string Report(std::size_t topN = 10) const;
		// True once if anything noteworthy happened since the last call (for periodic log summaries).
		bool ConsumeActivity();
		void Reset();
		// Clears a stale error rate / flood flag when the VM has gone quiet (maintenance).
		void Tick(TimePoint now);

		// "[Quest (0F012345)].MyMod:MyScript.OnTimer() - ..." -> {"MyMod:MyScript", "OnTimer"}.
		// Returns every frame found, innermost first.
		[[nodiscard]] static std::vector<std::pair<std::string, std::string>> ParseStackFrames(std::string_view message);
		[[nodiscard]] static bool IsStackDumpMessage(std::string_view message) noexcept;
		// Text inside the brackets of the first stack frame ("[Alias X on quest Y (0F001234)]").
		[[nodiscard]] static std::string FirstFrameObject(std::string_view message);
		[[nodiscard]] bool IsIgnored(std::string_view script) const noexcept;

	private:
		ScriptIssue& Issue(const std::string& script);  // caller holds _mutex
		void EvictIfNeeded();

		PapyrusMonitorConfig _cfg;
		mutable std::mutex _mutex;
		VMStatsSnapshot _stats;
		std::map<std::string, ScriptIssue> _scripts;  // keyed by lower-case script name
		bool _activity{ false };
		bool _inDump{ false };  // following log messages belong to a stack dump
		TimePoint _dumpUntil{};
		TimePoint _lastSample{};
		Duration _overFor{};   // unbroken time over / under the game's limit
		Duration _underFor{};
		TimePoint _rateWindow{};
		std::uint32_t _errorsThisSecond{ 0 };
		std::uint32_t _parsedErrorsThisSecond{ 0 };
		std::uint32_t _ignoredErrorsThisSecond{ 0 };
		std::uint64_t _parsedErrors{ 0 };  // errors with attributable text, for share percentages
	};
}
