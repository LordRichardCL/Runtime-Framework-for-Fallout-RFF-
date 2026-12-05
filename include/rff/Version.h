#pragma once

#include <cstdint>

namespace rff
{
	inline constexpr std::uint32_t kVersionMajor = 0;
	inline constexpr std::uint32_t kVersionMinor = 10;
	inline constexpr std::uint32_t kVersionPatch = 0;
	// Packed as Papyrus-friendly int: MMmmpp (0.6.0 -> 600)
	inline constexpr std::int32_t kVersionInt = kVersionMajor * 10000 + kVersionMinor * 100 + kVersionPatch;
	inline constexpr const char* kVersionString = "0.10.0";
	inline constexpr const char* kPluginName = "RuntimeFramework";

	// Papyrus/C API contract version. Bumped only on breaking changes; additive
	// changes keep the number so mods compiled against older APIs keep working.
	inline constexpr std::int32_t kApiVersion = 1;
}
