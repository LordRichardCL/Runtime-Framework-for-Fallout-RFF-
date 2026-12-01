// Passive stabilization, phase 2: OnMagicEffectApply coalescing.
//
// How Papyrus receives OnMagicEffectApply: the engine raises TESMagicEffectApplyEvent;
// one of that event source's sinks is GameScript::CombatEventHandler, which looks
// the target up in its registration map (scripts that called
// RegisterForMagicEffectApplyEvent, single-shot) and dispatches to those scripts.
//
// RFF wraps that one sink: the event source's sink list gets a proxy in its place
// that forwards to the original handler unless the CoalescingGate identifies the
// event as a repeat (same target, effect and caster within the window) that would
// reach Papyrus. No code or vtable is patched; the swap is a single pointer in the
// source's sink array, made under the source's own lock, and every failure path
// falls back to calling the original handler.
//
// Engine pieces used, all dual-runtime: TESMagicEffectApplyEvent::GetEventSource
// (RelocationID), CombatEventHandler's RTTI type descriptor (RelocationID), the
// VM handle policy (virtual), BSSpinLock::lock (RelocationID).

#include "Coalescing.h"

#include "rff/CoalescingGate.h"

#include "Platform.h"

namespace rff::f4se
{
	namespace
	{
		using MagicEvent = RE::TESMagicEffectApplyEvent;
		using MagicSink = RE::BSTEventSink<MagicEvent>;
		using Control = RE::BSEventNotifyControl;

		// BSTEventSource's members are private; mirror its documented layout.
		struct SourceView
		{
			RE::BSSpinLock lock;                       // 00
			RE::BSTArray<MagicSink*> sinks;            // 08
			RE::BSTArray<MagicSink*> pendingRegisters; // 20
			RE::BSTArray<MagicSink*> pendingUnregisters;  // 38
			std::int8_t notifying;                     // 50
		};
		static_assert(sizeof(SourceView) == sizeof(RE::BSTEventSource<MagicEvent>));
		static_assert(offsetof(SourceView, sinks) == 0x08);

		RE::GameScript::CombatEventHandler* g_handler = nullptr;
		MagicSink* g_original = nullptr;

		bool IsCombatEventHandler(MagicSink* sink)
		{
			if (!sink) {
				return false;
			}
			// MSVC RTTI: the complete object locator sits just before the vtable.
			auto** vtbl = *reinterpret_cast<void***>(sink);
			const auto* col = static_cast<const RE::RTTI::CompleteObjectLocator*>(vtbl[-1]);
			if (!col) {
				return false;
			}
			const REL::Relocation<std::uintptr_t> expected{ RE::RTTI::GameScript__CombatEventHandler };
			return reinterpret_cast<std::uintptr_t>(col->typeDescriptor.get()) == expected.address();
		}

		// Would this application be delivered to any script? (Target has registrations.)
		bool IsDeliverable(const MagicEvent& e)
		{
			auto* target = e.target.get();
			auto* game = RE::GameVM::GetSingleton();
			auto vm = game ? game->GetVM() : nullptr;
			if (!target || !vm || !g_handler) {
				return true;  // unknown: treat as deliverable (the gate's safe side)
			}
			const auto handle = vm->GetObjectHandlePolicy().GetHandleForObject(static_cast<std::uint32_t>(target->GetFormType()), target);
			g_handler->magicEffectApplyLock.lock();
			const bool found = g_handler->magicEffectApplyEvents.find(handle) != g_handler->magicEffectApplyEvents.end();
			g_handler->magicEffectApplyLock.unlock();
			return found;
		}

		struct ProxySink final : MagicSink
		{
			Control ProcessEvent(const MagicEvent& e, RE::BSTEventSource<MagicEvent>* src) override
			{
				try {
					if (HasRuntime()) {
						const bool deliverable = IsDeliverable(e);
						const FormID target = e.target ? e.target->GetFormID() : 0;
						const FormID caster = e.caster ? e.caster->GetFormID() : 0;
						if (!GetRuntime().MagicEffectGate().Admit(target, e.magicEffectFormID, caster, deliverable, Clock::now())) {
							return Control::kContinue;  // coalesced repeat: other sinks still run
						}
					}
				} catch (...) {
					// Any failure: deliver normally.
				}
				return g_original->ProcessEvent(e, src);
			}
		};
	}

	void StartMagicEffectCoalescing()
	{
		static bool started = false;
		if (started || !HasRuntime()) {
			return;
		}
		const auto mode = GetRuntime().MagicEffectGate().Mode();
		if (mode == CoalesceMode::Off) {
			return;
		}
		auto* source = MagicEvent::GetEventSource();
		if (!source) {
			log::warn("Coalescing: TESMagicEffectApplyEvent source unavailable; OnMagicEffectApply coalescing not started");
			return;
		}
		auto* view = reinterpret_cast<SourceView*>(source);
		static ProxySink proxy;
		std::size_t total = 0;
		{
			view->lock.lock();
			total = view->sinks.size();
			for (auto& sink : view->sinks) {
				if (IsCombatEventHandler(sink)) {
					g_original = sink;
					g_handler = static_cast<RE::GameScript::CombatEventHandler*>(sink);
					sink = &proxy;  // single pointer swap; dispatch sees old or new, both valid
					break;
				}
			}
			view->lock.unlock();
		}
		if (!g_original) {
			log::warn("Coalescing: GameScript::CombatEventHandler not found among {} TESMagicEffectApplyEvent sinks; "
					  "OnMagicEffectApply coalescing not started (nothing changed)",
				total);
			return;
		}
		started = true;
		const auto& st = GetRuntime().GetConfig().stabilization;
		log::info("Coalescing: OnMagicEffectApply coalescing active in {} mode ({} ms window){}", CoalesceModeName(mode),
			st.coalesceWindowMs, mode == CoalesceMode::DryRun ? " - measuring only, nothing suppressed" : "");
	}
}
