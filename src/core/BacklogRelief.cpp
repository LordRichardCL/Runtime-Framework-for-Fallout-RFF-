#include "rff/BacklogRelief.h"

#include <algorithm>
#include <cmath>
#include <format>

#include "rff/Json.h"

namespace rff
{
	namespace
	{
		constexpr std::size_t kRecentEpisodes = 6;
		double Secs(Duration d) { return std::chrono::duration<double>(d).count(); }
	}

	double BacklogEpisode::DrainRate() const
	{
		const double s = Secs(end - peakAt);
		if (s < 0.5 || peakStacks <= endStacks) {
			return 0.0;
		}
		return static_cast<double>(peakStacks - endStacks) / s;
	}

	float BudgetSlot::Raise(float current, float want) noexcept
	{
		_original = current;
		_want = want;
		_ours = std::max(current, want);
		_active = true;
		return _ours;
	}

	std::optional<float> BudgetSlot::Hold(float current) noexcept
	{
		if (!_active || current == _ours) {
			return std::nullopt;
		}
		_original = current;
		_ours = std::max(current, _want);
		return _ours;
	}

	std::optional<float> BudgetSlot::Restore(float current) noexcept
	{
		if (!_active) {
			return std::nullopt;
		}
		_active = false;
		return current == _ours ? std::optional(_original) : std::nullopt;
	}

	ReliefAction BacklogRelief::Observe(LoadLevel level, std::uint32_t stacks, TimePoint now)
	{
		if (_cfg.mode == CoalesceMode::Off) {
			return ReliefAction::None;
		}
		std::lock_guard lock(_mutex);
		if (_origin == TimePoint{}) {
			_origin = now;
		}
		const bool loaded = level != LoadLevel::Normal;
		if (loaded && !_inEpisode) {
			_inEpisode = true;
			_current = {};
			_current.enforced = _cfg.mode == CoalesceMode::Enforce && _unavailable.empty();
			if (_cfg.alternate && _current.enforced) {
				const auto t = ABTotalsLocked();
				_current.enforced = t.raised.episodes <= t.notRaised.episodes;
			}
			_current.start = _current.end = _current.peakAt = now;
			_current.startStacks = _current.peakStacks = stacks;
			++_stats.episodes;
		}
		if (_inEpisode) {
			_current.end = now;
			_current.endStacks = stacks;
			_current.critical |= level == LoadLevel::Critical;
			if (stacks > _current.peakStacks) {
				_current.peakStacks = stacks;
				_current.peakAt = now;
				_current.halfAt = {};
			} else if (_current.halfAt == TimePoint{} && stacks <= _current.peakStacks / 2) {
				_current.halfAt = now;
				_current.halfStacks = stacks;
			}
		}
		const bool enforce = _current.enforced;

		ReliefAction action = ReliefAction::None;
		if (_boosted) {
			const bool capHit = now - _boostStart >= _cfg.maxBoost;
			if (!loaded || capHit) {
				_current.boosted += now - _boostStart;
				_stats.boostedSeconds += Secs(now - _boostStart);
				_boosted = false;
				if (capHit && loaded) {
					_current.capped = true;
					++_stats.capped;
				}
				action = enforce ? ReliefAction::Restore : ReliefAction::None;
			}
		} else if (loaded && !_current.capped && _unavailable.empty()) {
			_boosted = true;
			_boostStart = now;
			++_stats.boosts;
			action = enforce ? ReliefAction::Boost : ReliefAction::None;
		}

		if (!loaded && _inEpisode) {
			CloseEpisode(now, stacks);
		}
		return action;
	}

	void BacklogRelief::CloseEpisode(TimePoint now, std::uint32_t stacks)
	{
		_inEpisode = false;
		_current.end = now;
		_current.endStacks = stacks;
		_current.ongoing = false;
		_stats.longestSeconds = std::max(_stats.longestSeconds, _current.Seconds());
		_stats.peakStacks = std::max(_stats.peakStacks, _current.peakStacks);
		if (const double d = _current.DrainRate(); d > 0.0) {
			_stats.drainRateSum += d;
			++_stats.drainSamples;
		}
		// The A/B only takes real backlogs that halved while the budget stayed as chosen.
		if (const double s = Secs(_current.halfAt - _current.peakAt); _cfg.alternate && _unavailable.empty() && !_current.capped &&
																		_current.halfAt != TimePoint{} && s >= 0.05) {
			auto& t = _current.enforced ? _abRaised : _abNotRaised;
			++t.episodes;
			t.stacks += static_cast<double>(_current.peakStacks - _current.halfStacks);
			t.seconds += s;
			t.peaks += _current.peakStacks;
		}
		_recent.push_back(_current);
		while (_recent.size() > kRecentEpisodes) {
			_recent.pop_front();
		}
	}

	bool BacklogRelief::NoteHold(bool overwritten)
	{
		std::lock_guard lock(_mutex);
		++_stats.holdChecks;
		return overwritten && ++_stats.holdOverwritten == 1;
	}

	bool BacklogRelief::Boosted() const
	{
		std::lock_guard lock(_mutex);
		return _boosted && _current.enforced;
	}

	BacklogReliefStats BacklogRelief::Stats() const
	{
		std::lock_guard lock(_mutex);
		return _stats;
	}

	void BacklogRelief::NoteUnavailable(std::string reason)
	{
		std::lock_guard lock(_mutex);
		_unavailable = std::move(reason);
		_boosted = false;
		_current.enforced = false;
	}

	std::string BacklogRelief::ABSettings() const
	{
		return std::format("{:.1f}/{:.1f} ms, cap {:.0f} s, running stacks from peak to half", _cfg.updateBudgetMs, _cfg.taskletBudgetMs, Secs(_cfg.maxBoost));
	}

	ReliefABTotals BacklogRelief::ABTotalsLocked() const
	{
		auto t = _abEarlier;
		t.settings = ABSettings();
		const auto add = [](ReliefTally& to, const ReliefTally& from) {
			to.episodes += from.episodes;
			to.stacks += from.stacks;
			to.seconds += from.seconds;
			to.peaks += from.peaks;
		};
		add(t.raised, _abRaised);
		add(t.notRaised, _abNotRaised);
		if (_abRaised.episodes || _abNotRaised.episodes) {
			++t.sessions;
		}
		return t;
	}

	ReliefABTotals BacklogRelief::ABTotals() const
	{
		std::lock_guard lock(_mutex);
		return ABTotalsLocked();
	}

	bool BacklogRelief::RememberAB(const ReliefABTotals& earlier)
	{
		std::lock_guard lock(_mutex);
		if (earlier.Empty() || earlier.settings != ABSettings()) {
			return false;
		}
		_abEarlier = earlier;
		return true;
	}

	std::string ReliefABTotals::Verdict() const
	{
		if (raised.episodes < kMinEpisodes || notRaised.episodes < kMinEpisodes) {
			return std::format("not enough data yet (needs {} backlogs of each kind)", kMinEpisodes);
		}
		const double a = raised.AvgPeak(), b = notRaised.AvgPeak();
		if (std::max(a, b) > kMaxPeakRatio * std::min(a, b) || notRaised.Rate() <= 0.0) {
			return "the backlogs were too different in size to compare yet";
		}
		const double change = raised.Rate() / notRaised.Rate() - 1.0;
		const auto pct = std::abs(change) * 100.0;
		return change >= kClearDifference ? std::format("RELIEF HELPS: backlogs clear {:.0f}% faster", pct)
		     : change <= -kClearDifference ? std::format("relief makes it worse: backlogs clear {:.0f}% slower", pct)
		                                   : std::format("no clear difference ({:+.0f}%)", change * 100.0);
	}

	std::string ReliefABTotals::ToJson() const
	{
		const auto tally = [](const ReliefTally& t) {
			json::Object o;
			o.emplace_back("episodes", json::Num(t.episodes));
			o.emplace_back("stacks", json::Num(t.stacks));
			o.emplace_back("seconds", json::Num(t.seconds));
			o.emplace_back("peaks", json::Num(t.peaks));
			return json::Value(std::move(o));
		};
		json::Object root;
		root.emplace_back("comment", json::Str("Backlog relief A/B totals (sBacklogRelief = Alternate). Delete this file to start over, e.g. after changing your [Papyrus] budget."));
		root.emplace_back("settings", json::Str(settings));
		root.emplace_back("sessions", json::Num(sessions));
		root.emplace_back("raised", tally(raised));
		root.emplace_back("notRaised", tally(notRaised));
		return json::Write(json::Value(std::move(root)), 2) + "\n";
	}

	ReliefABTotals ReliefABTotals::FromJson(const std::string& text)
	{
		json::Value root;
		json::ParseError err;
		if (!json::Parse(text, root, err) || !root.IsObject()) {
			return {};
		}
		// A hand-edited or damaged file must not produce nonsense totals.
		const auto num = [](const json::Value& v, double max) {
			const double d = v.AsNumber();
			return d >= 0.0 && d <= max ? d : 0.0;
		};
		const auto tally = [&](const json::Value& v) {
			ReliefTally t;
			t.episodes = static_cast<std::uint32_t>(num(v["episodes"], 1e6));
			t.stacks = num(v["stacks"], 1e12);
			t.seconds = num(v["seconds"], 1e9);
			t.peaks = num(v["peaks"], 1e12);
			return t.episodes && t.stacks > 0.0 && t.seconds > 0.0 && t.peaks > 0.0 ? t : ReliefTally{};
		};
		ReliefABTotals out;
		out.settings = root["settings"].AsString();
		out.sessions = static_cast<std::uint32_t>(num(root["sessions"], 1e6));
		out.raised = tally(root["raised"]);
		out.notRaised = tally(root["notRaised"]);
		return out;
	}

	std::string BacklogRelief::Report() const
	{
		std::lock_guard lock(_mutex);
		const bool enforce = _cfg.mode == CoalesceMode::Enforce;
		std::string r = std::format("Backlog relief ({}, Papyrus budget raised to {:.1f}/{:.1f} ms while Elevated or Critical, cap {:.0f} s): ",
			_cfg.alternate ? "Alternate A/B" : CoalesceModeName(_cfg.mode), _cfg.updateBudgetMs, _cfg.taskletBudgetMs, Secs(_cfg.maxBoost));
		if (!_unavailable.empty()) {
			r += std::format("NOT ACTING ({}); measuring only. ", _unavailable);
		}
		const auto ab = [&] {
			if (!_cfg.alternate) {
				return std::string();
			}
			const auto t = ABTotalsLocked();
			return std::format("  A/B over {} session(s): budget raised {} backlogs, {:.0f} stacks/s (avg peak {:.0f}) | left alone {}, {:.0f} stacks/s (avg peak {:.0f}) -> {}\n",
				t.sessions, t.raised.episodes, t.raised.Rate(), t.raised.AvgPeak(), t.notRaised.episodes, t.notRaised.Rate(), t.notRaised.AvgPeak(), t.Verdict());
		};
		if (_stats.episodes == 0) {
			r += "no backlog episodes yet\n" + ab();
			return r;
		}
		double boosted = _stats.boostedSeconds;
		if (_boosted) {
			boosted += Secs(_current.end - _boostStart);
		}
		r += std::format("{} backlog episodes, longest {:.1f} s, peak {} stacks; budget {} {:.1f} s in total{}\n", _stats.episodes,
			std::max(_stats.longestSeconds, _inEpisode ? _current.Seconds() : 0.0), std::max(_stats.peakStacks, _current.peakStacks),
			_cfg.alternate ? "raised (or left alone, for comparison) for" : enforce ? "raised for" : "would have been raised for", boosted, _stats.capped ? std::format(" ({} hit the cap)", _stats.capped) : std::string());
		r += ab();
		if (_stats.drainSamples && !_cfg.alternate) {
			r += std::format("  average drain rate {:.0f} stacks/s over {} episodes (compare DryRun vs Enforce sessions: faster = relief helps)\n",
				_stats.drainRateSum / static_cast<double>(_stats.drainSamples), _stats.drainSamples);
		}
		if (_stats.holdOverwritten) {
			r += std::format("  another mod changed the budget while it was raised, in {} of {} checks; RFF raised it again each time{}\n", _stats.holdOverwritten,
				_stats.holdChecks,
				_stats.holdOverwritten * 2 > _stats.holdChecks ? " (it keeps happening, so relief may have little effect: set the budget in that mod instead)" : "");
		}
		auto line = [&](const BacklogEpisode& e) {
			r += std::format("  at +{:.1f} min: {:.1f} s{}, {} -> peak {} -> {} stacks, drain {:.0f}/s, boost {:.1f} s{}{}{}\n",
				Secs(e.start - _origin) / 60.0, e.Seconds(), e.critical ? " (Critical)" : "", e.startStacks, e.peakStacks, e.endStacks,
				e.DrainRate(), Secs(e.boosted), !_cfg.alternate ? "" : e.enforced ? " [raised]" : " [left alone]", e.capped ? " (capped)" : "", e.ongoing ? " [ongoing]" : "");
		};
		for (const auto& e : _recent) {
			line(e);
		}
		if (_inEpisode) {
			auto e = _current;
			if (_boosted) {
				e.boosted += e.end - _boostStart;
			}
			line(e);
		}
		return r;
	}
}
