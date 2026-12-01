#pragma once
// Global Event Bus.
//
//   hook threads ──Publish──► EventQueue ──► dispatcher thread
//                                              │  observers (caches, rule triggers)
//                                              │  pending list (coalescing, bounded backlog)
//                                              │  fan-out: filters + per-subscriber rate limits
//                                              ▼
//                                          outbound deliveries
//                                              │  (main thread pump, budget scaled by backpressure)
//                                              ▼
//                                          IPapyrusSink::Deliver  ──► Papyrus
//
// Guarantees:
//  * Ordered: deliveries to any receiver occur in publish order.
//  * No silent drops: every event is either delivered, merged (coalesced),
//    rate-limited, or dropped with a counter + log line.
//  * Isolation: a receiver that keeps failing is quarantined; it cannot stall
//    other receivers because the main-thread pump has a fixed budget.

#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <thread>
#include <unordered_map>
#include <vector>

#include "rff/Config.h"
#include "rff/EventQueue.h"
#include "rff/Platform.h"
#include "rff/Safety.h"

namespace rff
{
	class BinaryWriter;
	class BinaryReader;

	using SubscriptionId = std::uint64_t;

	struct EventFilter
	{
		FormID source{ 0 };  // 0 = any
		FormID target{ 0 };
		FormID object{ 0 };
		std::string customName;  // Custom events only; empty = any

		[[nodiscard]] bool Matches(const Event& e, std::string_view customTag) const noexcept;
		friend bool operator==(const EventFilter&, const EventFilter&) = default;
	};

	struct SubscriptionInfo
	{
		SubscriptionId id;
		Receiver receiver;
		EventType type;
		EventFilter filter;
		std::string owner;  // free-form mod name for diagnostics
		std::uint64_t delivered;
		std::uint64_t throttled;
		std::uint32_t failures;
	};

	class EventBus
	{
	public:
		using Observer = std::function<void(const Event&)>;
		using WakeFn = std::function<void()>;

		EventBus(const Config& config, Profiler& profiler, BackpressureMonitor& backpressure);
		~EventBus();
		EventBus(const EventBus&) = delete;
		EventBus& operator=(const EventBus&) = delete;

		// ---- producers (any thread) ----
		bool Publish(const Event& e);
		// Custom (mod-defined) events carry a name; stored in a small intern table.
		bool PublishCustom(std::string_view name, Event e);
		[[nodiscard]] std::string CustomName(std::uint32_t id) const;

		// Deliveries that bypass event fan-out (task callbacks, timers, rules).
		void EnqueueDirect(Delivery d);

		// ---- subscriptions (any thread) ----
		SubscriptionId Subscribe(Receiver r, EventType type, EventFilter filter = {}, std::string owner = {});
		bool Unsubscribe(Receiver r, EventType type, const EventFilter* filter = nullptr);
		std::size_t UnsubscribeAll(Receiver r);
		void ClearSubscriptions();
		[[nodiscard]] bool HasSubscribers(EventType type) const noexcept;
		[[nodiscard]] std::size_t SubscriptionCount() const;
		[[nodiscard]] std::vector<SubscriptionInfo> ListSubscriptions() const;

		// Native observers see every raw event on the dispatcher thread, before
		// coalescing or rate limiting. They must be fast and thread-safe.
		// May be added at any time; returns an id for RemoveObserver.
		std::uint32_t AddObserver(Observer o);
		void RemoveObserver(std::uint32_t id);

		// ---- lifecycle ----
		void Start(WakeFn wakeMainThread);
		void Stop();
		// Drops all in-flight events and deliveries (new game / load game).
		void ResetInFlight();

		// ---- main thread ----
		// Delivers up to the backpressure-scaled budget. Returns deliveries made.
		std::size_t Pump(IPapyrusSink& sink);
		// Called by the scheduler shim when the posted pump actually runs.
		void NotePumpStarted();

		// Synchronous processing for tests and for hosts without a dispatcher thread:
		// drains the queue and fans out exactly like the dispatcher thread would.
		void DispatchOnce();

		// ---- persistence ----
		void Serialize(BinaryWriter& w) const;
		// remap: old VM handle -> new handle (nullopt drops the subscription)
		bool Deserialize(BinaryReader& r, const std::function<std::optional<VMHandle>(VMHandle)>& remap);

		struct Stats
		{
			EventQueue::Stats queue;
			std::size_t pending{ 0 };
			std::size_t outbound{ 0 };
			std::uint64_t pumps{ 0 };
			std::uint64_t quarantined{ 0 };
			std::uint64_t receiversGone{ 0 };
		};
		[[nodiscard]] Stats GetStats() const;

	private:
		struct SubState
		{
			TokenBucket bucket;  // dispatcher thread only
			std::atomic<std::uint64_t> delivered{ 0 };
			std::atomic<std::uint64_t> throttled{ 0 };
			std::atomic<std::uint32_t> failures{ 0 };
			std::atomic<bool> dead{ false };
		};

		struct Subscription
		{
			SubscriptionId id;
			Receiver receiver;
			EventType type;
			EventFilter filter;
			std::string owner;
			std::shared_ptr<SubState> state;
		};

		using Table = std::array<std::vector<Subscription>, kEventTypeCount>;

		void ThreadMain();
		void Ingest(std::vector<Event>& batch);
		void FanOut();
		void MaybeWake();
		void PruneDead();
		[[nodiscard]] std::shared_ptr<const Table> Snapshot() const;
		void Mutate(const std::function<void(Table&)>& fn);
		void RecountTypes(const Table& t);

		const Config& _config;
		Profiler& _profiler;
		BackpressureMonitor& _backpressure;

		EventQueue _queue;

		// Subscription table, copy-on-write.
		mutable std::mutex _subsMutex;
		std::shared_ptr<const Table> _subs;
		std::array<std::atomic<std::uint32_t>, kEventTypeCount> _subCounts{};
		std::atomic<SubscriptionId> _nextSubId{ 1 };
		std::atomic<bool> _needsPrune{ false };

		// Observers, copy-on-write.
		mutable std::mutex _obsMutex;
		std::shared_ptr<const std::vector<std::pair<std::uint32_t, Observer>>> _observers{
			std::make_shared<const std::vector<std::pair<std::uint32_t, Observer>>>()
		};
		std::uint32_t _nextObserverId{ 1 };

		// Custom event names.
		mutable std::shared_mutex _namesMutex;
		std::vector<std::string> _customNames;

		// Dispatcher-owned state (also used by DispatchOnce under _dispatchMutex).
		mutable std::mutex _dispatchMutex;
		std::deque<Event> _pending;
		std::unordered_map<CoalesceKey, std::uint64_t, CoalesceKeyHash> _coalesceIndex;
		std::uint64_t _droppedSinceLog{ 0 };
		TimePoint _lastDropLog{};

		// Outbound deliveries (dispatcher -> main thread). Event deliveries keep a
		// reference to their subscription state so the pump needs no lookups.
		struct OutItem
		{
			Delivery delivery;
			std::shared_ptr<SubState> state;
		};
		mutable std::mutex _outMutex;
		std::deque<OutItem> _outbound;

		std::atomic<bool> _pumpScheduled{ false };
		std::atomic<std::int64_t> _pumpPostedAt{ 0 };
		std::atomic<std::uint64_t> _pumps{ 0 };
		std::atomic<std::uint64_t> _quarantined{ 0 };
		std::atomic<std::uint64_t> _receiversGone{ 0 };

		WakeFn _wake;
		std::thread _thread;
		std::atomic<bool> _running{ false };
	};
}
