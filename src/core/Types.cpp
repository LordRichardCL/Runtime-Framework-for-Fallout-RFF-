#include "rff/Types.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

namespace rff
{
	namespace ScriptNames
	{
		namespace
		{
			std::shared_mutex g_mutex;
			std::vector<std::string> g_names{ std::string() };
			std::unordered_map<std::string, std::uint32_t> g_ids;  // lower-case
		}

		std::uint32_t Intern(std::string_view name)
		{
			if (name.empty()) {
				return 0;
			}
			const auto key = ToLower(name);
			{
				std::shared_lock lock(g_mutex);
				if (auto it = g_ids.find(key); it != g_ids.end()) {
					return it->second;
				}
			}
			std::unique_lock lock(g_mutex);
			auto [it, inserted] = g_ids.try_emplace(key, static_cast<std::uint32_t>(g_names.size()));
			if (inserted) {
				g_names.emplace_back(name);
			}
			return it->second;
		}

		std::string Name(std::uint32_t id)
		{
			std::shared_lock lock(g_mutex);
			return id < g_names.size() ? g_names[id] : std::string();
		}
	}

	std::int32_t Value::AsInt(std::int32_t def) const noexcept
	{
		switch (GetKind()) {
		case Kind::Int:
			return std::get<std::int32_t>(_v);
		case Kind::Float:
			{
				// Out-of-range conversion is undefined: clamp (NaN = default).
				const float f = std::get<float>(_v);
				if (std::isnan(f)) {
					return def;
				}
				return f >= 2147483648.0f ? INT32_MAX : f <= -2147483648.0f ? INT32_MIN : static_cast<std::int32_t>(f);
			}
		case Kind::Form:
			return static_cast<std::int32_t>(std::get<FormRef>(_v).id);
		case Kind::String:
			if (auto p = ParseInt(std::get<std::string>(_v))) {
				return static_cast<std::int32_t>(*p);
			}
			return def;
		default:
			return def;
		}
	}

	float Value::AsFloat(float def) const noexcept
	{
		switch (GetKind()) {
		case Kind::Int:
			return static_cast<float>(std::get<std::int32_t>(_v));
		case Kind::Float:
			return std::get<float>(_v);
		case Kind::String:
			if (auto p = ParseFloat(std::get<std::string>(_v))) {
				return static_cast<float>(*p);
			}
			return def;
		default:
			return def;
		}
	}

	std::string Value::AsString() const
	{
		switch (GetKind()) {
		case Kind::Int:
			return std::to_string(std::get<std::int32_t>(_v));
		case Kind::Float:
			{
				char buf[32];
				auto [p, ec] = std::to_chars(buf, buf + sizeof(buf), std::get<float>(_v));
				return ec == std::errc{} ? std::string(buf, p) : std::string("0");
			}
		case Kind::String:
			return std::get<std::string>(_v);
		case Kind::Form:
			{
				char buf[16];
				auto [p, ec] = std::to_chars(buf, buf + sizeof(buf), std::get<FormRef>(_v).id, 16);
				return "0x" + std::string(buf, p);
			}
		default:
			return {};
		}
	}

	FormID Value::AsForm(FormID def) const noexcept
	{
		switch (GetKind()) {
		case Kind::Form:
			return std::get<FormRef>(_v).id;
		case Kind::Int:
			return static_cast<FormID>(std::get<std::int32_t>(_v));
		default:
			return def;
		}
	}

	bool Value::Truthy() const noexcept
	{
		switch (GetKind()) {
		case Kind::Int:
			return std::get<std::int32_t>(_v) != 0;
		case Kind::Float:
			return std::get<float>(_v) != 0.0f;
		case Kind::String:
			return !std::get<std::string>(_v).empty();
		case Kind::Form:
			return std::get<FormRef>(_v).id != 0;
		default:
			return false;
		}
	}

	int Value::Compare(const Value& rhs) const noexcept
	{
		const auto lk = GetKind();
		const auto rk = rhs.GetKind();
		if (IsNumeric() && rhs.IsNumeric()) {
			if (lk == Kind::Int && rk == Kind::Int) {
				const auto a = std::get<std::int32_t>(_v);
				const auto b = std::get<std::int32_t>(rhs._v);
				return a < b ? -1 : (a > b ? 1 : 0);
			}
			const float a = AsFloat();
			const float b = rhs.AsFloat();
			return a < b ? -1 : (a > b ? 1 : 0);
		}
		if (lk != rk) {
			return lk < rk ? -1 : 1;
		}
		switch (lk) {
		case Kind::String:
			{
				// Papyrus semantics: case-insensitive.
				const auto& a = std::get<std::string>(_v);
				const auto& b = std::get<std::string>(rhs._v);
				const auto n = std::min(a.size(), b.size());
				for (std::size_t i = 0; i < n; ++i) {
					const auto ca = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(a[i])));
					const auto cb = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(b[i])));
					if (ca != cb) {
						return ca < cb ? -1 : 1;
					}
				}
				return a.size() < b.size() ? -1 : (a.size() > b.size() ? 1 : 0);
			}
		case Kind::Form:
			{
				const auto a = std::get<FormRef>(_v).id;
				const auto b = std::get<FormRef>(rhs._v).id;
				return a < b ? -1 : (a > b ? 1 : 0);
			}
		default:
			return 0;
		}
	}

	std::size_t Value::Hash() const noexcept
	{
		const auto kindSalt = static_cast<std::size_t>(GetKind()) * 0x9E3779B97F4A7C15ull;
		switch (GetKind()) {
		case Kind::Int:
			// Ints and integral floats must hash equal because they compare equal.
			return std::hash<float>{}(static_cast<float>(std::get<std::int32_t>(_v)));
		case Kind::Float:
			return std::hash<float>{}(std::get<float>(_v));
		case Kind::String:
			return std::hash<std::string>{}(ToLower(std::get<std::string>(_v))) ^ kindSalt;
		case Kind::Form:
			return std::hash<std::uint32_t>{}(std::get<FormRef>(_v).id) ^ kindSalt;
		default:
			return kindSalt;
		}
	}

	bool IEquals(std::string_view a, std::string_view b) noexcept
	{
		if (a.size() != b.size()) {
			return false;
		}
		for (std::size_t i = 0; i < a.size(); ++i) {
			if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
				return false;
			}
		}
		return true;
	}

	std::string ToLower(std::string_view s)
	{
		std::string out(s);
		for (auto& c : out) {
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		}
		return out;
	}

	std::string_view Trim(std::string_view s) noexcept
	{
		constexpr std::string_view ws = " \t\r\n";
		const auto b = s.find_first_not_of(ws);
		if (b == std::string_view::npos) {
			return {};
		}
		const auto e = s.find_last_not_of(ws);
		return s.substr(b, e - b + 1);
	}

	std::vector<std::string_view> Split(std::string_view s, char delim)
	{
		std::vector<std::string_view> out;
		std::size_t start = 0;
		while (true) {
			const auto pos = s.find(delim, start);
			out.push_back(s.substr(start, pos == std::string_view::npos ? std::string_view::npos : pos - start));
			if (pos == std::string_view::npos) {
				break;
			}
			start = pos + 1;
		}
		return out;
	}

	std::optional<std::int64_t> ParseInt(std::string_view s) noexcept
	{
		s = Trim(s);
		bool neg = false;
		if (!s.empty() && (s.front() == '-' || s.front() == '+')) {
			neg = s.front() == '-';
			s.remove_prefix(1);
		}
		int base = 10;
		if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
			base = 16;
			s.remove_prefix(2);
		}
		if (s.empty()) {
			return std::nullopt;
		}
		std::int64_t v = 0;
		auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v, base);
		if (ec != std::errc{} || p != s.data() + s.size()) {
			return std::nullopt;
		}
		return neg ? -v : v;
	}

	std::optional<double> ParseFloat(std::string_view s) noexcept
	{
		s = Trim(s);
		if (s.empty()) {
			return std::nullopt;
		}
		// std::from_chars for double is available on MSVC and GCC 11+.
		if (s.front() == '+') {
			s.remove_prefix(1);
		}
		double v = 0;
		auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
		if (ec != std::errc{} || p != s.data() + s.size()) {
			return std::nullopt;
		}
		return v;
	}
}
