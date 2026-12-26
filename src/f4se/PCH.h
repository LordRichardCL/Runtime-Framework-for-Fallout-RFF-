#pragma once
// Precompiled header for the F4SE adapter.

#include "F4SE/F4SE.h"
#include "RE/Fallout.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "rff/Log.h"
#include "rff/Runtime.h"

using namespace std::literals;

// Engine API usage here is verified two ways (see tools/check_adapter.sh):
//   1. syntax/type check of every adapter file against the pinned CommonLibF4
//      headers, including all Papyrus binding template instantiations;
//   2. every relocated engine function called has an address for BOTH runtimes
//      (OG 1.10.163 and NG 1.10.984+); OG-only ones are wrapped in Compat.h.
// "VERIFY-IN-GAME" marks behaviour only a running game can confirm.
