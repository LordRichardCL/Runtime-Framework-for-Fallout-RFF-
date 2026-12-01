#pragma once
// Passive stabilization, phase 2: OnMagicEffectApply coalescing gate.
//
// Decides, per engine magic-effect application that is about to be delivered to
// Papyrus, whether it is a repeat of one already delivered for the same
// (target, effect, caster) within a short window. Fallout 4's OnMagicEffectApply
// registrations are single-shot, so a script never needed those repeats: it got
// the first one and must re-register for the next.
//
// Guarantees:
//  * The first application per (target, effect, caster) in each window always
//    passes. Distinct targets, effects or casters are never merged.
//  * Only events that would reach Papyrus are considered.
//  * DryRun never suppresses; it counts what Enforce would.
//  * Excluded effects always pass.
// See docs/STABILIZATION.md.

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "rff/Types.h"

namespace rff
{
	enum class CoalesceMode : std::uint8_t
	{
		Off,
		DryRun,
		Enforce
	};

	[[nodiscard]] CoalesceMode ParseCoalesceMode(std::string_view s, CoalesceMode def = CoalesceMode::Off) noexcept;
	[[nodiscard]] std::string_view CoalesceModeName(CoalesceMode m) noexcept;

	struct CoalescingGateConfig
	{
		CoalesceMode mode{ CoalesceMode::Off };
		Duration window{ std::chrono::milliseconds(100) };
		std::vector<FormID> excludedEffects;
		std::size_t maxKeys{ 65536 };  // bounds memory; oldest keys pruned
	};

	struct CoalescingStats
	{
		std::uint64_t seen{ 0 };           // all engine applications observed
		std::uint64_t deliverable{ 0 };    // of those, targets with registered scripts (reach Papyrus)
		std::uint64_t passed{ 0 };         // deliverable and passed on
		std::uint64_t repeats{ 0 };        // deliverable repeats inside the window
		std::uint64_t suppressed{ 0 };     // repeats actually suppressed (Enforce only)
		std::uint64_t excluded{ 0 };       // repeats passed because the effect is excluded
	};

	class CoalescingGate
	{
	public:
		explicit CoalescingGate(CoalescingGateConfig cfg = {});

		// Returns true if the event must be delivered, false to suppress it.
		// `deliverable` = whether the target has scripts registered for the event.
		bool Admit(FormID target, FormID effect, FormID caster, bool deliverable, TimePoint now);

		[[nodiscard]] CoalescingStats Stats() const;
		[[nodiscard]] CoalesceMode Mode() const noexcept { return _cfg.mode; }
		[[nodiscard]] std::string Report() const;
		// Top effects by repeats (would-be or actual suppressions).
		[[nodiscard]] std::vector<std::pair<FormID, std::uint64_t>> TopEffects(std::size_t n) const;
		void Reset();

	private:
		struct Key
		{
			FormID target, effect, caster;
			friend bool operator==(const Key&, const Key&) = default;
		};
		struct KeyHash
		{
			std::size_t operator()(const Key& k) const noexcept
			{
				std::uint64_t h = (static_cast<std::uint64_t>(k.target) << 32) ^ k.effect;
				h ^= static_cast<std::uint64_t>(k.caster) * 0x9E3779B97F4A7C15ull;
				return static_cast<std::size_t>(h ^ (h >> 29));
			}
		};

		void Prune(TimePoint now);  // caller holds _mutex

		CoalescingGateConfig _cfg;
		std::unordered_set<FormID> _excluded;
		mutable std::mutex _mutex;
		std::unordered_map<Key, TimePoint, KeyHash> _windowStart;  // start of the current window per key
		std::unordered_map<FormID, std::uint64_t> _repeatsByEffect;
		CoalescingStats _stats;
		TimePoint _lastPrune{};
		TimePoint _firstSeen{};
		TimePoint _lastSeen{};
	};
}
