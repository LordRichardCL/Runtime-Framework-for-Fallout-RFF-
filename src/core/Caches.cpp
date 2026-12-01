#include "rff/Caches.h"

#include <algorithm>

namespace rff
{
	// -------------------------------------------------------- ActorStateCache

	ActorState& ActorStateCache::Touch(FormID id, TimePoint now)
	{
		auto& s = _actors[id];
		s.lastSeen = now;
		return s;
	}

	void ActorStateCache::EvictIfNeeded()
	{
		if (_actors.size() <= _capacity) {
			return;
		}
		// Evict unloaded, out-of-combat actors, oldest first, down to 90% capacity.
		std::vector<std::pair<TimePoint, FormID>> candidates;
		for (const auto& [id, s] : _actors) {
			if (!s.loaded && !s.inCombat) {
				candidates.emplace_back(s.lastSeen, id);
			}
		}
		std::sort(candidates.begin(), candidates.end());
		const auto target = _capacity * 9 / 10;
		for (const auto& [t, id] : candidates) {
			if (_actors.size() <= target) {
				break;
			}
			_actors.erase(id);
		}
	}

	void ActorStateCache::Observe(const Event& e)
	{
		const auto now = e.timestamp == TimePoint{} ? Clock::now() : e.timestamp;
		std::unique_lock lock(_mutex);
		switch (e.type) {
		case EventType::Hit:
			{
				// Hit: source = aggressor, target = victim, object = weapon, value = damage
				if (e.target) {
					auto& v = Touch(e.target, now);
					v.lastAttacker = e.source;
					v.lastWeapon = e.object;
					v.lastHit = now;
					v.damageTaken += e.value;
					++v.hitsTaken;
				}
				if (e.source) {
					++Touch(e.source, now).hitsDealt;
				}
				break;
			}
		case EventType::Death:
			if (e.target) {
				auto& v = Touch(e.target, now);
				v.dead = true;
				v.inCombat = false;
				v.combatTarget = 0;
				v.killer = e.source;
			}
			break;
		case EventType::EnterCombat:
			if (e.source) {
				auto& a = Touch(e.source, now);
				a.inCombat = true;
				a.combatTarget = e.target;
			}
			break;
		case EventType::LeaveCombat:
			if (e.source) {
				auto& a = Touch(e.source, now);
				a.inCombat = false;
				a.combatTarget = 0;
			}
			break;
		case EventType::ActorLoaded:
			if (e.source) {
				auto& a = Touch(e.source, now);
				a.loaded = true;
				a.lastCell = e.object;
				a.damageTaken = 0;
				a.hitsTaken = 0;
			}
			break;
		case EventType::ActorUnloaded:
			if (e.source) {
				auto& a = Touch(e.source, now);
				a.loaded = false;
				a.inCombat = false;
			}
			break;
		case EventType::ActorCreated:
			if (e.source) {
				Touch(e.source, now).dead = false;
			}
			break;
		default:
			return;
		}
		EvictIfNeeded();
	}

	std::optional<ActorState> ActorStateCache::Get(FormID actor) const
	{
		std::shared_lock lock(_mutex);
		const auto it = _actors.find(actor);
		if (it == _actors.end()) {
			return std::nullopt;
		}
		return it->second;
	}

	std::vector<FormID> ActorStateCache::ActorsInCombat() const
	{
		std::vector<FormID> out;
		std::shared_lock lock(_mutex);
		for (const auto& [id, s] : _actors) {
			if (s.inCombat && !s.dead) {
				out.push_back(id);
			}
		}
		std::sort(out.begin(), out.end());
		return out;
	}

	std::vector<FormID> ActorStateCache::LoadedActors() const
	{
		std::vector<FormID> out;
		std::shared_lock lock(_mutex);
		for (const auto& [id, s] : _actors) {
			if (s.loaded) {
				out.push_back(id);
			}
		}
		std::sort(out.begin(), out.end());
		return out;
	}

	std::size_t ActorStateCache::Size() const
	{
		std::shared_lock lock(_mutex);
		return _actors.size();
	}

	void ActorStateCache::Forget(FormID actor)
	{
		std::unique_lock lock(_mutex);
		_actors.erase(actor);
	}

	void ActorStateCache::Clear()
	{
		std::unique_lock lock(_mutex);
		_actors.clear();
	}

	// --------------------------------------------------------- InventoryCache

	void InventoryCache::Seed(FormID container, const std::vector<std::pair<FormID, std::int32_t>>& items)
	{
		std::unique_lock lock(_mutex);
		auto& c = _containers[container];
		c.clear();
		for (const auto& [item, count] : items) {
			if (count > 0) {
				c[item] += count;
			}
		}
	}

	void InventoryCache::Observe(const Event& e)
	{
		if (e.type != EventType::ItemAdded && e.type != EventType::ItemRemoved) {
			return;
		}
		// ItemAdded: target = receiving container; ItemRemoved: source = losing container.
		const FormID container = e.type == EventType::ItemAdded ? e.target : e.source;
		const std::int32_t delta = e.type == EventType::ItemAdded ? e.count : -e.count;
		std::unique_lock lock(_mutex);
		const auto it = _containers.find(container);
		if (it == _containers.end()) {
			return;
		}
		auto& n = it->second[e.object];
		n += delta;
		if (n <= 0) {
			it->second.erase(e.object);
		}
	}

	bool InventoryCache::IsTracked(FormID container) const
	{
		std::shared_lock lock(_mutex);
		return _containers.contains(container);
	}

	std::int32_t InventoryCache::Count(FormID container, FormID item) const
	{
		std::shared_lock lock(_mutex);
		const auto it = _containers.find(container);
		if (it == _containers.end()) {
			return -1;
		}
		const auto i = it->second.find(item);
		return i == it->second.end() ? 0 : i->second;
	}

	std::vector<std::pair<FormID, std::int32_t>> InventoryCache::Items(FormID container) const
	{
		std::vector<std::pair<FormID, std::int32_t>> out;
		std::shared_lock lock(_mutex);
		if (const auto it = _containers.find(container); it != _containers.end()) {
			out.assign(it->second.begin(), it->second.end());
		}
		std::sort(out.begin(), out.end());
		return out;
	}

	void InventoryCache::Untrack(FormID container)
	{
		std::unique_lock lock(_mutex);
		_containers.erase(container);
	}

	void InventoryCache::Clear()
	{
		std::unique_lock lock(_mutex);
		_containers.clear();
	}

	// ----------------------------------------------------------- FormListCache

	std::optional<std::vector<FormID>> FormListCache::Find(FormID form) const
	{
		std::shared_lock lock(_mutex);
		const auto it = _entries.find(form);
		if (it == _entries.end()) {
			_misses.fetch_add(1, std::memory_order_relaxed);
			return std::nullopt;
		}
		_hits.fetch_add(1, std::memory_order_relaxed);
		return it->second;
	}

	std::vector<FormID> FormListCache::GetOrLoad(FormID form, const Loader& loader)
	{
		if (auto v = Find(form)) {
			return *v;
		}
		auto values = loader ? loader(form) : std::vector<FormID>{};
		std::sort(values.begin(), values.end());
		values.erase(std::unique(values.begin(), values.end()), values.end());
		std::unique_lock lock(_mutex);
		return _entries.try_emplace(form, std::move(values)).first->second;
	}

	std::optional<bool> FormListCache::Contains(FormID form, FormID value) const
	{
		std::shared_lock lock(_mutex);
		const auto it = _entries.find(form);
		if (it == _entries.end()) {
			_misses.fetch_add(1, std::memory_order_relaxed);
			return std::nullopt;
		}
		_hits.fetch_add(1, std::memory_order_relaxed);
		return std::binary_search(it->second.begin(), it->second.end(), value);
	}

	void FormListCache::Put(FormID form, std::vector<FormID> values)
	{
		std::sort(values.begin(), values.end());
		values.erase(std::unique(values.begin(), values.end()), values.end());
		std::unique_lock lock(_mutex);
		_entries[form] = std::move(values);
	}

	std::size_t FormListCache::Size() const
	{
		std::shared_lock lock(_mutex);
		return _entries.size();
	}

	void FormListCache::Clear()
	{
		std::unique_lock lock(_mutex);
		_entries.clear();
	}

	FormListCache::Stats FormListCache::GetStats() const
	{
		return { _hits.load(), _misses.load() };
	}
}
