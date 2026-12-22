#include "rff/DataStore.h"

#include <algorithm>
#include <cctype>

#include "rff/Log.h"
#include "rff/Serialization.h"

namespace rff
{
	namespace
	{
		constexpr char kSep = '\x1F';
		constexpr std::uint32_t kDataSerialVersion = 1;

		void WarnKindMismatch(std::string_view ns, std::string_view name, ContainerKind wanted)
		{
			static constexpr const char* names[] = { "Map", "Set", "List", "Queue" };
			log::warn("DataStore: '{}/{}' exists with a different type (wanted {})", ns, name, names[static_cast<int>(wanted)]);
		}
	}

	bool ILess::operator()(std::string_view a, std::string_view b) const noexcept
	{
		const auto n = std::min(a.size(), b.size());
		for (std::size_t i = 0; i < n; ++i) {
			const int ca = std::tolower(static_cast<unsigned char>(a[i]));
			const int cb = std::tolower(static_cast<unsigned char>(b[i]));
			if (ca != cb) {
				return ca < cb;
			}
		}
		return a.size() < b.size();
	}

	std::size_t DataStore::Container::Size() const
	{
		switch (kind) {
		case ContainerKind::Map:
			return map.size();
		case ContainerKind::Set:
			return set.size();
		case ContainerKind::List:
			return list.size();
		case ContainerKind::Queue:
			return queue.size();
		}
		return 0;
	}

	std::string DataStore::Key(std::string_view ns, std::string_view name)
	{
		std::string k;
		k.reserve(ns.size() + name.size() + 1);
		k.append(ns).push_back(kSep);
		k.append(name);
		return k;
	}

	DataStore::ContainerPtr DataStore::FindAny(std::string_view ns, std::string_view name) const
	{
		const auto key = Key(ns, name);
		std::shared_lock lock(_mutex);
		const auto it = _containers.find(key);
		return it == _containers.end() ? nullptr : it->second;
	}

	DataStore::ContainerPtr DataStore::Find(std::string_view ns, std::string_view name, ContainerKind kind) const
	{
		auto c = FindAny(ns, name);
		return c && c->kind == kind ? c : nullptr;
	}

	DataStore::ContainerPtr DataStore::Acquire(std::string_view ns, std::string_view name, ContainerKind kind)
	{
		if (ns.empty() || name.empty()) {
			log::warn("DataStore: empty namespace or container name");
			return nullptr;
		}
		const auto key = Key(ns, name);
		{
			std::shared_lock lock(_mutex);
			if (const auto it = _containers.find(key); it != _containers.end()) {
				if (it->second->kind != kind) {
					WarnKindMismatch(ns, name, kind);
					return nullptr;
				}
				return it->second;
			}
		}
		std::unique_lock lock(_mutex);
		auto& slot = _containers[key];
		if (!slot) {
			slot = std::make_shared<Container>();
			slot->kind = kind;
		} else if (slot->kind != kind) {
			WarnKindMismatch(ns, name, kind);
			return nullptr;
		}
		return slot;
	}

	// ------------------------------------------------------------------- Map

	void DataStore::MapSet(std::string_view ns, std::string_view name, std::string_view key, Value v)
	{
		if (auto c = Acquire(ns, name, ContainerKind::Map)) {
			std::unique_lock lock(c->mutex);
			if (c->map.size() >= kMaxElementsPerContainer && !c->map.contains(key)) {
				return;
			}
			c->map.insert_or_assign(std::string(key), std::move(v));
		}
	}

	Value DataStore::MapGet(std::string_view ns, std::string_view name, std::string_view key, Value def) const
	{
		if (auto c = Find(ns, name, ContainerKind::Map)) {
			std::shared_lock lock(c->mutex);
			if (const auto it = c->map.find(key); it != c->map.end()) {
				return it->second;
			}
		}
		return def;
	}

	bool DataStore::MapHas(std::string_view ns, std::string_view name, std::string_view key) const
	{
		if (auto c = Find(ns, name, ContainerKind::Map)) {
			std::shared_lock lock(c->mutex);
			return c->map.find(key) != c->map.end();
		}
		return false;
	}

	bool DataStore::MapRemove(std::string_view ns, std::string_view name, std::string_view key)
	{
		if (auto c = Find(ns, name, ContainerKind::Map)) {
			std::unique_lock lock(c->mutex);
			if (const auto it = c->map.find(key); it != c->map.end()) {
				c->map.erase(it);
				return true;
			}
		}
		return false;
	}

	Value DataStore::MapAdd(std::string_view ns, std::string_view name, std::string_view key, Value delta)
	{
		auto c = Acquire(ns, name, ContainerKind::Map);
		if (!c) {
			return {};
		}
		std::unique_lock lock(c->mutex);
		auto it = c->map.find(key);
		const Value cur = it == c->map.end() ? Value(0) : it->second;
		Value next;
		if (cur.GetKind() == Value::Kind::Float || delta.GetKind() == Value::Kind::Float) {
			next = Value(cur.AsFloat() + delta.AsFloat());
		} else {
			// Wraps around like Papyrus does; signed overflow is undefined in C++.
			next = Value(static_cast<std::int32_t>(static_cast<std::uint32_t>(cur.AsInt()) + static_cast<std::uint32_t>(delta.AsInt())));
		}
		c->map.insert_or_assign(std::string(key), next);
		return next;
	}

	std::vector<std::string> DataStore::MapKeys(std::string_view ns, std::string_view name) const
	{
		std::vector<std::string> out;
		if (auto c = Find(ns, name, ContainerKind::Map)) {
			std::shared_lock lock(c->mutex);
			out.reserve(c->map.size());
			for (const auto& [k, v] : c->map) {
				out.push_back(k);
			}
		}
		return out;
	}

	// ------------------------------------------------------------------- Set

	bool DataStore::SetAdd(std::string_view ns, std::string_view name, Value v)
	{
		if (auto c = Acquire(ns, name, ContainerKind::Set)) {
			std::unique_lock lock(c->mutex);
			if (c->set.size() >= kMaxElementsPerContainer) {
				return false;
			}
			return c->set.insert(std::move(v)).second;
		}
		return false;
	}

	bool DataStore::SetHas(std::string_view ns, std::string_view name, const Value& v) const
	{
		if (auto c = Find(ns, name, ContainerKind::Set)) {
			std::shared_lock lock(c->mutex);
			return c->set.contains(v);
		}
		return false;
	}

	bool DataStore::SetRemove(std::string_view ns, std::string_view name, const Value& v)
	{
		if (auto c = Find(ns, name, ContainerKind::Set)) {
			std::unique_lock lock(c->mutex);
			return c->set.erase(v) != 0;
		}
		return false;
	}

	// ------------------------------------------------------------------ List

	void DataStore::ListAdd(std::string_view ns, std::string_view name, Value v)
	{
		if (auto c = Acquire(ns, name, ContainerKind::List)) {
			std::unique_lock lock(c->mutex);
			if (c->list.size() < kMaxElementsPerContainer) {
				c->list.push_back(std::move(v));
			}
		}
	}

	Value DataStore::ListGet(std::string_view ns, std::string_view name, std::int32_t index) const
	{
		if (auto c = Find(ns, name, ContainerKind::List)) {
			std::shared_lock lock(c->mutex);
			if (index >= 0 && static_cast<std::size_t>(index) < c->list.size()) {
				return c->list[static_cast<std::size_t>(index)];
			}
		}
		return {};
	}

	bool DataStore::ListSet(std::string_view ns, std::string_view name, std::int32_t index, Value v)
	{
		if (auto c = Find(ns, name, ContainerKind::List)) {
			std::unique_lock lock(c->mutex);
			if (index >= 0 && static_cast<std::size_t>(index) < c->list.size()) {
				c->list[static_cast<std::size_t>(index)] = std::move(v);
				return true;
			}
		}
		return false;
	}

	bool DataStore::ListInsert(std::string_view ns, std::string_view name, std::int32_t index, Value v)
	{
		if (auto c = Acquire(ns, name, ContainerKind::List)) {
			std::unique_lock lock(c->mutex);
			if (index >= 0 && static_cast<std::size_t>(index) <= c->list.size() && c->list.size() < kMaxElementsPerContainer) {
				c->list.insert(c->list.begin() + index, std::move(v));
				return true;
			}
		}
		return false;
	}

	bool DataStore::ListRemoveAt(std::string_view ns, std::string_view name, std::int32_t index)
	{
		if (auto c = Find(ns, name, ContainerKind::List)) {
			std::unique_lock lock(c->mutex);
			if (index >= 0 && static_cast<std::size_t>(index) < c->list.size()) {
				c->list.erase(c->list.begin() + index);
				return true;
			}
		}
		return false;
	}

	std::int32_t DataStore::ListFind(std::string_view ns, std::string_view name, const Value& v) const
	{
		if (auto c = Find(ns, name, ContainerKind::List)) {
			std::shared_lock lock(c->mutex);
			const auto it = std::find(c->list.begin(), c->list.end(), v);
			if (it != c->list.end()) {
				return static_cast<std::int32_t>(it - c->list.begin());
			}
		}
		return -1;
	}

	// ----------------------------------------------------------------- Queue

	void DataStore::QueuePush(std::string_view ns, std::string_view name, Value v)
	{
		if (auto c = Acquire(ns, name, ContainerKind::Queue)) {
			std::unique_lock lock(c->mutex);
			if (c->queue.size() < kMaxElementsPerContainer) {
				c->queue.push_back(std::move(v));
			}
		}
	}

	std::optional<Value> DataStore::QueuePop(std::string_view ns, std::string_view name)
	{
		if (auto c = Find(ns, name, ContainerKind::Queue)) {
			std::unique_lock lock(c->mutex);
			if (!c->queue.empty()) {
				Value v = std::move(c->queue.front());
				c->queue.pop_front();
				return v;
			}
		}
		return std::nullopt;
	}

	std::optional<Value> DataStore::QueuePeek(std::string_view ns, std::string_view name) const
	{
		if (auto c = Find(ns, name, ContainerKind::Queue)) {
			std::shared_lock lock(c->mutex);
			if (!c->queue.empty()) {
				return c->queue.front();
			}
		}
		return std::nullopt;
	}

	// --------------------------------------------------------------- generic

	std::int32_t DataStore::Count(std::string_view ns, std::string_view name) const
	{
		if (auto c = FindAny(ns, name)) {
			std::shared_lock lock(c->mutex);
			return static_cast<std::int32_t>(c->Size());
		}
		return -1;
	}

	std::optional<ContainerKind> DataStore::KindOf(std::string_view ns, std::string_view name) const
	{
		if (auto c = FindAny(ns, name)) {
			return c->kind;
		}
		return std::nullopt;
	}

	std::vector<Value> DataStore::Values(std::string_view ns, std::string_view name) const
	{
		std::vector<Value> out;
		auto c = FindAny(ns, name);
		if (!c) {
			return out;
		}
		std::shared_lock lock(c->mutex);
		out.reserve(c->Size());
		switch (c->kind) {
		case ContainerKind::Map:
			for (const auto& [k, v] : c->map) {
				out.push_back(v);
			}
			break;
		case ContainerKind::Set:
			out.assign(c->set.begin(), c->set.end());
			break;
		case ContainerKind::List:
			out = c->list;
			break;
		case ContainerKind::Queue:
			out.assign(c->queue.begin(), c->queue.end());
			break;
		}
		return out;
	}

	bool DataStore::Clear(std::string_view ns, std::string_view name)
	{
		auto c = FindAny(ns, name);
		if (!c) {
			return false;
		}
		std::unique_lock lock(c->mutex);
		c->map.clear();
		c->set.clear();
		c->list.clear();
		c->queue.clear();
		return true;
	}

	bool DataStore::Delete(std::string_view ns, std::string_view name)
	{
		std::unique_lock lock(_mutex);
		return _containers.erase(Key(ns, name)) != 0;
	}

	std::size_t DataStore::DeleteNamespace(std::string_view ns)
	{
		const auto prefix = Key(ns, {});
		std::unique_lock lock(_mutex);
		return std::erase_if(_containers, [&](const auto& kv) {
			return kv.first.size() >= prefix.size() && IEquals(std::string_view(kv.first).substr(0, prefix.size()), prefix);
		});
	}

	void DataStore::SetTransient(std::string_view ns, std::string_view name, bool transient)
	{
		if (auto c = FindAny(ns, name)) {
			c->transient = transient;
		}
	}

	std::vector<std::string> DataStore::ContainerNames(std::string_view ns) const
	{
		const auto prefix = Key(ns, {});
		std::vector<std::string> out;
		std::shared_lock lock(_mutex);
		for (const auto& [k, c] : _containers) {
			if (k.size() > prefix.size() && IEquals(std::string_view(k).substr(0, prefix.size()), prefix)) {
				out.push_back(k.substr(prefix.size()));
			}
		}
		return out;
	}

	std::size_t DataStore::ContainerCount() const
	{
		std::shared_lock lock(_mutex);
		return _containers.size();
	}

	void DataStore::Reset()
	{
		std::unique_lock lock(_mutex);
		_containers.clear();
	}

	// ----------------------------------------------------------- persistence

	void DataStore::Serialize(BinaryWriter& w) const
	{
		std::vector<std::pair<std::string, ContainerPtr>> items;
		{
			std::shared_lock lock(_mutex);
			for (const auto& [k, c] : _containers) {
				if (!c->transient) {
					items.emplace_back(k, c);
				}
			}
		}
		w.U32(kDataSerialVersion);
		w.U32(static_cast<std::uint32_t>(items.size()));
		for (const auto& [k, c] : items) {
			std::shared_lock lock(c->mutex);
			w.Str(k);
			w.U8(static_cast<std::uint8_t>(c->kind));
			w.U32(static_cast<std::uint32_t>(c->Size()));
			switch (c->kind) {
			case ContainerKind::Map:
				for (const auto& [key, v] : c->map) {
					w.Str(key);
					w.Val(v);
				}
				break;
			case ContainerKind::Set:
				for (const auto& v : c->set) {
					w.Val(v);
				}
				break;
			case ContainerKind::List:
				for (const auto& v : c->list) {
					w.Val(v);
				}
				break;
			case ContainerKind::Queue:
				for (const auto& v : c->queue) {
					w.Val(v);
				}
				break;
			}
		}
	}

	bool DataStore::Deserialize(BinaryReader& r)
	{
		std::uint32_t version, count;
		if (!r.U32(version) || version != kDataSerialVersion || !r.U32(count)) {
			log::error("DataStore: unsupported data record");
			return false;
		}
		std::map<std::string, ContainerPtr, ILess> loaded;
		std::size_t lostForms = 0;
		for (std::uint32_t i = 0; i < count; ++i) {
			std::string key;
			std::uint8_t kind;
			std::uint32_t n;
			if (!r.Str(key) || !r.U8(kind) || kind > 3 || !r.U32(n)) {
				log::error("DataStore: corrupt container header");
				return false;
			}
			auto c = std::make_shared<Container>();
			c->kind = static_cast<ContainerKind>(kind);
			for (std::uint32_t j = 0; j < n; ++j) {
				std::string mk;
				Value v;
				bool lost = false;
				if ((c->kind == ContainerKind::Map && !r.Str(mk)) || !r.Val(v, &lost)) {
					log::error("DataStore: truncated container '{}'", key);
					return false;
				}
				if (lost) {
					// The form's plugin was removed; drop the element rather than keep a dangling id.
					++lostForms;
					continue;
				}
				switch (c->kind) {
				case ContainerKind::Map:
					c->map.insert_or_assign(std::move(mk), std::move(v));
					break;
				case ContainerKind::Set:
					c->set.insert(std::move(v));
					break;
				case ContainerKind::List:
					c->list.push_back(std::move(v));
					break;
				case ContainerKind::Queue:
					c->queue.push_back(std::move(v));
					break;
				}
			}
			loaded.emplace(std::move(key), std::move(c));
		}
		{
			std::unique_lock lock(_mutex);
			_containers = std::move(loaded);
		}
		log::info("DataStore: loaded {} containers ({} elements referenced removed forms and were dropped)", count, lostForms);
		return true;
	}
}
