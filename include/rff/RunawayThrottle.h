#pragma once
// Passive stabilization, phase 2e: rate limits for runaway scripts.
//
// A script is "runaway" when it keeps producing Papyrus errors from inside an
// event handler RFF can gate without hooks (OnHit, OnMagicEffectApply): e.g. an
// OnHit handler that fails ~10 times per hit. The monitor's parsed stack traces
// name the receiving script and the handler, so detection is per script.
//
// While any script is flagged for an event, deliveries of that event are limited
// per target (token bucket, default 2/s). Fallout 4's hit / magic-effect
// registrations are single-shot: an event that is held back does not consume the
// registration, so the script still gets the next one. Events are spread out,
// never stopped. Limitation: the engine's registration lists are opaque, so the
// limit applies per target, not per receiving script; other scripts registered on
// the same target are spread out too while a runaway is flagged.
//
// Thread-safe. See docs/STABILIZATION.md.

#include <cstdint>
#include <array>
#include <atomic>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "rff/CoalescingGate.h"  // CoalesceMode
#include "rff/Types.h"

namespace rff
{
	enum class GatedEvent : std::uint8_t
	{
		Hit,
		MagicEffect,
		Count
	};

	[[nodiscard]] std::string_view GatedEventName(GatedEvent e) noexcept;

	struct RunawayThrottleConfig
	{
		CoalesceMode mode{ CoalesceMode::Off };
		std::uint32_t errorsPerSecond{ 10 };  // average parsed handler errors/s from one script...
		Duration sustain{ std::chrono::seconds(10) };  // ...over this rolling window (max 60 s) to flag
		Duration clear{ std::chrono::seconds(30) };    // seconds with the window below it to unflag
		double perTargetPerSecond{ 2.0 };     // deliveries per target while flagged
		std::vector<std::string> excludeScripts;  // never flagged; "Prefix*" matches a prefix
		std::size_t maxTargets{ 8192 };
		// sRunawayThrottle = Alternate: each new flag switches between DryRun and
		// Enforce (first DryRun), so one session gives a balanced A/B comparison.
		bool alternate{ false };
		// Loops come in short bursts (one fight moment: 2-6 s). The first flag can
		// only land as a burst ends, so a script flagged once is remembered and
		// re-flags on its next second with errorsPerSecond errors (about one hit).
		bool reflagKnown{ true };
	};

	struct RunawayFlag
	{
		std::string script;
		GatedEvent event{ GatedEvent::Hit };
		TimePoint start{};
		TimePoint end{};       // last high second, or unflag time once cleared
		std::uint32_t peakErrorsPerSecond{ 0 };
		std::uint64_t errorsWhileFlagged{ 0 };  // handler errors from flag to unflag
		TimePoint lastError{};
		bool active{ true };
		// Average handler errors/s while flagged: the number to compare DryRun vs Enforce.
		[[nodiscard]] double ErrorsPerSecond(TimePoint now) const;
	};

	// A script flagged in this or an earlier session (RuntimeFramework_Known.json).
	struct KnownRunaway
	{
		std::string script;  // lower case
		GatedEvent event{ GatedEvent::Hit };
		std::uint32_t flags{ 0 };          // times flagged, all sessions
		std::int64_t lastFlagged{ 0 };     // Unix seconds
		bool fromEarlierSession{ false };  // loaded at startup, not flagged yet this session
	};

	// Entries older than maxAgeDays (by lastFlagged, against nowUnix) are dropped.
	[[nodiscard]] std::vector<KnownRunaway> KnownRunawaysFromJson(std::string_view text, std::int64_t nowUnix, std::uint32_t maxAgeDays);

	struct RunawayStats
	{
		std::uint64_t flags{ 0 };
		std::uint64_t considered{ 0 };   // deliverable events seen while a runaway was flagged
		std::uint64_t limited{ 0 };      // held back (Enforce)
		std::uint64_t wouldLimit{ 0 };   // DryRun
	};

	// Structured view of the throttle, for the analysis file (RuntimeFramework_Analysis.json).
	struct RunawayModeTotals
	{
		CoalesceMode mode{ CoalesceMode::DryRun };
		std::uint32_t episodes{ 0 };
		std::uint64_t errors{ 0 };         // handler errors while flagged
		std::int64_t flaggedSeconds{ 0 };  // script-seconds
		std::uint64_t hits{ 0 };           // deliverable events while flagged
		std::uint64_t heldBack{ 0 };       // held back, or would be on DryRun
	};

	// The Alternate A/B, added up over sessions: one session has too few hits to
	// tell the modes apart. Only sessions on Alternate count, and only while the
	// thresholds stay the same (settings): other numbers aren't comparable.
	enum class ABVerdict : std::uint8_t
	{
		NotEnoughData,
		EnforceHelps,
		NoClearDifference,
		EnforceWorse
	};
	[[nodiscard]] std::string_view ABVerdictName(ABVerdict v) noexcept;
	struct RunawayABTotals
	{
		static constexpr std::uint64_t kMinHits = 100;     // per mode, before a verdict
		static constexpr std::uint32_t kMinEpisodes = 5;   // per mode
		static constexpr double kClearDifference = 0.20;   // relative change that counts

		std::string settings;         // thresholds the totals were measured with
		std::uint32_t sessions{ 0 };  // sessions with at least one episode
		RunawayModeTotals dryRun{ CoalesceMode::DryRun };
		RunawayModeTotals enforce{ CoalesceMode::Enforce };

		[[nodiscard]] bool Empty() const noexcept { return dryRun.episodes == 0 && enforce.episodes == 0; }
		// Errors per hit on Enforce relative to DryRun: -0.3 = 30% fewer. nullopt without hits.
		[[nodiscard]] std::optional<double> Change() const noexcept;
		[[nodiscard]] ABVerdict Verdict() const noexcept;
	};

	// The file that carries known runaways and the A/B totals between sessions (schema 1).
	[[nodiscard]] std::string KnownRunawaysToJson(const std::vector<KnownRunaway>& known, const RunawayABTotals& ab = {});
	// Empty totals if the file has none (written before 0.14.0) or can't be read.
	[[nodiscard]] RunawayABTotals ABTotalsFromJson(std::string_view text);

	struct RunawayNearMiss
	{
		std::string script;
		GatedEvent event{ GatedEvent::Hit };
		double avgErrorsPerSecond{ 0.0 };
		std::uint32_t busySeconds{ 0 };
		std::uint32_t windowSeconds{ 0 };
	};
	struct RunawaySummary
	{
		CoalesceMode mode{ CoalesceMode::Off };
		bool alternating{ false };
		std::uint32_t episodes{ 0 };
		RunawayStats stats;
		std::vector<RunawayModeTotals> byMode;  // DryRun, Enforce (those with time flagged)
		std::optional<RunawayNearMiss> closest;
		std::uint32_t errorsPerSecond{ 0 };  // thresholds in force
		std::uint32_t minBusySeconds{ 0 };
		std::uint32_t windowSeconds{ 0 };
	};

	class RunawayThrottle
	{
	public:
		explicit RunawayThrottle(RunawayThrottleConfig cfg = {});

		// From a parsed Papyrus error whose stack contains the handler frame.
		void OnHandlerError(std::string_view script, GatedEvent event, TimePoint now);
		// Must the event be delivered? Only ever false in Enforce mode.
		// special: power, sneak, blocked... hits are never held back, but they reach the
		// same handlers and cause the same errors, so they count in "errors per hit".
		bool Admit(GatedEvent event, FormID target, bool deliverable, TimePoint now, bool special = false);
		void Tick(TimePoint now);  // expires flags when errors stop arriving

		[[nodiscard]] CoalesceMode Mode() const noexcept { return _mode.load(std::memory_order_relaxed); }
		// Switch between DryRun and Enforce at runtime (console A/B test in one session).
		// Not possible from or to Off: detection and the event proxies are set up at startup.
		bool SetMode(CoalesceMode mode, std::string& message, TimePoint now = Clock::now());
		[[nodiscard]] bool Active(GatedEvent event, TimePoint now);
		[[nodiscard]] RunawayStats Stats() const;
		[[nodiscard]] std::vector<RunawayFlag> Flags() const;  // active and recent
		[[nodiscard]] std::string Report() const;
		[[nodiscard]] RunawaySummary Summary() const;
		// Scripts flagged right now (no expiry check; for the indicator).
		[[nodiscard]] std::uint32_t ActiveCount() const;
		[[nodiscard]] bool IsExcluded(std::string_view script) const noexcept;
		[[nodiscard]] bool Alternating() const noexcept { return _alternate.load(std::memory_order_relaxed); }

		// Known runaways: re-flag on their first busy second (bRunawayReflagKnown).
		void Remember(const std::vector<KnownRunaway>& known);  // from an earlier session
		[[nodiscard]] std::vector<KnownRunaway> Known() const;

		// A/B totals from earlier sessions. False (and ignored) if they were measured
		// with other thresholds. The first episode goes to the mode that is behind.
		bool RememberAB(const RunawayABTotals& earlier);
		[[nodiscard]] RunawayABTotals ABTotals() const;  // earlier sessions + this one

		// From the handler frame of a Papyrus stack (innermost first): which gated
		// event, and the receiving script. False if no such frame.
		static bool FindHandler(const std::vector<std::pair<std::string, std::string>>& frames, std::string& script, GatedEvent& event);

	private:
		struct Track
		{
			std::int64_t second{ -1 };      // current one-second bucket
			std::uint32_t count{ 0 };
			std::deque<std::uint32_t> window;  // closed per-second counts, oldest first
			std::uint32_t windowSum{ 0 };
			std::int64_t lastHighSecond{ -1 };  // last second the window average was at the rate
			std::uint32_t peak{ 0 };
			bool flagged{ false };
			std::uint64_t flagId{ 0 };       // its _history entry while flagged (see FlagOf)
		};
		struct Bucket
		{
			double tokens{ 0.0 };
			TimePoint last{};
		};

		void Push(Track& t, std::uint32_t count) const;  // caller holds _mutex
		void Roll(Track& t, const std::string& key, GatedEvent ev, std::int64_t second, TimePoint now);  // caller holds _mutex
		[[nodiscard]] std::uint32_t WindowSeconds() const noexcept;
		[[nodiscard]] bool WindowHigh(const Track& t) const;
		[[nodiscard]] std::uint32_t MinBusySeconds() const noexcept;
		void ExpireLocked(TimePoint now);
		std::int64_t SecondOf(TimePoint now);
		// The history entry of a flagged track; nullptr if it isn't flagged.
		[[nodiscard]] RunawayFlag* FlagOf(const Track& t);
		[[nodiscard]] RunawayABTotals ABTotalsLocked() const;
		[[nodiscard]] std::string ABSettings() const;

		RunawayThrottleConfig _cfg;
		mutable std::mutex _mutex;
		TimePoint _origin{};
		TimePoint _lastExpire{};
		std::map<std::pair<std::string, GatedEvent>, Track> _tracks;  // (lower-case script, event)
		std::unordered_map<std::uint64_t, Bucket> _buckets;             // (event, target)
		std::deque<RunawayFlag> _history;
		std::uint64_t _historyDropped{ 0 };  // entries dropped from the front: _history[i] has id _historyDropped + i
		std::map<std::pair<std::string, GatedEvent>, KnownRunaway> _known;  // flagged this session or remembered
		RunawayABTotals _abEarlier;       // earlier sessions
		bool _alternateFromEnforce{ false };  // DryRun is ahead: start this session on Enforce
		std::uint32_t _episodes{ 0 };  // stretches with something flagged
		std::uint32_t _activeCount[static_cast<std::size_t>(GatedEvent::Count)]{};
		RunawayStats _stats;
		std::atomic<CoalesceMode> _mode{ CoalesceMode::Off };
		std::atomic<bool> _alternate{ false };
		struct ModeTotals
		{
			std::uint64_t errors{ 0 };         // handler errors from flagged scripts
			std::int64_t flaggedSeconds{ 0 };  // script-seconds spent flagged
			std::uint32_t episodes{ 0 };       // episodes (stretches with something flagged) in this mode
			std::uint64_t hits{ 0 };           // deliverable events seen while flagged
			std::uint64_t heldBack{ 0 };       // held back (Enforce) / would be (DryRun)
		};
		std::array<ModeTotals, 3> _byMode{};  // indexed by CoalesceMode
		struct NearMiss
		{
			std::string script;
			GatedEvent event{ GatedEvent::Hit };
			std::uint32_t windowSum{ 0 };   // highest window total that did not flag
			std::uint32_t busySeconds{ 0 }; // seconds with errors in that window
		};
		NearMiss _closest;  // tuning aid: how close an unflagged script came
	};
}
