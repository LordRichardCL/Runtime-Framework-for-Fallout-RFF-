#include "rff/AnimationGate.h"

#include <algorithm>
#include <format>
#include <tuple>

namespace rff
{
	AnimationGate::AnimationGate(AnimationGateConfig cfg) :
		_cfg(std::move(cfg))
	{
		if (_cfg.window <= Duration::zero()) {
			_cfg.window = std::chrono::milliseconds(100);
		}
	}

	bool AnimationGate::Admit(FormID actor, std::string_view event, Listeners listeners, TimePoint now, bool underLoad)
	{
		if (_cfg.mode == CoalesceMode::Off || IEquals(event, "GraphDeleting")) {
			return true;
		}
		std::lock_guard lock(_mutex);
		if (_firstSeen == TimePoint{}) {
			_firstSeen = now;
		}
		_lastSeen = now;
		++_stats.seen;
		if (listeners == Listeners::None) {
			return true;
		}
		++_stats.deliverable;

		auto it = _actors.find(actor);
		if (it == _actors.end()) {
			if (_actors.size() >= _cfg.maxActors) {
				return true;  // not tracked: always delivered
			}
			it = _actors.try_emplace(actor).first;
		}
		auto& a = it->second;
		const auto known = std::find_if(a.recent.begin(), a.recent.end(), [&](const Recent& r) { return !r.event.empty() && IEquals(r.event, event); });
		const bool inWindow = known != a.recent.end() && now - known->start < _cfg.window;
		if (known != a.recent.begin() || !inWindow || listeners == Listeners::Waiting) {
			// A new event, or one that must be delivered: it's now the latest.
			if (listeners == Listeners::Waiting) {
				++_stats.waitedFor;
			} else if (inWindow) {
				++_stats.interleaved;
			}
			const auto slot = known != a.recent.end() ? known : a.recent.end() - 1;  // forget the oldest
			slot->event.assign(event);
			slot->start = now;
			std::rotate(a.recent.begin(), slot, slot + 1);
			return true;
		}

		++_stats.repeats;
		if (const std::string name(event); a.repeats.size() < 64 || a.repeats.contains(name)) {
			++a.repeats[name];
		}
		if (std::any_of(_cfg.excludedEvents.begin(), _cfg.excludedEvents.end(), [&](const std::string& e) { return IEquals(e, event); })) {
			++_stats.excluded;
			return true;
		}
		if (_cfg.onlyUnderLoad && !underLoad) {
			++_stats.passedNoLoad;
			return true;
		}
		if (_cfg.mode == CoalesceMode::Enforce) {
			++_stats.suppressed;
			return false;
		}
		++_stats.wouldSuppress;
		return true;
	}

	AnimationGateStats AnimationGate::Stats() const
	{
		std::lock_guard lock(_mutex);
		return _stats;
	}

	std::vector<AnimationRepeat> AnimationGate::Top(std::size_t n) const
	{
		std::vector<AnimationRepeat> v;
		{
			std::lock_guard lock(_mutex);
			for (const auto& [actor, a] : _actors) {
				for (const auto& [event, count] : a.repeats) {
					v.push_back({ actor, event, count });
				}
			}
		}
		std::sort(v.begin(), v.end(), [](const AnimationRepeat& a, const AnimationRepeat& b) {
			return a.repeats != b.repeats ? a.repeats > b.repeats : std::tie(a.actor, a.event) < std::tie(b.actor, b.event);
		});
		if (v.size() > n) {
			v.resize(n);
		}
		return v;
	}

	std::string AnimationGate::Report() const
	{
		const auto s = Stats();
		const bool enforce = _cfg.mode == CoalesceMode::Enforce;
		const auto acted = enforce ? s.suppressed : s.wouldSuppress;
		std::string r = std::format("OnAnimationEvent coalescing ({}{}, {} ms window): {} events, {} with a script listening, {} repeats, {} {}", CoalesceModeName(_cfg.mode),
			_cfg.onlyUnderLoad ? ", only under VM load" : "", std::chrono::duration_cast<std::chrono::milliseconds>(_cfg.window).count(), s.seen, s.deliverable, s.repeats, acted,
			enforce ? "suppressed" : "would be suppressed");
		if (_cfg.onlyUnderLoad) {
			r += std::format(", {} passed while the VM was Normal", s.passedNoLoad);
		}
		if (s.excluded) {
			r += std::format(", {} excluded", s.excluded);
		}
		if (s.waitedFor) {
			r += std::format(", {} passed because a script was waiting for them", s.waitedFor);
		}
		if (s.interleaved) {
			r += std::format(", {} kept because another event came in between", s.interleaved);
		}
		r += '\n';
		for (const auto& t : Top(5)) {
			r += std::format("  {} on {:#010x}: {} repeats\n", t.event, t.actor, t.repeats);
		}
		return r;
	}
}
