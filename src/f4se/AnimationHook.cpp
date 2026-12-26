// Passive stabilization, phase 2: OnAnimationEvent coalescing, the engine side.
//
// GameScript::Internal::AnimationCallbacks is the engine's listener on one actor's
// animation graphs. It exists while scripts are registered for that actor's events, and
// its ProcessEvent hands every event to AnimCallbackMgr, which sends OnAnimationEvent to
// the scripts registered for that name (docs/ENGINE_NOTES.md).
//
// There is one such listener per actor, made and destroyed by the game, so there is no
// single sink to wrap as for OnHit. RFF replaces ProcessEvent in the class's vtable
// instead: one pointer, and the original is called for everything that isn't a repeat.
//
// 1.10.163 only. Installed only if the vtable slot still holds the game's function and
// that function reads the manager pointer from the expected address.

#include "Coalescing.h"

#include "rff/AnimationGate.h"

#include "Platform.h"

namespace rff::f4se
{
	namespace
	{
		using Control = RE::BSEventNotifyControl;
		using Event = RE::BSAnimationGraphEvent;

		constexpr std::uintptr_t kProcessEvent = 0x12CA100;     // AnimationCallbacks::ProcessEvent
		constexpr std::size_t kProcessEventSize = 76;
		constexpr std::uintptr_t kManagerPointer = 0x5ADC8F8;   // AnimCallbackMgr*

		// Scripts interested in one event name of one actor.
		struct CallbackList
		{
			std::uint32_t refCount;                                // 00
			std::uint32_t sender;                                  // 04
			RE::BSFixedString event;                               // 08
			RE::BSTArray<void*> latent;                            // 10 - paused in WaitForAnimationEvent and the like
			RE::BSTHashMap<std::uint64_t, void*> registered;       // 28 - RegisterForAnimationEvent, per script object
		};
		static_assert(offsetof(CallbackList, latent) == 0x10);
		static_assert(offsetof(CallbackList, registered) == 0x28);
		static_assert(sizeof(CallbackList) == 0x58);

		struct AnimationCallbacks
		{
			void* vtable;                                          // 00
			std::uint32_t refCount;                                // 08
			FormID actor;                                          // 0C
			RE::BSTHashMap<RE::BSFixedString, CallbackList*> lists; // 10
		};
		static_assert(offsetof(AnimationCallbacks, actor) == 0x0C);
		static_assert(offsetof(AnimationCallbacks, lists) == 0x10);

		struct AnimCallbackMgr
		{
			std::uint32_t unk00;  // 00
			RE::BSSpinLock lock;  // 04 - guards every AnimationCallbacks too
		};
		static_assert(offsetof(AnimCallbackMgr, lock) == 0x04);

		using ProcessEvent_t = Control(AnimationCallbacks*, const Event&, RE::BSTEventSource<Event>*);
		ProcessEvent_t* g_original = nullptr;
		AnimCallbackMgr** g_manager = nullptr;

		AnimationGate::Listeners ListenersOf(AnimCallbackMgr& mgr, const AnimationCallbacks& self, const RE::BSFixedString& event)
		{
			using L = AnimationGate::Listeners;
			auto result = L::None;
			mgr.lock.lock();
			if (const auto it = self.lists.find(event); it != self.lists.end() && it->second) {
				const auto& list = *it->second;
				result = !list.latent.empty() ? L::Waiting : !list.registered.empty() ? L::Registered : L::None;
			}
			mgr.lock.unlock();
			return result;
		}

		Control ProcessEvent(AnimationCallbacks* self, const Event& e, RE::BSTEventSource<Event>* source)
		{
			try {
				auto* const mgr = *g_manager;
				if (HasRuntime() && mgr && self) {
					auto& rt = GetRuntime();
					const auto* const name = e.tag.c_str();
					if (!rt.AnimationEventGate().Admit(self->actor, name ? name : "", ListenersOf(*mgr, *self, e.tag), Clock::now(), rt.VMUnderLoad())) {
						return Control::kContinue;
					}
				}
			} catch (...) {
				// Any failure: deliver normally.
			}
			return g_original(self, e, source);
		}

		// Whether the game's function loads a pointer from `target` (mov r64, [rip+disp32]).
		bool ReadsFrom(std::uintptr_t function, std::uintptr_t target)
		{
			const auto* const code = reinterpret_cast<const std::uint8_t*>(function);
			for (std::size_t i = 0; i + 7 <= kProcessEventSize; ++i) {
				if ((code[i] & 0xFB) == 0x48 && code[i + 1] == 0x8B && (code[i + 2] & 0xC7) == 0x05) {
					std::int32_t disp = 0;
					std::memcpy(&disp, code + i + 3, sizeof(disp));
					if (function + i + 7 + static_cast<std::intptr_t>(disp) == target) {
						return true;
					}
				}
			}
			return false;
		}
	}

	void StartAnimationCoalescing()
	{
		if (g_original || !HasRuntime()) {
			return;
		}
		const auto& gate = GetRuntime().AnimationEventGate();
		if (gate.Mode() == CoalesceMode::Off) {
			return;
		}
		if (REL::Module::IsNG()) {
			log::warn("Coalescing: OnAnimationEvent coalescing needs game version 1.10.163; not started");
			return;
		}
		const auto base = REL::Module::get().base();
		REL::Relocation<std::uintptr_t> vtable{ RE::VTABLE::GameScript__Internal__AnimationCallbacks[0] };
		const auto current = reinterpret_cast<const std::uintptr_t*>(vtable.address())[1];
		if (current != base + kProcessEvent || !ReadsFrom(current, base + kManagerPointer)) {
			log::warn("Coalescing: the game's animation event listener isn't what RFF expects (another plugin may have changed it); "
					  "OnAnimationEvent coalescing not started (nothing changed)");
			return;
		}
		g_manager = reinterpret_cast<AnimCallbackMgr**>(base + kManagerPointer);
		g_original = reinterpret_cast<ProcessEvent_t*>(current);
		vtable.write_vfunc(1, reinterpret_cast<std::uintptr_t>(&ProcessEvent));
		log::info("Coalescing: OnAnimationEvent hook installed; {} ({} ms window, {}){}", CoalesceModeName(gate.Mode()), GetRuntime().GetConfig().stabilization.coalesceWindowMs,
			gate.OnlyUnderLoad() ? "only while the VM is under load" : "always", gate.Mode() == CoalesceMode::DryRun ? " - measuring only" : "");
	}
}
