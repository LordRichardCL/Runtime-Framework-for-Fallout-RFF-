#pragma once
// Passive stabilization, phase 2d: backlog relief (dump prevention).
//
// When the Papyrus VM backs up (monitor level Elevated or Critical), give it more
// time per frame to drain, by temporarily raising the game's own Papyrus budget
// settings (fUpdateBudgetMS / fExtraTaskletBudgetMS), and restore them once the VM
// is back to Normal. No hooks: the platform changes two floats on the main thread.
//
// This class is the decision and measurement logic. It tracks backlog episodes
// (Normal -> loaded -> Normal) with their peak and drain rate, so a DryRun session
// and an Enforce session can be compared: if raising the budget helps, episodes
// drain faster.
//
// Backlog size is the VM's running-stack count, which includes the suspended ones:
// a backlog of new calls (thousands running, few suspended) is a backlog too.
//
// Safety: boosts are capped per episode (maxBoost); a backlog that persists past
// the cap is not helped by more budget, so the original values come back.
// Thread-safe.

#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>

#include "rff/CoalescingGate.h"  // CoalesceMode (Off / DryRun / Enforce)
#include "rff/Safety.h"          // LoadLevel
#include "rff/Types.h"

namespace rff
{
	struct BacklogReliefConfig
	{
		CoalesceMode mode{ CoalesceMode::Off };
		float updateBudgetMs{ 4.0f };   // fUpdateBudgetMS while boosted (game default 1.2)
		float taskletBudgetMs{ 4.0f };  // fExtraTaskletBudgetMS while boosted (game default 1.2)
		Duration maxBoost{ std::chrono::seconds(60) };
	};

	// One budget setting that another mod may also write while the game runs (e.g. one
	// that scales it with frame rate). Remembers what to put back: always the last value
	// someone else wrote, never a stale one.
	class BudgetSlot
	{
	public:
		// Starts a raise; returns the value to write (never below `current`).
		float Raise(float current, float want) noexcept;
		// While raised: if someone else changed the value, remembers theirs and returns
		// the value to write again.
		std::optional<float> Hold(float current) noexcept;
		// Ends the raise; returns the value to write, or nothing if someone else's is there.
		std::optional<float> Restore(float current) noexcept;
		[[nodiscard]] bool Active() const noexcept { return _active; }

	private:
		float _original{ 0.0f };
		float _want{ 0.0f };
		float _ours{ 0.0f };
		bool _active{ false };
	};

	enum class ReliefAction : std::uint8_t
	{
		None,
		Boost,
		Restore
	};

	struct BacklogEpisode
	{
		TimePoint start{};
		TimePoint end{};             // == start while ongoing
		TimePoint peakAt{};
		std::uint32_t startStacks{ 0 };
		std::uint32_t peakStacks{ 0 };
		std::uint32_t endStacks{ 0 };
		Duration boosted{};          // time the budget was (or in DryRun would have been) raised
		bool capped{ false };        // the boost hit maxBoost
		bool critical{ false };      // reached Critical
		bool ongoing{ true };

		[[nodiscard]] double Seconds() const { return std::chrono::duration<double>(end - start).count(); }
		// Stacks drained per second from the peak to the end (0 if unknown).
		[[nodiscard]] double DrainRate() const;
	};

	struct BacklogReliefStats
	{
		std::uint64_t episodes{ 0 };
		std::uint64_t boosts{ 0 };    // boosts applied (Enforce) or that would have been (DryRun)
		std::uint64_t capped{ 0 };
		double longestSeconds{ 0.0 };
		std::uint32_t peakStacks{ 0 };
		double boostedSeconds{ 0.0 };
		double drainRateSum{ 0.0 };   // over finished episodes with a measurable drain
		std::uint64_t drainSamples{ 0 };
		std::uint64_t holdChecks{ 0 };     // times the raised budget was checked
		std::uint64_t holdOverwritten{ 0 };  // ...and another mod had changed it
	};

	class BacklogRelief
	{
	public:
		explicit BacklogRelief(BacklogReliefConfig cfg = {}) : _cfg(cfg) {}

		// Feed every VM stats sample (or a periodic tick). `stacks` = running stacks. Returns what the platform
		// must do now: only ever Boost/Restore in Enforce mode.
		ReliefAction Observe(LoadLevel level, std::uint32_t stacks, TimePoint now);
		// Result of one check of the raised budget. True the first time it was found changed.
		bool NoteHold(bool overwritten);

		[[nodiscard]] CoalesceMode Mode() const noexcept { return _cfg.mode; }
		[[nodiscard]] const BacklogReliefConfig& Config() const noexcept { return _cfg; }
		[[nodiscard]] bool Boosted() const;
		[[nodiscard]] BacklogReliefStats Stats() const;
		[[nodiscard]] std::string Report() const;
		// Records that the platform could not apply a boost (setting missing etc.).
		void NoteUnavailable(std::string reason);

	private:
		void CloseEpisode(TimePoint now, std::uint32_t stacks);  // caller holds _mutex

		BacklogReliefConfig _cfg;
		mutable std::mutex _mutex;
		bool _inEpisode{ false };
		bool _boosted{ false };      // real (Enforce) or virtual (DryRun)
		TimePoint _boostStart{};
		TimePoint _origin{};         // first observation, for report times
		BacklogEpisode _current;
		std::deque<BacklogEpisode> _recent;  // last few finished episodes
		BacklogReliefStats _stats;
		std::string _unavailable;
	};
}
