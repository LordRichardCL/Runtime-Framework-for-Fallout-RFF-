#include "rff/CoalescingGate.h"

#include <algorithm>
#include <format>

namespace rff
{
	CoalesceMode ParseCoalesceMode(std::string_view s, CoalesceMode def) noexcept
	{
		s = Trim(s);
		if (IEquals(s, "Off") || IEquals(s, "false") || s == "0") {
			return CoalesceMode::Off;
		}
		if (IEquals(s, "DryRun") || IEquals(s, "Dry")) {
			return CoalesceMode::DryRun;
		}
		if (IEquals(s, "Enforce") || IEquals(s, "On") || IEquals(s, "true") || s == "1") {
			return CoalesceMode::Enforce;
		}
		return def;
	}

	std::string_view CoalesceModeName(CoalesceMode m) noexcept
	{
		switch (m) {
		case CoalesceMode::Off:
			return "Off";
		case CoalesceMode::DryRun:
			return "DryRun";
		case CoalesceMode::Enforce:
			return "Enforce";
		}
		return "?";
	}

	CoalescingGate::CoalescingGate(CoalescingGateConfig cfg) :
		_cfg(std::move(cfg)), _excluded(_cfg.excludedEffects.begin(), _cfg.excludedEffects.end())
	{
		if (_cfg.window <= Duration::zero()) {
			_cfg.window = std::chrono::milliseconds(100);
		}
	}

	void CoalescingGate::Prune(TimePoint now)
	{
		if (_windowStart.size() < _cfg.maxKeys && now - _lastPrune < std::chrono::seconds(5)) {
			return;
		}
		_lastPrune = now;
		std::erase_if(_windowStart, [&](const auto& kv) { return now - kv.second >= _cfg.window; });
		if (_windowStart.size() >= _cfg.maxKeys) {
			_windowStart.clear();  // pathological key churn: start over (only makes the gate more permissive)
		}
	}

	bool CoalescingGate::Admit(FormID target, FormID effect, FormID caster, bool deliverable, TimePoint now)
	{
		if (_cfg.mode == CoalesceMode::Off) {
			return true;
		}
		std::lock_guard lock(_mutex);
		if (_firstSeen == TimePoint{}) {
			_firstSeen = now;
		}
		_lastSeen = now;
		++_stats.seen;
		if (!deliverable) {
			return true;  // nothing reaches Papyrus either way
		}
		++_stats.deliverable;
		Prune(now);

		const Key key{ target, effect, caster };
		auto it = _windowStart.find(key);
		if (it == _windowStart.end() || now - it->second >= _cfg.window) {
			// First application in a new window: always delivered.
			_windowStart[key] = now;
			++_stats.passed;
			return true;
		}

		++_stats.repeats;
		++_repeatsByEffect[effect];
		if (_excluded.contains(effect)) {
			++_stats.excluded;
			++_stats.passed;
			return true;
		}
		if (_cfg.mode == CoalesceMode::Enforce) {
			++_stats.suppressed;
			return false;
		}
		++_stats.passed;  // DryRun: counted as a repeat, still delivered
		return true;
	}

	CoalescingStats CoalescingGate::Stats() const
	{
		std::lock_guard lock(_mutex);
		return _stats;
	}

	std::vector<std::pair<FormID, std::uint64_t>> CoalescingGate::TopEffects(std::size_t n) const
	{
		std::vector<std::pair<FormID, std::uint64_t>> out;
		{
			std::lock_guard lock(_mutex);
			out.assign(_repeatsByEffect.begin(), _repeatsByEffect.end());
		}
		std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
		if (out.size() > n) {
			out.resize(n);
		}
		return out;
	}

	std::string CoalescingGate::Report() const
	{
		const auto s = Stats();
		const auto pct = [](std::uint64_t part, std::uint64_t whole) { return whole ? 100.0 * static_cast<double>(part) / static_cast<double>(whole) : 0.0; };
		std::string r = std::format(
			"OnMagicEffectApply coalescing ({}, {} ms window): {} applications, {} reached Papyrus ({:.1f}%), {} repeats in window ({:.1f}% of Papyrus deliveries), {} {}{}\n",
			CoalesceModeName(_cfg.mode), std::chrono::duration_cast<std::chrono::milliseconds>(_cfg.window).count(), s.seen, s.deliverable,
			pct(s.deliverable, s.seen), s.repeats, pct(s.repeats, s.deliverable), _cfg.mode == CoalesceMode::Enforce ? s.suppressed : s.repeats - s.excluded,
			_cfg.mode == CoalesceMode::Enforce ? "suppressed" : "would be suppressed", s.excluded ? std::format(" ({} excluded)", s.excluded) : std::string());
		double minutes = 0.0;
		{
			std::lock_guard lock(_mutex);
			if (_firstSeen != TimePoint{}) {
				minutes = std::chrono::duration<double>(_lastSeen - _firstSeen).count() / 60.0;
			}
		}
		if (minutes > 0.0) {
			const double secs = minutes * 60.0;
			const double perSec = static_cast<double>(_cfg.mode == CoalesceMode::Enforce ? s.suppressed : s.repeats - s.excluded) / secs;
			r += std::format("  over {:.1f} min: {:.0f} applications/s, {:.1f} reached Papyrus/s, {:.2f} {}/s\n", minutes,
				static_cast<double>(s.seen) / secs, static_cast<double>(s.deliverable) / secs, perSec,
				_cfg.mode == CoalesceMode::Enforce ? "suppressed" : "would be suppressed");
			if (minutes >= 5.0) {
				// Verdict thresholds: a handful of skipped script events per second is
				// noise next to a VM that runs thousands of calls per second.
				r += perSec < 5.0 ? "  verdict: little to gain on this setup - the storm is native engine work that scripts barely see; DryRun or Off is the right setting\n"
								  : "  verdict: worthwhile - repeats reach Papyrus often enough that Enforce should measurably reduce script load\n";
			}
		}
		for (const auto& [effect, n] : TopEffects(5)) {
			r += std::format("  effect {:#010x}: {} repeats\n", effect, n);
		}
		return r;
	}

	void CoalescingGate::Reset()
	{
		std::lock_guard lock(_mutex);
		_windowStart.clear();
		_repeatsByEffect.clear();
		_stats = {};
		_firstSeen = {};
		_lastSeen = {};
	}
}
