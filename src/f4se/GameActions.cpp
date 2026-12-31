// Game-side rule actions. All run on the main thread (the rule engine only
// executes actions from main-thread jobs).
//
// Every action targets `ref` (defaults to the rule's subject) and reads its
// parameters through RuleAction::Param, so "$subject.ref", "$other.ref",
// "$event.object" etc. work everywhere.

#include "GameActions.h"

#include "Platform.h"

namespace rff::f4se
{
	namespace
	{
		RE::TESObjectREFR* TargetRef(const RuleActionContext& c, std::string_view key = "ref")
		{
			const auto id = c.action.Param(key, c.facts, Value(FormRef{ c.subject })).AsForm();
			return LookupForm<RE::TESObjectREFR>(id);
		}

		RE::TESForm* FormParam(const RuleActionContext& c, std::string_view key)
		{
			return LookupForm(c.action.Param(key, c.facts).AsForm());
		}

		constexpr std::uint32_t kConstantGlobal = 1u << 6;  // form flag

		bool Fail(const RuleActionContext& c, std::string_view why)
		{
			log::warn("Rule '{}' action '{}': {}", c.rule.id, c.action.name, why);
			return false;
		}
	}

	void RegisterGameActions(ActionRegistry& actions)
	{
		// AddItem { ref?, form, count=1, silent=true }
		actions.Register("AddItem", [](const RuleActionContext& c) {
			auto* ref = TargetRef(c);
			auto* item = FormParam(c, "form");
			const auto count = c.action.Param("count", c.facts, Value(1)).AsInt();
			if (!ref || !item || count <= 0) {
				return Fail(c, "needs a valid ref, form and positive count");
			}
			auto* bound = item->As<RE::TESBoundObject>();
			if (!bound) {
				return Fail(c, "form is not an item");
			}
			ref->AddObjectToContainer(bound, nullptr, count, nullptr, RE::ITEM_REMOVE_REASON::kNone);
			return true;
		});

		// RemoveItem { ref?, form, count=1 }
		actions.Register("RemoveItem", [](const RuleActionContext& c) {
			auto* ref = TargetRef(c);
			auto* item = FormParam(c, "form");
			const auto count = c.action.Param("count", c.facts, Value(1)).AsInt();
			auto* bound = item ? item->As<RE::TESBoundObject>() : nullptr;
			if (!ref || !bound || count <= 0) {
				return Fail(c, "needs a valid ref, item form and positive count");
			}
			RE::TESObjectREFR::RemoveItemData data{ bound, count };
			data.reason = RE::ITEM_REMOVE_REASON::kNone;
			ref->RemoveItem(data);
			return true;
		});

		// ModActorValue / SetActorValue { ref?, av (ActorValueInfo form), value }
		auto avAction = [](bool set) {
			return [set](const RuleActionContext& c) {
				auto* ref = TargetRef(c);
				auto* actor = ref ? ref->As<RE::Actor>() : nullptr;
				auto* av = FormParam(c, "av");
				auto* info = av ? av->As<RE::ActorValueInfo>() : nullptr;
				if (!actor || !info) {
					return Fail(c, "needs an actor ref and an ActorValueInfo 'av'");
				}
				const float v = c.action.Param("value", c.facts).AsFloat();
				if (set) {
					actor->SetActorValue(*info, v);
				} else {
					// What Papyrus ModValue does. The game clears a temporary modifier as soon as
					// it finds no active magic effect behind it.
					actor->ModActorValue(RE::ACTOR_VALUE_MODIFIER::kPermanent, *info, v);
				}
				return true;
			};
		};
		actions.Register("ModActorValue", avAction(false));
		actions.Register("SetActorValue", avAction(true));

		// SetGlobal { form, value }
		actions.Register("SetGlobal", [](const RuleActionContext& c) {
			auto* g = LookupForm<RE::TESGlobal>(c.action.Param("form", c.facts).AsForm());
			if (!g) {
				return Fail(c, "needs a GlobalVariable 'form'");
			}
			if (g->formFlags & kConstantGlobal) {
				return Fail(c, "this GlobalVariable is a constant; the game doesn't let scripts change it either");
			}
			g->value = c.action.Param("value", c.facts).AsFloat();
			return true;
		});

		// Notify { text } — HUD notification
		actions.Register("Notify", [](const RuleActionContext& c) {
			const auto text = c.action.Param("text", c.facts).AsString();
			if (text.empty()) {
				return Fail(c, "needs 'text'");
			}
			RE::SendHUDMessage::ShowHUDMessage(text.c_str(), nullptr, false, false);
			return true;
		});

		// Papyrus-backed actions use the Callback action (core) — scripts handle
		// anything the native set doesn't cover via OnRuntimeRule.
	}
}
