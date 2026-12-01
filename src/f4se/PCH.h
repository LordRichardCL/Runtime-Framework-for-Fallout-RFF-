#pragma once
// Precompiled header for the F4SE adapter.

#include "F4SE/F4SE.h"
#include "RE/Fallout.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "rff/Log.h"
#include "rff/Runtime.h"

using namespace std::literals;

// "RE-CHECK" markers in this directory flag engine structure/field accesses
// that should be verified against the pinned CommonLibF4 revision when bumping
// it. Everything else here is plain C++ glue around the engine-agnostic core.
