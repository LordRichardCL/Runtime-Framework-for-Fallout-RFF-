#include "rff/Safety.h"

#include <algorithm>
#include <format>

namespace rff
{
	TokenBucket::TokenBucket(float ratePerSecond, float burst) noexcept
	{
		Configure(ratePerSecond, burst);
	}

	void TokenBucket::Configure(float ratePerSecond, float burst) noexcept
	{
		_rate = std::max(ratePerSecond, 0.001f);
		_burst = std::max(burst, 1.0f);
		_tokens = _burst;
		_last = TimePoint{};
	}

	void TokenBucket::Refill(TimePoint now) noexcept
	{
		if (_last == TimePoint{}) {
			_last = now;
			return;
		}
		if (now <= _last) {
			return;
		}
		const float secs = std::chrono::duration<float>(now - _last).count();
		_tokens = std::min(_burst, _tokens + secs * _rate);
		_last = now;
	}

	bool TokenBucket::TryConsume(TimePoint now, float tokens) noexcept
	{
		Refill(now);
		if (_tokens >= tokens) {
			_tokens -= tokens;
			return true;
		}
		return false;
	}

	float TokenBucket::Available(TimePoint now) const noexcept
	{
		auto copy = *this;
		copy.Refill(now);
		return copy._tokens;
	}

	std::string_view LoadLevelName(LoadLevel l) noexcept
	{
		switch (l) {
		case LoadLevel::Normal:
			return "Normal";
		case LoadLevel::Elevated:
			return "Elevated";
		case LoadLevel::Critical:
			return "Critical";
		}
		return "?";
	}

	BackpressureMonitor::BackpressureMonitor(std::uint32_t elevatedMs, std::uint32_t criticalMs) noexcept :
		_elevated(static_cast<float>(elevatedMs)),
		_critical(static_cast<float>(std::max(criticalMs, elevatedMs + 1)))
	{}

	void BackpressureMonitor::RecordPumpLatency(Duration latency) noexcept
	{
		const float ms = std::chrono::duration<float, std::milli>(latency).count();
		// EWMA with alpha 0.2: reacts within a handful of frames, ignores single hitches.
		float prev = _ewmaMs.load(std::memory_order_relaxed);
		float next;
		do {
			next = prev == 0.0f ? ms : prev * 0.8f + ms * 0.2f;
		} while (!_ewmaMs.compare_exchange_weak(prev, next, std::memory_order_relaxed));

		// Hysteresis: step down only once latency falls well below the threshold.
		int level = _level.load(std::memory_order_relaxed);
		int target = level;
		if (next >= _critical) {
			target = 2;
		} else if (next >= _elevated) {
			target = std::max(1, level == 2 && next > _critical * 0.75f ? 2 : 1);
		} else if (next < _elevated * 0.75f) {
			target = 0;
		}
		_level.store(target, std::memory_order_relaxed);
	}

	LoadLevel BackpressureMonitor::Level() const noexcept
	{
		const int forced = _forced.load(std::memory_order_relaxed);
		if (forced >= 0) {
			return static_cast<LoadLevel>(forced);
		}
		return static_cast<LoadLevel>(std::max(_level.load(std::memory_order_relaxed), _external.load(std::memory_order_relaxed)));
	}

	float BackpressureMonitor::SmoothedLatencyMs() const noexcept { return _ewmaMs.load(std::memory_order_relaxed); }

	float BackpressureMonitor::BudgetScale() const noexcept
	{
		switch (Level()) {
		case LoadLevel::Normal:
			return 1.0f;
		case LoadLevel::Elevated:
			return 0.4f;
		case LoadLevel::Critical:
			return 0.1f;
		}
		return 1.0f;
	}

	void BackpressureMonitor::ForceLevel(std::optional<LoadLevel> level) noexcept
	{
		_forced.store(level ? static_cast<int>(*level) : -1, std::memory_order_relaxed);
	}

	void Profiler::RecordDeliveryLatency(Duration d) noexcept
	{
		using namespace std::chrono_literals;
		static constexpr Duration bounds[] = { 1ms, 5ms, 16ms, 33ms, 100ms, 250ms, 1000ms };
		std::size_t i = 0;
		while (i < std::size(bounds) && d >= bounds[i]) {
			++i;
		}
		_latency[i].fetch_add(1, std::memory_order_relaxed);
	}

	std::array<std::uint64_t, Profiler::kLatencyBuckets> Profiler::LatencyHistogram() const noexcept
	{
		std::array<std::uint64_t, kLatencyBuckets> out{};
		for (std::size_t i = 0; i < kLatencyBuckets; ++i) {
			out[i] = _latency[i].load(std::memory_order_relaxed);
		}
		return out;
	}

	std::uint64_t Profiler::Total(std::atomic<std::uint64_t> TypeCounters::*field) const noexcept
	{
		std::uint64_t sum = 0;
		for (const auto& t : _types) {
			sum += (t.*field).load(std::memory_order_relaxed);
		}
		return sum;
	}

	std::string Profiler::Report() const
	{
		std::string out = std::format("{:<18}{:>12}{:>12}{:>11}{:>11}{:>9}\n", "event", "published", "delivered", "coalesced", "throttled", "dropped");
		for (std::size_t i = 0; i < kEventTypeCount; ++i) {
			const auto& t = _types[i];
			const auto pub = t.published.load(std::memory_order_relaxed);
			if (pub == 0) {
				continue;
			}
			out += std::format("{:<18}{:>12}{:>12}{:>11}{:>11}{:>9}\n", EventTypeName(static_cast<EventType>(i)), pub,
				t.delivered.load(), t.coalesced.load(), t.throttled.load(), t.dropped.load());
		}
		const auto h = LatencyHistogram();
		out += std::format("latency  <1ms:{} <5ms:{} <16ms:{} <33ms:{} <100ms:{} <250ms:{} <1s:{} >=1s:{}\n", h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7]);
		return out;
	}

	void Profiler::Reset() noexcept
	{
		for (auto& t : _types) {
			t.published = 0;
			t.delivered = 0;
			t.coalesced = 0;
			t.throttled = 0;
			t.dropped = 0;
			t.noSubscribers = 0;
		}
		for (auto& l : _latency) {
			l = 0;
		}
	}
}
