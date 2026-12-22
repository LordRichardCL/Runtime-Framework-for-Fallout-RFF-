#include "rff/EventBus.h"

#include <algorithm>

#include "rff/Log.h"
#include "rff/Serialization.h"

namespace rff
{
	namespace
	{
		constexpr std::uint32_t kSubsSerialVersion = 2;
		constexpr std::size_t kIngestBatch = 1024;

		std::int64_t NowTicks() { return Clock::now().time_since_epoch().count(); }
	}

	bool EventFilter::Matches(const Event& e, std::string_view customTag) const noexcept
	{
		if (source != 0 && e.source != source) {
			return false;
		}
		if (target != 0 && e.target != target) {
			return false;
		}
		if (object != 0 && e.object != object) {
			return false;
		}
		if (!customName.empty() && !IEquals(customName, customTag)) {
			return false;
		}
		return true;
	}

	EventBus::EventBus(const Config& config, Profiler& profiler, BackpressureMonitor& backpressure) :
		_config(config),
		_profiler(profiler),
		_backpressure(backpressure),
		_queue(config.eventBus.queueCapacity),
		_subs(std::make_shared<Table>())
	{
		_customNames.emplace_back();  // id 0 = no name
	}

	EventBus::~EventBus() { Stop(); }

	// ------------------------------------------------------------ producers

	bool EventBus::Publish(const Event& e)
	{
		auto& counters = _profiler.For(e.type);
		counters.published.fetch_add(1, std::memory_order_relaxed);
		const auto r = _queue.Push(e);
		if (r != EventQueue::PushResult::Accepted) {
			counters.dropped.fetch_add(1, std::memory_order_relaxed);
			return false;
		}
		return true;
	}

	bool EventBus::PublishCustom(std::string_view name, Event e)
	{
		std::uint32_t id = 0;
		{
			std::shared_lock lock(_namesMutex);
			for (std::uint32_t i = 1; i < _customNames.size(); ++i) {
				if (IEquals(_customNames[i], name)) {
					id = i;
					break;
				}
			}
		}
		if (id == 0) {
			std::unique_lock lock(_namesMutex);
			// Another thread may have added it between the two locks.
			for (std::uint32_t i = 1; i < _customNames.size() && id == 0; ++i) {
				if (IEquals(_customNames[i], name)) {
					id = i;
				}
			}
			if (id == 0) {
				if (_customNames.size() >= 4096) {
					log::warn("EventBus: custom event name table full, rejecting '{}'", name);
					return false;
				}
				_customNames.emplace_back(name);
				id = static_cast<std::uint32_t>(_customNames.size() - 1);
			}
		}
		e.type = EventType::Custom;
		e.custom = id;
		return Publish(e);
	}

	std::string EventBus::CustomName(std::uint32_t id) const
	{
		std::shared_lock lock(_namesMutex);
		return id < _customNames.size() ? _customNames[id] : std::string{};
	}

	void EventBus::EnqueueDirect(Delivery d)
	{
		{
			std::lock_guard lock(_outMutex);
			_outbound.push_back({ std::move(d), nullptr });
		}
		MaybeWake();
	}

	// --------------------------------------------------------- subscriptions

	std::shared_ptr<const EventBus::Table> EventBus::Snapshot() const
	{
		std::lock_guard lock(_subsMutex);
		return _subs;
	}

	void EventBus::Mutate(const std::function<void(Table&)>& fn)
	{
		std::lock_guard lock(_subsMutex);
		auto next = std::make_shared<Table>(*_subs);
		fn(*next);
		RecountTypes(*next);
		_subs = std::move(next);
	}

	void EventBus::RecountTypes(const Table& t)
	{
		for (std::size_t i = 0; i < kEventTypeCount; ++i) {
			_subCounts[i].store(static_cast<std::uint32_t>(t[i].size()), std::memory_order_relaxed);
		}
	}

	SubscriptionId EventBus::Subscribe(Receiver r, EventType type, EventFilter filter, std::string owner)
	{
		if (!r.Valid() || type >= EventType::kCount) {
			return 0;
		}
		SubscriptionId result = 0;
		Mutate([&](Table& t) {
			auto& list = t[static_cast<std::size_t>(type)];
			for (const auto& s : list) {
				// Idempotent, like Papyrus RegisterFor*: same receiver + filter = same subscription.
				if (s.receiver == r && s.filter == filter && !s.state->dead.load()) {
					result = s.id;
					return;
				}
			}
			Subscription s;
			s.id = _nextSubId.fetch_add(1);
			s.receiver = r;
			s.type = type;
			s.filter = std::move(filter);
			s.owner = std::move(owner);
			s.state = std::make_shared<SubState>();
			s.state->bucket.Configure(_config.safety.subscriberRate, _config.safety.subscriberBurst);
			result = s.id;
			list.push_back(std::move(s));
		});
		log::debug("EventBus: subscription {} -> {} (handle {:#x})", result, EventTypeName(type), r.handle);
		return result;
	}

	bool EventBus::Unsubscribe(Receiver r, EventType type, const EventFilter* filter)
	{
		bool removed = false;
		Mutate([&](Table& t) {
			auto& list = t[static_cast<std::size_t>(type)];
			const auto before = list.size();
			std::erase_if(list, [&](const Subscription& s) {
				const bool match = s.receiver == r && (!filter || s.filter == *filter);
				if (match) {
					s.state->dead.store(true);  // drops deliveries already in flight
				}
				return match;
			});
			removed = list.size() != before;
		});
		return removed;
	}

	std::size_t EventBus::UnsubscribeAll(Receiver r)
	{
		std::size_t removed = 0;
		Mutate([&](Table& t) {
			for (auto& list : t) {
				removed += std::erase_if(list, [&](const Subscription& s) {
					const bool match = s.receiver == r;
					if (match) {
						s.state->dead.store(true);
					}
					return match;
				});
			}
		});
		return removed;
	}

	void EventBus::ClearSubscriptions()
	{
		Mutate([](Table& t) {
			for (auto& list : t) {
				for (auto& s : list) {
					s.state->dead.store(true);
				}
				list.clear();
			}
		});
	}

	bool EventBus::HasSubscribers(EventType type) const noexcept
	{
		return type < EventType::kCount && _subCounts[static_cast<std::size_t>(type)].load(std::memory_order_relaxed) != 0;
	}

	std::size_t EventBus::SubscriptionCount() const
	{
		const auto t = Snapshot();
		std::size_t n = 0;
		for (const auto& l : *t) {
			n += l.size();
		}
		return n;
	}

	std::vector<SubscriptionInfo> EventBus::ListSubscriptions() const
	{
		std::vector<SubscriptionInfo> out;
		const auto t = Snapshot();
		for (const auto& list : *t) {
			for (const auto& s : list) {
				out.push_back({ s.id, s.receiver, s.type, s.filter, s.owner, s.state->delivered.load(), s.state->throttled.load(), s.state->failures.load() });
			}
		}
		return out;
	}

	void EventBus::PruneDead()
	{
		if (!_needsPrune.exchange(false)) {
			return;
		}
		Mutate([](Table& t) {
			for (auto& list : t) {
				std::erase_if(list, [](const Subscription& s) { return s.state->dead.load(); });
			}
		});
	}

	std::uint32_t EventBus::AddObserver(Observer o)
	{
		std::lock_guard lock(_obsMutex);
		auto next = std::make_shared<std::vector<std::pair<std::uint32_t, Observer>>>(*_observers);
		const auto id = _nextObserverId++;
		next->emplace_back(id, std::move(o));
		_observers = std::move(next);
		return id;
	}

	void EventBus::RemoveObserver(std::uint32_t id)
	{
		std::lock_guard lock(_obsMutex);
		auto next = std::make_shared<std::vector<std::pair<std::uint32_t, Observer>>>(*_observers);
		std::erase_if(*next, [id](const auto& p) { return p.first == id; });
		_observers = std::move(next);
	}

	// ------------------------------------------------------------- lifecycle

	void EventBus::Start(WakeFn wakeMainThread)
	{
		if (_running.exchange(true)) {
			return;
		}
		_wake = std::move(wakeMainThread);
		_queue.Reopen();
		_thread = std::thread([this] { ThreadMain(); });
		log::info("EventBus: dispatcher started (queue {}, backlog {}, pump budget {})", _config.eventBus.queueCapacity,
			_config.eventBus.backlogCapacity, _config.eventBus.maxDeliveriesPerPump);
	}

	void EventBus::Stop()
	{
		if (!_running.exchange(false)) {
			return;
		}
		_queue.Close();
		if (_thread.joinable()) {
			_thread.join();
		}
		log::info("EventBus: dispatcher stopped");
	}

	void EventBus::ResetInFlight()
	{
		{
			std::lock_guard lock(_dispatchMutex);
			std::vector<Event> sink;
			while (_queue.PopBatch(sink, kIngestBatch, Duration::zero()) != 0) {
				sink.clear();
			}
			_pending.clear();
			_coalesceIndex.clear();
		}
		std::lock_guard lock(_outMutex);
		_outbound.clear();
	}

	void EventBus::ThreadMain()
	{
		const auto interval = std::chrono::milliseconds(_config.eventBus.dispatchIntervalMs);
		std::vector<Event> batch;
		batch.reserve(kIngestBatch);
		while (_running.load(std::memory_order_relaxed)) {
			batch.clear();
			_queue.PopBatch(batch, kIngestBatch, interval);
			std::lock_guard lock(_dispatchMutex);
			Ingest(batch);
			FanOut();
			PruneDead();
			MaybeWake();
		}
	}

	void EventBus::DispatchOnce()
	{
		std::vector<Event> batch;
		std::lock_guard lock(_dispatchMutex);
		while (_queue.PopBatch(batch, kIngestBatch, Duration::zero()) != 0) {
			Ingest(batch);
			batch.clear();
		}
		FanOut();
		PruneDead();
	}

	// ------------------------------------------------------- dispatcher work

	void EventBus::Ingest(std::vector<Event>& batch)
	{
		const auto now = Clock::now();
		std::shared_ptr<const std::vector<std::pair<std::uint32_t, Observer>>> observers;
		{
			std::lock_guard lock(_obsMutex);
			observers = _observers;
		}
		for (auto& e : batch) {
			for (const auto& [id, o] : *observers) {
				try {
					o(e);
				} catch (const std::exception& ex) {
					log::error("EventBus: observer threw on {}: {}", EventTypeName(e.type), ex.what());
				}
			}

			auto& counters = _profiler.For(e.type);
			if (!HasSubscribers(e.type)) {
				counters.noSubscribers.fetch_add(1, std::memory_order_relaxed);
				continue;
			}

			if (_config.eventBus.coalesce && GetEventTypeInfo(e.type).coalescable) {
				const auto key = MakeCoalesceKey(e);
				if (auto it = _coalesceIndex.find(key); it != _coalesceIndex.end()) {
					// Pending is sorted by sequence: binary search the earlier event.
					auto pos = std::lower_bound(_pending.begin(), _pending.end(), it->second,
						[](const Event& p, std::uint64_t seq) { return p.sequence < seq; });
					if (pos != _pending.end() && pos->sequence == it->second) {
						MergeInto(*pos, e);
						counters.coalesced.fetch_add(1, std::memory_order_relaxed);
						continue;
					}
				}
				if (_pending.size() < _config.eventBus.backlogCapacity) {
					_coalesceIndex[key] = e.sequence;
				}
			}

			if (_pending.size() >= _config.eventBus.backlogCapacity) {
				counters.dropped.fetch_add(1, std::memory_order_relaxed);
				++_droppedSinceLog;
				continue;
			}
			_pending.push_back(e);
		}

		if (_droppedSinceLog != 0 && now - _lastDropLog > std::chrono::seconds(1)) {
			log::warn("EventBus: backlog full ({} pending), dropped {} events; main thread load {} ({:.1f} ms)", _pending.size(),
				_droppedSinceLog, LoadLevelName(_backpressure.Level()), _backpressure.SmoothedLatencyMs());
			_droppedSinceLog = 0;
			_lastDropLog = now;
		}
	}

	void EventBus::FanOut()
	{
		if (_pending.empty()) {
			return;
		}
		// Keep the outbound buffer about two pumps deep. Anything beyond that waits
		// in _pending where it can still be coalesced instead of piling up as
		// per-receiver copies.
		const std::size_t highWater = std::max<std::size_t>(64, _config.eventBus.maxDeliveriesPerPump * 2);
		const auto table = Snapshot();
		const auto now = Clock::now();

		std::vector<OutItem> produced;
		std::size_t outSize;
		{
			std::lock_guard lock(_outMutex);
			outSize = _outbound.size();
		}

		while (!_pending.empty() && outSize + produced.size() < highWater) {
			Event e = _pending.front();
			_pending.pop_front();
			if (GetEventTypeInfo(e.type).coalescable) {
				const auto key = MakeCoalesceKey(e);
				if (auto it = _coalesceIndex.find(key); it != _coalesceIndex.end() && it->second == e.sequence) {
					_coalesceIndex.erase(it);
				}
			}

			auto& counters = _profiler.For(e.type);
			const auto customTag = e.type == EventType::Custom ? CustomName(e.custom) : std::string{};
			for (const auto& s : (*table)[static_cast<std::size_t>(e.type)]) {
				if (s.state->dead.load(std::memory_order_relaxed) || !s.filter.Matches(e, customTag)) {
					continue;
				}
				if (!s.state->bucket.TryConsume(now)) {
					s.state->throttled.fetch_add(1, std::memory_order_relaxed);
					counters.throttled.fetch_add(1, std::memory_order_relaxed);
					continue;
				}
				Delivery d;
				d.receiver = s.receiver;
				d.kind = DeliveryKind::Event;
				d.subscription = s.id;
				d.event = e;
				d.tag = customTag;
				produced.push_back({ std::move(d), s.state });
			}
		}

		if (!produced.empty()) {
			std::lock_guard lock(_outMutex);
			for (auto& d : produced) {
				_outbound.push_back(std::move(d));
			}
		}
	}

	void EventBus::MaybeWake()
	{
		bool hasWork;
		{
			std::lock_guard lock(_outMutex);
			hasWork = !_outbound.empty();
		}
		if (!hasWork || !_wake) {
			return;
		}
		if (!_pumpScheduled.exchange(true)) {
			_pumpPostedAt.store(NowTicks(), std::memory_order_relaxed);
			_wake();
		}
	}

	// ------------------------------------------------------------ main thread

	void EventBus::NotePumpStarted()
	{
		const auto posted = _pumpPostedAt.load(std::memory_order_relaxed);
		if (posted != 0) {
			_backpressure.RecordPumpLatency(Duration(NowTicks() - posted));
		}
		_pumpScheduled.store(false);
	}

	std::size_t EventBus::Pump(IPapyrusSink& sink)
	{
		_pumps.fetch_add(1, std::memory_order_relaxed);
		const auto budget = std::max<std::size_t>(1,
			static_cast<std::size_t>(static_cast<float>(_config.eventBus.maxDeliveriesPerPump) * _backpressure.BudgetScale()));

		std::vector<OutItem> work;
		{
			std::lock_guard lock(_outMutex);
			const auto n = std::min(budget, _outbound.size());
			work.reserve(n);
			for (std::size_t i = 0; i < n; ++i) {
				work.push_back(std::move(_outbound.front()));
				_outbound.pop_front();
			}
		}
		if (work.empty()) {
			return 0;
		}

		const auto now = Clock::now();
		std::size_t delivered = 0;
		for (const auto& [d, state] : work) {
			if (state && state->dead.load(std::memory_order_relaxed)) {
				continue;  // unsubscribed or quarantined while in flight
			}
			DeliveryResult r;
			try {
				r = sink.Deliver(d);
			} catch (const std::exception& ex) {
				log::error("EventBus: sink threw delivering to {:#x}: {}", d.receiver.handle, ex.what());
				r = DeliveryResult::Failed;
			}

			if (r == DeliveryResult::Ok) {
				++delivered;
				if (state) {
					state->failures.store(0, std::memory_order_relaxed);
					state->delivered.fetch_add(1, std::memory_order_relaxed);
					_profiler.For(d.event.type).delivered.fetch_add(1, std::memory_order_relaxed);
					_profiler.RecordDeliveryLatency(now - d.event.timestamp);
				}
				continue;
			}
			if (r == DeliveryResult::Skipped) {
				if (state) {
					state->failures.store(0, std::memory_order_relaxed);
				}
				continue;
			}
			if (!state) {
				log::warn("EventBus: direct delivery (kind {}) to {:#x} failed", static_cast<int>(d.kind), d.receiver.handle);
				continue;
			}
			if (r == DeliveryResult::ReceiverGone) {
				state->dead.store(true);
				_needsPrune.store(true);
				_receiversGone.fetch_add(1, std::memory_order_relaxed);
				log::info("EventBus: receiver {:#x} is gone, removing subscription {}", d.receiver.handle, d.subscription);
			} else if (state->failures.fetch_add(1) + 1 >= _config.safety.quarantineAfterFailures) {
				state->dead.store(true);
				_needsPrune.store(true);
				_quarantined.fetch_add(1, std::memory_order_relaxed);
				log::warn("EventBus: quarantined subscription {} ({:#x}) after {} consecutive failures", d.subscription,
					d.receiver.handle, _config.safety.quarantineAfterFailures);
			}
		}
		return delivered;
	}

	// ------------------------------------------------------------ persistence

	void EventBus::Serialize(BinaryWriter& w) const
	{
		const auto t = Snapshot();
		w.U32(kSubsSerialVersion);
		std::uint32_t n = 0;
		for (const auto& l : *t) {
			n += static_cast<std::uint32_t>(l.size());
		}
		w.U32(n);
		for (const auto& l : *t) {
			for (const auto& s : l) {
				w.U64(s.receiver.handle);
				w.Str(ScriptNames::Name(s.receiver.script));
				w.Str(EventTypeName(s.type));  // by name: stable across enum reordering
				w.U32(s.filter.source);
				w.U32(s.filter.target);
				w.U32(s.filter.object);
				w.Str(s.filter.customName);
				w.Str(s.owner);
			}
		}
	}

	bool EventBus::Deserialize(BinaryReader& r, const std::function<std::optional<VMHandle>(VMHandle)>& remap)
	{
		std::uint32_t version, n;
		if (!r.U32(version) || version != kSubsSerialVersion || !r.U32(n)) {
			log::error("EventBus: unsupported subscription record (version {})", version);
			return false;
		}
		std::size_t restored = 0, lost = 0;
		for (std::uint32_t i = 0; i < n; ++i) {
			Receiver rec;
			std::string script, typeName, custom, owner;
			EventFilter f;
			if (!r.U64(rec.handle) || !r.Str(script) || !r.Str(typeName) || !r.U32(f.source) || !r.U32(f.target) ||
				!r.U32(f.object) || !r.Str(custom) || !r.Str(owner)) {
				log::error("EventBus: truncated subscription record");
				return false;
			}
			f.customName = std::move(custom);
			rec.script = ScriptNames::Intern(script);
			const auto type = ParseEventType(typeName);
			const auto handle = remap ? remap(rec.handle) : std::optional<VMHandle>(rec.handle);
			const auto src = r.Remap(f.source), tgt = r.Remap(f.target), obj = r.Remap(f.object);
			if (!type || !handle || !src || !tgt || !obj) {
				++lost;
				continue;
			}
			rec.handle = *handle;
			f.source = *src;
			f.target = *tgt;
			f.object = *obj;
			Subscribe(rec, *type, std::move(f), std::move(owner));
			++restored;
		}
		log::info("EventBus: restored {} subscriptions ({} dropped: receiver or filter form no longer exists)", restored, lost);
		return true;
	}

	EventBus::Stats EventBus::GetStats() const
	{
		Stats s;
		s.queue = _queue.GetStats();
		{
			std::lock_guard lock(_dispatchMutex);
			s.pending = _pending.size();
		}
		{
			std::lock_guard lock(_outMutex);
			s.outbound = _outbound.size();
		}
		s.pumps = _pumps.load();
		s.quarantined = _quarantined.load();
		s.receiversGone = _receiversGone.load();
		return s;
	}
}
