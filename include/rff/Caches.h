#pragma once
// Caches fed by the Event Bus (as native observers) so Papyrus can ask
// "is this actor in combat / who hit it last / how many stimpaks does the
// player carry" with one native call instead of polling or cloak spells.

#include <atomic>
#include <functional>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

#include "rff/Event.h"

namespace rff
{
	struct ActorState
	{
		bool loaded{ false };
		bool inCombat{ false };
		bool dead{ false };
		FormID combatTarget{ 0 };
		FormID lastAttacker{ 0 };
		FormID lastWeapon{ 0 };
		FormID killer{ 0 };
		FormID lastCell{ 0 };
		TimePoint lastHit{};
		TimePoint lastSeen{};
		float damageTaken{ 0.0f };  // cumulative since load
		std::uint32_t hitsTaken{ 0 };
		std::uint32_t hitsDealt{ 0 };
	};

	class ActorStateCache
	{
	public:
		explicit ActorStateCache(std::size_t capacity = 4096) : _capacity(capacity) {}

		void Observe(const Event& e);  // dispatcher thread
		[[nodiscard]] std::optional<ActorState> Get(FormID actor) const;
		[[nodiscard]] std::vector<FormID> ActorsInCombat() const;
		[[nodiscard]] std::vector<FormID> LoadedActors() const;
		[[nodiscard]] std::size_t Size() const;
		void Forget(FormID actor);
		void Clear();

	private:
		ActorState& Touch(FormID id, TimePoint now);  // caller holds unique lock
		void EvictIfNeeded();

		mutable std::shared_mutex _mutex;
		std::unordered_map<FormID, ActorState> _actors;
		std::size_t _capacity;
	};

	// Tracks container contents for refs that were explicitly snapshotted. After
	// the seed, ItemAdded/ItemRemoved events keep it current with no game calls.
	class InventoryCache
	{
	public:
		void Seed(FormID container, const std::vector<std::pair<FormID, std::int32_t>>& items);
		void Observe(const Event& e);
		[[nodiscard]] bool IsTracked(FormID container) const;
		[[nodiscard]] std::int32_t Count(FormID container, FormID item) const;  // -1 if not tracked
		[[nodiscard]] std::vector<std::pair<FormID, std::int32_t>> Items(FormID container) const;
		void Untrack(FormID container);
		void Clear();

	private:
		mutable std::shared_mutex _mutex;
		std::unordered_map<FormID, std::unordered_map<FormID, std::int32_t>> _containers;
	};

	// Immutable per-form attribute lists (base form keywords, factions...). Base
	// form data does not change at runtime, so entries never go stale within a
	// session. Loading happens on the main thread; lookups are safe anywhere.
	class FormListCache
	{
	public:
		using Loader = std::function<std::vector<FormID>(FormID)>;

		[[nodiscard]] std::optional<std::vector<FormID>> Find(FormID form) const;
		std::vector<FormID> GetOrLoad(FormID form, const Loader& loader);
		[[nodiscard]] std::optional<bool> Contains(FormID form, FormID value) const;  // nullopt = not cached
		void Put(FormID form, std::vector<FormID> values);
		[[nodiscard]] std::size_t Size() const;
		void Clear();

		struct Stats
		{
			std::uint64_t hits{ 0 }, misses{ 0 };
		};
		[[nodiscard]] Stats GetStats() const;

	private:
		mutable std::shared_mutex _mutex;
		std::unordered_map<FormID, std::vector<FormID>> _entries;
		mutable std::atomic<std::uint64_t> _hits{ 0 }, _misses{ 0 };
	};
}
