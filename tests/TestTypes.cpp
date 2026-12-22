#include "Test.h"

#include "rff/Config.h"
#include "rff/Event.h"
#include "rff/Json.h"
#include "rff/Safety.h"
#include "rff/Serialization.h"
#include "rff/Types.h"

using namespace rff;

TEST_CASE("Value: numeric cross-kind comparison and hashing")
{
	CHECK(Value(3) == Value(3.0f));
	CHECK(Value(3).Hash() == Value(3.0f).Hash());
	CHECK(Value(2) < Value(2.5));
	CHECK(Value("Hello") == Value("hELLO"));
	CHECK(!(Value(FormRef{ 5 }) == Value(5)));
	CHECK_EQ(Value(FormRef{ 0x14 }).AsString(), std::string("0x14"));
	CHECK_EQ(Value("0x10").AsInt(), 16);
	CHECK(!Value().Truthy());
}

TEST_CASE("Parsing helpers")
{
	CHECK_EQ(ParseInt(" 0x1F ").value(), 31);
	CHECK_EQ(ParseInt("-12").value(), -12);
	CHECK(!ParseInt("12abc"));
	CHECK_NEAR(ParseFloat("2.5").value(), 2.5, 1e-9);
	CHECK_EQ(Split("a,b,,c", ',').size(), 4u);
}

TEST_CASE("Event type names and aliases")
{
	CHECK(ParseEventType("Hit") == EventType::Hit);
	CHECK(ParseEventType("CombatHit") == EventType::Hit);
	CHECK(ParseEventType("OnHit") == EventType::Hit);
	CHECK(ParseEventType("onitemadded") == EventType::ItemAdded);
	CHECK(ParseEventType("OnEnterCombat") == EventType::EnterCombat);
	CHECK(!ParseEventType("NotAnEvent"));
	CHECK_EQ(EventTypeName(EventType::ActorValueChange), std::string_view("ActorValueChange"));
}

TEST_CASE("INI config parsing with clamping and defaults")
{
	const auto ini = IniDocument::Parse(R"(
; comment
[General]
sLogLevel = debug
[EventBus]
iQueueCapacity = 10      ; clamped up to 256
iMaxDeliveriesPerPump=512
bCoalesce = false
[Safety]
fSubscriberRate = 50
iElevatedLatencyMs = 30
iCriticalLatencyMs = 10  ; must be > elevated
[Rules]
sDirectory = "Data/Rules"
)");
	const auto c = Config::FromIni(ini);
	CHECK(c.general.logLevel == log::Level::Debug);
	CHECK_EQ(c.eventBus.queueCapacity, 256u);
	CHECK_EQ(c.eventBus.maxDeliveriesPerPump, 512u);
	CHECK(!c.eventBus.coalesce);
	CHECK_NEAR(c.safety.subscriberRate, 50.0, 1e-6);
	CHECK_NEAR(c.safety.subscriberBurst, 400.0, 1e-6);
	CHECK_EQ(c.safety.criticalLatencyMs, 31u);
	CHECK_EQ(c.rules.directory, std::string("Data/Rules"));
	CHECK_EQ(c.tasks.resultTtlSeconds, 120u);  // untouched default
}

TEST_CASE("Token bucket refills over time")
{
	using namespace std::chrono_literals;
	TokenBucket b(10.0f, 2.0f);
	const auto t0 = Clock::now();
	CHECK(b.TryConsume(t0));
	CHECK(b.TryConsume(t0));
	CHECK(!b.TryConsume(t0));
	CHECK(b.TryConsume(t0 + 150ms));  // 1.5 tokens refilled
	CHECK(!b.TryConsume(t0 + 150ms));
}

TEST_CASE("Backpressure levels with hysteresis")
{
	using namespace std::chrono_literals;
	BackpressureMonitor m(40, 200);
	CHECK(m.Level() == LoadLevel::Normal);
	for (int i = 0; i < 20; ++i) {
		m.RecordPumpLatency(80ms);
	}
	CHECK(m.Level() == LoadLevel::Elevated);
	for (int i = 0; i < 30; ++i) {
		m.RecordPumpLatency(400ms);
	}
	CHECK(m.Level() == LoadLevel::Critical);
	CHECK_NEAR(m.BudgetScale(), 0.1, 1e-6);
	for (int i = 0; i < 60; ++i) {
		m.RecordPumpLatency(1ms);
	}
	CHECK(m.Level() == LoadLevel::Normal);
}

TEST_CASE("JSON parser handles comments, escapes, nesting and errors")
{
	json::Value v;
	json::ParseError err;
	CHECK(json::Parse(R"({
		// comment
		"a": [1, 2.5, true, null, "x\"yé"],
		"b": { "nested": { "deep": -3e2 } }, /* trailing comma ok */
	})", v, err));
	CHECK(v.IsObject());
	CHECK_EQ(v["a"].AsArray().size(), 5u);
	CHECK_NEAR(v["a"].AsArray()[1].AsNumber(), 2.5, 1e-9);
	CHECK_EQ(v["a"].AsArray()[4].AsString(), std::string("x\"y\xC3\xA9"));
	CHECK_NEAR(v["B"]["nested"]["deep"].AsNumber(), -300.0, 1e-9);
	CHECK(!json::Parse("{\"a\": }", v, err));
	CHECK_EQ(err.line, 1u);
	CHECK(!json::Parse("[1, 2", v, err));
}

TEST_CASE("Binary serialization round trip with form remapping")
{
	BinaryWriter w;
	w.U32(7);
	w.Str("hello");
	w.Val(Value(3));
	w.Val(Value(1.5f));
	w.Val(Value("str"));
	w.Val(Value(FormRef{ 0x05000800 }));
	w.Val(Value(FormRef{ 0x09000001 }));
	const auto bytes = w.Take();
	BinaryReader r(bytes, [](FormID id) -> std::optional<FormID> {
		if ((id >> 24) == 0x05) {
			return (0x06u << 24) | (id & 0xFFFFFF);  // plugin moved in load order
		}
		return std::nullopt;  // plugin removed
	});
	std::uint32_t u;
	std::string s;
	Value a, b, c, d, e;
	bool lost = false;
	CHECK(r.U32(u) && u == 7);
	CHECK(r.Str(s) && s == "hello");
	CHECK(r.Val(a) && a == Value(3));
	CHECK(r.Val(b) && b == Value(1.5f));
	CHECK(r.Val(c) && c == Value("str"));
	CHECK(r.Val(d) && d.AsForm() == 0x06000800u);
	CHECK(r.Val(e, &lost) && e.IsNone() && lost);
	CHECK(!r.U32(u));  // past the end
}

TEST_CASE("JSON: surrogate pairs decode; half a pair becomes U+FFFD, not broken UTF-8")
{
	json::Value v;
	json::ParseError err;
	CHECK(json::Parse(R"(["\uD83D\uDE00", "\uD83Dx", "\uDE00", "\uD83D\u0041"])", v, err));
	CHECK_EQ(v.AsArray()[0].AsString(), std::string("\xF0\x9F\x98\x80"));
	CHECK_EQ(v.AsArray()[1].AsString(), std::string("\xEF\xBF\xBD" "x"));
	CHECK_EQ(v.AsArray()[2].AsString(), std::string("\xEF\xBF\xBD"));
	CHECK_EQ(v.AsArray()[3].AsString(), std::string("\xEF\xBF\xBD" "A"));
}

TEST_CASE("Value: out-of-range floats clamp to int, NaN gives the default")
{
	CHECK_EQ(Value(3e9f).AsInt(), std::numeric_limits<std::int32_t>::max());
	CHECK_EQ(Value(-3e9f).AsInt(), std::numeric_limits<std::int32_t>::min());
	CHECK_EQ(Value(-7.9f).AsInt(), -7);
	CHECK_EQ(Value(std::numeric_limits<float>::quiet_NaN()).AsInt(5), 5);
}
