#include "Test.h"

#include <thread>

#include "rff/Caches.h"
#include "rff/DataStore.h"
#include "rff/Serialization.h"

using namespace rff;

TEST_CASE("DataStore: maps with case-insensitive keys and atomic add")
{
	DataStore ds;
	ds.MapSet("ModA", "Stats", "Kills", Value(3));
	CHECK(ds.MapGet("moda", "stats", "KILLS") == Value(3));
	CHECK(ds.MapAdd("ModA", "Stats", "kills", Value(2)) == Value(5));
	CHECK(ds.MapAdd("ModA", "Stats", "dmg", Value(1.5f)) == Value(1.5f));
	CHECK(ds.MapHas("ModA", "Stats", "Dmg"));
	CHECK(ds.MapGet("ModA", "Stats", "nope", Value(-1)) == Value(-1));
	CHECK_EQ(ds.MapKeys("ModA", "Stats").size(), 2u);
	CHECK(ds.MapRemove("ModA", "Stats", "dmg"));
	CHECK_EQ(ds.Count("ModA", "Stats"), 1);
	CHECK_EQ(ds.Count("ModA", "Missing"), -1);
}

TEST_CASE("DataStore: sets, lists, queues and type safety")
{
	DataStore ds;
	CHECK(ds.SetAdd("M", "Seen", Value(FormRef{ 1 })));
	CHECK(!ds.SetAdd("M", "Seen", Value(FormRef{ 1 })));
	CHECK(ds.SetHas("M", "Seen", Value(FormRef{ 1 })));
	CHECK(!ds.SetHas("M", "Seen", Value(1)));  // an int is not a form

	ds.ListAdd("M", "L", Value("a"));
	ds.ListAdd("M", "L", Value("c"));
	CHECK(ds.ListInsert("M", "L", 1, Value("b")));
	CHECK(ds.ListGet("M", "L", 1) == Value("b"));
	CHECK_EQ(ds.ListFind("M", "L", Value("C")), 2);
	CHECK(ds.ListRemoveAt("M", "L", 0));
	CHECK(ds.ListGet("M", "L", 0) == Value("b"));
	CHECK(!ds.ListSet("M", "L", 9, Value(0)));

	ds.QueuePush("M", "Q", Value(1));
	ds.QueuePush("M", "Q", Value(2));
	CHECK(ds.QueuePeek("M", "Q").value() == Value(1));
	CHECK(ds.QueuePop("M", "Q").value() == Value(1));
	CHECK(ds.QueuePop("M", "Q").value() == Value(2));
	CHECK(!ds.QueuePop("M", "Q"));

	// Using a Set container as a Map is rejected, not corrupted.
	ds.MapSet("M", "Seen", "x", Value(1));
	CHECK(ds.KindOf("M", "Seen") == ContainerKind::Set);
	CHECK_EQ(ds.ContainerNames("m").size(), 3u);
	CHECK_EQ(ds.DeleteNamespace("M"), 3u);
}

TEST_CASE("DataStore: concurrent writers")
{
	DataStore ds;
	std::vector<std::thread> ts;
	for (int t = 0; t < 8; ++t) {
		ts.emplace_back([&] {
			for (int i = 0; i < 1000; ++i) {
				ds.MapAdd("C", "Counter", "n", Value(1));
				ds.ListAdd("C", "List", Value(i));
			}
		});
	}
	for (auto& t : ts) {
		t.join();
	}
	CHECK(ds.MapGet("C", "Counter", "n") == Value(8000));
	CHECK_EQ(ds.Count("C", "List"), 8000);
}

TEST_CASE("DataStore: serialization skips transient containers and drops removed forms")
{
	DataStore ds;
	ds.MapSet("A", "M", "k", Value("v"));
	ds.SetAdd("A", "S", Value(FormRef{ 0x01000001 }));
	ds.SetAdd("A", "S", Value(FormRef{ 0x02000002 }));
	ds.ListAdd("A", "Tmp", Value(1));
	ds.SetTransient("A", "Tmp", true);
	BinaryWriter w;
	ds.Serialize(w);
	const auto bytes = w.Take();

	DataStore loaded;
	BinaryReader r(bytes, [](FormID id) -> std::optional<FormID> {
		if ((id >> 24) == 0x02) {
			return std::nullopt;
		}
		return id;
	});
	CHECK(loaded.Deserialize(r));
	CHECK(loaded.MapGet("a", "m", "K") == Value("v"));
	CHECK_EQ(loaded.Count("A", "S"), 1);
	CHECK(loaded.SetHas("A", "S", Value(FormRef{ 0x01000001 })));
	CHECK_EQ(loaded.Count("A", "Tmp"), -1);
}

TEST_CASE("ActorStateCache: combat lifecycle from events")
{
	ActorStateCache cache;
	auto ev = [](EventType t, FormID s, FormID tg, float v = 0, FormID obj = 0) {
		Event e;
		e.type = t;
		e.source = s;
		e.target = tg;
		e.value = v;
		e.object = obj;
		return e;
	};
	cache.Observe(ev(EventType::ActorLoaded, 0xA, 0, 0, 0xCE11));
	cache.Observe(ev(EventType::EnterCombat, 0xA, 0x14));
	cache.Observe(ev(EventType::Hit, 0x14, 0xA, 25.0f, 0xBEEF));
	cache.Observe(ev(EventType::Hit, 0x14, 0xA, 10.0f, 0xBEEF));
	auto s = cache.Get(0xA).value();
	CHECK(s.loaded && s.inCombat && s.combatTarget == 0x14);
	CHECK(s.lastAttacker == 0x14 && s.lastWeapon == 0xBEEF && s.hitsTaken == 2);
	CHECK_NEAR(s.damageTaken, 35.0, 1e-6);
	CHECK(cache.ActorsInCombat() == std::vector<FormID>{ 0xA });
	CHECK_EQ(cache.Get(0x14).value().hitsDealt, 2u);
	cache.Observe(ev(EventType::Death, 0x14, 0xA));
	s = cache.Get(0xA).value();
	CHECK(s.dead && !s.inCombat && s.killer == 0x14);
	CHECK(cache.ActorsInCombat().empty());
}

TEST_CASE("InventoryCache: seeded then maintained by events")
{
	InventoryCache inv;
	Event add;
	add.type = EventType::ItemAdded;
	add.target = 0x14;
	add.object = 0xF;
	add.count = 10;
	inv.Observe(add);  // untracked: ignored
	CHECK_EQ(inv.Count(0x14, 0xF), -1);
	inv.Seed(0x14, { { 0xF, 100 }, { 0x33, 2 } });
	inv.Observe(add);
	CHECK_EQ(inv.Count(0x14, 0xF), 110);
	Event rem;
	rem.type = EventType::ItemRemoved;
	rem.source = 0x14;
	rem.object = 0x33;
	rem.count = 2;
	inv.Observe(rem);
	CHECK_EQ(inv.Count(0x14, 0x33), 0);
	CHECK_EQ(inv.Items(0x14).size(), 1u);
}

TEST_CASE("FormListCache: lazy load once, sorted lookup")
{
	FormListCache c;
	int loads = 0;
	auto loader = [&](FormID) {
		++loads;
		return std::vector<FormID>{ 9, 3, 3, 7 };
	};
	CHECK(!c.Contains(1, 3).has_value());
	CHECK((c.GetOrLoad(1, loader) == std::vector<FormID>{ 3, 7, 9 }));
	c.GetOrLoad(1, loader);
	CHECK_EQ(loads, 1);
	CHECK(c.Contains(1, 7).value());
	CHECK(!c.Contains(1, 8).value());
}
