#include "rff/EventQueue.h"

#include <algorithm>

namespace rff
{
	EventQueue::EventQueue(std::size_t capacity) :
		_ring(std::max<std::size_t>(capacity, 1))
	{}

	EventQueue::PushResult EventQueue::Push(Event e)
	{
		{
			std::lock_guard lock(_mutex);
			if (_closed) {
				return PushResult::Closed;
			}
			if (_size == _ring.size()) {
				++_overflowed;
				return PushResult::Overflow;
			}
			e.sequence = _nextSequence++;
			if (e.timestamp == TimePoint{}) {
				e.timestamp = Clock::now();
			}
			_ring[(_head + _size) % _ring.size()] = e;
			++_size;
			_highWater = std::max(_highWater, _size);
		}
		_cv.notify_one();
		return PushResult::Accepted;
	}

	std::size_t EventQueue::PopBatch(std::vector<Event>& out, std::size_t max, Duration timeout)
	{
		std::unique_lock lock(_mutex);
		if (_size == 0 && !_closed) {
			_cv.wait_for(lock, timeout, [this] { return _size != 0 || _closed; });
		}
		const auto n = std::min(max, _size);
		out.reserve(out.size() + n);
		for (std::size_t i = 0; i < n; ++i) {
			out.push_back(_ring[_head]);
			_head = (_head + 1) % _ring.size();
		}
		_size -= n;
		return n;
	}

	void EventQueue::Close()
	{
		{
			std::lock_guard lock(_mutex);
			_closed = true;
		}
		_cv.notify_all();
	}

	void EventQueue::Reopen()
	{
		std::lock_guard lock(_mutex);
		_closed = false;
	}

	EventQueue::Stats EventQueue::GetStats() const
	{
		std::lock_guard lock(_mutex);
		return { _nextSequence - 1, _overflowed, _size, _highWater, _ring.size() };
	}

	// ---------------------------------------------------------------- AuxStore

	AuxStore::AuxStore(std::size_t slots) :
		_slots(std::clamp<std::size_t>(slots, 1, 0xFFFF))
	{}

	AuxStore::Handle AuxStore::Put(std::vector<Field> fields)
	{
		std::lock_guard lock(_mutex);
		const auto index = _cursor;
		_cursor = (_cursor + 1) % _slots.size();
		auto& slot = _slots[index];
		slot.generation = static_cast<std::uint16_t>(slot.generation + 1);
		if (slot.generation == 0) {
			slot.generation = 1;  // generation 0 never valid, so handle 0 is "none"
		}
		slot.fields = std::move(fields);
		return (static_cast<Handle>(slot.generation) << 16) | static_cast<Handle>(index + 1);
	}

	namespace
	{
		inline bool Decode(AuxStore::Handle h, std::size_t slotCount, std::size_t& index, std::uint16_t& gen)
		{
			const auto low = h & 0xFFFF;
			if (low == 0 || low > slotCount) {
				return false;
			}
			index = low - 1;
			gen = static_cast<std::uint16_t>(h >> 16);
			return gen != 0;
		}
	}

	std::optional<Value> AuxStore::Get(Handle h, std::string_view key) const
	{
		std::lock_guard lock(_mutex);
		std::size_t index;
		std::uint16_t gen;
		if (!Decode(h, _slots.size(), index, gen) || _slots[index].generation != gen) {
			return std::nullopt;
		}
		for (const auto& f : _slots[index].fields) {
			if (IEquals(f.key, key)) {
				return f.value;
			}
		}
		return std::nullopt;
	}

	bool AuxStore::IsValid(Handle h) const
	{
		std::lock_guard lock(_mutex);
		std::size_t index;
		std::uint16_t gen;
		return Decode(h, _slots.size(), index, gen) && _slots[index].generation == gen;
	}

	std::vector<std::string> AuxStore::Keys(Handle h) const
	{
		std::lock_guard lock(_mutex);
		std::size_t index;
		std::uint16_t gen;
		std::vector<std::string> out;
		if (Decode(h, _slots.size(), index, gen) && _slots[index].generation == gen) {
			for (const auto& f : _slots[index].fields) {
				out.push_back(f.key);
			}
		}
		return out;
	}
}
