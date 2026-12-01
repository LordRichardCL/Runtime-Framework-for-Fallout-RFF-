#pragma once
// Thread-safe, bounded, strictly ordered multi-producer queue between engine
// hooks and the dispatcher. Sequence numbers are assigned under the lock, so
// the dispatcher observes events in exactly the order they were published.
//
// Overflow is never silent: a rejected push is counted and reported through
// Stats(); the dispatcher logs drop totals once per second.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <vector>

#include "rff/Event.h"

namespace rff
{
	class EventQueue
	{
	public:
		explicit EventQueue(std::size_t capacity);

		enum class PushResult
		{
			Accepted,
			Overflow,
			Closed
		};

		PushResult Push(Event e);

		// Waits up to `timeout` for at least one event, then moves up to `max`
		// events into `out` (appending). Returns the number moved.
		std::size_t PopBatch(std::vector<Event>& out, std::size_t max, Duration timeout);

		void Close();  // wakes waiters; further pushes are rejected
		void Reopen();

		struct Stats
		{
			std::uint64_t pushed{ 0 };
			std::uint64_t overflowed{ 0 };
			std::size_t depth{ 0 };
			std::size_t highWater{ 0 };
			std::size_t capacity{ 0 };
		};
		[[nodiscard]] Stats GetStats() const;

	private:
		mutable std::mutex _mutex;
		std::condition_variable _cv;
		std::vector<Event> _ring;
		std::size_t _head{ 0 };  // next to pop
		std::size_t _size{ 0 };
		std::size_t _highWater{ 0 };
		std::uint64_t _nextSequence{ 1 };
		std::uint64_t _overflowed{ 0 };
		bool _closed{ false };
	};

	// Fixed-size ring of detailed event payloads. Writers overwrite the oldest
	// slot; handles carry a generation so a stale handle reads as "expired"
	// instead of returning another event's data.
	class AuxStore
	{
	public:
		using Handle = std::uint32_t;
		static constexpr Handle kNone = 0;

		struct Field
		{
			std::string key;
			Value value;
		};

		explicit AuxStore(std::size_t slots);

		Handle Put(std::vector<Field> fields);
		[[nodiscard]] std::optional<Value> Get(Handle h, std::string_view key) const;
		[[nodiscard]] bool IsValid(Handle h) const;
		[[nodiscard]] std::vector<std::string> Keys(Handle h) const;

	private:
		struct Slot
		{
			std::uint16_t generation{ 0 };
			std::vector<Field> fields;
		};

		mutable std::mutex _mutex;
		std::vector<Slot> _slots;
		std::size_t _cursor{ 0 };
	};
}
