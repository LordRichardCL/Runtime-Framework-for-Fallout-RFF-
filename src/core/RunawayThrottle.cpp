#include "rff/RunawayThrottle.h"

#include <algorithm>
#include <cmath>
#include <format>

#include "rff/Json.h"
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

	void RunawayThrottle::Remember(const std::vector<KnownRunaway>& known)
	{
		std::lock_guard lock(_mutex);
		for (auto k : known) {
			k.script = ToLower(k.script);
			k.fromEarlierSession = true;
			auto [it, inserted] = _known.try_emplace({ k.script, k.event }, k);
			if (!inserted) {
				it->second.flags = std::max(it->second.flags, k.flags);
				it->second.lastFlagged = std::max(it->second.lastFlagged, k.lastFlagged);
			}
		}
	}

	std::vector<KnownRunaway> RunawayThrottle::Known() const
	{
		std::lock_guard lock(_mutex);
		std::vector<KnownRunaway> out;
		out.reserve(_known.size());
		for (const auto& [_, k] : _known) {
			out.push_back(k);
		}
		return out;
	}

	// ================================================= A/B over sessions

	std::string_view ABVerdictName(ABVerdict v) noexcept
	{
		switch (v) {
		case ABVerdict::EnforceHelps: return "EnforceHelps";
		case ABVerdict::NoClearDifference: return "NoClearDifference";
		case ABVerdict::EnforceWorse: return "EnforceWorse";
		default: return "NotEnoughData";
		}
	}

	std::optional<double> RunawayABTotals::Change() const noexcept
	{
		if (dryRun.hits == 0 || enforce.hits == 0 || dryRun.errors == 0) {
			return std::nullopt;
		}
		const double dry = static_cast<double>(dryRun.errors) / static_cast<double>(dryRun.hits);
		const double enf = static_cast<double>(enforce.errors) / static_cast<double>(enforce.hits);
		return enf / dry - 1.0;
	}

	ABVerdict RunawayABTotals::Verdict() const noexcept
	{
		const auto change = Change();
		if (!change || dryRun.hits < kMinHits || enforce.hits < kMinHits || dryRun.episodes < kMinEpisodes || enforce.episodes < kMinEpisodes) {
			return ABVerdict::NotEnoughData;
		}
		return *change <= -kClearDifference ? ABVerdict::EnforceHelps : *change >= kClearDifference ? ABVerdict::EnforceWorse : ABVerdict::NoClearDifference;
	}

	std::string RunawayThrottle::ABSettings() const
	{
		return std::format("{} errors/s over {} s, clear {:.0f} s, {:.2f}/s per target{}, all hits and aliases", _cfg.errorsPerSecond, WindowSeconds(), Secs(_cfg.clear),
			_cfg.perTargetPerSecond, _cfg.reflagKnown ? ", reflag known" : "");
	}

	bool RunawayThrottle::RememberAB(const RunawayABTotals& earlier)
	{
		std::lock_guard lock(_mutex);
		if (earlier.Empty() || earlier.settings != ABSettings()) {
			return false;
		}
		_abEarlier = earlier;
		_alternateFromEnforce = earlier.dryRun.episodes > earlier.enforce.episodes;
		return true;
	}

	RunawayABTotals RunawayThrottle::ABTotalsLocked() const
	{
		auto out = _abEarlier;
		out.settings = ABSettings();
		if (_cfg.alternate) {
			const auto add = [this](RunawayModeTotals& to, CoalesceMode m) {
				const auto& b = _byMode[static_cast<std::size_t>(m)];
				to.episodes += b.episodes;
				to.errors += b.errors;
				to.flaggedSeconds += b.flaggedSeconds;
				to.hits += b.hits;
				to.heldBack += b.heldBack;
			};
			add(out.dryRun, CoalesceMode::DryRun);
			add(out.enforce, CoalesceMode::Enforce);
			out.sessions += _episodes > 0 ? 1 : 0;
		}
		return out;
	}

	RunawayABTotals RunawayThrottle::ABTotals() const
	{
		std::lock_guard lock(_mutex);
		return ABTotalsLocked();
	}

	RunawayABTotals ABTotalsFromJson(std::string_view text)
	{
		json::Value root;
		json::ParseError err;
		if (!json::Parse(text, root, err) || root["schema"].AsNumber() != 1) {
			return {};
		}
		const auto& ab = root["ab"];
		const auto count = [](const json::Value& v) { return static_cast<std::uint64_t>(std::clamp(v.AsNumber(), 0.0, 9.0e15)); };
		const auto read = [&](const json::Value& v, RunawayModeTotals& to) {
			to.episodes = static_cast<std::uint32_t>(std::min<std::uint64_t>(count(v["episodes"]), 0xFFFFFFFFu));
			to.errors = count(v["errors"]);
			to.flaggedSeconds = static_cast<std::int64_t>(count(v["flaggedSeconds"]));
			to.hits = count(v["hits"]);
			to.heldBack = count(v["heldBack"]);
		};
		RunawayABTotals out;
		out.settings = ab["settings"].AsString();
		out.sessions = static_cast<std::uint32_t>(std::min<std::uint64_t>(count(ab["sessions"]), 0xFFFFFFFFu));
		read(ab["dryRun"], out.dryRun);
		read(ab["enforce"], out.enforce);
		return out;
	}

	std::string KnownRunawaysToJson(const std::vector<KnownRunaway>& known, const RunawayABTotals& ab)
	{
		json::Array list;
		for (const auto& k : known) {
			json::Object o;
			o.emplace_back("script", json::Str(k.script));
			o.emplace_back("event", json::Str(std::string(GatedEventName(k.event))));
			o.emplace_back("flags", json::Num(k.flags));
			o.emplace_back("lastFlagged", json::Num(static_cast<double>(k.lastFlagged)));
			list.emplace_back(std::move(o));
		}
		json::Object root;
		root.emplace_back("schema", json::Num(1));
		root.emplace_back("comment", json::Str("Scripts RFF caught in a runaway error loop; they re-flag on their first busy second. Also the Alternate A/B totals. Delete this file to forget both."));
		root.emplace_back("known", json::Value(std::move(list)));
		if (!ab.Empty()) {
			const auto mode = [](const RunawayModeTotals& m) {
				json::Object o;
				o.emplace_back("episodes", json::Num(m.episodes));
				o.emplace_back("errors", json::Num(static_cast<double>(m.errors)));
				o.emplace_back("flaggedSeconds", json::Num(static_cast<double>(m.flaggedSeconds)));
				o.emplace_back("hits", json::Num(static_cast<double>(m.hits)));
				o.emplace_back("heldBack", json::Num(static_cast<double>(m.heldBack)));
				return json::Value(std::move(o));
			};
			json::Object o;
			o.emplace_back("settings", json::Str(ab.settings));
			o.emplace_back("sessions", json::Num(ab.sessions));
			o.emplace_back("dryRun", mode(ab.dryRun));
			o.emplace_back("enforce", mode(ab.enforce));
			root.emplace_back("ab", json::Value(std::move(o)));
		}
		return json::Write(json::Value(std::move(root)), 2) + "\n";
	}

	std::vector<KnownRunaway> KnownRunawaysFromJson(std::string_view text, std::int64_t nowUnix, std::uint32_t maxAgeDays)
	{
		std::vector<KnownRunaway> out;
		json::Value root;
		json::ParseError err;
		if (!json::Parse(text, root, err) || root["schema"].AsNumber() != 1) {
			return out;
		}
		const auto maxAge = static_cast<std::int64_t>(maxAgeDays) * 86400;
		for (const auto& e : root["known"].AsArray()) {
			KnownRunaway k;
			k.script = ToLower(e["script"].AsString());
			const auto& ev = e["event"].AsString();
			if (k.script.empty()) {
				continue;
			}
			if (IEquals(ev, GatedEventName(GatedEvent::Hit))) {
				k.event = GatedEvent::Hit;
			} else if (IEquals(ev, GatedEventName(GatedEvent::MagicEffect))) {
				k.event = GatedEvent::MagicEffect;
			} else {
				continue;
			}
			k.flags = static_cast<std::uint32_t>(std::max(0.0, e["flags"].AsNumber()));
			k.lastFlagged = static_cast<std::int64_t>(e["lastFlagged"].AsNumber());
			if (nowUnix - k.lastFlagged > maxAge) {
				continue;  // not seen for too long: the mod may have been fixed or removed
			}
			k.fromEarlierSession = true;
			out.push_back(std::move(k));
		}
		return out;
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
		_alternate.store(_cfg.alternate && _cfg.mode != CoalesceMode::Off, std::memory_order_relaxed);
		if (Alternating()) {
			_mode.store(CoalesceMode::DryRun, std::memory_order_relaxed);
		}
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

	RunawayFlag* RunawayThrottle::FlagOf(const Track& t)
	{
		// By id, not index: dropping old entries shifts the indexes of the others.
		if (!t.flagged || t.flagId < _historyDropped || t.flagId - _historyDropped >= _history.size()) {
			return nullptr;
		}
		return &_history[static_cast<std::size_t>(t.flagId - _historyDropped)];
	}

	std::uint32_t RunawayThrottle::WindowSeconds() const noexcept
	{
		const auto s = std::chrono::duration_cast<std::chrono::seconds>(_cfg.sustain).count();
		return static_cast<std::uint32_t>(std::clamp<std::int64_t>(s, 1, 60));
	}

	void RunawayThrottle::Push(Track& t, std::uint32_t count) const
	{
		t.window.push_back(count);
		t.windowSum += count;
		while (t.window.size() > WindowSeconds()) {
			t.windowSum -= t.window.front();
			t.window.pop_front();
		}
	}

	std::uint32_t RunawayThrottle::MinBusySeconds() const noexcept
	{
		// 3 of 10: a fight burst (4-6 s) flags; one spike (1-2 s) doesn't.
		return std::max<std::uint32_t>(1, (WindowSeconds() * 3 + 9) / 10);
	}

	bool RunawayThrottle::WindowHigh(const Track& t) const
	{
		// Average over the full window at the rate, with errors in at least 3 of its
		// 10 seconds: a runaway handler fails on every hit (~10 per hit, in bursts
		// of a few seconds per fight moment), while one spike must not flag alone.
		// Seconds not yet in the window count as quiet (zero), so a window is
		// judged as soon as its errors are in, whether or not it has filled.
		const auto n = WindowSeconds();
		if (t.windowSum < _cfg.errorsPerSecond * n) {
			return false;
		}
		const auto busy = static_cast<std::uint32_t>(std::count_if(t.window.begin(), t.window.end(), [](auto c) { return c > 0; }));
		return busy >= MinBusySeconds();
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
		// Close the finished second (and any quiet seconds since) into the window.
		if (t.second >= 0) {
			Push(t, t.count);
			t.peak = std::max(t.peak, t.count);
			const auto knownIt = _cfg.reflagKnown ? _known.find({ key, ev }) : _known.end();
			const bool known = knownIt != _known.end();
			const bool fromEarlier = known && knownIt->second.fromEarlierSession;
			const bool reflag = known && !t.flagged && t.count >= _cfg.errorsPerSecond;
			const bool high = WindowHigh(t) || reflag;
			if (high) {
				t.lastHighSecond = t.second;
			} else if (!t.flagged && t.windowSum > _closest.windowSum) {
				_closest.script = key;
				_closest.event = ev;
				_closest.windowSum = t.windowSum;
				_closest.busySeconds = static_cast<std::uint32_t>(std::count_if(t.window.begin(), t.window.end(), [](auto n) { return n > 0; }));
			}
			if (!t.flagged && high) {
				// Alternate A/B: a flag that starts while nothing else is flagged
				// picks the mode for this episode, opposite to the previous one.
				std::uint32_t active = 0;
				for (auto n : _activeCount) {
					active += n;
				}
				// An episode is a stretch with something flagged; scripts that fire
				// together (two OnHit handlers on one hit) share it.
				if (active == 0) {
					if (Alternating()) {
						const auto m = ((_episodes % 2 == 0) != _alternateFromEnforce) ? CoalesceMode::DryRun : CoalesceMode::Enforce;
						_mode.store(m, std::memory_order_relaxed);
					}
					++_episodes;
					++_byMode[static_cast<std::size_t>(Mode())].episodes;
				}
				t.flagged = true;
				{
					auto& k = _known[{ key, ev }];
					k.script = key;
					k.event = ev;
					++k.flags;
					k.lastFlagged = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
					k.fromEarlierSession = false;
				}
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
					++_historyDropped;
				}
				t.flagId = _historyDropped + _history.size() - 1;
				if (reflag) {
					log::warn("Stabilization: runaway script {} is back ({} errors in 1 s from its {} handler; {}, so no 10 s wait); {} deliveries limited to {:.1f}/s per target{}{}",
						key, t.count, GatedEventName(ev), fromEarlier ? "known from an earlier session" : "flagged before", GatedEventName(ev), _cfg.perTargetPerSecond,
						Mode() == CoalesceMode::DryRun ? " (DryRun: measuring only)" : "",
						Alternating() ? std::format(" [Alternate A/B: episode {} on {}]", _episodes, CoalesceModeName(Mode())) : std::string());
				} else {
					log::warn("Stabilization: runaway script {} (avg {:.1f} errors/s from its {} handler over {} s, peak {}/s); {} deliveries limited to {:.1f}/s per target{}{}",
						key, static_cast<double>(t.windowSum) / WindowSeconds(), GatedEventName(ev), WindowSeconds(), t.peak, GatedEventName(ev), _cfg.perTargetPerSecond,
						Mode() == CoalesceMode::DryRun ? " (DryRun: measuring only)" : "",
						Alternating() ? std::format(" [Alternate A/B: episode {} on {}]", _episodes, CoalesceModeName(Mode())) : std::string());
				}
			}
			if (auto* f = FlagOf(t)) {
				f->peakErrorsPerSecond = std::max(f->peakErrorsPerSecond, t.count);
				if (high) {
					f->end = now;
				}
			}
			// Quiet seconds between the closed one and now.
			const auto gap = std::min<std::int64_t>(second - t.second - 1, WindowSeconds());
			for (std::int64_t i = 0; i < gap; ++i) {
				Push(t, 0);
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
		if (auto* f = FlagOf(t)) {
			++f->errorsWhileFlagged;
			f->lastError = now;
		}
	}

	void RunawayThrottle::ExpireLocked(TimePoint now)
	{
		const auto second = SecondOf(now);
		const auto clear = std::chrono::duration_cast<std::chrono::seconds>(_cfg.clear).count();
		for (auto& [k, t] : _tracks) {
			Roll(t, k.first, k.second, second, now);
			if (t.flagged && second - t.lastHighSecond >= clear) {
				if (auto* f = FlagOf(t)) {
					f->active = false;
					// End at the last error, so the quiet wait before unflagging doesn't dilute the rate.
					f->end = f->lastError > f->start ? f->lastError : now;
				}
				t.flagged = false;
				t.window.clear();
				t.windowSum = 0;
				t.peak = 0;
				--_activeCount[static_cast<std::size_t>(k.second)];
				log::info("Stabilization: runaway script {} quiet for {} s; {} deliveries back to normal", k.first, clear, GatedEventName(k.second));
			}
		}
		// Drop idle scripts: unflagged, and the whole window has gone quiet.
		std::erase_if(_tracks, [&](const auto& kv) {
			const auto& t = kv.second;
			return !t.flagged && t.count == 0 && t.windowSum == 0 && second - t.lastHighSecond > 120;
		});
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

	bool RunawayThrottle::Admit(GatedEvent event, FormID target, bool deliverable, TimePoint now, bool special)
	{
		if (Mode() == CoalesceMode::Off || !deliverable) {
			return true;
		}
		std::lock_guard lock(_mutex);
		// Close finished seconds at most once a second: flags start (and clear) on
		// the next hit instead of waiting for the 10 s maintenance tick.
		if (now - _lastExpire >= std::chrono::seconds(1)) {
			_lastExpire = now;
			ExpireLocked(now);
		}
		if (_activeCount[static_cast<std::size_t>(event)] == 0) {
			return true;  // fast path: nothing flagged for this event
		}
		++_stats.considered;
		auto& byMode = _byMode[static_cast<std::size_t>(Mode())];
		++byMode.hits;
		if (special) {
			return true;
		}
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
			++byMode.heldBack;
			return false;
		}
		++_stats.wouldLimit;
		++byMode.heldBack;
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
		const bool wasAlternating = _alternate.exchange(false, std::memory_order_relaxed);
		message = std::format("Runaway throttle: {} -> {}{}", CoalesceModeName(current), CoalesceModeName(mode),
			wasAlternating ? " (Alternate A/B stopped; mode now fixed)" : "");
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

	RunawaySummary RunawayThrottle::Summary() const
	{
		std::lock_guard lock(_mutex);
		RunawaySummary out;
		out.mode = Mode();
		out.alternating = Alternating();
		out.episodes = _episodes;
		out.stats = _stats;
		out.errorsPerSecond = _cfg.errorsPerSecond;
		out.minBusySeconds = MinBusySeconds();
		out.windowSeconds = WindowSeconds();
		for (const auto m : { CoalesceMode::DryRun, CoalesceMode::Enforce }) {
			const auto& b = _byMode[static_cast<std::size_t>(m)];
			if (b.flaggedSeconds > 0 || b.episodes > 0) {
				out.byMode.push_back({ m, b.episodes, b.errors, b.flaggedSeconds, b.hits, b.heldBack });
			}
		}
		if (_closest.windowSum > 0) {
			out.closest = RunawayNearMiss{ _closest.script, _closest.event, static_cast<double>(_closest.windowSum) / WindowSeconds(),
				_closest.busySeconds, WindowSeconds() };
		}
		return out;
	}

	std::string RunawayThrottle::Report() const
	{
		std::lock_guard lock(_mutex);
		const auto now = Clock::now();
		const bool enforce = Mode() == CoalesceMode::Enforce;
		std::string r = std::format("Runaway throttle ({}{}, flag at avg {} handler errors/s over {:.0f} s, {:.1f} deliveries/s per target while flagged): ",
			CoalesceModeName(Mode()), Alternating() ? " now, Alternate A/B" : "", _cfg.errorsPerSecond, Secs(_cfg.sustain), _cfg.perTargetPerSecond);
		std::string closest;
		if (_closest.windowSum > 0) {
			const auto n = WindowSeconds();
			closest = std::format("  closest to flagging: {} ({}) avg {:.1f} errors/s over {} s, errors in {} of those seconds (flags at avg {}/s, errors in {}+)\n",
				_closest.script, GatedEventName(_closest.event), static_cast<double>(_closest.windowSum) / n, n, _closest.busySeconds,
				_cfg.errorsPerSecond, MinBusySeconds());
		}
		std::string remembered;
		{
			std::size_t earlier = 0;
			std::string names;
			for (const auto& [_, k] : _known) {
				if (k.fromEarlierSession) {
					++earlier;
					names += std::format("{}{} ({})", names.empty() ? "" : ", ", k.script, GatedEventName(k.event));
				}
			}
			if (earlier > 0) {
				remembered = std::format("  remembered from earlier sessions, not seen yet: {}\n", names);
			}
		}
		// The A/B added up over sessions, with a verdict once there's enough of it.
		std::string overall;
		if (const auto ab = ABTotalsLocked(); _cfg.alternate && !ab.Empty()) {
			const auto side = [](const RunawayModeTotals& m) {
				return std::format("{} {} errors per hit ({} hits, {} episodes)", CoalesceModeName(m.mode),
					m.hits ? std::format("{:.1f}", static_cast<double>(m.errors) / static_cast<double>(m.hits)) : std::string("-"), m.hits, m.episodes);
			};
			std::string verdict;
			const double pct = std::abs(ab.Change().value_or(0.0)) * 100.0;
			switch (ab.Verdict()) {
			case ABVerdict::EnforceHelps: verdict = std::format("Enforce helps: {:.0f}% fewer errors per hit", pct); break;
			case ABVerdict::EnforceWorse: verdict = std::format("Enforce is worse: {:.0f}% more errors per hit", pct); break;
			case ABVerdict::NoClearDifference: verdict = "no clear difference (under 20%)"; break;
			default:
				verdict = std::format("not enough data yet (needs {} hits and {} episodes on each)", RunawayABTotals::kMinHits, RunawayABTotals::kMinEpisodes);
			}
			overall = std::format("  A/B over {} session{}: {} | {} => {}\n", ab.sessions, ab.sessions == 1 ? "" : "s", side(ab.dryRun), side(ab.enforce), verdict);
		}
		if (_stats.flags == 0) {
			r += "no runaway scripts\n";
			r += overall;
			r += closest;
			r += remembered;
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
		// Same-session A/B (Alternate, or mode switched from the console): errors/s while flagged, per mode.
		std::string byMode;
		for (const auto m : { CoalesceMode::DryRun, CoalesceMode::Enforce }) {
			const auto& b = _byMode[static_cast<std::size_t>(m)];
			if (b.flaggedSeconds > 0) {
				byMode += std::format("{}{} {:.1f} errors/s over {} s ({} episode{})", byMode.empty() ? "" : " | ", CoalesceModeName(m),
					static_cast<double>(b.errors) / static_cast<double>(b.flaggedSeconds), b.flaggedSeconds, b.episodes, b.episodes == 1 ? "" : "s");
				if (b.hits > 0) {
					// Per hit evens out fight size: the fairer A/B number.
					byMode += std::format(", {:.1f} errors per hit ({} {}, {} {})", static_cast<double>(b.errors) / static_cast<double>(b.hits), b.hits, b.hits == 1 ? "hit" : "hits", b.heldBack,
						m == CoalesceMode::Enforce ? "held back" : "would be held back");
				}
			}
		}
		if (!byMode.empty()) {
			r += std::format("  while flagged, by mode: {}  (fewer errors per hit on Enforce = the throttle helps)\n", byMode);
		}
		r += overall;
		r += closest;
		r += remembered;
		return r;
	}
}
