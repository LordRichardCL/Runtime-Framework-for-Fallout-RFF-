#include "rff/BacklogRelief.h"

#include <algorithm>
#include <format>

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
		const bool enforce = _cfg.mode == CoalesceMode::Enforce;

		if (loaded && !_inEpisode) {
			_inEpisode = true;
			_current = {};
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
			}
		}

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
		return _boosted;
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
	}

	std::string BacklogRelief::Report() const
	{
		std::lock_guard lock(_mutex);
		const bool enforce = _cfg.mode == CoalesceMode::Enforce;
		std::string r = std::format("Backlog relief ({}, Papyrus budget raised to {:.1f}/{:.1f} ms while Elevated or Critical, cap {:.0f} s): ",
			CoalesceModeName(_cfg.mode), _cfg.updateBudgetMs, _cfg.taskletBudgetMs, Secs(_cfg.maxBoost));
		if (!_unavailable.empty()) {
			r += std::format("NOT ACTING ({}); measuring only. ", _unavailable);
		}
		if (_stats.episodes == 0) {
			r += "no backlog episodes yet\n";
			return r;
		}
		double boosted = _stats.boostedSeconds;
		if (_boosted) {
			boosted += Secs(_current.end - _boostStart);
		}
		r += std::format("{} backlog episodes, longest {:.1f} s, peak {} stacks; budget {} {:.1f} s in total{}\n", _stats.episodes,
			std::max(_stats.longestSeconds, _inEpisode ? _current.Seconds() : 0.0), std::max(_stats.peakStacks, _current.peakStacks),
			enforce ? "raised for" : "would have been raised for", boosted, _stats.capped ? std::format(" ({} hit the cap)", _stats.capped) : std::string());
		if (_stats.drainSamples) {
			r += std::format("  average drain rate {:.0f} stacks/s over {} episodes (compare DryRun vs Enforce sessions: faster = relief helps)\n",
				_stats.drainRateSum / static_cast<double>(_stats.drainSamples), _stats.drainSamples);
		}
		if (_stats.holdOverwritten) {
			r += std::format("  another mod changed the budget while it was raised, in {} of {} checks; RFF raised it again each time{}\n", _stats.holdOverwritten,
				_stats.holdChecks,
				_stats.holdOverwritten * 2 > _stats.holdChecks ? " (it keeps happening, so relief may have little effect: set the budget in that mod instead)" : "");
		}
		auto line = [&](const BacklogEpisode& e) {
			r += std::format("  at +{:.1f} min: {:.1f} s{}, {} -> peak {} -> {} stacks, drain {:.0f}/s, boost {:.1f} s{}{}\n",
				Secs(e.start - _origin) / 60.0, e.Seconds(), e.critical ? " (Critical)" : "", e.startStacks, e.peakStacks, e.endStacks,
				e.DrainRate(), Secs(e.boosted), e.capped ? " (capped)" : "", e.ongoing ? " [ongoing]" : "");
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
