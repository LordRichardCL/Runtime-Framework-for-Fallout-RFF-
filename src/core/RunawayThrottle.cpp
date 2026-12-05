#include "rff/RunawayThrottle.h"

#include <algorithm>
#include <format>

#include "rff/Log.h"

namespace rff
{
	namespace
	{
		constexpr std::size_t kHistory = 16;
		double Secs(Duration d) { return std::chrono::duration<double>(d).count(); }
	}

	double RunawayFlag::ErrorsPerSecond(TimePoint now) const
	{
		const auto until = active ? now : end;
		const double s = Secs(until - start);
		return s >= 1.0 ? static_cast<double>(errorsWhileFlagged) / s : 0.0;
	}

	std::uint32_t RunawayThrottle::ActiveCount() const
	{
		std::lock_guard lock(_mutex);
		std::uint32_t n = 0;
		for (auto c : _activeCount) {
			n += c;
		}
		return n;
	}

	std::string_view GatedEventName(GatedEvent e) noexcept
	{
		switch (e) {
		case GatedEvent::Hit:
			return "OnHit";
		case GatedEvent::MagicEffect:
			return "OnMagicEffectApply";
		default:
			return "?";
		}
	}

	RunawayThrottle::RunawayThrottle(RunawayThrottleConfig cfg) : _cfg(std::move(cfg)), _mode(_cfg.mode)
	{
		_cfg.errorsPerSecond = std::max<std::uint32_t>(_cfg.errorsPerSecond, 1);
		_cfg.perTargetPerSecond = std::max(_cfg.perTargetPerSecond, 0.1);
	}

	bool RunawayThrottle::IsExcluded(std::string_view script) const noexcept
	{
		for (const auto& pattern : _cfg.excludeScripts) {
			std::string_view p = pattern;
			if (!p.empty() && p.back() == '*') {
				p.remove_suffix(1);
				if (script.size() >= p.size() && IEquals(script.substr(0, p.size()), p)) {
					return true;
				}
			} else if (IEquals(script, p)) {
				return true;
			}
		}
		return false;
	}

	bool RunawayThrottle::FindHandler(const std::vector<std::pair<std::string, std::string>>& frames, std::string& script, GatedEvent& event)
	{
		for (const auto& [s, fn] : frames) {
			if (IEquals(fn, "OnHit")) {
				script = s;
				event = GatedEvent::Hit;
				return true;
			}
			if (IEquals(fn, "OnMagicEffectApply")) {
				script = s;
				event = GatedEvent::MagicEffect;
				return true;
			}
		}
		return false;
	}

	std::int64_t RunawayThrottle::SecondOf(TimePoint now)
	{
		if (_origin == TimePoint{}) {
			_origin = now;
		}
		return std::chrono::duration_cast<std::chrono::seconds>(now - _origin).count();
	}

	void RunawayThrottle::Roll(Track& t, const std::string& key, GatedEvent ev, std::int64_t second, TimePoint now)
	{
		if (second <= t.second) {
			return;  // same second, or an older timestamp from another thread: nothing to close
		}
		// Time spent flagged, charged to the mode in force (covers quiet gaps too).
		if (t.flagged && t.second >= 0) {
			_byMode[static_cast<std::size_t>(Mode())].flaggedSeconds += second - t.second;
		}
		// Close the finished second.
		if (t.second >= 0) {
			if (t.count >= _cfg.errorsPerSecond) {
				t.consecutiveHigh = (t.lastHighSecond == t.second - 1) ? t.consecutiveHigh + 1 : 1;
				t.lastHighSecond = t.second;
				t.peak = std::max(t.peak, t.count);
			}
			const auto sustain = static_cast<std::uint32_t>(std::max<std::int64_t>(1, std::chrono::duration_cast<std::chrono::seconds>(_cfg.sustain).count()));
			if (!t.flagged && t.consecutiveHigh >= sustain) {
				t.flagged = true;
				++_activeCount[static_cast<std::size_t>(ev)];
				++_stats.flags;
				RunawayFlag f;
				f.script = key;
				f.event = ev;
				f.start = f.end = now;
				f.peakErrorsPerSecond = t.peak;
				_history.push_back(std::move(f));
				while (_history.size() > kHistory && !_history.front().active) {
					_history.pop_front();
				}
				t.flagIndex = _history.size() - 1;
				log::warn("Stabilization: runaway script {} ({} errors/s from its {} handler for {} s); {} deliveries limited to {:.1f}/s per target{}",
					key, t.count, GatedEventName(ev), t.consecutiveHigh, GatedEventName(ev), _cfg.perTargetPerSecond,
					Mode() == CoalesceMode::DryRun ? " (DryRun: measuring only)" : "");
			}
			if (t.flagged && t.flagIndex < _history.size()) {
				auto& f = _history[t.flagIndex];
				f.peakErrorsPerSecond = std::max(f.peakErrorsPerSecond, t.count);
				if (t.count >= _cfg.errorsPerSecond) {
					f.end = now;
				}
			}
		}
		t.second = second;
		t.count = 0;
	}

	void RunawayThrottle::OnHandlerError(std::string_view script, GatedEvent event, TimePoint now)
	{
		if (Mode() == CoalesceMode::Off || IsExcluded(script)) {
			return;
		}
		std::lock_guard lock(_mutex);
		const auto second = SecondOf(now);
		const auto key = ToLower(script);
		auto& t = _tracks[{ key, event }];
		Roll(t, key, event, second, now);
		++t.count;
		if (t.flagged) {
			++_byMode[static_cast<std::size_t>(Mode())].errors;
		}
		if (t.flagged && t.flagIndex < _history.size()) {
			++_history[t.flagIndex].errorsWhileFlagged;
			_history[t.flagIndex].lastError = now;
		}
	}

	void RunawayThrottle::ExpireLocked(TimePoint now)
	{
		const auto second = SecondOf(now);
		const auto clear = std::chrono::duration_cast<std::chrono::seconds>(_cfg.clear).count();
		for (auto& [k, t] : _tracks) {
			Roll(t, k.first, k.second, second, now);
			if (t.flagged && second - t.lastHighSecond >= clear) {
				t.flagged = false;
				t.consecutiveHigh = 0;
				--_activeCount[static_cast<std::size_t>(k.second)];
				if (t.flagIndex < _history.size()) {
					auto& f = _history[t.flagIndex];
					f.active = false;
					// End at the last error, so the quiet wait before unflagging doesn't dilute the rate.
					f.end = f.lastError > f.start ? f.lastError : now;
				}
				log::info("Stabilization: runaway script {} quiet for {} s; {} deliveries back to normal", k.first, clear, GatedEventName(k.second));
			}
		}
		std::erase_if(_tracks, [&](const auto& kv) { return !kv.second.flagged && second - kv.second.second > 120; });
	}

	void RunawayThrottle::Tick(TimePoint now)
	{
		if (Mode() == CoalesceMode::Off) {
			return;
		}
		std::lock_guard lock(_mutex);
		ExpireLocked(now);
	}

	bool RunawayThrottle::Active(GatedEvent event, TimePoint now)
	{
		if (Mode() == CoalesceMode::Off) {
			return false;
		}
		std::lock_guard lock(_mutex);
		ExpireLocked(now);
		return _activeCount[static_cast<std::size_t>(event)] > 0;
	}

	bool RunawayThrottle::Admit(GatedEvent event, FormID target, bool deliverable, TimePoint now)
	{
		if (Mode() == CoalesceMode::Off || !deliverable) {
			return true;
		}
		std::lock_guard lock(_mutex);
		if (_activeCount[static_cast<std::size_t>(event)] == 0) {
			return true;  // fast path: nothing flagged for this event
		}
		if (now - _lastExpire >= std::chrono::seconds(1)) {
			_lastExpire = now;
			ExpireLocked(now);
			if (_activeCount[static_cast<std::size_t>(event)] == 0) {
				return true;
			}
		}
		++_stats.considered;
		if (_buckets.size() >= _cfg.maxTargets) {
			_buckets.clear();  // only makes the throttle more permissive
		}
		const auto key = (static_cast<std::uint64_t>(event) << 32) | target;
		const double burst = std::max(1.0, _cfg.perTargetPerSecond);
		auto [it, inserted] = _buckets.try_emplace(key, Bucket{ burst, now });
		auto& b = it->second;
		if (!inserted) {
			b.tokens = std::min(burst, b.tokens + Secs(now - b.last) * _cfg.perTargetPerSecond);
			b.last = now;
		}
		if (b.tokens >= 1.0) {
			b.tokens -= 1.0;
			return true;
		}
		if (Mode() == CoalesceMode::Enforce) {
			++_stats.limited;
			return false;
		}
		++_stats.wouldLimit;
		return true;
	}

	bool RunawayThrottle::SetMode(CoalesceMode mode, std::string& message, TimePoint now)
	{
		const auto current = Mode();
		if (current == CoalesceMode::Off) {
			message = "Runaway throttle is Off in RuntimeFramework.ini; set sRunawayThrottle = DryRun or Enforce and restart the game";
			return false;
		}
		if (mode == CoalesceMode::Off) {
			message = "Use DryRun to stop limiting; Off needs a restart";
			return false;
		}
		{
			std::lock_guard lock(_mutex);
			// Close every flagged script's current second under the old mode first.
			const auto second = SecondOf(now);
			for (auto& [k, t] : _tracks) {
				Roll(t, k.first, k.second, second, now);
			}
			_mode.store(mode, std::memory_order_relaxed);
		}
		message = std::format("Runaway throttle: {} -> {}", CoalesceModeName(current), CoalesceModeName(mode));
		log::info("Stabilization: {}", message);
		return true;
	}

	RunawayStats RunawayThrottle::Stats() const
	{
		std::lock_guard lock(_mutex);
		return _stats;
	}

	std::vector<RunawayFlag> RunawayThrottle::Flags() const
	{
		std::lock_guard lock(_mutex);
		return { _history.begin(), _history.end() };
	}

	std::string RunawayThrottle::Report() const
	{
		std::lock_guard lock(_mutex);
		const auto now = Clock::now();
		const bool enforce = Mode() == CoalesceMode::Enforce;
		std::string r = std::format("Runaway throttle ({}, flag at {} handler errors/s for {:.0f} s, {:.1f} deliveries/s per target while flagged): ",
			CoalesceModeName(Mode()), _cfg.errorsPerSecond, Secs(_cfg.sustain), _cfg.perTargetPerSecond);
		if (_stats.flags == 0) {
			r += "no runaway scripts\n";
			return r;
		}
		r += std::format("{} flagged; {} deliveries while flagged, {} {}\n", _stats.flags, _stats.considered, enforce ? _stats.limited : _stats.wouldLimit,
			enforce ? "held back (each script still got the next one)" : "would be held back");
		for (const auto& f : _history) {
			const auto until = f.active ? now : f.end;
			r += std::format("  {:<45} {:<18} flagged {:.0f} s, peak {} errors/s, avg {:.1f} errors/s while flagged ({} errors){}\n", f.script,
				GatedEventName(f.event), Secs(until - f.start), f.peakErrorsPerSecond, f.ErrorsPerSecond(now), f.errorsWhileFlagged,
				f.active ? " [active]" : "");
		}
		// Same-session A/B (mode switched from the console): errors/s while flagged, per mode.
		std::string byMode;
		for (const auto m : { CoalesceMode::DryRun, CoalesceMode::Enforce }) {
			const auto& b = _byMode[static_cast<std::size_t>(m)];
			if (b.flaggedSeconds > 0) {
				byMode += std::format("{}{} {:.1f} errors/s over {} s", byMode.empty() ? "" : " | ", CoalesceModeName(m),
					static_cast<double>(b.errors) / static_cast<double>(b.flaggedSeconds), b.flaggedSeconds);
			}
		}
		if (!byMode.empty()) {
			r += std::format("  while flagged, by mode: {}  (lower on Enforce = the throttle helps)\n", byMode);
		}
		return r;
	}
}
