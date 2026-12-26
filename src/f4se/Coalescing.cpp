// Passive stabilization, phase 2: OnMagicEffectApply and OnHit coalescing.
//
// How Papyrus receives these events: the engine raises TESMagicEffectApplyEvent /
// TESHitEvent; one sink of each event source is GameScript::CombatEventHandler,
// which looks the target up in its registration map (scripts that called
// RegisterForMagicEffectApplyEvent / RegisterForHitEvent; both single-shot) and
// dispatches to those scripts.
//
// RFF wraps that handler's sink for each event: the source's sink list gets a
// proxy in its place that forwards to the original handler unless a
// CoalescingGate identifies the event as a repeat (same target, effect/source and
// caster/aggressor within the window) that would reach Papyrus. No code or vtable
// is patched; each swap is a single pointer in the source's sink array, made under
// the source's own lock, and every failure path calls the original handler.
//
// Engine pieces used, all dual-runtime: the events' GetEventSource (RelocationID),
// CombatEventHandler's RTTI type descriptor (RelocationID), the VM handle policy
// (virtual), BSSpinLock::lock (RelocationID).

#include "Coalescing.h"

#include "rff/CoalescingGate.h"

#include "Platform.h"

namespace rff::f4se
{
	namespace
	{
		using Control = RE::BSEventNotifyControl;
		using Handler = RE::GameScript::CombatEventHandler;

		// BSTEventSource's members are private; mirror its documented layout.
		template <class Event>
		struct SourceView
		{
			using Sink = RE::BSTEventSink<Event>;
			RE::BSSpinLock lock;                    // 00
			RE::BSTArray<Sink*> sinks;              // 08
			RE::BSTArray<Sink*> pendingRegisters;   // 20
			RE::BSTArray<Sink*> pendingUnregisters; // 38
			std::int8_t notifying;                  // 50
		};
		static_assert(sizeof(SourceView<RE::TESHitEvent>) == sizeof(RE::BSTEventSource<RE::TESHitEvent>));
		static_assert(offsetof(SourceView<RE::TESHitEvent>, sinks) == 0x08);
		static_assert(sizeof(SourceView<RE::TESMagicEffectApplyEvent>) == sizeof(RE::BSTEventSource<RE::TESMagicEffectApplyEvent>));

		// Every sub-object vtable of a class carries the same RTTI type descriptor,
		// so this works for any BSTEventSink base of CombatEventHandler.
		bool IsCombatEventHandler(void* sink)
		{
			if (!sink) {
				return false;
			}
			// Other plugins' sinks are in this list too. One built without RTTI has
			// arbitrary bytes before its vtable, so only look at vtables (and locators)
			// inside Fallout4.exe itself, where the engine's handler lives.
			const auto base = REL::Module::get().base();
			const auto* dos = reinterpret_cast<const REX::W32::IMAGE_DOS_HEADER*>(base);
			const auto* nt = reinterpret_cast<const REX::W32::IMAGE_NT_HEADERS64*>(base + dos->lfanew);
			const auto end = base + nt->optionalHeader.imageSize;
			const auto inGame = [base, end](const void* p, std::size_t size) {
				const auto a = reinterpret_cast<std::uintptr_t>(p);
				return a >= base && a < end && size <= end - a;
			};
			// MSVC RTTI: the complete object locator sits just before the vtable.
			auto** vtbl = *reinterpret_cast<void***>(sink);
			if (!inGame(vtbl - 1, sizeof(void*))) {
				return false;
			}
			const auto* col = static_cast<const RE::RTTI::CompleteObjectLocator*>(vtbl[-1]);
			if (!inGame(col, sizeof(*col))) {
				return false;
			}
			const REL::Relocation<std::uintptr_t> expected{ RE::RTTI::GameScript__CombatEventHandler };
			return reinterpret_cast<std::uintptr_t>(col->typeDescriptor.get()) == expected.address();
		}

		// How an event would reach Papyrus.
		enum class Reach
		{
			None,       // no script registered: the engine handler does nothing
			Target,     // registered on the target itself
			AliasOnly,  // only on a quest alias the target fills
		};

		constexpr std::size_t kMaxAliases = 64;  // a reference fills a handful at most

		// Script handles of the quest aliases that hold the target. The engine handler
		// looks these up after the target's own (docs/ENGINE_NOTES.md). Read under the
		// alias array's own lock, and finished before the caller takes the handler's.
		std::size_t AliasHandles(const RE::TESObjectREFR& target, const RE::BSScript::IVirtualMachine& vm, const RE::BSScript::IObjectHandlePolicy& policy,
			std::array<std::uint64_t, kMaxAliases>& out)
		{
			if (REL::Module::IsNG()) {
				return 0;  // only known for 1.10.163; elsewhere alias events stay uncounted and always pass
			}
			const auto* extras = target.extraList.get();
			const auto* extra = extras ? extras->GetByType<RE::ExtraAliasInstanceArray>() : nullptr;
			if (!extra) {
				return 0;
			}
			static std::atomic<std::uint32_t> cachedType{ 0 };
			auto type = cachedType.load(std::memory_order_relaxed);
			if (type == 0) {
				if (!vm.GetTypeIDForScriptObject("ReferenceAlias", type) || type == 0) {
					return 0;
				}
				cachedType.store(type, std::memory_order_relaxed);
			}
			std::size_t n = 0;
			// The engine locks this array the same way before calling back per alias.
			const RE::BSAutoReadLock l{ const_cast<RE::BSReadWriteLock&>(extra->aliasArrayLock) };
			for (const auto& instance : extra->aliasArray) {
				if (instance.alias && n < out.size()) {
					// A collection alias has the same kind of handle (quest + alias ID).
					out[n++] = policy.GetHandleForObject(type, instance.alias);
				}
			}
			return n;
		}

		template <class Map>
		Reach FindRegistration(RE::TESObjectREFR* target, RE::BSSpinLock& lock, Map& map)
		{
			auto* game = RE::GameVM::GetSingleton();
			auto vm = game ? game->GetVM() : nullptr;
			if (!target || !vm) {
				return Reach::Target;  // unknown: treat as deliverable (the gate's safe side)
			}
			auto& policy = vm->GetObjectHandlePolicy();
			const auto handle = policy.GetHandleForObject(static_cast<std::uint32_t>(target->GetFormType()), target);
			lock.lock();
			const bool found = map.find(handle) != map.end();
			const bool any = !map.empty();
			lock.unlock();
			if (found) {
				return Reach::Target;
			}
			if (!any) {
				return Reach::None;
			}
			std::array<std::uint64_t, kMaxAliases> aliases;
			const auto n = AliasHandles(*target, *vm, policy, aliases);
			if (n == 0) {
				return Reach::None;
			}
			bool viaAlias = false;
			lock.lock();
			for (std::size_t i = 0; i < n && !viaAlias; ++i) {
				viaAlias = map.find(aliases[i]) != map.end();
			}
			lock.unlock();
			return viaAlias ? Reach::AliasOnly : Reach::None;
		}

		FormID IdOf(const RE::TESForm* f) { return f ? f->GetFormID() : 0; }

		// Per-event specifics: which gate, the key, deliverability, and events that
		// must never be merged.
		struct MagicTraits
		{
			using Event = RE::TESMagicEffectApplyEvent;
			static constexpr const char* kName = "OnMagicEffectApply";
			static constexpr GatedEvent kGated = GatedEvent::MagicEffect;
			static CoalescingGate& Gate() { return GetRuntime().MagicEffectGate(); }
			static bool Special(const Event&) { return false; }
			static FormID Target(const Event& e) { return IdOf(e.target.get()); }
			static FormID Middle(const Event& e) { return e.magicEffectFormID; }
			static FormID Actor(const Event& e) { return IdOf(e.caster.get()); }
			static Reach Lookup(Handler& h, const Event& e)
			{
				return FindRegistration(e.target.get(), h.magicEffectApplyLock, h.magicEffectApplyEvents);
			}
		};

		struct HitTraits
		{
			using Event = RE::TESHitEvent;
			static constexpr const char* kName = "OnHit";
			static constexpr GatedEvent kGated = GatedEvent::Hit;
			static CoalescingGate& Gate() { return GetRuntime().HitGate(); }
			// Power, sneak and bash attacks and blocked hits are reported to scripts
			// as distinct facts (OnHit's flags); never merge them into another hit. The
			// engine's abHitBlocked is either block flag, so blocking with a weapon counts too.
			static bool Special(const Event& e)
			{
				if (!e.usesHitData) {
					return false;
				}
				using F = RE::HitData::Flag;
				return e.hitData.flags.any(F::kPowerAttack, F::kSneakAttack, F::kBash, F::kTimedBash, F::kBlocked, F::kBlockWithWeapon, F::kFatal);
			}
			static FormID Target(const Event& e) { return IdOf(e.target.get()); }
			static FormID Middle(const Event& e) { return e.sourceFormID; }  // weapon or spell
			static FormID Actor(const Event& e) { return IdOf(e.cause.get()); }
			static Reach Lookup(Handler& h, const Event& e) { return FindRegistration(e.target.get(), h.hitLock, h.hitEvents); }
		};

		template <class Traits>
		struct Proxy final : RE::BSTEventSink<typename Traits::Event>
		{
			using Event = typename Traits::Event;
			using Sink = RE::BSTEventSink<Event>;

			Control ProcessEvent(const Event& e, RE::BSTEventSource<Event>* src) override
			{
				try {
					if (HasRuntime() && handler) {
						auto& gate = Traits::Gate();
						auto& rt = GetRuntime();
						const auto now = Clock::now();
						const auto reach = Traits::Lookup(*handler, e);
						const bool deliverable = reach != Reach::None;
						if (reach == Reach::AliasOnly) {
							gate.NoteViaAlias();
						}
						if (Traits::Special(e)) {
							gate.Bypass(deliverable);
							(void)rt.Throttle().Admit(Traits::kGated, Traits::Target(e), deliverable, now, true);  // counted, never held back
						} else {
							if (!gate.Admit(Traits::Target(e), Traits::Middle(e), Traits::Actor(e), deliverable, now, rt.VMUnderLoad())) {
								return Control::kContinue;  // coalesced repeat: other sinks still run
							}
							// Phase 2e: while a runaway script is flagged for this event,
							// spread deliveries out per target (registration stays: the next one arrives).
							if (!rt.Throttle().Admit(Traits::kGated, Traits::Target(e), deliverable, now)) {
								return Control::kContinue;
							}
						}
					}
				} catch (...) {
					// Any failure: deliver normally.
				}
				return original->ProcessEvent(e, src);
			}

			Sink* original{ nullptr };
			Handler* handler{ nullptr };
		};

		template <class Traits>
		void Install()
		{
			using Event = typename Traits::Event;
			static bool started = false;
			if (started || !HasRuntime()) {
				return;
			}
			const auto mode = Traits::Gate().Mode();
			const bool throttle = GetRuntime().Throttle().Mode() != CoalesceMode::Off;
			if (mode == CoalesceMode::Off && !throttle) {
				return;
			}
			auto* source = Event::GetEventSource();
			if (!source) {
				log::warn("Coalescing: {} event source unavailable; {} coalescing not started", Traits::kName, Traits::kName);
				return;
			}
			auto* view = reinterpret_cast<SourceView<Event>*>(source);
			static Proxy<Traits> proxy;
			std::size_t total = 0;
			{
				view->lock.lock();
				total = view->sinks.size();
				for (auto& sink : view->sinks) {
					if (sink != &proxy && IsCombatEventHandler(sink)) {
						proxy.original = sink;
						proxy.handler = static_cast<Handler*>(sink);
						sink = &proxy;  // single pointer swap; dispatch sees old or new, both valid
						break;
					}
				}
				view->lock.unlock();
			}
			if (!proxy.original) {
				log::warn("Coalescing: GameScript::CombatEventHandler not found among {} {} sinks; {} coalescing not started (nothing changed)",
					total, Traits::kName, Traits::kName);
				return;
			}
			started = true;
			const auto& gate = Traits::Gate();
			log::info("Coalescing: {} proxy installed; coalescing {} ({} ms window, {}){}; runaway throttle {}{}", Traits::kName, CoalesceModeName(mode),
				GetRuntime().GetConfig().stabilization.coalesceWindowMs, gate.OnlyUnderLoad() ? "only while the VM is under load" : "always",
				mode == CoalesceMode::DryRun ? " - measuring only" : "", CoalesceModeName(GetRuntime().Throttle().Mode()),
				GetRuntime().Throttle().Alternating() ? " (Alternate A/B: switches each flag)" : "");
		}
	}

	void StartCoalescing()
	{
		Install<MagicTraits>();
		Install<HitTraits>();
	}
}
