#pragma once
// Passive stabilization, phase 2 dry run: event storm detection.
//
// The engine events RFF receives (hits, magic effects, item transfers,
// activations) are the same ones the Papyrus VM fans out to scripts as OnHit,
// OnMagicEffectApply, OnItemAdded, ... A burst of them on one target is an
// "event storm": the classic cause of script lag and stack dumps.
//
// This detector observes those bursts and reports what phase 2's coalescing
// WOULD do (how many deliveries it would merge), without changing anything.
// That data decides whether, where and with which thresholds phase 2 acts.
// See docs/STABILIZATION.md.

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "rff/Event.h"

namespace rff
{
	struct StormDetectorConfig
	{
		std::uint32_t threshold{ 30 };                       // events/second on one target to count as a storm
		Duration coalesceWindow{ std::chrono::milliseconds(100) };  // phase 2's would-be merge window
		std::size_t maxStorms{ 256 };
	};

	struct StormRecord
	{
		EventType type{};
		FormID target{ 0 };
		std::uint64_t windows{ 0 };          // 1-second windows that were storms
		std::uint64_t events{ 0 };           // events seen during those windows
		std::uint64_t wouldDeliver{ 0 };     // deliveries after the would-be coalescing
		std::uint32_t peakPerSecond{ 0 };
		FormID topObject{ 0 };               // most frequent effect / item / base in the storm
		FormID topSource{ 0 };               // most frequent caster / attacker / other party
		TimePoint lastSeen{};

		[[nodiscard]] double Reduction() const noexcept
		{
			return events ? 1.0 - static_cast<double>(wouldDeliver) / static_cast<double>(events) : 0.0;
		}
	};

	class StormDetector
	{
	public:
		explicit StormDetector(StormDetectorConfig cfg = {}) : _cfg(cfg) {}

		// Whether this event type is one the VM fans out to scripts and phase 2 would consider.
		[[nodiscard]] static bool IsCandidate(EventType t) noexcept;

		void Observe(const Event& e, TimePoint now);  // any thread
		void Flush(TimePoint now);                    // close the current window now (tests)
		void Tick(TimePoint now);                     // close the window if a second has passed (maintenance)

		[[nodiscard]] std::vector<StormRecord> Top(std::size_t n) const;
		[[nodiscard]] std::uint64_t StormWindows() const;
		// `nameOf` (optional) turns a FormID into its plugin name for the report.
		using NameFn = std::function<std::string(FormID)>;
		[[nodiscard]] std::string Report(std::size_t topN = 10, const NameFn& nameOf = {}) const;
		bool ConsumeActivity();

	private:
		struct Key
		{
			EventType type;
			FormID target;
			friend bool operator==(const Key&, const Key&) = default;
		};
		struct KeyHash
		{
			std::size_t operator()(const Key& k) const noexcept { return (static_cast<std::size_t>(k.type) << 32) ^ k.target; }
		};
		struct Window
		{
			std::uint32_t count{ 0 };
			std::unordered_map<FormID, std::uint32_t> objects;  // bounded
			std::unordered_map<FormID, std::uint32_t> sources;  // bounded
			std::unordered_set<std::uint64_t> merged;  // (source, object, sub-window) the would-be coalescer keeps
		};

		void CloseWindow();  // caller holds _mutex

		StormDetectorConfig _cfg;
		mutable std::mutex _mutex;
		TimePoint _windowStart{};
		std::unordered_map<Key, Window, KeyHash> _current;
		std::map<std::pair<int, FormID>, StormRecord> _storms;
		std::uint64_t _stormWindows{ 0 };
		bool _activity{ false };
	};
}
