#include "Fakes.h"
#include "Test.h"

#include "rff/Rules.h"

using namespace rff;
using namespace rfftest;

namespace
{
	FactSet RaiderFacts(std::int32_t level)
	{
		FactSet f;
		f.Set("subject.level", level);
		f.Add("subject.keywords", FormRef{ 0x00013794 });
		f.Add("subject.keywords", FormRef{ 0x0001D4A1 });
		f.Set("subject.race", FormRef{ 0x00013746 });
		f.Set("world.hour", 22.0f);
		return f;
	}

	std::mt19937 Rng() { return std::mt19937(1234); }
}

TEST_CASE("Rules: JSON load, condition evaluation, priority order")
{
	FakeForms forms;
	RuleEngine engine;
	RuleLoader loader(engine, &forms);
	const auto report = loader.LoadJson(R"({
		"plugin": "ModA.esp",
		"rules": [
			{
				"id": "loot.raider.ammo", "domain": "loot", "priority": 10,
				"when": [
					{ "fact": "subject.level", "op": ">=", "value": 10 },
					{ "fact": "subject.keywords", "op": "contains", "value": "Fallout4.esm|0x013794" }
				],
				"then": [ { "action": "AddItem", "form": "Fallout4.esm|0x01F276", "count": 30 } ]
			},
			{
				"id": "loot.night.bonus", "domain": "loot", "priority": 50,
				"when": { "any": [ { "fact": "world.hour", "op": ">=", "value": 20 }, { "fact": "world.hour", "op": "<", "value": 5 } ] },
				"then": [ { "action": "Log", "text": "night" } ]
			},
			{
				"id": "loot.robots", "domain": "loot",
				"when": [ { "fact": "subject.keywords", "op": "contains", "value": "@ActorTypeRobot" } ],
				"then": [ { "action": "Log" } ]
			}
		]
	})", "test.json");
	CHECK_EQ(report.added, 3u);
	CHECK(report.errors.empty());

	auto rng = Rng();
	auto m = engine.Evaluate("LOOT", RaiderFacts(12), rng);
	CHECK_EQ(m.size(), 2u);
	CHECK(m[0]->id == "loot.night.bonus");  // higher priority first
	CHECK(m[1]->id == "loot.raider.ammo");
	CHECK(m[1]->loadOrder == 2);             // ModA.esp index in FakeForms
	CHECK(m[1]->then[0].params[0].second.AsForm() == 0x0001F276u);

	m = engine.Evaluate("loot", RaiderFacts(5), rng);
	CHECK_EQ(m.size(), 1u);
	CHECK(engine.Evaluate("crafting", RaiderFacts(12), rng).empty());
}

TEST_CASE("Rules: load-order-aware overrides and tombstones")
{
	FakeForms forms;
	RuleEngine engine;
	RuleLoader loader(engine, &forms);
	const char* base = R"([{ "id": "r1", "domain": "d", "priority": 1, "then": [{ "action": "Log", "text": "from B" }] }])";
	const char* over = R"([{ "id": "R1", "domain": "d", "priority": 1, "then": [{ "action": "Log", "text": "from A" }] }])";
	// ModB loads after ModA, so ModB's definition must win regardless of load sequence.
	auto r1 = loader.LoadJson(base, "b.json", "ModB.esp");
	auto r2 = loader.LoadJson(over, "a.json", "ModA.esp");
	CHECK_EQ(r1.added, 1u);
	CHECK_EQ(r2.shadowed, 1u);
	CHECK(engine.Find("r1")->origin == "b.json");

	// An unattributed rule never beats a plugin-attributed one.
	auto r3 = loader.LoadJson(over, "loose.json");
	CHECK_EQ(r3.shadowed, 1u);

	// Rules from plugins that aren't loaded are skipped.
	auto r4 = loader.LoadJson(base, "x.json", "NotInstalled.esp");
	CHECK_EQ(r4.skipped, 1u);

	// A later plugin disables it.
	forms.plugins.push_back("Patch.esp");
	auto r5 = loader.LoadJson(R"([{ "id": "r1", "disabled": true }])", "patch.json", "Patch.esp");
	CHECK_EQ(r5.tombstoned, 1u);
	auto rng = Rng();
	CHECK(engine.Evaluate("d", FactSet{}, rng).empty());
	CHECK_EQ(engine.Count(), 0u);
}

TEST_CASE("Rules: exclusive cuts lower priorities; chance is deterministic with a seed")
{
	RuleEngine engine;
	RuleLoader loader(engine, nullptr);
	loader.LoadJson(R"([
		{ "id": "a", "domain": "enc", "priority": 100, "exclusive": true,
		  "when": [{ "fact": "subject.level", "op": ">", "value": 30 }], "then": [{ "action": "Log" }] },
		{ "id": "b", "domain": "enc", "priority": 1, "then": [{ "action": "Log" }] },
		{ "id": "c", "domain": "enc", "priority": 0, "chance": 0.0, "then": [{ "action": "Log" }] }
	])", "x");
	auto rng = Rng();
	CHECK_EQ(engine.Evaluate("enc", RaiderFacts(50), rng).size(), 1u);
	CHECK_EQ(engine.Evaluate("enc", RaiderFacts(10), rng).size(), 1u);  // b only; c never fires
}

TEST_CASE("Rules: operators in/notIn/exists/missing/not")
{
	auto rng = Rng();
	const auto facts = RaiderFacts(10);
	auto cmp = [&](std::string fact, CompareOp op, std::vector<Value> ops) {
		Condition c;
		c.kind = Condition::Kind::Compare;
		c.fact = std::move(fact);
		c.op = op;
		c.operands = std::move(ops);
		return c.Evaluate(facts, rng);
	};
	CHECK(cmp("subject.level", CompareOp::In, { Value(5), Value(10) }));
	CHECK(!cmp("subject.level", CompareOp::NotIn, { Value(10) }));
	CHECK(cmp("subject.race", CompareOp::Exists, {}));
	CHECK(cmp("subject.nothing", CompareOp::Missing, {}));
	CHECK(cmp("subject.nothing", CompareOp::Ne, { Value(1) }));
	CHECK(!cmp("subject.nothing", CompareOp::Eq, { Value(1) }));
	CHECK(cmp("subject.keywords", CompareOp::NotContains, { Value(FormRef{ 0xDEAD }) }));
	CHECK(!cmp("subject.keywords", CompareOp::Contains, { Value(FormRef{ 0x00013794 }), Value(FormRef{ 0xDEAD }) }));
	Condition n;
	n.kind = Condition::Kind::Not;
	n.children.push_back(Condition{});  // empty All == true
	CHECK(!n.Evaluate(facts, rng));
}

TEST_CASE("Rules: CSV format with quoted fields, conditions and multiple actions")
{
	FakeForms forms;
	RuleEngine engine;
	RuleLoader loader(engine, &forms);
	const auto report = loader.LoadCsv(
		"id,domain,priority,plugin,when,then\n"
		"# comment line\n"
		"csv.one,loot,5,ModA.esp,\"subject.level >= 10 && subject.keywords contains Fallout4.esm|0x013794\","
		"\"AddItem(form=Fallout4.esm|0x01F276; count=30) && Log(text='hi, there')\"\n"
		"csv.two,loot,1,,!subject.level < 3,Log\n"
		"csv.bad,loot,1,,subject.level ?? 3,Log\n",
		"rules.csv");
	CHECK_EQ(report.added, 2u);
	CHECK_EQ(report.skipped, 1u);
	const auto r = engine.Find("csv.one");
	CHECK(r != nullptr);
	CHECK_EQ(r->then.size(), 2u);
	CHECK(r->then[0].name == "AddItem");
	CHECK(r->then[0].params[1].second == Value(30));
	CHECK(r->then[1].params[0].second == Value("hi, there"));
	auto rng = Rng();
	CHECK_EQ(engine.Evaluate("loot", RaiderFacts(12), rng).size(), 2u);
	CHECK_EQ(engine.Evaluate("loot", RaiderFacts(2), rng).size(), 0u);
}

TEST_CASE("Rules: execution passes resolved $fact params to actions")
{
	RuleEngine engine;
	RuleLoader loader(engine, nullptr);
	loader.LoadJson(R"([{ "id": "x", "domain": "d", "then": [
		{ "action": "Grant", "who": "$subject.race", "amount": 3 },
		{ "action": "Unknown" }
	] }])", "x");
	ActionRegistry actions;
	FormID got = 0;
	std::int32_t amount = 0;
	actions.Register("grant", [&](const RuleActionContext& c) {
		got = c.action.Param("who", c.facts).AsForm();
		amount = c.action.Param("amount", c.facts).AsInt();
		return true;
	});
	const auto facts = RaiderFacts(1);
	auto rng = Rng();
	const auto res = engine.Execute(engine.Evaluate("d", facts, rng), facts, actions, 0x1, 0x2);
	CHECK_EQ(res.matched, 1u);
	CHECK_EQ(res.actionsRun, 1u);
	CHECK_EQ(res.actionsFailed, 1u);
	CHECK(got == 0x00013746u);
	CHECK_EQ(amount, 3);
}

TEST_CASE("Rules: invalid documents report errors with positions")
{
	RuleEngine engine;
	RuleLoader loader(engine, nullptr);
	auto r = loader.LoadJson("[{ \"id\": \"a\", ", "broken.json");
	CHECK_EQ(r.skipped, 1u);
	CHECK(!r.errors.empty());
	r = loader.LoadJson(R"([{ "id": "a", "domain": "d", "when": [{ "fact": "x", "op": "~~", "value": 1 }], "then": [{ "action": "Log" }] },
	                        { "id": "b", "domain": "d" },
	                        { "id": "c", "trigger": "NoSuchEvent", "then": [{ "action": "Log" }] }])", "bad.json");
	CHECK_EQ(r.skipped, 3u);
	CHECK_EQ(r.errors.size(), 3u);
}

TEST_CASE("Rules: trigger rules index by event type")
{
	RuleEngine engine;
	RuleLoader loader(engine, nullptr);
	loader.LoadJson(R"([{ "id": "t", "trigger": "OnDeath", "then": [{ "action": "Log" }] }])", "t.json");
	CHECK(engine.HasTrigger(EventType::Death));
	CHECK(!engine.HasTrigger(EventType::Hit));
	CHECK(engine.Find("t")->domain == "Death");
	auto rng = Rng();
	CHECK_EQ(engine.EvaluateTrigger(EventType::Death, FactSet{}, rng).size(), 1u);
	engine.Remove("t");
	CHECK(!engine.HasTrigger(EventType::Death));
}

TEST_CASE("Rules: shipped example rule files load cleanly, CSV patch tombstones a JSON rule")
{
	FakeForms forms;
	RuleEngine engine;
	RuleLoader loader(engine, &forms);
	const auto report = loader.LoadDirectory(std::string(RFF_SOURCE_DIR) + "/data/rules");
	for (const auto& e : report.errors) {
		std::cout << "         " << e << "\n";
	}
	CHECK(report.errors.empty());
	CHECK_EQ(report.added, 4u);
	CHECK_EQ(report.tombstoned, 1u);
	CHECK(engine.Find("example.loot.raider_ammo") != nullptr);
	CHECK(engine.Find("example.night.kill_notice")->disabled);
	CHECK(engine.HasTrigger(EventType::Death));
	CHECK_EQ(engine.Count(), 3u);
}

TEST_CASE("Rules: a batch indexes once, when it closes; thousands of rules load quickly")
{
	RuleEngine e;
	const auto rule = [](int i) {
		Rule r;
		r.id = "r" + std::to_string(i);
		r.domain = "d";
		return r;
	};
	{
		const RuleEngine::Batch outer(e);
		{
			const RuleEngine::Batch inner(e);
			e.Add(rule(0));
		}
		CHECK_EQ(e.Count(), 1u);
		CHECK_EQ(e.Evaluate("d", FactSet{}).size(), 0u);  // outer still open
		for (int i = 1; i < 5000; ++i) {
			e.Add(rule(i));
		}
	}
	CHECK_EQ(e.Evaluate("d", FactSet{}).size(), 5000u);
	CHECK(e.Remove("r3"));
	CHECK_EQ(e.Evaluate("d", FactSet{}).size(), 4999u);
}

TEST_CASE("Rules: numbers too big for an int are kept as floats or clamped")
{
	RuleEngine e;
	RuleLoader loader(e, nullptr);
	const auto rep = loader.LoadJson(R"([{ "id": "big", "domain": "d", "priority": 1e12,
		"when": [ { "fact": "x", "op": ">", "value": 5000000000 } ], "then": [ { "action": "A" } ] }])", "t");
	CHECK_EQ(rep.added, 1u);
	const auto r = e.Find("big");
	CHECK(r && r->priority == std::numeric_limits<std::int32_t>::max());
	FactSet f;
	f.Set("x", Value(100));
	CHECK_EQ(e.Evaluate("d", f).size(), 0u);  // 5e9 must not wrap around to a small number
	f.Set("x", Value(6e9f));
	CHECK_EQ(e.Evaluate("d", f).size(), 1u);
}
