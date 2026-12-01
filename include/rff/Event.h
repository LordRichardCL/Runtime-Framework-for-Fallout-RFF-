#pragma once
// Event vocabulary for the Global Event Bus.
//
// Engine -> Hook -> Event (this struct) -> EventQueue -> Dispatcher -> Papyrus
//
// An Event is a small POD so hooks can publish without allocating. Anything
// larger than the inline payload goes into the AuxStore and the event carries a
// 32-bit handle that Papyrus can query (RFF:Runtime.GetAuxFloat etc).

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

#include "rff/Types.h"

namespace rff
{
	enum class EventType : std::uint16_t
	{
		// Combat
		Hit,
		Death,
		EnterCombat,
		LeaveCombat,
		// Inventory
		ItemAdded,
		ItemRemoved,
		Equip,
		Unequip,
		// Actors
		ActorCreated,
		ActorLoaded,
		ActorUnloaded,
		ActorValueChange,
		// World
		CellEnter,
		CellLeave,
		LocationChange,
		WeatherChange,
		// Quests / globals
		QuestStageSet,
		GlobalChanged,
		// Free-form events posted by mods through the API (RFF:Runtime.PostEvent / C API).
		Custom,
		// Added in 0.6 (appended after Custom so existing C API values stay stable).
		Activate,
		MagicEffectApply,
		FurnitureEnter,
		FurnitureExit,
		SneakStart,
		FormDeleted,

		kCount
	};

	inline constexpr std::size_t kEventTypeCount = static_cast<std::size_t>(EventType::kCount);

	enum class EventCategory : std::uint8_t
	{
		Combat,
		Inventory,
		Actor,
		World,
		Quest,
		Custom
	};

	struct EventTypeInfo
	{
		EventType type;
		std::string_view name;       // canonical name delivered to Papyrus
		std::string_view altName;    // accepted alias at registration ("OnHit", "CombatHit", ...)
		EventCategory category;
		bool coalescable;            // bursts with identical keys may be merged
	};

	[[nodiscard]] const EventTypeInfo& GetEventTypeInfo(EventType type) noexcept;
	[[nodiscard]] std::string_view EventTypeName(EventType type) noexcept;
	// Accepts canonical names, "On"-prefixed names, documented aliases; case-insensitive.
	[[nodiscard]] std::optional<EventType> ParseEventType(std::string_view name) noexcept;

	struct Event
	{
		EventType type{ EventType::Custom };
		std::uint16_t flags{ 0 };
		std::uint32_t aux{ 0 };       // AuxStore handle, 0 = none
		std::uint64_t sequence{ 0 };  // assigned by the queue: strict global order
		TimePoint timestamp{};

		FormID source{ 0 };  // aggressor / container / actor / old cell ...
		FormID target{ 0 };  // victim / item owner / new cell ...
		FormID object{ 0 };  // weapon / item / location / quest ...

		float value{ 0.0f };      // damage, AV delta, ...
		std::int32_t count{ 0 };  // item count, quest stage, ...

		// Number of raw events merged into this one by coalescing (>= 1).
		std::uint32_t merged{ 1 };
		// Interned name for Custom events (EventBus::CustomName), 0 otherwise.
		std::uint32_t custom{ 0 };
	};

	// Event-specific field conventions are documented in docs/EVENTS.md.

	// Coalescing key: two events with equal keys may be merged into one delivery
	// when they are both pending. Only meaningful for coalescable types.
	struct CoalesceKey
	{
		EventType type;
		FormID source, target, object;
		friend bool operator==(const CoalesceKey&, const CoalesceKey&) = default;
	};

	struct CoalesceKeyHash
	{
		std::size_t operator()(const CoalesceKey& k) const noexcept
		{
			std::uint64_t h = static_cast<std::uint64_t>(k.type) * 0x9E3779B97F4A7C15ull;
			h ^= (static_cast<std::uint64_t>(k.source) << 32 | k.target) + 0x7F4A7C15ull + (h << 6) + (h >> 2);
			h ^= k.object + 0x9E3779B9ull + (h << 6) + (h >> 2);
			return static_cast<std::size_t>(h);
		}
	};

	[[nodiscard]] inline CoalesceKey MakeCoalesceKey(const Event& e) noexcept
	{
		return { e.type, e.source, e.target, e.object };
	}

	// Merge `incoming` into `pending` (same key). Sums value/count, keeps newest aux/timestamp.
	void MergeInto(Event& pending, const Event& incoming) noexcept;
}
