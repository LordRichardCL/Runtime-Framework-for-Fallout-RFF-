#include "rff/Event.h"

namespace rff
{
	namespace
	{
		using C = EventCategory;
		constexpr std::array<EventTypeInfo, kEventTypeCount> kInfos{ {
			{ EventType::Hit, "Hit", "CombatHit", C::Combat, false },
			{ EventType::Death, "Death", "CombatDeath", C::Combat, false },
			{ EventType::EnterCombat, "EnterCombat", "CombatStart", C::Combat, false },
			{ EventType::LeaveCombat, "LeaveCombat", "CombatEnd", C::Combat, false },
			{ EventType::ItemAdded, "ItemAdded", "InventoryAdd", C::Inventory, true },
			{ EventType::ItemRemoved, "ItemRemoved", "InventoryRemove", C::Inventory, true },
			{ EventType::Equip, "Equip", "Equipped", C::Inventory, false },
			{ EventType::Unequip, "Unequip", "Unequipped", C::Inventory, false },
			{ EventType::ActorCreated, "ActorCreated", "ActorSpawned", C::Actor, false },
			{ EventType::ActorLoaded, "ActorLoaded", "ActorAttached", C::Actor, false },
			{ EventType::ActorUnloaded, "ActorUnloaded", "ActorDetached", C::Actor, false },
			{ EventType::ActorValueChange, "ActorValueChange", "AVChange", C::Actor, true },
			{ EventType::CellEnter, "CellEnter", "CellAttach", C::World, false },
			{ EventType::CellLeave, "CellLeave", "CellDetach", C::World, false },
			{ EventType::LocationChange, "LocationChange", "LocationChanged", C::World, false },
			{ EventType::WeatherChange, "WeatherChange", "WeatherChanged", C::World, false },
			{ EventType::QuestStageSet, "QuestStageSet", "QuestStage", C::Quest, false },
			{ EventType::GlobalChanged, "GlobalChanged", "GlobalChange", C::Quest, true },
			{ EventType::Custom, "Custom", "ModEvent", C::Custom, false },
			{ EventType::Activate, "Activate", "Activated", C::World, false },
			{ EventType::MagicEffectApply, "MagicEffectApply", "EffectApplied", C::Combat, true },
			{ EventType::FurnitureEnter, "FurnitureEnter", "SitDown", C::Actor, false },
			{ EventType::FurnitureExit, "FurnitureExit", "GetUp", C::Actor, false },
			{ EventType::SneakStart, "SneakStart", "EnterSneaking", C::Actor, false },
			{ EventType::FormDeleted, "FormDeleted", "FormDelete", C::World, false },
		} };

		static_assert([] {
			for (std::size_t i = 0; i < kInfos.size(); ++i) {
				if (static_cast<std::size_t>(kInfos[i].type) != i) {
					return false;
				}
			}
			return true;
		}(), "event info table out of order");
	}

	const EventTypeInfo& GetEventTypeInfo(EventType type) noexcept
	{
		const auto i = static_cast<std::size_t>(type);
		return kInfos[i < kInfos.size() ? i : static_cast<std::size_t>(EventType::Custom)];
	}

	std::string_view EventTypeName(EventType type) noexcept { return GetEventTypeInfo(type).name; }

	std::optional<EventType> ParseEventType(std::string_view name) noexcept
	{
		name = Trim(name);
		auto stripped = name;
		if (stripped.size() > 2 && (stripped[0] == 'O' || stripped[0] == 'o') && (stripped[1] == 'N' || stripped[1] == 'n')) {
			stripped.remove_prefix(2);
		}
		for (const auto& info : kInfos) {
			if (IEquals(name, info.name) || IEquals(name, info.altName) || IEquals(stripped, info.name) || IEquals(stripped, info.altName)) {
				return info.type;
			}
		}
		return std::nullopt;
	}

	void MergeInto(Event& pending, const Event& incoming) noexcept
	{
		pending.value += incoming.value;
		pending.count += incoming.count;
		pending.merged += incoming.merged;
		if (incoming.aux != 0) {
			pending.aux = incoming.aux;
		}
		pending.timestamp = incoming.timestamp;
		pending.flags |= incoming.flags;
		// Keep the original sequence number: the merged event is delivered at the
		// position of the first occurrence, preserving order relative to others.
	}
}
