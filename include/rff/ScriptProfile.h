#pragma once
// Script profile: which scripts use the Papyrus VM's time, and what the VM costs per frame.
//
// In normal play the game gives every script that has work to do one slice of up to 100
// instructions per frame (docs/ENGINE_NOTES.md). Just before it hands them out, the list of
// those scripts is complete and none of them is running. Up to ten times a second the
// platform counts that list per script function, so a function's share of what was counted
// is its share of the slices. The game also marks a script that was cut off at the end of its
// last slice, which tells heavy calculation from a script that only does a little each time.
//
// The game's own script profiler writes every call to a text log and slows the game down;
// this only reads. Both classes are thread-safe.

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "rff/Types.h"

namespace rff
{
	struct ActiveScript
	{
		std::string script;
		std::string function;
		std::uint32_t count{ 0 };   // running copies with work to do
		std::uint32_t cutOff{ 0 };  // ...of which were cut off at the end of their last slice
	};

	// One look at the list.
	struct ActiveScriptSample
	{
		std::uint32_t total{ 0 };
		std::uint32_t unnamed{ 0 };
		double lockedMs{ 0.0 };  // how long the game's list was held
		std::vector<ActiveScript> scripts;
	};

	struct ScriptProfileEntry
	{
		std::string script;
		std::string function;
		std::uint64_t slices{ 0 };    // added up over all looks
		std::uint64_t cutOff{ 0 };
		std::uint64_t backedUp{ 0 };  // slices while the VM was backed up
		std::uint32_t peak{ 0 };      // most in one look
		std::uint32_t looks{ 0 };     // looks it appeared in
	};

	struct ScriptProfileStats
	{
		std::uint64_t looks{ 0 };     // empty ones included
		std::uint64_t slices{ 0 };
		std::uint64_t cutOff{ 0 };
		std::uint64_t backedUp{ 0 };
		std::uint64_t unnamed{ 0 };   // includes functions beyond the tracking limit
		std::uint32_t peak{ 0 };
		double maxLockedMs{ 0.0 };

		[[nodiscard]] double Average() const noexcept { return looks ? static_cast<double>(slices) / static_cast<double>(looks) : 0.0; }
	};

	class ScriptProfile
	{
	public:
		static constexpr Duration kInterval = std::chrono::milliseconds(100);
		static constexpr std::size_t kMaxTracked = 2048;

		// True if it's time to look (and claims the slot, so one caller gets it).
		bool Claim(TimePoint now);
		void Add(const ActiveScriptSample& sample, bool backedUp, TimePoint now);
		// The platform can't read the list: stop asking, and say why in the report.
		void NoteUnavailable(std::string reason);

		[[nodiscard]] ScriptProfileStats Stats() const;
		// Most slices first; with `backedUp`, only those while the VM was backed up.
		[[nodiscard]] std::vector<ScriptProfileEntry> Top(std::size_t n, bool backedUp = false) const;
		// "" until there is something to report.
		[[nodiscard]] std::string Report(std::size_t topN = 10) const;

	private:
		[[nodiscard]] std::vector<ScriptProfileEntry> TopLocked(std::size_t n, bool backedUp) const;

		mutable std::mutex _mutex;
		std::map<std::pair<std::string, std::string>, ScriptProfileEntry> _entries;  // script, function
		ScriptProfileStats _stats;
		TimePoint _next{};
		std::string _unavailable;
	};

	// What the game checks each frame before any script runs, out of the same time budget.
	struct VMRegistrations
	{
		std::uint32_t timers{ 0 };       // running script timers (real time and game time)
		std::uint32_t lineOfSight{ 0 };
		std::uint32_t distance{ 0 };
		std::uint32_t stackMemory{ 0 };       // bytes in use for script stacks
		std::uint32_t stackMemoryLimit{ 0 };  // iMaxAllocatedMemoryBytes as the VM uses it; 0 if unknown
	};

	// How long the VM's per-frame update takes: starting calls, resuming and cleaning up. The
	// scripts' own instructions run after it, spread over the game's worker threads.
	struct UpdateTimes
	{
		// Upper edges in ms; one more bucket holds the rest.
		static constexpr std::array<double, 13> kEdges{ 0.05, 0.1, 0.25, 0.5, 1.0, 1.5, 2.0, 3.0, 4.0, 6.0, 10.0, 20.0, 50.0 };

		std::uint64_t frames{ 0 };
		double totalMs{ 0.0 };
		double maxMs{ 0.0 };
		std::array<std::uint64_t, kEdges.size() + 1> buckets{};

		void Add(double ms) noexcept;
		[[nodiscard]] double Average() const noexcept { return frames ? totalMs / static_cast<double>(frames) : 0.0; }
		// A time that at least this share of the frames stayed within.
		[[nodiscard]] double Within(double share) const noexcept;
	};

	enum class UpdateKind : std::uint8_t
	{
		Normal,
		BackedUp,
		Raised  // backed up, with the budget raised by backlog relief
	};

	struct VMUpdateStats
	{
		std::array<UpdateTimes, 3> byKind{};  // by UpdateKind
		std::uint64_t longUpdates{ 0 };       // over kLongMs: loading screens, where the game allows far more
		double longestMs{ 0.0 };              // of those
		VMRegistrations now;
		VMRegistrations peak;

		[[nodiscard]] const UpdateTimes& Of(UpdateKind k) const noexcept { return byKind[static_cast<std::size_t>(k)]; }
	};

	class VMUpdateTimer
	{
	public:
		static constexpr double kLongMs = 100.0;

		void Begin(const VMRegistrations& r, TimePoint now);
		void End(UpdateKind kind, TimePoint now);  // ignored without a Begin

		[[nodiscard]] VMUpdateStats Stats() const;
		// "" until there is something to report.
		[[nodiscard]] std::string Report() const;

	private:
		mutable std::mutex _mutex;
		VMUpdateStats _stats;
		TimePoint _start{};
		bool _open{ false };
	};
}
