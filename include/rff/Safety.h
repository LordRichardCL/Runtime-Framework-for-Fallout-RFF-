#pragma once
// Papyrus Safety Net primitives: rate limiting, backpressure, profiling.

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

#include "rff/Event.h"

namespace rff
{
	// Classic token bucket. Not thread-safe by itself; owned by the dispatcher thread.
	class TokenBucket
	{
	public:
		TokenBucket() = default;
		TokenBucket(float ratePerSecond, float burst) noexcept;

		bool TryConsume(TimePoint now, float tokens = 1.0f) noexcept;
		[[nodiscard]] float Available(TimePoint now) const noexcept;
		void Configure(float ratePerSecond, float burst) noexcept;

	private:
		void Refill(TimePoint now) noexcept;

		float _rate{ 100.0f };
		float _burst{ 200.0f };
		float _tokens{ 200.0f };
		TimePoint _last{};
	};

	enum class LoadLevel : std::uint8_t
	{
		Normal,
		Elevated,
		Critical
	};

	[[nodiscard]] std::string_view LoadLevelName(LoadLevel l) noexcept;

	// Tracks how long the main thread takes to service our delivery pump. That
	// latency is a direct, engine-version-independent measurement of how busy the
	// game/VM thread is. The level steers how many Papyrus events we release.
	class BackpressureMonitor
	{
	public:
		BackpressureMonitor(std::uint32_t elevatedMs, std::uint32_t criticalMs) noexcept;

		void RecordPumpLatency(Duration latency) noexcept;  // thread-safe
		[[nodiscard]] LoadLevel Level() const noexcept;
		[[nodiscard]] float SmoothedLatencyMs() const noexcept;
		// Fraction of the configured delivery budget to use right now.
		[[nodiscard]] float BudgetScale() const noexcept;
		void ForceLevel(std::optional<LoadLevel> level) noexcept;  // diagnostics / tests
		// A second load signal (e.g. Papyrus VM suspended stacks). Level() reports
		// the worse of the pump-latency level and this one.
		void SetExternalLevel(LoadLevel level) noexcept { _external.store(static_cast<int>(level), std::memory_order_relaxed); }
		[[nodiscard]] LoadLevel LatencyLevel() const noexcept { return static_cast<LoadLevel>(_level.load(std::memory_order_relaxed)); }

	private:
		std::atomic<float> _ewmaMs{ 0.0f };
		std::atomic<int> _level{ 0 };
		std::atomic<int> _forced{ -1 };
		std::atomic<int> _external{ 0 };
		float _elevated;
		float _critical;
	};

	// Lock-free counters per event type plus a coarse latency histogram.
	class Profiler
	{
	public:
		struct TypeCounters
		{
			std::atomic<std::uint64_t> published{ 0 };
			std::atomic<std::uint64_t> delivered{ 0 };
			std::atomic<std::uint64_t> coalesced{ 0 };
			std::atomic<std::uint64_t> throttled{ 0 };
			std::atomic<std::uint64_t> dropped{ 0 };
			std::atomic<std::uint64_t> noSubscribers{ 0 };
		};

		// Latency from publish to Papyrus hand-off, in buckets:
		// <1ms, <5ms, <16ms, <33ms, <100ms, <250ms, <1s, >=1s
		static constexpr std::size_t kLatencyBuckets = 8;

		TypeCounters& For(EventType t) noexcept { return _types[static_cast<std::size_t>(t)]; }
		const TypeCounters& For(EventType t) const noexcept { return _types[static_cast<std::size_t>(t)]; }

		void RecordDeliveryLatency(Duration d) noexcept;
		[[nodiscard]] std::array<std::uint64_t, kLatencyBuckets> LatencyHistogram() const noexcept;
		[[nodiscard]] std::uint64_t Total(std::atomic<std::uint64_t> TypeCounters::*field) const noexcept;
		[[nodiscard]] std::string Report() const;
		void Reset() noexcept;

	private:
		std::array<TypeCounters, kEventTypeCount> _types{};
		std::array<std::atomic<std::uint64_t>, kLatencyBuckets> _latency{};
	};
}
