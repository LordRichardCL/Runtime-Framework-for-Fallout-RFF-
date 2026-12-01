#pragma once
// Runtime Framework for Fallout (RFF) - core vocabulary types.
//
// Everything in the core is engine-agnostic: forms are plain 32-bit FormIDs and
// Papyrus objects are opaque 64-bit VM handles. The F4SE adapter layer translates
// between these and the real engine types.

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace rff
{
	using FormID = std::uint32_t;
	using VMHandle = std::uint64_t;  // Papyrus VM object handle
	using Clock = std::chrono::steady_clock;
	using Duration = Clock::duration;
	using TimePoint = Clock::time_point;

	inline constexpr VMHandle kInvalidVMHandle = 0xFFFF00000000ull;  // engine's "none" handle

	// Process-wide intern table for Papyrus script names. Ids are stable for the
	// lifetime of the process only; persist names, not ids.
	namespace ScriptNames
	{
		[[nodiscard]] std::uint32_t Intern(std::string_view name);  // 0 for empty
		[[nodiscard]] std::string Name(std::uint32_t id);
	}

	// A Papyrus receiver: an object handle plus the script (by interned name)
	// whose methods receive callbacks. The VM routes method calls by
	// (handle, script name), so both are needed.
	struct Receiver
	{
		VMHandle handle{ kInvalidVMHandle };
		std::uint32_t script{ 0 };  // ScriptNames id

		[[nodiscard]] bool Valid() const noexcept { return handle != kInvalidVMHandle; }
		friend bool operator==(const Receiver&, const Receiver&) = default;
	};

	// Distinguishes a form reference from a plain integer inside a Value.
	struct FormRef
	{
		FormID id{ 0 };
		friend auto operator<=>(const FormRef&, const FormRef&) = default;
	};

	// The universal dynamic value used by the data layer, rule engine and aux payloads.
	class Value
	{
	public:
		enum class Kind : std::uint8_t
		{
			None,
			Int,
			Float,
			String,
			Form
		};

		Value() = default;
		Value(std::int32_t v) : _v(v) {}
		Value(int64_t v) : _v(static_cast<std::int32_t>(v)) {}
		Value(bool v) : _v(static_cast<std::int32_t>(v)) {}
		Value(float v) : _v(v) {}
		Value(double v) : _v(static_cast<float>(v)) {}
		Value(std::string v) : _v(std::move(v)) {}
		Value(std::string_view v) : _v(std::string(v)) {}
		Value(const char* v) : _v(std::string(v)) {}
		Value(FormRef v) : _v(v) {}

		[[nodiscard]] Kind GetKind() const noexcept { return static_cast<Kind>(_v.index()); }
		[[nodiscard]] bool IsNone() const noexcept { return GetKind() == Kind::None; }
		[[nodiscard]] bool IsNumeric() const noexcept { return GetKind() == Kind::Int || GetKind() == Kind::Float; }

		[[nodiscard]] std::int32_t AsInt(std::int32_t def = 0) const noexcept;
		[[nodiscard]] float AsFloat(float def = 0.0f) const noexcept;
		[[nodiscard]] std::string AsString() const;
		[[nodiscard]] FormID AsForm(FormID def = 0) const noexcept;
		[[nodiscard]] bool Truthy() const noexcept;

		// Total ordering usable for sets/maps. Numeric kinds compare by value across Int/Float.
		[[nodiscard]] int Compare(const Value& rhs) const noexcept;
		friend bool operator==(const Value& a, const Value& b) noexcept { return a.Compare(b) == 0; }
		friend bool operator<(const Value& a, const Value& b) noexcept { return a.Compare(b) < 0; }

		[[nodiscard]] std::size_t Hash() const noexcept;
		[[nodiscard]] const auto& Raw() const noexcept { return _v; }

	private:
		std::variant<std::monostate, std::int32_t, float, std::string, FormRef> _v;
	};

	struct ValueHash
	{
		std::size_t operator()(const Value& v) const noexcept { return v.Hash(); }
	};

	// Case-insensitive ASCII helpers (Papyrus strings are case-insensitive).
	[[nodiscard]] bool IEquals(std::string_view a, std::string_view b) noexcept;
	[[nodiscard]] std::string ToLower(std::string_view s);
	[[nodiscard]] std::string_view Trim(std::string_view s) noexcept;
	[[nodiscard]] std::vector<std::string_view> Split(std::string_view s, char delim);
	[[nodiscard]] std::optional<std::int64_t> ParseInt(std::string_view s) noexcept;  // accepts 0x prefix
	[[nodiscard]] std::optional<double> ParseFloat(std::string_view s) noexcept;
}
