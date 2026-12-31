#include "rff/ScriptProfile.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <tuple>

namespace rff
{
	namespace
	{
		double Percent(std::uint64_t part, std::uint64_t whole)
		{
			return whole ? 100.0 * static_cast<double>(part) / static_cast<double>(whole) : 0.0;
		}

		std::string Name(const ScriptProfileEntry& e)
		{
			return std::format("{}.{}", e.script.empty() ? "(no script)" : e.script, e.function);
		}
	}

	bool ScriptProfile::Claim(TimePoint now)
	{
		std::lock_guard lock(_mutex);
		if (!_unavailable.empty() || now < _next) {
			return false;
		}
		_next = now + kInterval;
		return true;
	}

	void ScriptProfile::Add(const ActiveScriptSample& sample, bool backedUp, TimePoint now)
	{
		std::lock_guard lock(_mutex);
		++_stats.looks;
		_stats.slices += sample.total;
		_stats.backedUp += backedUp ? sample.total : 0;
		_stats.unnamed += sample.unnamed;
		_stats.peak = std::max(_stats.peak, sample.total);
		_stats.maxLockedMs = std::max(_stats.maxLockedMs, sample.lockedMs);
		// Never hold the game's list for more than 0.1% of the time.
		const auto pause = std::chrono::duration_cast<Duration>(std::chrono::duration<double, std::milli>(sample.lockedMs * 1000.0));
		_next = std::max(_next, now + std::max(kInterval, pause));
		for (const auto& s : sample.scripts) {
			_stats.cutOff += s.cutOff;
			auto key = std::pair(s.script, s.function);
			auto it = _entries.find(key);
			if (it == _entries.end()) {
				if (_entries.size() >= kMaxTracked) {
					_stats.unnamed += s.count;
					continue;
				}
				it = _entries.emplace(std::move(key), ScriptProfileEntry{ s.script, s.function }).first;
			}
			auto& e = it->second;
			e.slices += s.count;
			e.cutOff += s.cutOff;
			e.backedUp += backedUp ? s.count : 0;
			e.peak = std::max(e.peak, s.count);
			++e.looks;
		}
	}

	void ScriptProfile::NoteUnavailable(std::string reason)
	{
		std::lock_guard lock(_mutex);
		_unavailable = std::move(reason);
	}

	ScriptProfileStats ScriptProfile::Stats() const
	{
		std::lock_guard lock(_mutex);
		return _stats;
	}

	std::vector<ScriptProfileEntry> ScriptProfile::TopLocked(std::size_t n, bool backedUp) const
	{
		const auto value = [backedUp](const ScriptProfileEntry& e) { return backedUp ? e.backedUp : e.slices; };
		std::vector<ScriptProfileEntry> v;
		v.reserve(_entries.size());
		for (const auto& [key, e] : _entries) {
			if (value(e) > 0) {
				v.push_back(e);
			}
		}
		std::sort(v.begin(), v.end(), [&](const ScriptProfileEntry& a, const ScriptProfileEntry& b) {
			return value(a) != value(b) ? value(a) > value(b) : std::tie(a.script, a.function) < std::tie(b.script, b.function);
		});
		if (v.size() > n) {
			v.resize(n);
		}
		return v;
	}

	std::vector<ScriptProfileEntry> ScriptProfile::Top(std::size_t n, bool backedUp) const
	{
		std::lock_guard lock(_mutex);
		return TopLocked(n, backedUp);
	}

	std::string ScriptProfile::Report(std::size_t topN) const
	{
		std::lock_guard lock(_mutex);
		std::string r;
		if (!_unavailable.empty()) {
			r += std::format("Script time: not available ({})\n", _unavailable);
		}
		if (_stats.slices == 0) {
			return r;
		}
		r += std::format("Script time: {} looks; {:.1f} scripts had work to do per frame on average, most {} (each gets one slice of up to 100 instructions per frame)\n",
			_stats.looks, _stats.Average(), _stats.peak);
		for (const auto& e : TopLocked(topN, false)) {
			r += std::format("  {:5.1f}%  {}  (busy in {:.0f}% of looks, at most {} at once; {:.0f}% cut off mid-work)\n", Percent(e.slices, _stats.slices), Name(e),
				Percent(e.looks, _stats.looks), e.peak, Percent(e.cutOff, e.slices));
		}
		if (_stats.backedUp > 0) {
			std::string top;
			for (const auto& e : TopLocked(5, true)) {
				top += std::format("{}{} {:.0f}%", top.empty() ? "" : ", ", Name(e), Percent(e.backedUp, _stats.backedUp));
			}
			r += std::format("  while the VM was backed up: {}\n", top.empty() ? "(not named)" : top);
		}
		if (_stats.unnamed > 0) {
			r += std::format("  not named: {:.1f}%\n", Percent(_stats.unnamed, _stats.slices));
		}
		return r;
	}

	void UpdateTimes::Add(double ms) noexcept
	{
		++frames;
		totalMs += ms;
		maxMs = std::max(maxMs, ms);
		const auto it = std::lower_bound(kEdges.begin(), kEdges.end(), ms);
		++buckets[static_cast<std::size_t>(it - kEdges.begin())];
	}

	double UpdateTimes::Within(double share) const noexcept
	{
		std::uint64_t seen = 0;
		for (std::size_t i = 0; i < kEdges.size(); ++i) {
			seen += buckets[i];
			if (static_cast<double>(seen) >= share * static_cast<double>(frames)) {
				return std::min(kEdges[i], maxMs);
			}
		}
		return maxMs;
	}

	void VMUpdateTimer::Begin(const VMRegistrations& r, TimePoint now)
	{
		std::lock_guard lock(_mutex);
		_start = now;
		_open = true;
		_stats.now = r;
		_stats.peak.timers = std::max(_stats.peak.timers, r.timers);
		_stats.peak.lineOfSight = std::max(_stats.peak.lineOfSight, r.lineOfSight);
		_stats.peak.distance = std::max(_stats.peak.distance, r.distance);
		_stats.peak.stackMemory = std::max(_stats.peak.stackMemory, r.stackMemory);
		_stats.peak.stackMemoryLimit = r.stackMemoryLimit;
	}

	void VMUpdateTimer::End(UpdateKind kind, TimePoint now)
	{
		std::lock_guard lock(_mutex);
		if (!_open) {
			return;
		}
		_open = false;
		const double ms = std::max(0.0, std::chrono::duration<double, std::milli>(now - _start).count());
		if (ms > kLongMs) {
			++_stats.longUpdates;
			_stats.longestMs = std::max(_stats.longestMs, ms);
			return;
		}
		_stats.byKind[static_cast<std::size_t>(kind)].Add(ms);
	}

	VMUpdateStats VMUpdateTimer::Stats() const
	{
		std::lock_guard lock(_mutex);
		return _stats;
	}

	std::string VMUpdateTimer::Report() const
	{
		const auto s = Stats();
		const auto line = [](const UpdateTimes& t) {
			return std::format("{:.2f} ms per frame on average, 95% within {:.2f} ms, longest {:.2f} ms ({} frames)", t.Average(), t.Within(0.95), t.maxMs, t.frames);
		};
		const auto& normal = s.Of(UpdateKind::Normal);
		const auto& backedUp = s.Of(UpdateKind::BackedUp);
		const auto& raised = s.Of(UpdateKind::Raised);
		std::string r;
		if (normal.frames > 0) {
			r += std::format("Papyrus VM: its update takes {}\n", line(normal));
		}
		if (backedUp.frames > 0) {
			r += std::format("Papyrus VM: while backed up, {}\n", line(backedUp));
		}
		if (raised.frames > 0) {
			r += std::format("Papyrus VM: while backed up with the budget raised, {}\n", line(raised));
		}
		if (s.longUpdates > 0) {
			r += std::format("Papyrus VM: {} update(s) over {:.0f} ms left out, longest {:.0f} ms (normal around loading screens)\n", s.longUpdates, kLongMs, s.longestMs);
		}
		if (!r.empty()) {
			r += std::format("Papyrus VM: checked every frame before scripts run: {} script timers (most {}), {} distance (most {}) and {} line-of-sight (most {}) registrations; "
							 "stack memory {} KB (most {} KB{})\n",
				s.now.timers, s.peak.timers, s.now.distance, s.peak.distance, s.now.lineOfSight, s.peak.lineOfSight, s.now.stackMemory / 1024, s.peak.stackMemory / 1024,
				s.now.stackMemoryLimit ? std::format(", limit {} KB", s.now.stackMemoryLimit / 1024) : std::string());
		}
		return r;
	}
}
