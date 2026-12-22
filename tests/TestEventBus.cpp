#include "Fakes.h"
#include "Test.h"

#include <atomic>
#include <thread>

#include "rff/EventBus.h"
#include "rff/Serialization.h"

using namespace rff;
using namespace rfftest;

namespace
{
	struct Bus
	{
		explicit Bus(Config c = {}) :
			config(std::move(c)), backpressure(config.safety.elevatedLatencyMs, config.safety.criticalLatencyMs), bus(config, profiler, backpressure)
		{}
		Config config;
		Profiler profiler;
		BackpressureMonitor backpressure;
		EventBus bus;
	};

	Event Ev(EventType t, FormID src, FormID tgt, float value = 0, std::int32_t count = 0, FormID obj = 0)
	{
		Event e;
		e.type = t;
		e.source = src;
		e.target = tgt;
		e.object = obj;
		e.value = value;
		e.count = count;
		return e;
	}

	Receiver R(VMHandle h) { return Receiver{ h, 1 }; }
}

TEST_CASE("EventBus: ordered delivery to matching subscribers only")
{
	Bus b;
	FakeSink sink;
	b.bus.Subscribe(R(1), EventType::Hit);
	b.bus.Subscribe(R(2), EventType::Death);
	for (int i = 0; i < 10; ++i) {
		b.bus.Publish(Ev(EventType::Hit, 100, 200 + i, static_cast<float>(i)));
	}
	b.bus.Publish(Ev(EventType::Death, 100, 999));
	b.bus.Publish(Ev(EventType::Equip, 1, 2));  // nobody listens
	b.bus.DispatchOnce();
	b.bus.Pump(sink);

	const auto d = sink.Snapshot();
	CHECK_EQ(d.size(), 11u);
	for (int i = 0; i < 10; ++i) {
		CHECK(d[i].receiver.handle == 1);
		CHECK(d[i].event.target == static_cast<FormID>(200 + i));
		if (i > 0) {
			CHECK(d[i].event.sequence > d[i - 1].event.sequence);
		}
	}
	CHECK(d[10].receiver.handle == 2 && d[10].event.type == EventType::Death);
	CHECK_EQ(b.profiler.For(EventType::Equip).noSubscribers.load(), 1u);
	CHECK_EQ(b.profiler.For(EventType::Hit).delivered.load(), 10u);
}

TEST_CASE("EventBus: subscribe is idempotent and unsubscribe works")
{
	Bus b;
	FakeSink sink;
	const auto a = b.bus.Subscribe(R(1), EventType::Hit);
	const auto a2 = b.bus.Subscribe(R(1), EventType::Hit);
	CHECK_EQ(a, a2);
	CHECK_EQ(b.bus.SubscriptionCount(), 1u);
	b.bus.Subscribe(R(1), EventType::Death);
	CHECK_EQ(b.bus.UnsubscribeAll(R(1)), 2u);
	CHECK(!b.bus.HasSubscribers(EventType::Hit));
	b.bus.Publish(Ev(EventType::Hit, 1, 2));
	b.bus.DispatchOnce();
	CHECK_EQ(b.bus.Pump(sink), 0u);
}

TEST_CASE("EventBus: filters on source/target/object")
{
	Bus b;
	FakeSink sink;
	EventFilter onlyPlayerVictim;
	onlyPlayerVictim.target = 0x14;
	b.bus.Subscribe(R(1), EventType::Hit, onlyPlayerVictim);
	b.bus.Publish(Ev(EventType::Hit, 0x500, 0x14));
	b.bus.Publish(Ev(EventType::Hit, 0x14, 0x500));
	b.bus.DispatchOnce();
	b.bus.Pump(sink);
	CHECK_EQ(sink.Snapshot().size(), 1u);
	CHECK(sink.Snapshot()[0].event.source == 0x500);
}

TEST_CASE("EventBus: coalesces bursts of coalescable events")
{
	Bus b;
	FakeSink sink;
	b.bus.Subscribe(R(1), EventType::ItemAdded);
	b.bus.Subscribe(R(1), EventType::Hit);
	// 100 x "add 1 bottlecap to player" collapse into one delivery of 100.
	for (int i = 0; i < 100; ++i) {
		b.bus.Publish(Ev(EventType::ItemAdded, 0, 0x14, 0, 1, 0xF));
	}
	b.bus.Publish(Ev(EventType::Hit, 1, 2));  // not coalescable
	b.bus.Publish(Ev(EventType::ItemAdded, 0, 0x14, 0, 5, 0xA));  // different key
	b.bus.DispatchOnce();
	b.bus.Pump(sink);
	const auto d = sink.Snapshot();
	CHECK_EQ(d.size(), 3u);
	CHECK(d[0].event.type == EventType::ItemAdded && d[0].event.count == 100 && d[0].event.merged == 100);
	CHECK(d[1].event.type == EventType::Hit);
	CHECK(d[2].event.count == 5);
	CHECK_EQ(b.profiler.For(EventType::ItemAdded).coalesced.load(), 99u);
}

TEST_CASE("EventBus: per-subscriber rate limit throttles a storm")
{
	Config c;
	c.safety.subscriberRate = 1.0f;
	c.safety.subscriberBurst = 5.0f;
	Bus b(c);
	FakeSink sink;
	b.bus.Subscribe(R(1), EventType::Hit);
	for (int i = 0; i < 50; ++i) {
		b.bus.Publish(Ev(EventType::Hit, 1, static_cast<FormID>(i + 1)));
	}
	b.bus.DispatchOnce();
	while (b.bus.Pump(sink) != 0) {
	}
	CHECK_EQ(sink.Snapshot().size(), 5u);
	CHECK_EQ(b.profiler.For(EventType::Hit).throttled.load(), 45u);
	const auto subs = b.bus.ListSubscriptions();
	CHECK_EQ(subs.at(0).throttled, 45u);
}

TEST_CASE("EventBus: gone receivers are removed, failing receivers quarantined, others unaffected")
{
	Config c;
	c.safety.quarantineAfterFailures = 3;
	Bus b(c);
	FakeSink sink;
	sink.gone.insert(10);
	sink.failing.insert(20);
	b.bus.Subscribe(R(10), EventType::Hit);
	b.bus.Subscribe(R(20), EventType::Hit);
	b.bus.Subscribe(R(30), EventType::Hit);
	for (int i = 0; i < 5; ++i) {
		b.bus.Publish(Ev(EventType::Hit, 1, 2 + i));
		b.bus.DispatchOnce();
		b.bus.Pump(sink);
	}
	b.bus.DispatchOnce();  // prune
	CHECK_EQ(sink.Snapshot().size(), 5u);  // receiver 30 got everything
	CHECK_EQ(b.bus.SubscriptionCount(), 1u);
	const auto st = b.bus.GetStats();
	CHECK_EQ(st.receiversGone, 1u);
	CHECK_EQ(st.quarantined, 1u);
}

TEST_CASE("EventBus: pump budget shrinks under backpressure; nothing is lost")
{
	Config c;
	c.eventBus.maxDeliveriesPerPump = 100;
	c.safety.subscriberBurst = 1e6f;
	c.safety.subscriberRate = 1e6f;
	Bus b(c);
	FakeSink sink;
	b.bus.Subscribe(R(1), EventType::Hit);
	for (int i = 0; i < 150; ++i) {
		b.bus.Publish(Ev(EventType::Hit, 1, static_cast<FormID>(i + 1)));
	}
	b.backpressure.ForceLevel(LoadLevel::Critical);
	b.bus.DispatchOnce();
	CHECK_EQ(b.bus.Pump(sink), 10u);
	b.backpressure.ForceLevel(std::nullopt);
	std::size_t total = 10;
	for (int i = 0; i < 10; ++i) {
		b.bus.DispatchOnce();
		total += b.bus.Pump(sink);
	}
	CHECK_EQ(total, 150u);
	const auto d = sink.Snapshot();
	for (std::size_t i = 1; i < d.size(); ++i) {
		CHECK(d[i].event.sequence > d[i - 1].event.sequence);
	}
}

TEST_CASE("EventBus: queue overflow is counted, never silent")
{
	Config c;
	c.eventBus.queueCapacity = 256;
	Bus b(c);
	b.bus.Subscribe(R(1), EventType::Hit);
	int rejected = 0;
	for (int i = 0; i < 300; ++i) {
		rejected += b.bus.Publish(Ev(EventType::Hit, 1, 2)) ? 0 : 1;
	}
	CHECK_EQ(rejected, 44);
	CHECK_EQ(b.profiler.For(EventType::Hit).dropped.load(), 44u);
	CHECK_EQ(b.bus.GetStats().queue.overflowed, 44u);
}

TEST_CASE("EventBus: custom events route by name")
{
	Bus b;
	FakeSink sink;
	EventFilter f;
	f.customName = "MyMod_Alarm";
	b.bus.Subscribe(R(1), EventType::Custom, f);
	b.bus.Subscribe(R(2), EventType::Custom);  // all custom events
	Event e;
	e.count = 3;
	b.bus.PublishCustom("MyMod_Alarm", e);
	b.bus.PublishCustom("Other", e);
	b.bus.DispatchOnce();
	b.bus.Pump(sink);
	const auto d = sink.Snapshot();
	CHECK_EQ(d.size(), 3u);
	CHECK(d[0].tag == "MyMod_Alarm");
	CHECK(std::count_if(d.begin(), d.end(), [](const Delivery& x) { return x.receiver.handle == 1; }) == 1);
}

TEST_CASE("EventBus: subscriptions survive save/load with handle and form remap")
{
	Bus a;
	EventFilter f;
	f.source = 0x05000123;
	a.bus.Subscribe(R(0x1111), EventType::Hit, f, "ModA");
	a.bus.Subscribe(R(0x2222), EventType::Death);
	a.bus.Subscribe(R(0x3333), EventType::Equip);
	BinaryWriter w;
	a.bus.Serialize(w);
	const auto bytes = w.Take();

	Bus b;
	BinaryReader r(bytes, [](FormID id) -> std::optional<FormID> { return (0x07u << 24) | (id & 0xFFFFFF); });
	CHECK(b.bus.Deserialize(r, [](VMHandle h) -> std::optional<VMHandle> {
		if (h == 0x3333) {
			return std::nullopt;  // object no longer exists
		}
		return h + 1;
	}));
	const auto subs = b.bus.ListSubscriptions();
	CHECK_EQ(subs.size(), 2u);
	bool sawHit = false;
	for (const auto& s : subs) {
		if (s.type == EventType::Hit) {
			sawHit = true;
			CHECK(s.receiver.handle == 0x1112);
			CHECK(s.filter.source == 0x07000123u);
			CHECK(s.owner == "ModA");
		}
	}
	CHECK(sawHit);
}

TEST_CASE("EventBus: threaded dispatcher under multi-producer load keeps order per producer")
{
	Config c;
	c.eventBus.queueCapacity = 1 << 16;
	c.eventBus.backlogCapacity = 1 << 16;
	c.eventBus.maxDeliveriesPerPump = 4096;
	c.safety.subscriberRate = 1e9f;
	c.safety.subscriberBurst = 1e9f;
	c.eventBus.dispatchIntervalMs = 1;
	Bus b(c);
	FakeSink sink;
	FakeScheduler sched;
	std::atomic<int> observed{ 0 };
	b.bus.AddObserver([&](const Event&) { observed.fetch_add(1); });
	b.bus.Subscribe(R(1), EventType::Hit);
	b.bus.Start([&] { sched.Post([&] { b.bus.NotePumpStarted(); b.bus.Pump(sink); }); });

	constexpr int kProducers = 4, kPerProducer = 5000;
	std::vector<std::thread> producers;
	for (int p = 0; p < kProducers; ++p) {
		producers.emplace_back([&, p] {
			for (int i = 0; i < kPerProducer; ++i) {
				b.bus.Publish(Ev(EventType::Hit, static_cast<FormID>(p + 1), static_cast<FormID>(i)));
			}
		});
	}
	for (auto& t : producers) {
		t.join();
	}
	CHECK(sched.RunUntil([&] { return sink.Snapshot().size() == kProducers * kPerProducer; }, 5000));
	b.bus.Stop();
	CHECK_EQ(observed.load(), kProducers * kPerProducer);

	std::vector<int> last(kProducers, -1);
	for (const auto& d : sink.Snapshot()) {
		const int p = static_cast<int>(d.event.source) - 1;
		CHECK(static_cast<int>(d.event.target) == last[p] + 1);
		last[p] = static_cast<int>(d.event.target);
	}
}

TEST_CASE("AuxStore: handles expire when their slot is reused")
{
	AuxStore aux(4);
	const auto h1 = aux.Put({ { "damage", Value(12.5f) }, { "weapon", Value(FormRef{ 0x1234 }) } });
	CHECK(aux.Get(h1, "DAMAGE").value().AsFloat() == 12.5f);
	CHECK(!aux.Get(h1, "missing"));
	for (int i = 0; i < 4; ++i) {
		aux.Put({});
	}
	CHECK(!aux.IsValid(h1));
	CHECK(!aux.Get(h1, "damage"));
	CHECK(!aux.IsValid(0));
}

TEST_CASE("EventBus: skipped deliveries (unbound receivers) never quarantine")
{
	Config c;
	c.safety.quarantineAfterFailures = 2;
	Bus b(c);
	struct SkipSink : IPapyrusSink
	{
		int calls = 0;
		DeliveryResult Deliver(const Delivery&) override
		{
			++calls;
			return DeliveryResult::Skipped;
		}
	} sink;
	b.bus.Subscribe(R(1), EventType::Hit);
	for (int i = 0; i < 10; ++i) {
		b.bus.Publish(Ev(EventType::Hit, 1, 2 + i));
	}
	b.bus.DispatchOnce();
	b.bus.Pump(sink);
	b.bus.DispatchOnce();
	CHECK_EQ(sink.calls, 10);
	CHECK_EQ(b.bus.SubscriptionCount(), 1u);
	CHECK_EQ(b.bus.GetStats().quarantined, 0u);
}

TEST_CASE("EventBus: receivers are (handle, script) — scripts on one object are independent")
{
	Bus b;
	FakeSink sink;
	const Receiver a{ 42, ScriptNames::Intern("ModA:Tracker") };
	const Receiver c{ 42, ScriptNames::Intern("ModB:Other") };
	CHECK(a.script != c.script);
	CHECK_EQ(ScriptNames::Intern("moda:tracker"), a.script);
	CHECK(ScriptNames::Name(a.script) == "ModA:Tracker");
	b.bus.Subscribe(a, EventType::Hit);
	b.bus.Subscribe(c, EventType::Hit);
	CHECK_EQ(b.bus.UnsubscribeAll(a), 1u);
	b.bus.Publish(Ev(EventType::Hit, 1, 2));
	b.bus.DispatchOnce();
	b.bus.Pump(sink);
	CHECK_EQ(sink.Snapshot().size(), 1u);
	CHECK(sink.Snapshot()[0].receiver == c);

	// Script names persist by name, not by process-local id.
	BinaryWriter w;
	b.bus.Serialize(w);
	const auto bytes = w.Take();
	Bus loaded;
	BinaryReader r(bytes);
	CHECK(loaded.bus.Deserialize(r, nullptr));
	CHECK(ScriptNames::Name(loaded.bus.ListSubscriptions().at(0).receiver.script) == "ModB:Other");
}

TEST_CASE("EventBus: threads publishing the same new custom name share one id")
{
	Bus h;
	for (std::uint32_t round = 1; round <= 500; ++round) {
		const auto name = "SameName" + std::to_string(round);
		std::atomic<int> ready{ 0 };
		std::vector<std::thread> threads;
		for (int i = 0; i < 4; ++i) {
			threads.emplace_back([&] {
				++ready;
				while (ready.load() < 4) {}  // all at once: the race is a few hundred ns wide
				h.bus.PublishCustom(name, Event{});
			});
		}
		for (auto& t : threads) {
			t.join();
		}
		CHECK(IEquals(h.bus.CustomName(round), name));
		CHECK(h.bus.CustomName(round + 1).empty());
	}
}
