#include "rff/BacklogCensus.h"

#include "rff/Analysis.h"  // FormIDInObjectText

#include <algorithm>
#include <format>
#include <tuple>

namespace rff
{
	namespace
	{
		void SortAndCut(std::vector<CensusEntry>& v, std::size_t n)
		{
			std::sort(v.begin(), v.end(), [](const CensusEntry& a, const CensusEntry& b) {
				return a.waiting != b.waiting ? a.waiting > b.waiting : std::tie(a.script, a.function) < std::tie(b.script, b.function);
			});
			if (v.size() > n) {
				v.resize(n);
			}
		}

		double Percent(std::uint64_t part, std::uint64_t whole)
		{
			return whole ? 100.0 * static_cast<double>(part) / static_cast<double>(whole) : 0.0;
		}
	}

	bool BacklogCensus::Claim(LoadLevel level, std::uint32_t waiting, TimePoint now)
	{
		if (level == LoadLevel::Normal || waiting < kMinWaiting) {
			return false;
		}
		std::lock_guard lock(_mutex);
		if (!_unavailable.empty() || now < _next) {
			return false;
		}
		_next = now + kInterval;
		return true;
	}

	void BacklogCensus::Add(const WaitingCallSample& sample, TimePoint now)
	{
		if (sample.Total() == 0 && sample.suspended == 0) {
			return;
		}
		std::lock_guard lock(_mutex);
		++_stats.samples;
		_stats.waiting += sample.Total();
		_stats.returns += sample.returns;
		_stats.unnamed += sample.unnamed;
		_stats.peakTotal = std::max(_stats.peakTotal, sample.Total());
		_stats.peakOverflow = std::max(_stats.peakOverflow, sample.overflow);
		_stats.samplesWithOverflow += sample.overflow > 0 ? 1 : 0;
		_stats.suspended += sample.suspended;
		_stats.suspendedOnMemory += sample.suspendedOnMemory;
		_stats.peakSuspended = std::max(_stats.peakSuspended, sample.suspended);
		_stats.maxLockedMs = std::max(_stats.maxLockedMs, sample.lockedMs);
		// Never hold the game's queue for more than 0.1% of the time.
		const auto pause = std::chrono::duration_cast<Duration>(std::chrono::duration<double, std::milli>(sample.lockedMs * 1000.0));
		_next = std::max(_next, now + std::max(kInterval, pause));
		for (const auto& c : sample.calls) {
			auto key = std::pair(c.script, c.function);
			auto it = _entries.find(key);
			if (it == _entries.end()) {
				if (_entries.size() >= kMaxTracked) {
					_stats.unnamed += c.count;
					continue;
				}
				it = _entries.emplace(std::move(key), CensusEntry{ c.script, c.function }).first;
			}
			auto& e = it->second;
			e.waiting += c.count;
			e.peak = std::max(e.peak, c.count);
			++e.samples;
		}
		std::map<std::pair<std::string, std::string>, std::uint32_t> perObject;  // in this sample
		for (const auto& b : sample.blocked) {
			auto key = std::pair(b.object, b.script);
			if (!_busy.contains(key) && _busy.size() >= kMaxTracked) {
				continue;
			}
			auto& e = _busy[key];
			e.waiting += b.count;
			if (e.functions.size() < 16 || e.functions.contains(b.function)) {
				e.functions[b.function] += b.count;
			}
			perObject[std::move(key)] += b.count;
		}
		for (const auto& [key, count] : perObject) {
			auto& e = _busy[key];
			e.peak = std::max(e.peak, count);
			++e.samples;
		}
	}

	void BacklogCensus::NoteUnavailable(std::string reason)
	{
		std::lock_guard lock(_mutex);
		_unavailable = std::move(reason);
	}

	BacklogCensusStats BacklogCensus::Stats() const
	{
		std::lock_guard lock(_mutex);
		return _stats;
	}

	std::vector<CensusEntry> BacklogCensus::TopLocked(std::size_t n) const
	{
		std::vector<CensusEntry> v;
		v.reserve(_entries.size());
		for (const auto& [key, e] : _entries) {
			v.push_back(e);
		}
		SortAndCut(v, n);
		return v;
	}

	std::vector<CensusEntry> BacklogCensus::TopFunctionsLocked(std::size_t n) const
	{
		// Peaks and sample counts of different scripts don't add up, so only `waiting` is set.
		std::map<std::string, std::uint64_t> sums;
		for (const auto& [key, e] : _entries) {
			sums[e.function] += e.waiting;
		}
		std::vector<CensusEntry> v;
		v.reserve(sums.size());
		for (const auto& [name, waiting] : sums) {
			CensusEntry e;
			e.function = name;
			e.waiting = waiting;
			v.push_back(std::move(e));
		}
		SortAndCut(v, n);
		return v;
	}

	std::vector<CensusEntry> BacklogCensus::Top(std::size_t n) const
	{
		std::lock_guard lock(_mutex);
		return TopLocked(n);
	}

	std::vector<CensusEntry> BacklogCensus::TopFunctions(std::size_t n) const
	{
		std::lock_guard lock(_mutex);
		return TopFunctionsLocked(n);
	}

	std::vector<BusyObject> BacklogCensus::TopBusyLocked(std::size_t n) const
	{
		std::vector<BusyObject> v;
		v.reserve(_busy.size());
		for (const auto& [key, e] : _busy) {
			const auto top = std::max_element(e.functions.begin(), e.functions.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
			v.push_back({ key.first, key.second, top != e.functions.end() ? top->first : std::string(), e.waiting, e.peak, e.samples });
		}
		std::sort(v.begin(), v.end(), [](const BusyObject& a, const BusyObject& b) {
			return a.waiting != b.waiting ? a.waiting > b.waiting : std::tie(a.object, a.script) < std::tie(b.object, b.script);
		});
		if (v.size() > n) {
			v.resize(n);
		}
		return v;
	}

	std::vector<BusyObject> BacklogCensus::TopBusyObjects(std::size_t n) const
	{
		std::lock_guard lock(_mutex);
		return TopBusyLocked(n);
	}

	std::string BacklogCensus::Report(std::size_t topN, const NameFn& pluginOf) const
	{
		std::lock_guard lock(_mutex);
		std::string r;
		if (!_unavailable.empty()) {
			r += std::format("Backlog census: not available ({})\n", _unavailable);
		}
		if (_stats.samples == 0) {
			return r;
		}
		r += std::format("Backlog census: {} look(s) while the VM was backed up; most at once: {} waiting calls, {} suspended stacks\n", _stats.samples,
			_stats.peakTotal, _stats.peakSuspended);
		if (_stats.peakOverflow > 0) {
			r += std::format("  up to {} were past the game's {}-call queue (in {} of {} looks); the game answers those last, newest first\n",
				_stats.peakOverflow, kGameQueueSize, _stats.samplesWithOverflow, _stats.samples);
		}
		std::string functions;
		for (const auto& f : TopFunctionsLocked(5)) {
			functions += std::format("{}{} {:.0f}%", functions.empty() ? "" : ", ", f.function, Percent(f.waiting, _stats.waiting));
		}
		if (_stats.returns > 0) {
			functions += std::format("{}results on their way back to a script {:.0f}%", functions.empty() ? "" : ", ", Percent(_stats.returns, _stats.waiting));
		}
		if (_stats.unnamed > 0) {
			functions += std::format("{}not named {:.0f}%", functions.empty() ? "" : ", ", Percent(_stats.unnamed, _stats.waiting));
		}
		if (!functions.empty()) {
			r += std::format("  what waits: {}\n", functions);
		}
		for (const auto& e : TopLocked(topN)) {
			r += std::format("  {:5.1f}%  {}.{}  (at most {} at once, in {} look(s))\n", Percent(e.waiting, _stats.waiting),
				e.script.empty() ? "(no script)" : e.script, e.function, e.peak, e.samples);
		}
		const auto busy = TopBusyLocked(topN);
		if (!busy.empty()) {
			r += "  suspended stacks wait for these busy objects (an object runs one script call at a time):\n";
			for (const auto& b : busy) {
				const auto id = FormIDInObjectText(b.object);
				const auto plugin = id && pluginOf ? pluginOf(*id) : std::string();
				r += std::format("  {:5.1f}%  {}{}  {}.{}  (at most {} at once, in {} look(s))\n", Percent(b.waiting, _stats.suspended),
					b.object.empty() ? "(unknown object)" : b.object, plugin.empty() ? "" : std::format(" [{}]", plugin), b.script, b.function, b.peak, b.samples);
			}
		}
		if (_stats.suspendedOnMemory > 0) {
			r += std::format("  {:.0f}% of the suspended stacks waited for stack memory; a higher iMaxAllocatedMemoryBytes would help (the game allows up to 1048576)\n",
				Percent(_stats.suspendedOnMemory, _stats.suspended));
		}
		return r;
	}
}
