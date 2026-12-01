// Micro-benchmarks for the core runtime. Numbers are for the core only (no game):
// they bound the framework's own overhead, not Papyrus execution time.

#include <chrono>
#include <cstdio>
#include <thread>

#include "rff/EventBus.h"
#include "rff/Log.h"
#include "rff/Rules.h"
#include "rff/DataStore.h"

using namespace rff;
using Ms = std::chrono::duration<double, std::milli>;

namespace
{
	struct CountingSink : IPapyrusSink
	{
		std::uint64_t n = 0;
		DeliveryResult Deliver(const Delivery&) override
		{
			++n;
			return DeliveryResult::Ok;
		}
	};

	void BenchPublish()
	{
		Config c;
		c.eventBus.queueCapacity = 1 << 20;
		c.eventBus.backlogCapacity = 1 << 20;
		c.eventBus.maxDeliveriesPerPump = 1 << 20;
		c.safety.subscriberRate = 1e12f;
		c.safety.subscriberBurst = 1e12f;
		Profiler prof;
		BackpressureMonitor bp(40, 200);
		EventBus bus(c, prof, bp);
		bus.Subscribe({ 1, 1 }, EventType::Hit);
		CountingSink sink;
		constexpr int N = 500000;
		Event e;
		e.type = EventType::Hit;
		const auto t0 = std::chrono::steady_clock::now();
		for (int i = 0; i < N; ++i) {
			e.target = static_cast<FormID>(i);
			bus.Publish(e);
		}
		const auto t1 = std::chrono::steady_clock::now();
		bus.DispatchOnce();
		while (bus.Pump(sink)) {
			bus.DispatchOnce();
		}
		const auto t2 = std::chrono::steady_clock::now();
		std::printf("event publish (hook cost):     %8.1f ns/event\n", Ms(t1 - t0).count() * 1e6 / N);
		std::printf("dispatch + deliver (to sink):  %8.1f ns/event  (%llu delivered)\n", Ms(t2 - t1).count() * 1e6 / N,
			static_cast<unsigned long long>(sink.n));
	}

	void BenchRules()
	{
		RuleEngine engine;
		RuleLoader loader(engine, nullptr);
		std::string doc = "[";
		for (int i = 0; i < 200; ++i) {
			doc += std::string(i ? "," : "") + R"({"id":"r)" + std::to_string(i) + R"(","domain":"loot","priority":)" + std::to_string(i % 7) +
			       R"(,"when":[{"fact":"subject.level","op":">=","value":)" + std::to_string(i % 50) +
			       R"(},{"fact":"subject.keywords","op":"contains","value":)" + std::to_string(i % 5) +
			       R"(}],"then":[{"action":"Log"}]})";
		}
		doc += "]";
		loader.LoadJson(doc, "bench");
		FactSet f;
		f.Set("subject.level", 25);
		for (int k = 0; k < 12; ++k) {
			f.Add("subject.keywords", Value(k % 3));
		}
		std::mt19937 rng(1);
		constexpr int N = 20000;
		std::size_t matched = 0;
		const auto t0 = std::chrono::steady_clock::now();
		for (int i = 0; i < N; ++i) {
			matched += engine.Evaluate("loot", f, rng).size();
		}
		const auto t1 = std::chrono::steady_clock::now();
		std::printf("rule eval (200 rules, 2 cond): %8.2f us/evaluation  (%zu matches each)\n", Ms(t1 - t0).count() * 1e3 / N, matched / N);
	}

	void BenchData()
	{
		DataStore ds;
		constexpr int N = 200000;
		const auto t0 = std::chrono::steady_clock::now();
		for (int i = 0; i < N; ++i) {
			ds.SetAdd("Bench", "Set", Value(FormRef{ static_cast<FormID>(i) }));
		}
		const auto t1 = std::chrono::steady_clock::now();
		int hits = 0;
		for (int i = 0; i < N; ++i) {
			hits += ds.SetHas("Bench", "Set", Value(FormRef{ static_cast<FormID>(i * 7) })) ? 1 : 0;
		}
		const auto t2 = std::chrono::steady_clock::now();
		std::printf("data set insert:               %8.1f ns/op\n", Ms(t1 - t0).count() * 1e6 / N);
		std::printf("data set lookup (200k items):  %8.1f ns/op  (%d hits)\n", Ms(t2 - t1).count() * 1e6 / N, hits);
	}
}

int main()
{
	log::SetSink([](log::Level, std::string_view) {});
	BenchPublish();
	BenchRules();
	BenchData();
}
