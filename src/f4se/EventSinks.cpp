// Engine event sinks: translate engine events into rff::Event and publish.
//
// Sinks run on whichever thread the engine fires the event on (mostly the
// main thread). They only copy a few IDs into a POD and push it into the
// lock-protected queue, so they cost well under a microsecond each and never
// call into Papyrus. Field conventions are documented in docs/EVENTS.md.
//
// Target library: alandtse/CommonLibF4 (one DLL for 1.10.163 "OG" and 1.10.984+
// "NG"). Every event source used here has a relocation for both runtimes.
// Combat state and quest stages have no usable engine event in that library;
// Pollers.cpp derives EnterCombat/LeaveCombat and QuestStageSet instead.

#include "EventSinks.h"

#include "Platform.h"

namespace rff::f4se
{
	namespace
	{
		using Control = RE::BSEventNotifyControl;

		void Publish(EventType type, FormID source, FormID target, FormID object = 0, float value = 0.0f, std::int32_t count = 0,
			std::uint32_t aux = 0)
		{
			if (!HasRuntime()) {
				return;
			}
			Event e;
			e.type = type;
			e.source = source;
			e.target = target;
			e.object = object;
			e.value = value;
			e.count = count;
			e.aux = aux;
			GetRuntime().Events().Publish(e);
		}

		// An exception must never unwind into the engine's event dispatch.
		void SinkFailed(const char* sink, const char* what)
		{
			static std::atomic<int> reported{ 0 };
			if (reported.fetch_add(1) < 20) {
				log::error("EventSinks: {} threw: {} (event skipped)", sink, what);
			}
		}

		template <class T>
		FormID Id(const RE::NiPointer<T>& p)
		{
			return p ? p->GetFormID() : 0;
		}

		bool IsActorRef(const RE::TESForm* f) { return f && f->Is(RE::ENUM_FORM_ID::kACHR); }

		// ------------------------------------------------------------ combat

		struct HitSink final : RE::BSTEventSink<RE::TESHitEvent>
		{
			Control ProcessEvent(const RE::TESHitEvent& e, RE::BSTEventSource<RE::TESHitEvent>*) override
			{
				try {
					const FormID aggressor = Id(e.cause);
					const FormID victim = Id(e.target);
					const float damage = e.usesHitData ? e.hitData.totalDamage : 0.0f;
					std::uint32_t aux = 0;
					if (HasRuntime() && GetRuntime().Events().HasSubscribers(EventType::Hit)) {
						aux = GetRuntime().Aux().Put({
							{ "projectile", Value(FormRef{ e.projectileFormID }) },
							{ "damage", Value(damage) },
							{ "usesHitData", Value(e.usesHitData) },
						});
					}
					Publish(EventType::Hit, aggressor, victim, e.sourceFormID, damage, 1, aux);
					return Control::kContinue;
				} catch (const std::exception& ex) {
					SinkFailed("HitSink", ex.what());
				} catch (...) {
					SinkFailed("HitSink", "unknown exception");
				}
				return Control::kContinue;
			}
		};

		struct DeathSink final : RE::BSTEventSink<RE::TESDeathEvent>
		{
			Control ProcessEvent(const RE::TESDeathEvent& e, RE::BSTEventSource<RE::TESDeathEvent>*) override
			{
				try {
					// Fires twice (dying, then dead); publish once, when fully dead.
					if (e.dead) {
						Publish(EventType::Death, Id(e.actorKiller), Id(e.actorDying));
					}
					return Control::kContinue;
				} catch (const std::exception& ex) {
					SinkFailed("DeathSink", ex.what());
				} catch (...) {
					SinkFailed("DeathSink", "unknown exception");
				}
				return Control::kContinue;
			}
		};

		// --------------------------------------------------------- inventory

		struct ContainerSink final : RE::BSTEventSink<RE::TESContainerChangedEvent>
		{
			Control ProcessEvent(const RE::TESContainerChangedEvent& e, RE::BSTEventSource<RE::TESContainerChangedEvent>*) override
			{
				try {
					const auto count = static_cast<std::int32_t>(e.itemCount);
					if (e.newContainerFormID) {
						Publish(EventType::ItemAdded, e.oldContainerFormID, e.newContainerFormID, e.baseObjectFormID, 0.0f, count);
					}
					if (e.oldContainerFormID) {
						Publish(EventType::ItemRemoved, e.oldContainerFormID, e.newContainerFormID, e.baseObjectFormID, 0.0f, count);
					}
					return Control::kContinue;
				} catch (const std::exception& ex) {
					SinkFailed("ContainerSink", ex.what());
				} catch (...) {
					SinkFailed("ContainerSink", "unknown exception");
				}
				return Control::kContinue;
			}
		};

		// The library's own accessor only carries the OG address for this event;
		// pair it with the NG address (same Address Library lineage as the others).
		RE::BSTEventSource<RE::TESContainerChangedEvent>* ContainerEventSource()
		{
			using func_t = RE::BSTEventSource<RE::TESContainerChangedEvent>* (*)();
			static REL::Relocation<func_t> func{ REL::RelocationID(242538, 2201832) };
			return func();
		}

		struct EquipSink final : RE::BSTEventSink<RE::TESEquipEvent>
		{
			Control ProcessEvent(const RE::TESEquipEvent& e, RE::BSTEventSource<RE::TESEquipEvent>*) override
			{
				try {
					Publish(e.equipped ? EventType::Equip : EventType::Unequip, Id(e.actor), 0, e.baseObject, 0.0f, 1);
					return Control::kContinue;
				} catch (const std::exception& ex) {
					SinkFailed("EquipSink", ex.what());
				} catch (...) {
					SinkFailed("EquipSink", "unknown exception");
				}
				return Control::kContinue;
			}
		};

		// ------------------------------------------------------------- actors

		struct ObjectLoadedSink final : RE::BSTEventSink<RE::TESObjectLoadedEvent>
		{
			Control ProcessEvent(const RE::TESObjectLoadedEvent& e, RE::BSTEventSource<RE::TESObjectLoadedEvent>*) override
			{
				try {
					auto* ref = LookupForm<RE::TESObjectREFR>(e.formID);
					if (!IsActorRef(ref)) {
						return Control::kContinue;
					}
					Publish(e.loaded ? EventType::ActorLoaded : EventType::ActorUnloaded, e.formID, 0, IdOf(ref->parentCell));
					return Control::kContinue;
				} catch (const std::exception& ex) {
					SinkFailed("ObjectLoadedSink", ex.what());
				} catch (...) {
					SinkFailed("ObjectLoadedSink", "unknown exception");
				}
				return Control::kContinue;
			}
		};

		struct InitScriptSink final : RE::BSTEventSink<RE::TESInitScriptEvent>
		{
			Control ProcessEvent(const RE::TESInitScriptEvent& e, RE::BSTEventSource<RE::TESInitScriptEvent>*) override
			{
				try {
					// A reference's scripts initialize once, when it is created: our "ActorCreated".
					auto* ref = e.hObjectInitialized;
					if (IsActorRef(ref)) {
						Publish(EventType::ActorCreated, ref->GetFormID(), 0, IdOf(ref->GetObjectReference()));
					}
					return Control::kContinue;
				} catch (const std::exception& ex) {
					SinkFailed("InitScriptSink", ex.what());
				} catch (...) {
					SinkFailed("InitScriptSink", "unknown exception");
				}
				return Control::kContinue;
			}
		};

		// -------------------------------------------------------------- world

		struct PlayerCellSink final : RE::BSTEventSink<RE::BGSActorCellEvent>
		{
			Control ProcessEvent(const RE::BGSActorCellEvent& e, RE::BSTEventSource<RE::BGSActorCellEvent>*) override
			{
				try {
					// kEnter = 0 and kLeave = 1 are values, not bit masks: test for kLeave.
					auto* player = RE::PlayerCharacter::GetSingleton();
					const FormID playerID = player ? player->GetFormID() : 0x14;
					const bool leaving = e.flags.all(RE::BGSActorCellEvent::CellFlag::kLeave);
					Publish(leaving ? EventType::CellLeave : EventType::CellEnter, playerID, e.cellID);
					return Control::kContinue;
				} catch (const std::exception& ex) {
					SinkFailed("PlayerCellSink", ex.what());
				} catch (...) {
					SinkFailed("PlayerCellSink", "unknown exception");
				}
				return Control::kContinue;
			}
		};


		// ----------------------------------------------------- added in 0.6

#define RFF_GUARDED_SINK(Name, EventT, BODY)                                                       \
	struct Name final : RE::BSTEventSink<EventT>                                                   \
	{                                                                                              \
		Control ProcessEvent(const EventT& e, RE::BSTEventSource<EventT>*) override                \
		{                                                                                          \
			try {                                                                                  \
				BODY                                                                               \
			} catch (const std::exception& ex) {                                                   \
				SinkFailed(#Name, ex.what());                                                      \
			} catch (...) {                                                                        \
				SinkFailed(#Name, "unknown exception");                                           \
			}                                                                                      \
			return Control::kContinue;                                                             \
		}                                                                                          \
	};

		FormID BaseOf(const RE::NiPointer<RE::TESObjectREFR>& ref)
		{
			return ref ? IdOf(ref->GetObjectReference()) : 0;
		}

		// Activate: source = activator, target = activated ref, object = its base form.
		RFF_GUARDED_SINK(ActivateSink, RE::TESActivateEvent,
			Publish(EventType::Activate, Id(e.actionRef), Id(e.objectActivated), BaseOf(e.objectActivated));)

		// MagicEffectApply: source = caster, target = target, object = magic effect.
		RFF_GUARDED_SINK(MagicEffectSink, RE::TESMagicEffectApplyEvent,
			Publish(EventType::MagicEffectApply, Id(e.caster), Id(e.target), e.magicEffectFormID, 0.0f, 1);)

		// FurnitureEnter/Exit: source = actor, target = furniture ref, object = furniture base.
		// kEnter is 0 (not a bit), so only IsExit() is meaningful.
		RFF_GUARDED_SINK(FurnitureSink, RE::TESFurnitureEvent,
			Publish(e.IsExit() ? EventType::FurnitureExit : EventType::FurnitureEnter, Id(e.actor), Id(e.targetFurniture),
				BaseOf(e.targetFurniture));)

		// SneakStart: source = actor.
		RFF_GUARDED_SINK(SneakSink, RE::TESEnterSneakingEvent, Publish(EventType::SneakStart, Id(e.actor), 0);)

		// FormDeleted: object = the deleted form (also purges RFF's caches).
		RFF_GUARDED_SINK(FormDeleteSink, RE::TESFormDeleteEvent, Publish(EventType::FormDeleted, 0, 0, e.formID);)

#undef RFF_GUARDED_SINK

		// Upstream only carries the OG address for this source; pair it with NG.
		RE::BSTEventSource<RE::TESActivateEvent>* ActivateEventSource()
		{
			using func_t = RE::BSTEventSource<RE::TESActivateEvent>* (*)();
			static REL::Relocation<func_t> func{ REL::RelocationID(166230, 2201819) };
			return func();
		}

		int g_registered = 0;
		int g_attempted = 0;

		template <class Event, class Sink>
		void Register(RE::BSTEventSource<Event>* source, Sink& sink, const char* name)
		{
			++g_attempted;
			if (source) {
				source->RegisterSink(&sink);
				++g_registered;
				log::info("EventSinks: registered {}", name);
			} else {
				log::warn("EventSinks: no event source for {}; that event type will not fire", name);
			}
		}
	}

	std::pair<int, int> RegisteredSinkCount() { return { g_registered, g_attempted }; }

	void RegisterEventSinks()
	{
		static HitSink hit;
		static DeathSink death;
		static ContainerSink container;
		static EquipSink equip;
		static ObjectLoadedSink loaded;
		static InitScriptSink initScript;
		static PlayerCellSink cell;
		static ActivateSink activate;
		static MagicEffectSink magicEffect;
		static FurnitureSink furniture;
		static SneakSink sneak;
		static FormDeleteSink formDelete;
		static bool done = false;
		if (done) {
			return;
		}
		done = true;
		Register(RE::TESHitEvent::GetEventSource(), hit, "TESHitEvent");
		Register(RE::TESDeathEvent::GetEventSource(), death, "TESDeathEvent");
		Register(ContainerEventSource(), container, "TESContainerChangedEvent");
		Register(RE::TESEquipEvent::GetEventSource(), equip, "TESEquipEvent");
		Register(RE::TESObjectLoadedEvent::GetEventSource(), loaded, "TESObjectLoadedEvent");
		Register<RE::TESInitScriptEvent>(RE::TESInitScriptEventSource::GetSingleton(), initScript, "TESInitScriptEvent");
		Register(ActivateEventSource(), activate, "TESActivateEvent");
		Register(RE::TESMagicEffectApplyEvent::GetEventSource(), magicEffect, "TESMagicEffectApplyEvent");
		Register(RE::TESFurnitureEvent::GetEventSource(), furniture, "TESFurnitureEvent");
		Register(RE::TESEnterSneakingEvent::GetEventSource(), sneak, "TESEnterSneakingEvent");
		Register(RE::TESFormDeleteEvent::GetEventSource(), formDelete, "TESFormDeleteEvent");
		// Player cell changes come from the player's own event source.
		if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			Register<RE::BGSActorCellEvent>(player, cell, "BGSActorCellEvent");
		}
	}
}
