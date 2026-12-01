#pragma once

namespace rff::f4se
{
	// Registers all engine event sinks. Call once game data is ready.
	void RegisterEventSinks();

	// Main-thread pollers for state the engine has no event for (weather,
	// location, watched actor values and globals). See Pollers.cpp.
	void StartPollers();
	void StopPollers();
	void ResetPollers();  // new game / load

	// Watch lists used by RFF:Runtime.WatchActorValue / WatchGlobal.
	bool WatchActorValue(std::uint32_t actor, std::uint32_t avForm, float threshold);
	bool UnwatchActorValue(std::uint32_t actor, std::uint32_t avForm);
	bool WatchGlobal(std::uint32_t global);
	bool UnwatchGlobal(std::uint32_t global);
}
