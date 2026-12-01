#include "rff/StormDetector.h"

#include <algorithm>
#include <format>
#include <utility>

namespace rff
{
	namespace
	{
		constexpr auto kWindow = std::chrono::seconds(1);
		constexpr std::size_t kMaxTargetsPerWindow = 4096;  // bounds memory under extreme load
		constexpr std::size_t kMaxKeysPerTarget = 4096;
	}

	bool StormDetector::IsCandidate(EventType t) noexcept
	{
		switch (t) {
		case EventType::Hit:
		case EventType::MagicEffectApply:
		case EventType::ItemAdded:
		case EventType::ItemRemoved:
		case EventType::Activate:
		case EventType::Equip:
		case EventType::Unequip:
			return true;
		default:
			return false;
		}
	}

	void StormDetector::Observe(const Event& e, TimePoint now)
	{
		if (!IsCandidate(e.type)) {
			return;
		}
		std::lock_guard lock(_mutex);
		if (_windowStart == TimePoint{}) {
			_windowStart = now;
		} else if (now - _windowStart >= kWindow) {
			CloseWindow();
			_windowStart = now;
		}
		// The "target" a script receives the event on: the victim for hits and
		// effects, the container for inventory, the activated ref, the actor for equips.
		FormID target = e.target;
		if (e.type == EventType::ItemRemoved || e.type == EventType::Equip || e.type == EventType::Unequip) {
			target = e.source;
		}
		const Key key{ e.type, target };
		auto it = _current.find(key);
		if (it == _current.end()) {
			if (_current.size() >= kMaxTargetsPerWindow) {
				return;
			}
			it = _current.emplace(key, Window{}).first;
		}
		auto& w = it->second;
		++w.count;
		const auto other = e.type == EventType::ItemRemoved ? e.target : e.source;
		if (w.objects.size() < 32 || w.objects.contains(e.object)) {
			++w.objects[e.object];
		}
		if (w.sources.size() < 32 || w.sources.contains(other)) {
			++w.sources[other];
		}
		if (w.merged.size() < kMaxKeysPerTarget) {
			// Phase 2 would merge identical (source, object) events within one coalesce window.
			const auto sub = static_cast<std::uint64_t>((now - _windowStart) / _cfg.coalesceWindow);
			w.merged.insert((static_cast<std::uint64_t>(other) * 0x9E3779B97F4A7C15ull) ^ (static_cast<std::uint64_t>(e.object) << 8) ^ sub);
		}
	}

	void StormDetector::CloseWindow()
	{
		for (const auto& [key, w] : _current) {
			if (w.count < _cfg.threshold) {
				continue;
			}
			++_stormWindows;
			_activity = true;
			const auto mapKey = std::make_pair(static_cast<int>(key.type), key.target);
			auto it = _storms.find(mapKey);
			if (it == _storms.end()) {
				if (_storms.size() >= _cfg.maxStorms) {
					// Replace the least recently seen record.
					auto oldest = std::min_element(_storms.begin(), _storms.end(),
						[](const auto& a, const auto& b) { return a.second.lastSeen < b.second.lastSeen; });
					_storms.erase(oldest);
				}
				it = _storms.emplace(mapKey, StormRecord{ key.type, key.target }).first;
			}
			auto& r = it->second;
			++r.windows;
			r.events += w.count;
			r.wouldDeliver += std::max<std::size_t>(1, w.merged.size());
			r.peakPerSecond = std::max(r.peakPerSecond, w.count);
			r.lastSeen = _windowStart;
			auto top = [](const std::unordered_map<FormID, std::uint32_t>& m) {
				FormID best = 0;
				std::uint32_t n = 0;
				for (const auto& [id, c] : m) {
					if (c > n || (c == n && id < best)) {
						best = id;
						n = c;
					}
				}
				return best;
			};
			r.topObject = top(w.objects);
			r.topSource = top(w.sources);
		}
		_current.clear();
	}

	void StormDetector::Flush(TimePoint now)
	{
		std::lock_guard lock(_mutex);
		CloseWindow();
		_windowStart = now;
	}

	void StormDetector::Tick(TimePoint now)
	{
		std::lock_guard lock(_mutex);
		if (_windowStart != TimePoint{} && now - _windowStart >= kWindow) {
			CloseWindow();
			_windowStart = TimePoint{};  // the next event opens a fresh window
		}
	}

	std::vector<StormRecord> StormDetector::Top(std::size_t n) const
	{
		std::vector<StormRecord> out;
		{
			std::lock_guard lock(_mutex);
			for (const auto& [k, r] : _storms) {
				out.push_back(r);
			}
		}
		std::sort(out.begin(), out.end(), [](const StormRecord& a, const StormRecord& b) {
			return a.events != b.events ? a.events > b.events : a.target < b.target;
		});
		if (out.size() > n) {
			out.resize(n);
		}
		return out;
	}

	std::uint64_t StormDetector::StormWindows() const
	{
		std::lock_guard lock(_mutex);
		return _stormWindows;
	}

	std::string StormDetector::Report(std::size_t topN, const NameFn& nameOf) const
	{
		auto name = [&](FormID id) -> std::string {
			if (!id) {
				return "none";
			}
			const auto plugin = nameOf ? nameOf(id) : std::string();
			return plugin.empty() ? std::format("{:#010x}", id) : std::format("{:#010x} [{}]", id, plugin);
		};
		const auto top = Top(topN);
		std::uint64_t events = 0, deliver = 0;
		for (const auto& r : Top(1u << 20)) {
			events += r.events;
			deliver += r.wouldDeliver;
		}
		std::string s = std::format("Event storms (phase 2 dry run, nothing changed): {} storm-seconds, {} events; coalescing would deliver {} ({:.0f}% fewer)\n",
			StormWindows(), events, deliver, events ? 100.0 * (1.0 - static_cast<double>(deliver) / static_cast<double>(events)) : 0.0);
		for (const auto& r : top) {
			s += std::format("  {:<17} on {}: peak {}/s over {} s, {} events -> {} ({:.0f}% fewer) | mostly {} from {}\n", EventTypeName(r.type),
				name(r.target), r.peakPerSecond, r.windows, r.events, r.wouldDeliver, r.Reduction() * 100.0, name(r.topObject), name(r.topSource));
		}
		return s;
	}

	bool StormDetector::ConsumeActivity()
	{
		std::lock_guard lock(_mutex);
		return std::exchange(_activity, false);
	}
}
