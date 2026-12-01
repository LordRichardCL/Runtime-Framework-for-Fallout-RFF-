#pragma once

#include <utility>

namespace rff::f4se
{
	// Registers all engine event sinks. Call once game data is ready.
	void RegisterEventSinks();
	// (registered, attempted) — for the self-test.
	std::pair<int, int> RegisteredSinkCount();

	// Main-thread pollers for state without a usable engine event (combat state,
	// weather, location, watched actor values / globals / quests). See Pollers.cpp.
	void StartPollers();
	void StopPollers();
	void ResetPollers();  // new game / load

	// Watch lists used by RFF:Runtime.WatchActorValue / WatchGlobal.
	bool WatchActorValue(std::uint32_t actor, std::uint32_t avForm, float threshold);
	bool UnwatchActorValue(std::uint32_t actor, std::uint32_t avForm);
	bool WatchGlobal(std::uint32_t global);
	bool UnwatchGlobal(std::uint32_t global);
	bool WatchQuest(std::uint32_t quest);
	bool UnwatchQuest(std::uint32_t quest);
}
