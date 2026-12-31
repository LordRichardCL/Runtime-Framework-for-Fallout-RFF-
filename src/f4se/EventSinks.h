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
	void PausePollers();         // a save is about to load
	void ResetPollers();         // new game / load: forget per-save state
	void ResumePollers();        // the game is running
	std::uint32_t PollCount();   // polls since the last resume (for the self-test)

	// Self-test: of the quests that have reached a stage, how many have their highest done
	// stage as the current one. Main thread. 1.10.163 only; all zero elsewhere.
	struct QuestStageCheck
	{
		std::uint32_t quests{ 0 };
		std::uint32_t matching{ 0 };
	};
	QuestStageCheck CheckQuestStages();

	// Watch lists used by RFF:Runtime.WatchActorValue / WatchGlobal.
	bool WatchActorValue(std::uint32_t actor, std::uint32_t avForm, float threshold);
	bool UnwatchActorValue(std::uint32_t actor, std::uint32_t avForm);
	bool WatchGlobal(std::uint32_t global);
	bool UnwatchGlobal(std::uint32_t global);
	bool WatchQuest(std::uint32_t quest);
	bool UnwatchQuest(std::uint32_t quest);
}
