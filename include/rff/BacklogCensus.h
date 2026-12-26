#pragma once
// Backlog census: what the Papyrus VM's waiting calls actually are.
//
// The VM's statistics only say how many calls wait ("12,000 pending"). While the VM
// is backed up, the platform reads the game's own queue of waiting calls every few
// seconds and counts them per script and function. That names the scripts behind a
// backlog directly, instead of inferring them from errors or from a stack dump.
//
// It also looks at the suspended stacks. Nearly all of them wait for one thing: a script
// object runs one call at a time, so every other call to it is suspended and retried each
// frame. Counting them per object names the object (often one quest) a jam is about.
//
// Read-only. The queue holds kGameQueueSize calls; the game puts the rest in an
// overflow list that it only serves once the queue is empty, newest first
// (docs/ENGINE_NOTES.md), so the share in overflow says how unfair the wait is.
// Thread-safe.

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "rff/Safety.h"
#include "rff/Types.h"

namespace rff
{
	struct WaitingCall
	{
		std::string script;    // "" if the call has no script type
		std::string function;  // e.g. "OnHit"
		std::uint32_t count{ 0 };
	};

	// Suspended stacks waiting for the same busy object, to run (or get back into) a function on it.
	struct BlockedCall
	{
		std::string object;    // as the game's log writes it, e.g. "SomeQuest (0A001234)"
		std::string script;
		std::string function;
		std::uint32_t count{ 0 };
	};

	// One look at the queue.
	struct WaitingCallSample
	{
		std::uint32_t queued{ 0 };     // in the queue proper
		std::uint32_t overflow{ 0 };   // in the overflow list
		std::uint32_t returns{ 0 };    // finished calls waiting to hand their result back (not in `calls`)
		std::uint32_t unnamed{ 0 };    // waiting calls that could not be named
		std::uint32_t suspended{ 0 };          // suspended stacks, whatever they wait for
		std::uint32_t suspendedOnMemory{ 0 };  // ...for stack memory (iMaxAllocatedMemoryBytes)
		double lockedMs{ 0.0 };        // how long the game's queues were held
		std::vector<WaitingCall> calls;
		std::vector<BlockedCall> blocked;

		[[nodiscard]] std::uint32_t Total() const noexcept { return queued + overflow; }
	};

	struct CensusEntry
	{
		std::string script;
		std::string function;
		std::uint64_t waiting{ 0 };   // added up over all samples
		std::uint32_t peak{ 0 };      // most in one sample
		std::uint32_t samples{ 0 };   // samples it appeared in
	};

	struct BusyObject
	{
		std::string object;
		std::string script;
		std::string function;         // what most of them waited for
		std::uint64_t waiting{ 0 };   // added up over all samples
		std::uint32_t peak{ 0 };
		std::uint32_t samples{ 0 };
	};

	struct BacklogCensusStats
	{
		std::uint64_t samples{ 0 };
		std::uint64_t waiting{ 0 };        // calls and returns, added up over all samples
		std::uint64_t returns{ 0 };
		std::uint64_t unnamed{ 0 };        // includes calls of scripts beyond the tracking limit
		std::uint32_t peakTotal{ 0 };
		std::uint32_t peakOverflow{ 0 };
		std::uint64_t samplesWithOverflow{ 0 };
		std::uint64_t suspended{ 0 };          // added up over all samples
		std::uint64_t suspendedOnMemory{ 0 };
		std::uint32_t peakSuspended{ 0 };
		double maxLockedMs{ 0.0 };
	};

	class BacklogCensus
	{
	public:
		static constexpr std::uint32_t kGameQueueSize = 1024;
		static constexpr std::uint32_t kMinWaiting = 100;  // fewer is not worth looking at
		static constexpr Duration kInterval = std::chrono::seconds(2);
		static constexpr std::size_t kMaxTracked = 1024;

		// True if a sample should be taken now (and claims the slot, so one caller gets it).
		bool Claim(LoadLevel level, std::uint32_t waiting, TimePoint now);
		void Add(const WaitingCallSample& sample, TimePoint now);
		// The platform can't read the queue: stop asking, and say why in the report.
		void NoteUnavailable(std::string reason);

		[[nodiscard]] BacklogCensusStats Stats() const;
		// Most waiting first.
		[[nodiscard]] std::vector<CensusEntry> Top(std::size_t n) const;
		// The same per function name, over all scripts (script is empty).
		[[nodiscard]] std::vector<CensusEntry> TopFunctions(std::size_t n) const;
		// Objects that suspended stacks waited for, most waiting first.
		[[nodiscard]] std::vector<BusyObject> TopBusyObjects(std::size_t n) const;
		using NameFn = std::function<std::string(FormID)>;  // form -> plugin file
		// "" until there is something to report.
		[[nodiscard]] std::string Report(std::size_t topN = 10, const NameFn& pluginOf = {}) const;

	private:
		[[nodiscard]] std::vector<CensusEntry> TopFunctionsLocked(std::size_t n) const;
		[[nodiscard]] std::vector<CensusEntry> TopLocked(std::size_t n) const;
		[[nodiscard]] std::vector<BusyObject> TopBusyLocked(std::size_t n) const;

		struct Busy
		{
			std::uint64_t waiting{ 0 };
			std::uint32_t peak{ 0 };
			std::uint32_t samples{ 0 };
			std::map<std::string, std::uint64_t> functions;
		};

		mutable std::mutex _mutex;
		std::map<std::pair<std::string, std::string>, CensusEntry> _entries;  // script, function
		std::map<std::pair<std::string, std::string>, Busy> _busy;             // object, script
		BacklogCensusStats _stats;
		TimePoint _next{};
		std::string _unavailable;
	};
}
