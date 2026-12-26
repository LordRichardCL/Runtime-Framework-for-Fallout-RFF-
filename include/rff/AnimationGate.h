#pragma once
// Passive stabilization, phase 2: OnAnimationEvent coalescing gate.
//
// A script object runs one call at a time, so a fast animation event (automatic fire)
// piles up behind the quest that registered for it. The calls that wait are identical:
// OnAnimationEvent gets the actor and the event name, nothing else.
//
// Unlike OnHit, RegisterForAnimationEvent stays registered, so a skipped event is one
// the script never hears about. The rule is therefore narrower than CoalescingGate's:
//  * An event is only merged into the one delivered just before it: same actor, same
//    event name, within the window. If another event that scripts listen to came in
//    between, it is delivered, so scripts never see a wrong order of states.
//  * Events a script is paused on (WaitForAnimationEvent) always pass.
//  * GraphDeleting, the engine's own cleanup event, always passes.
//  * DryRun never suppresses; excluded event names always pass; with onlyUnderLoad
//    nothing is suppressed while the VM keeps up.
// A script that counts events can still count too few. See docs/STABILIZATION.md.

#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "rff/CoalescingGate.h"
#include "rff/Types.h"

namespace rff
{
	struct AnimationGateConfig
	{
		CoalesceMode mode{ CoalesceMode::Off };
		Duration window{ std::chrono::milliseconds(100) };
		std::vector<std::string> excludedEvents;  // names, any case
		bool onlyUnderLoad{ true };
		std::size_t maxActors{ 4096 };
	};

	struct AnimationGateStats
	{
		std::uint64_t seen{ 0 };           // events of actors that scripts registered for
		std::uint64_t deliverable{ 0 };    // of those, events a script is registered for
		std::uint64_t repeats{ 0 };        // same event again within the window, nothing in between
		std::uint64_t suppressed{ 0 };     // Enforce
		std::uint64_t wouldSuppress{ 0 };  // DryRun, same rule
		std::uint64_t passedNoLoad{ 0 };   // repeats passed because the VM kept up
		std::uint64_t excluded{ 0 };       // repeats passed because of the exclusion list
		std::uint64_t waitedFor{ 0 };      // passed because a script is paused on the event
		std::uint64_t interleaved{ 0 };    // within the window, but another event came in between
	};

	struct AnimationRepeat
	{
		FormID actor{ 0 };
		std::string event;
		std::uint64_t repeats{ 0 };
	};

	class AnimationGate
	{
	public:
		// Who would get the event.
		enum class Listeners : std::uint8_t
		{
			None,
			Registered,  // RegisterForAnimationEvent only
			Waiting      // at least one script is paused until it comes
		};

		explicit AnimationGate(AnimationGateConfig cfg = {});

		// True if the event must be delivered.
		bool Admit(FormID actor, std::string_view event, Listeners listeners, TimePoint now, bool underLoad);

		[[nodiscard]] CoalesceMode Mode() const noexcept { return _cfg.mode; }
		[[nodiscard]] bool OnlyUnderLoad() const noexcept { return _cfg.onlyUnderLoad; }
		[[nodiscard]] AnimationGateStats Stats() const;
		[[nodiscard]] std::vector<AnimationRepeat> Top(std::size_t n) const;
		[[nodiscard]] std::string Report() const;

	private:
		struct Recent
		{
			std::string event;
			TimePoint start{};  // when it was last delivered as a new event
		};
		struct Actor
		{
			std::array<Recent, 4> recent;  // recent[0] is the latest
			std::unordered_map<std::string, std::uint64_t> repeats;
		};

		AnimationGateConfig _cfg;
		mutable std::mutex _mutex;
		std::unordered_map<FormID, Actor> _actors;
		AnimationGateStats _stats;
		TimePoint _firstSeen{};
		TimePoint _lastSeen{};
	};
}
