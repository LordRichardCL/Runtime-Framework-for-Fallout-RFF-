#pragma once
// Status line for the on-screen indicator ("is it working?"). Pure logic, so
// it is unit-tested; the F4SE adapter only draws the result on the HUD.

#include <cstdint>
#include <string>

#include "rff/Config.h"
#include "rff/Types.h"

namespace rff
{
	class Runtime;

	enum class HealthLevel : std::uint8_t
	{
		Ok,
		Warn,
		Error
	};

	struct StatusSnapshot
	{
		std::string text;   // e.g. "RFF 0.7.0 | OK | Normal | 42 ev/s | test 14/14"
		HealthLevel level{ HealthLevel::Ok };
		std::uint32_t color{ 0 };  // RGB from the indicator config for `level`
	};

	class StatusTracker
	{
	public:
		explicit StatusTracker(Config::Indicator cfg) : _cfg(std::move(cfg)) {}

		// Call periodically. Event rate is measured between consecutive calls.
		StatusSnapshot Update(Runtime& rt, TimePoint now);

	private:
		Config::Indicator _cfg;
		std::uint64_t _lastPublished{ 0 };
		std::uint64_t _lastDropped{ 0 };
		TimePoint _lastTime{};
		float _rate{ 0.0f };
	};
}
