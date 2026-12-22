#include "rff/Json.h"

#include <cctype>
#include <charconv>
#include <cmath>
#include <format>

#include "rff/Types.h"

namespace rff::json
{
	const std::string& Value::AsString() const
	{
		static const std::string empty;
		return IsString() ? std::get<std::string>(_v) : empty;
	}

	const Array& Value::AsArray() const
	{
		static const Array empty;
		return IsArray() ? *std::get<std::shared_ptr<Array>>(_v) : empty;
	}

	const Object& Value::AsObject() const
	{
		static const Object empty;
		return IsObject() ? *std::get<std::shared_ptr<Object>>(_v) : empty;
	}

	const Value& Value::operator[](std::string_view key) const
	{
		static const Value null;
		for (const auto& [k, v] : AsObject()) {
			if (IEquals(k, key)) {
				return v;
			}
		}
		return null;
	}

	bool Value::Has(std::string_view key) const
	{
		for (const auto& [k, v] : AsObject()) {
			if (IEquals(k, key)) {
				return true;
			}
		}
		return false;
	}

	namespace
	{
		class Parser
		{
		public:
			explicit Parser(std::string_view t) : _t(t) {}

			bool Run(Value& out, ParseError& err)
			{
				if (!ParseValue(out, 0)) {
					Fill(err);
					return false;
				}
				SkipWs();
				if (_p != _t.size()) {
					_error = "trailing characters after document";
					Fill(err);
					return false;
				}
				return true;
			}

		private:
			static constexpr int kMaxDepth = 64;

			void Fill(ParseError& err) const
			{
				err.message = _error;
				err.line = 1;
				err.column = 1;
				for (std::size_t i = 0; i < _p && i < _t.size(); ++i) {
					if (_t[i] == '\n') {
						++err.line;
						err.column = 1;
					} else {
						++err.column;
					}
				}
			}

			bool Fail(std::string msg)
			{
				if (_error.empty()) {
					_error = std::move(msg);
				}
				return false;
			}

			void SkipWs()
			{
				while (_p < _t.size()) {
					const char c = _t[_p];
					if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
						++_p;
					} else if (c == '/' && _p + 1 < _t.size() && _t[_p + 1] == '/') {
						while (_p < _t.size() && _t[_p] != '\n') {
							++_p;
						}
					} else if (c == '/' && _p + 1 < _t.size() && _t[_p + 1] == '*') {
						const auto end = _t.find("*/", _p + 2);
						_p = end == std::string_view::npos ? _t.size() : end + 2;
					} else {
						break;
					}
				}
			}

			bool Consume(char c)
			{
				SkipWs();
				if (_p < _t.size() && _t[_p] == c) {
					++_p;
					return true;
				}
				return false;
			}

			bool ParseValue(Value& out, int depth)
			{
				if (depth > kMaxDepth) {
					return Fail("nesting too deep");
				}
				SkipWs();
				if (_p >= _t.size()) {
					return Fail("unexpected end of input");
				}
				const char c = _t[_p];
				if (c == '{') {
					return ParseObject(out, depth);
				}
				if (c == '[') {
					return ParseArray(out, depth);
				}
				if (c == '"') {
					std::string s;
					if (!ParseString(s)) {
						return false;
					}
					out = Value(std::move(s));
					return true;
				}
				if (_t.substr(_p, 4) == "true") {
					_p += 4;
					out = Value(true);
					return true;
				}
				if (_t.substr(_p, 5) == "false") {
					_p += 5;
					out = Value(false);
					return true;
				}
				if (_t.substr(_p, 4) == "null") {
					_p += 4;
					out = Value();
					return true;
				}
				if (c == '-' || (c >= '0' && c <= '9')) {
					return ParseNumber(out);
				}
				return Fail(std::format("unexpected character '{}'", c));
			}

			bool ParseNumber(Value& out)
			{
				const auto start = _p;
				if (_t[_p] == '-') {
					++_p;
				}
				while (_p < _t.size() && (std::isdigit(static_cast<unsigned char>(_t[_p])) || _t[_p] == '.' || _t[_p] == 'e' ||
											 _t[_p] == 'E' || _t[_p] == '+' || _t[_p] == '-')) {
					++_p;
				}
				double d = 0;
				auto [ptr, ec] = std::from_chars(_t.data() + start, _t.data() + _p, d);
				if (ec != std::errc{} || ptr != _t.data() + _p) {
					_p = start;
					return Fail("invalid number");
				}
				out = Value(d);
				return true;
			}

			static void AppendUtf8(std::string& s, std::uint32_t cp)
			{
				if (cp < 0x80) {
					s.push_back(static_cast<char>(cp));
				} else if (cp < 0x800) {
					s.push_back(static_cast<char>(0xC0 | (cp >> 6)));
					s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
				} else if (cp < 0x10000) {
					s.push_back(static_cast<char>(0xE0 | (cp >> 12)));
					s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
					s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
				} else {
					s.push_back(static_cast<char>(0xF0 | (cp >> 18)));
					s.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
					s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
					s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
				}
			}

			bool ParseHex4(std::uint32_t& cp)
			{
				if (_p + 4 > _t.size()) {
					return Fail("truncated \\u escape");
				}
				auto [ptr, ec] = std::from_chars(_t.data() + _p, _t.data() + _p + 4, cp, 16);
				if (ec != std::errc{} || ptr != _t.data() + _p + 4) {
					return Fail("invalid \\u escape");
				}
				_p += 4;
				return true;
			}

			bool ParseString(std::string& s)
			{
				++_p;  // opening quote
				while (_p < _t.size()) {
					const char c = _t[_p++];
					if (c == '"') {
						return true;
					}
					if (c != '\\') {
						s.push_back(c);
						continue;
					}
					if (_p >= _t.size()) {
						break;
					}
					const char e = _t[_p++];
					switch (e) {
					case '"':
					case '\\':
					case '/':
						s.push_back(e);
						break;
					case 'b':
						s.push_back('\b');
						break;
					case 'f':
						s.push_back('\f');
						break;
					case 'n':
						s.push_back('\n');
						break;
					case 'r':
						s.push_back('\r');
						break;
					case 't':
						s.push_back('\t');
						break;
					case 'u':
						{
							std::uint32_t cp;
							if (!ParseHex4(cp)) {
								return false;
							}
							if (cp >= 0xD800 && cp <= 0xDBFF && _t.substr(_p, 2) == "\\u") {
								const auto next = _p;
								_p += 2;
								std::uint32_t lo;
								if (!ParseHex4(lo)) {
									return false;
								}
								if (lo >= 0xDC00 && lo <= 0xDFFF) {
									cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
								} else {
									_p = next;  // not a pair: read the second escape on its own
								}
							}
							if (cp >= 0xD800 && cp <= 0xDFFF) {
								cp = 0xFFFD;  // half a pair has no UTF-8 form
							}
							AppendUtf8(s, cp);
							break;
						}
					default:
						return Fail(std::format("invalid escape '\\{}'", e));
					}
				}
				return Fail("unterminated string");
			}

			bool ParseArray(Value& out, int depth)
			{
				++_p;
				Array arr;
				while (true) {
					if (Consume(']')) {
						break;
					}
					Value v;
					if (!ParseValue(v, depth + 1)) {
						return false;
					}
					arr.push_back(std::move(v));
					if (Consume(',')) {
						continue;
					}
					if (Consume(']')) {
						break;
					}
					return Fail("expected ',' or ']'");
				}
				out = Value(std::move(arr));
				return true;
			}

			bool ParseObject(Value& out, int depth)
			{
				++_p;
				Object obj;
				while (true) {
					if (Consume('}')) {
						break;
					}
					SkipWs();
					if (_p >= _t.size() || _t[_p] != '"') {
						return Fail("expected object key");
					}
					std::string key;
					if (!ParseString(key)) {
						return false;
					}
					if (!Consume(':')) {
						return Fail("expected ':'");
					}
					Value v;
					if (!ParseValue(v, depth + 1)) {
						return false;
					}
					obj.emplace_back(std::move(key), std::move(v));
					if (Consume(',')) {
						continue;
					}
					if (Consume('}')) {
						break;
					}
					return Fail("expected ',' or '}'");
				}
				out = Value(std::move(obj));
				return true;
			}

			std::string_view _t;
			std::size_t _p{ 0 };
			std::string _error;
		};
	}

	bool Parse(std::string_view text, Value& out, ParseError& err)
	{
		if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
			static_cast<unsigned char>(text[2]) == 0xBF) {
			text.remove_prefix(3);  // UTF-8 BOM
		}
		return Parser(text).Run(out, err);
	}

	namespace
	{
		// Length of the valid UTF-8 multi-byte sequence s starts with; 0 if it isn't one.
		std::size_t Utf8Length(std::string_view s) noexcept
		{
			const auto at = [&](std::size_t i) { return static_cast<unsigned char>(s[i]); };
			const auto lead = at(0);
			const std::size_t n = lead >= 0xC2 && lead <= 0xDF ? 2 : (lead & 0xF0) == 0xE0 ? 3 : lead >= 0xF0 && lead <= 0xF4 ? 4 : 0;
			if (n == 0 || s.size() < n) {
				return 0;
			}
			for (std::size_t i = 1; i < n; ++i) {
				if ((at(i) & 0xC0) != 0x80) {
					return 0;
				}
			}
			// Overlong forms, surrogates and values past U+10FFFF.
			if ((lead == 0xE0 && at(1) < 0xA0) || (lead == 0xED && at(1) > 0x9F) || (lead == 0xF0 && at(1) < 0x90) || (lead == 0xF4 && at(1) > 0x8F)) {
				return 0;
			}
			return n;
		}

		void WriteString(std::string& out, std::string_view s)
		{
			out += '"';
			for (std::size_t i = 0; i < s.size(); ++i) {
				const char ch = s[i];
				const auto c = static_cast<unsigned char>(ch);
				if (c >= 0x80) {
					// The game's own strings are often Windows-1252 (accented names), and
					// truncation can cut a character in half: strict readers reject the
					// whole file over one such byte. Write it as Latin-1 instead.
					if (const auto n = Utf8Length(s.substr(i)); n > 0) {
						out.append(s.substr(i, n));
						i += n - 1;
					} else {
						out += std::format("\\u{:04x}", static_cast<unsigned>(c));
					}
					continue;
				}
				switch (c) {
				case '"': out += "\\\""; break;
				case '\\': out += "\\\\"; break;
				case '\n': out += "\\n"; break;
				case '\r': out += "\\r"; break;
				case '\t': out += "\\t"; break;
				default:
					if (c < 0x20) {
						out += std::format("\\u{:04x}", static_cast<unsigned>(c));
					} else {
						out += ch;
					}
				}
			}
			out += '"';
		}

		void WriteNumber(std::string& out, double d)
		{
			if (!std::isfinite(d)) {
				out += "null";
				return;
			}
			if (d == std::floor(d) && std::fabs(d) < 9.0e15) {
				out += std::format("{}", static_cast<long long>(d));
			} else {
				out += std::format("{}", d);  // shortest round-trip form
			}
		}

		void WriteValue(std::string& out, const Value& v, int indent, int depth)
		{
			const auto newline = [&](int d) {
				if (indent > 0) {
					out += '\n';
					out.append(static_cast<std::size_t>(indent * d), ' ');
				}
			};
			switch (v.GetType()) {
			case Value::Type::Null: out += "null"; break;
			case Value::Type::Bool: out += v.AsBool() ? "true" : "false"; break;
			case Value::Type::Number: WriteNumber(out, v.AsNumber()); break;
			case Value::Type::String: WriteString(out, v.AsString()); break;
			case Value::Type::Array: {
				const auto& a = v.AsArray();
				out += '[';
				for (std::size_t i = 0; i < a.size(); ++i) {
					if (i) out += ',';
					newline(depth + 1);
					WriteValue(out, a[i], indent, depth + 1);
				}
				if (!a.empty()) newline(depth);
				out += ']';
				break;
			}
			case Value::Type::Object: {
				const auto& o = v.AsObject();
				out += '{';
				for (std::size_t i = 0; i < o.size(); ++i) {
					if (i) out += ',';
					newline(depth + 1);
					WriteString(out, o[i].first);
					out += indent > 0 ? ": " : ":";
					WriteValue(out, o[i].second, indent, depth + 1);
				}
				if (!o.empty()) newline(depth);
				out += '}';
				break;
			}
			}
		}
	}

	std::string Write(const Value& v, int indent)
	{
		std::string out;
		WriteValue(out, v, indent, 0);
		return out;
	}
}
