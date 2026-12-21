#pragma once
// Small, strict JSON reader (RFC 8259 + // and /* */ comments, trailing commas
// tolerated) used for rule files. Dependency-free so the plugin ships as one DLL.

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace rff::json
{
	class Value;
	using Array = std::vector<Value>;
	using Object = std::vector<std::pair<std::string, Value>>;  // preserves order

	class Value
	{
	public:
		enum class Type
		{
			Null,
			Bool,
			Number,
			String,
			Array,
			Object
		};

		Value() = default;
		explicit Value(bool b) : _v(b) {}
		explicit Value(double d) : _v(d) {}
		explicit Value(std::string s) : _v(std::move(s)) {}
		explicit Value(Array a) : _v(std::make_shared<Array>(std::move(a))) {}
		explicit Value(Object o) : _v(std::make_shared<Object>(std::move(o))) {}

		[[nodiscard]] Type GetType() const noexcept { return static_cast<Type>(_v.index()); }
		[[nodiscard]] bool IsNull() const noexcept { return GetType() == Type::Null; }
		[[nodiscard]] bool IsBool() const noexcept { return GetType() == Type::Bool; }
		[[nodiscard]] bool IsNumber() const noexcept { return GetType() == Type::Number; }
		[[nodiscard]] bool IsString() const noexcept { return GetType() == Type::String; }
		[[nodiscard]] bool IsArray() const noexcept { return GetType() == Type::Array; }
		[[nodiscard]] bool IsObject() const noexcept { return GetType() == Type::Object; }

		[[nodiscard]] bool AsBool(bool def = false) const noexcept { return IsBool() ? std::get<bool>(_v) : def; }
		[[nodiscard]] double AsNumber(double def = 0) const noexcept { return IsNumber() ? std::get<double>(_v) : def; }
		[[nodiscard]] const std::string& AsString() const;  // empty string if not a string
		[[nodiscard]] const Array& AsArray() const;          // empty array if not an array
		[[nodiscard]] const Object& AsObject() const;        // empty object if not an object

		// Object member lookup (case-insensitive); returns a static null Value if absent.
		[[nodiscard]] const Value& operator[](std::string_view key) const;
		[[nodiscard]] bool Has(std::string_view key) const;

	private:
		std::variant<std::monostate, bool, double, std::string, std::shared_ptr<Array>, std::shared_ptr<Object>> _v;
	};

	struct ParseError
	{
		std::string message;
		std::size_t line{ 0 };
		std::size_t column{ 0 };
	};

	// Returns false and fills `err` on failure.
	bool Parse(std::string_view text, Value& out, ParseError& err);

	// Serialize; `indent` > 0 pretty-prints with that many spaces per level.
	// Non-finite numbers are written as null (JSON has no NaN / infinity).
	[[nodiscard]] std::string Write(const Value& v, int indent = 0);

	// Small builders for writing: json::Num(3), json::Str("x").
	[[nodiscard]] inline Value Num(double d) { return Value(d); }
	[[nodiscard]] inline Value Str(std::string s) { return Value(std::move(s)); }
}
