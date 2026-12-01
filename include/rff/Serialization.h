#pragma once
// Little-endian binary encoding used for co-save records. The F4SE adapter
// wraps the byte buffer in a serialization record; FormIDs are written raw and
// remapped on load through a caller-supplied function (load order may change).

#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "rff/Types.h"

namespace rff
{
	class BinaryWriter
	{
	public:
		void U8(std::uint8_t v) { _buf.push_back(v); }
		void U16(std::uint16_t v) { Raw(&v, sizeof v); }
		void U32(std::uint32_t v) { Raw(&v, sizeof v); }
		void U64(std::uint64_t v) { Raw(&v, sizeof v); }
		void I32(std::int32_t v) { Raw(&v, sizeof v); }
		void F32(float v) { Raw(&v, sizeof v); }
		void Str(std::string_view s)
		{
			U32(static_cast<std::uint32_t>(s.size()));
			Raw(s.data(), s.size());
		}
		void Val(const Value& v);

		[[nodiscard]] const std::vector<std::uint8_t>& Data() const noexcept { return _buf; }
		std::vector<std::uint8_t> Take() noexcept { return std::move(_buf); }

	private:
		void Raw(const void* p, std::size_t n)
		{
			const auto* b = static_cast<const std::uint8_t*>(p);
			_buf.insert(_buf.end(), b, b + n);
		}
		std::vector<std::uint8_t> _buf;
	};

	class BinaryReader
	{
	public:
		using FormRemap = std::function<std::optional<FormID>(FormID)>;

		explicit BinaryReader(std::span<const std::uint8_t> data, FormRemap remap = {}) :
			_data(data), _remap(std::move(remap))
		{}

		bool U8(std::uint8_t& v) { return Raw(&v, sizeof v); }
		bool U16(std::uint16_t& v) { return Raw(&v, sizeof v); }
		bool U32(std::uint32_t& v) { return Raw(&v, sizeof v); }
		bool U64(std::uint64_t& v) { return Raw(&v, sizeof v); }
		bool I32(std::int32_t& v) { return Raw(&v, sizeof v); }
		bool F32(float& v) { return Raw(&v, sizeof v); }
		bool Str(std::string& s)
		{
			std::uint32_t n;
			if (!U32(n) || n > Remaining()) {
				return Fail();
			}
			s.assign(reinterpret_cast<const char*>(_data.data() + _pos), n);
			_pos += n;
			return true;
		}
		// Reads a value; Form values are remapped. A form that no longer exists
		// (plugin removed) becomes None and `formLost` is set.
		bool Val(Value& v, bool* formLost = nullptr);
		// Remap a raw FormID read from the stream.
		[[nodiscard]] std::optional<FormID> Remap(FormID id) const
		{
			if (!_remap || id == 0) {
				return id;
			}
			return _remap(id);
		}

		[[nodiscard]] std::size_t Remaining() const noexcept { return _data.size() - _pos; }
		[[nodiscard]] bool Ok() const noexcept { return _ok; }

	private:
		bool Raw(void* p, std::size_t n)
		{
			if (!_ok || n > Remaining()) {
				return Fail();
			}
			std::memcpy(p, _data.data() + _pos, n);
			_pos += n;
			return true;
		}
		bool Fail()
		{
			_ok = false;
			return false;
		}

		std::span<const std::uint8_t> _data;
		std::size_t _pos{ 0 };
		bool _ok{ true };
		FormRemap _remap;
	};
}
