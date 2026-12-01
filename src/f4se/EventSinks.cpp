// Engine event sinks: translate engine events into rff::Event and publish.
//
// Sinks run on whichever thread the engine fires the event on (mostly the
// main thread). They only copy a few IDs into a POD and push it into the
// lock-protected queue, so they cost well under a microsecond each and never
// call into Papyrus. Field conventions are documented in docs/EVENTS.md.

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

		template <class T>
		FormID Id(const RE::NiPointer<T>& p)
		{
			return p ? p->GetFormID() : 0;
		}

		bool IsActor(FormID id)
		{
			auto* f = LookupForm(id);
			return f && f->Is(RE::ENUM_FORM_ID::kACHR);  // RE-CHECK: form type enum name
		}

		// ------------------------------------------------------------ combat

		struct HitSink final : RE::BSTEventSink<RE::TESHitEvent>
		{
			Control ProcessEvent(const RE::TESHitEvent& e, RE::BSTEventSource<RE::TESHitEvent>*) override
			{
				// RE-CHECK: TESHitEvent / HitData field names
				const FormID aggressor = Id(e.cause);
				const FormID victim = Id(e.target);
				const FormID weapon = e.sourceFormID;
				const float damage = e.usesHitData ? e.hitData.totalDamage : 0.0f;
				std::uint32_t aux = 0;
				if (HasRuntime() && GetRuntime().Events().HasSubscribers(EventType::Hit)) {
					aux = GetRuntime().Aux().Put({
						{ "projectile", Value(FormRef{ e.projectileFormID }) },
						{ "damage", Value(damage) },
						{ "usesHitData", Value(e.usesHitData) },
					});
				}
				Publish(EventType::Hit, aggressor, victim, weapon, damage, 1, aux);
				return Control::kContinue;
			}
		};

		struct DeathSink final : RE::BSTEventSink<RE::TESDeathEvent>
		{
			Control ProcessEvent(const RE::TESDeathEvent& e, RE::BSTEventSource<RE::TESDeathEvent>*) override
			{
				// Fires twice (dying, then dead); publish once, when fully dead.
				if (e.dead) {  // RE-CHECK
					Publish(EventType::Death, Id(e.actorKiller), Id(e.actorDying));
				}
				return Control::kContinue;
			}
		};

		struct CombatSink final : RE::BSTEventSink<RE::TESCombatEvent>
		{
			Control ProcessEvent(const RE::TESCombatEvent& e, RE::BSTEventSource<RE::TESCombatEvent>*) override
			{
				// RE-CHECK: TESCombatEvent field names; state 0 = not in combat
				const auto state = static_cast<std::int32_t>(e.newState.get());
				Publish(state == 0 ? EventType::LeaveCombat : EventType::EnterCombat, Id(e.sourceActor), Id(e.targetActor), 0, 0.0f, state);
				return Control::kContinue;
			}
		};

		// --------------------------------------------------------- inventory

		struct ContainerSink final : RE::BSTEventSink<RE::TESContainerChangedEvent>
		{
			Control ProcessEvent(const RE::TESContainerChangedEvent& e, RE::BSTEventSource<RE::TESContainerChangedEvent>*) override
			{
				// RE-CHECK: field names
				const auto count = static_cast<std::int32_t>(e.itemCount);
				if (e.targetContainerFormID) {
					Publish(EventType::ItemAdded, e.sourceContainerFormID, e.targetContainerFormID, e.baseObjectFormID, 0.0f, count);
				}
				if (e.sourceContainerFormID) {
					Publish(EventType::ItemRemoved, e.sourceContainerFormID, e.targetContainerFormID, e.baseObjectFormID, 0.0f, count);
				}
				return Control::kContinue;
			}
		};

		struct EquipSink final : RE::BSTEventSink<RE::TESEquipEvent>
		{
			Control ProcessEvent(const RE::TESEquipEvent& e, RE::BSTEventSource<RE::TESEquipEvent>*) override
			{
				// RE-CHECK: field names
				Publish(e.equipped ? EventType::Equip : EventType::Unequip, Id(e.actor), 0, e.baseObject, 0.0f, 1);
				return Control::kContinue;
			}
		};

		// ------------------------------------------------------------- actors

		struct ObjectLoadedSink final : RE::BSTEventSink<RE::TESObjectLoadedEvent>
		{
			Control ProcessEvent(const RE::TESObjectLoadedEvent& e, RE::BSTEventSource<RE::TESObjectLoadedEvent>*) override
			{
				// RE-CHECK: field names
				if (!IsActor(e.formID)) {
					return Control::kContinue;
				}
				FormID cell = 0;
				if (auto* ref = LookupForm<RE::TESObjectREFR>(e.formID)) {
					cell = IdOf(ref->parentCell);
				}
				Publish(e.loaded ? EventType::ActorLoaded : EventType::ActorUnloaded, e.formID, 0, cell);
				return Control::kContinue;
			}
		};

		struct InitScriptSink final : RE::BSTEventSink<RE::TESInitScriptEvent>
		{
			Control ProcessEvent(const RE::TESInitScriptEvent& e, RE::BSTEventSource<RE::TESInitScriptEvent>*) override
			{
				// A reference's scripts initialize once, when it is created: our "ActorCreated".
				const FormID id = Id(e.objectInitialized);  // RE-CHECK
				if (IsActor(id)) {
					FormID base = 0;
					if (auto* ref = LookupForm<RE::TESObjectREFR>(id)) {
						base = IdOf(ref->GetObjectReference());
					}
					Publish(EventType::ActorCreated, id, 0, base);
				}
				return Control::kContinue;
			}
		};

		// -------------------------------------------------------------- world

		struct PlayerCellSink final : RE::BSTEventSink<RE::BGSActorCellEvent>
		{
			Control ProcessEvent(const RE::BGSActorCellEvent& e, RE::BSTEventSource<RE::BGSActorCellEvent>*) override
			{
				// RE-CHECK: BGSActorCellEvent layout (cellID + enter/leave flag)
				auto* player = RE::PlayerCharacter::GetSingleton();
				const FormID playerID = player ? player->GetFormID() : 0x14;
				const bool entered = e.flags.all(RE::BGSActorCellEvent::CellFlag::kEnter);
				Publish(entered ? EventType::CellEnter : EventType::CellLeave, playerID, e.cellID);
				return Control::kContinue;
			}
		};

		struct QuestStageSink final : RE::BSTEventSink<RE::TESQuestStageEvent>
		{
			Control ProcessEvent(const RE::TESQuestStageEvent& e, RE::BSTEventSource<RE::TESQuestStageEvent>*) override
			{
				// RE-CHECK: field names
				Publish(EventType::QuestStageSet, 0, 0, e.formID, 0.0f, static_cast<std::int32_t>(e.stageID));
				return Control::kContinue;
			}
		};

		template <class Event, class Sink>
		void Register(Sink& sink, const char* name)
		{
			// RE-CHECK: CommonLibF4 exposes per-event sources via Event::GetEventSource()
			if (auto* source = Event::GetEventSource()) {
				source->RegisterSink(&sink);
				log::info("EventSinks: registered {}", name);
			} else {
				log::warn("EventSinks: no event source for {}; that event type will not fire", name);
			}
		}
	}

	void RegisterEventSinks()
	{
		static HitSink hit;
		static DeathSink death;
		static CombatSink combat;
		static ContainerSink container;
		static EquipSink equip;
		static ObjectLoadedSink loaded;
		static InitScriptSink initScript;
		static PlayerCellSink cell;
		static QuestStageSink quest;
		static bool done = false;
		if (done) {
			return;
		}
		done = true;
		Register<RE::TESHitEvent>(hit, "TESHitEvent");
		Register<RE::TESDeathEvent>(death, "TESDeathEvent");
		Register<RE::TESCombatEvent>(combat, "TESCombatEvent");
		Register<RE::TESContainerChangedEvent>(container, "TESContainerChangedEvent");
		Register<RE::TESEquipEvent>(equip, "TESEquipEvent");
		Register<RE::TESObjectLoadedEvent>(loaded, "TESObjectLoadedEvent");
		Register<RE::TESInitScriptEvent>(initScript, "TESInitScriptEvent");
		Register<RE::TESQuestStageEvent>(quest, "TESQuestStageEvent");
		// Player cell changes come from the player's own event source.
		if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			// RE-CHECK: PlayerCharacter derives BSTEventSource<BGSActorCellEvent>
			static_cast<RE::BSTEventSource<RE::BGSActorCellEvent>*>(player)->RegisterSink(&cell);
			log::info("EventSinks: registered BGSActorCellEvent");
		}
	}
}
