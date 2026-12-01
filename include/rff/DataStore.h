#pragma once
// Native Data Layer: named containers shared across mods.
//
// Containers live in a namespace (conventionally the mod's name) and are
// addressed as (namespace, name). They are thread-safe: Papyrus natives run on
// several VM threads at once, and async jobs may read them from workers.
//
//   Map   : string key -> Value     (case-insensitive keys)
//   Set   : unique Values
//   List  : ordered Values with random access
//   Queue : FIFO of Values
//
// Containers persist in the co-save unless marked transient.

#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "rff/Types.h"

namespace rff
{
	class BinaryWriter;
	class BinaryReader;

	enum class ContainerKind : std::uint8_t
	{
		Map,
		Set,
		List,
		Queue
	};

	struct ILess
	{
		using is_transparent = void;
		bool operator()(std::string_view a, std::string_view b) const noexcept;
	};

	class DataStore
	{
	public:
		static constexpr std::size_t kMaxElementsPerContainer = 1u << 20;

		// ---- Map ----
		void MapSet(std::string_view ns, std::string_view name, std::string_view key, Value v);
		[[nodiscard]] Value MapGet(std::string_view ns, std::string_view name, std::string_view key, Value def = {}) const;
		[[nodiscard]] bool MapHas(std::string_view ns, std::string_view name, std::string_view key) const;
		bool MapRemove(std::string_view ns, std::string_view name, std::string_view key);
		// Atomic add for numeric values (missing key counts as 0). Returns the new value.
		Value MapAdd(std::string_view ns, std::string_view name, std::string_view key, Value delta);
		[[nodiscard]] std::vector<std::string> MapKeys(std::string_view ns, std::string_view name) const;

		// ---- Set ----
		bool SetAdd(std::string_view ns, std::string_view name, Value v);  // true if newly added
		[[nodiscard]] bool SetHas(std::string_view ns, std::string_view name, const Value& v) const;
		bool SetRemove(std::string_view ns, std::string_view name, const Value& v);

		// ---- List ----
		void ListAdd(std::string_view ns, std::string_view name, Value v);
		[[nodiscard]] Value ListGet(std::string_view ns, std::string_view name, std::int32_t index) const;
		bool ListSet(std::string_view ns, std::string_view name, std::int32_t index, Value v);
		bool ListInsert(std::string_view ns, std::string_view name, std::int32_t index, Value v);
		bool ListRemoveAt(std::string_view ns, std::string_view name, std::int32_t index);
		[[nodiscard]] std::int32_t ListFind(std::string_view ns, std::string_view name, const Value& v) const;

		// ---- Queue ----
		void QueuePush(std::string_view ns, std::string_view name, Value v);
		std::optional<Value> QueuePop(std::string_view ns, std::string_view name);
		[[nodiscard]] std::optional<Value> QueuePeek(std::string_view ns, std::string_view name) const;

		// ---- generic ----
		[[nodiscard]] std::int32_t Count(std::string_view ns, std::string_view name) const;  // -1 if missing
		[[nodiscard]] std::optional<ContainerKind> KindOf(std::string_view ns, std::string_view name) const;
		// Snapshot of all values (Map: values in key order; Set: sorted).
		[[nodiscard]] std::vector<Value> Values(std::string_view ns, std::string_view name) const;
		bool Clear(std::string_view ns, std::string_view name);
		bool Delete(std::string_view ns, std::string_view name);
		std::size_t DeleteNamespace(std::string_view ns);
		void SetTransient(std::string_view ns, std::string_view name, bool transient);
		[[nodiscard]] std::vector<std::string> ContainerNames(std::string_view ns) const;
		[[nodiscard]] std::size_t ContainerCount() const;
		void Reset();

		// ---- persistence ----
		void Serialize(BinaryWriter& w) const;
		bool Deserialize(BinaryReader& r);

	private:
		struct Container
		{
			ContainerKind kind;
			std::atomic<bool> transient{ false };
			mutable std::shared_mutex mutex;
			std::map<std::string, Value, ILess> map;
			std::set<Value> set;
			std::vector<Value> list;
			std::deque<Value> queue;

			[[nodiscard]] std::size_t Size() const;
		};
		using ContainerPtr = std::shared_ptr<Container>;

		[[nodiscard]] static std::string Key(std::string_view ns, std::string_view name);
		ContainerPtr Acquire(std::string_view ns, std::string_view name, ContainerKind kind);
		[[nodiscard]] ContainerPtr Find(std::string_view ns, std::string_view name, ContainerKind kind) const;
		[[nodiscard]] ContainerPtr FindAny(std::string_view ns, std::string_view name) const;

		mutable std::shared_mutex _mutex;
		std::map<std::string, ContainerPtr, ILess> _containers;  // key = "ns\x1Fname"
	};
}
