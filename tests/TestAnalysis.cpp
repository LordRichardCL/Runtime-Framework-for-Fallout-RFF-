#include "Test.h"

#include <limits>
#include <sstream>

#include "rff/Json.h"
#include "rff/PapyrusLog.h"

using namespace rff;

TEST_CASE("Json: Write round-trips through Parse, escapes, and pretty-prints")
{
	json::Object o;
	o.emplace_back("s", json::Str("a\"b\\c\nd\x01"));
	o.emplace_back("n", json::Num(3));
	o.emplace_back("f", json::Num(2.5));
	o.emplace_back("b", json::Value(true));
	o.emplace_back("z", json::Value());
	o.emplace_back("a", json::Value(json::Array{ json::Num(1), json::Str("x") }));
	o.emplace_back("e", json::Value(json::Object{}));
	const json::Value v(std::move(o));
	const auto compact = json::Write(v);
	CHECK(compact == R"({"s":"a\"b\\c\nd\u0001","n":3,"f":2.5,"b":true,"z":null,"a":[1,"x"],"e":{}})");
	for (const auto& text : { compact, json::Write(v, 2) }) {
		json::Value back;
		json::ParseError err;
		CHECK(json::Parse(text, back, err));
		CHECK(back["s"].AsString() == "a\"b\\c\nd\x01");
		CHECK(back["f"].AsNumber() == 2.5);
		CHECK(back["a"].AsArray().size() == 2u);
	}
	CHECK(json::Write(v, 2).find("\n  \"n\": 3") != std::string::npos);
	CHECK(json::Write(json::Num(std::numeric_limits<double>::infinity())) == "null");
}

TEST_CASE("PapyrusLog: timestamps, severities and stack lines become messages")
{
	std::size_t start = 0;
	const auto t = ParsePapyrusTimestamp("[12/20/2026 - 10:45:41PM] error: x", &start);
	CHECK(t.has_value());
	CHECK_EQ(start, 26u);
	const auto midnight = ParsePapyrusTimestamp("[12/21/2026 - 12:00:00AM] x");
	CHECK(*midnight - *t == 3600 + 14 * 60 + 19);  // across midnight
	CHECK(!ParsePapyrusTimestamp("\t[SS2 (110A541D)].x.OnHit() - \"a.psc\" Line 1").has_value());
	CHECK(!ParsePapyrusTimestamp("[13/20/2026 - 10:45:41PM] x").has_value());

	std::istringstream in(
		"[12/20/2026 - 10:45:41PM] Papyrus log opened (PC-64)\r\n"
		"[12/20/2026 - 10:45:41PM] error: None: is not a valid OnHit target.\n"
		"stack:\n"
		"\t[SS2_FollowerManager (110A541D)].simsettlementsv2:quests:followermanager.RegisterForHitEvent() - \"<native>\" Line ?\n"
		"\t[SS2_FollowerManager (110A541D)].simsettlementsv2:quests:followermanager.OnHit() - \"followersscript.psc\" Line 179\n"
		"[12/20/2026 - 10:45:42PM] warning: Assigning None to a non-object variable named \"::temp0\"\n");
	PapyrusLogReader reader(in);
	PapyrusLogMessage m;
	CHECK(reader.Next(m));
	CHECK(m.severity == LogSeverity::Info);
	CHECK(m.text == "Papyrus log opened (PC-64)");
	CHECK(reader.Next(m));
	CHECK(m.severity == LogSeverity::Error);
	CHECK_EQ(m.indexInSecond, 1u);
	const auto frames = PapyrusMonitor::ParseStackFrames(m.text);
	CHECK_EQ(frames.size(), 2u);
	CHECK(frames[1].second == "OnHit");
	CHECK(reader.Next(m));
	CHECK(m.severity == LogSeverity::Warning);
	CHECK_EQ(m.indexInSecond, 0u);
	CHECK(!reader.Next(m));
	CHECK_EQ(reader.Lines(), 6u);
}

TEST_CASE("Json: bytes that aren't UTF-8 are written as Latin-1, so strict readers accept the file")
{
	CHECK(json::Write(json::Str("Caf\xC3\xA9")) == "\"Caf\xC3\xA9\"");       // valid UTF-8 passes through
	CHECK(json::Write(json::Str("Caf\xE9 x")) == "\"Caf\\u00e9 x\"");          // Windows-1252 from the game
	CHECK(json::Write(json::Str("cut \xE2\x80")) == "\"cut \\u00e2\\u0080\"");  // truncated character
	CHECK(json::Write(json::Str("\xC0\x80")) == "\"\\u00c0\\u0080\"");          // overlong form
	CHECK(json::Write(json::Str("\xF0\x9F\x98\x80")) == "\"\xF0\x9F\x98\x80\"");
}
