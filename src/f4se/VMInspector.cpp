// Backlog census, the reading side: counts the calls waiting in the Papyrus VM's queue
// per script and function.
//
// Every waiting call sits in VirtualMachine::funcMsgQueue (1024 entries) or, once that
// is full, in overflowFuncMsgs. The VM adds and takes calls while holding funcQueueLock
// and then the queue's own lock; this takes the same two in the same order. An entry
// keeps its script type and function name alive while it is queued, so both can be read
// for as long as the locks are held. Nothing is changed, and nothing is allocated or
// logged while they are held. See docs/ENGINE_NOTES.md.

#include "Platform.h"

#include <cstddef>
#include <cstring>
#include <thread>

namespace rff::f4se
{
	namespace
	{
		namespace Internal = RE::BSScript::Internal;
		using Message = Internal::FunctionMessage;

		// CommonLibF4's layout must match what the 1.10.163 decompilation shows.
		static_assert(offsetof(Internal::VirtualMachine, funcQueueLock) == 0x240);
		static_assert(offsetof(Internal::VirtualMachine, funcMsgQueue) == 0x8260);
		static_assert(offsetof(Internal::VirtualMachine, overflowFuncMsgs) == 0x8288);
		static_assert(offsetof(Internal::RawFuncCallQuery, objType) == 0x18);
		static_assert(offsetof(Internal::RawFuncCallQuery, name) == 0x20);

		constexpr std::size_t kSlots = 512;             // power of two
		constexpr std::size_t kMaxUsed = 384;           // keeps probing short
		constexpr std::uint32_t kMaxOverflowRead = 3072;  // beyond this, every n-th entry stands for n
		constexpr int kLockAttempts = 200;

		struct Slot
		{
			const void* type;
			const void* name;
			std::uint32_t count;
			char script[96];
			char function[64];
		};
		std::array<Slot, kSlots> g_slots;  // main thread only

		template <std::size_t N>
		void CopyName(char (&to)[N], const char* from)
		{
			std::size_t i = 0;
			for (; from && i + 1 < N && from[i]; ++i) {
				to[i] = from[i];
			}
			to[i] = '\0';
		}

		// Is this the one query class the game has (RawFuncCallQuery)? Asks the object's own
		// type information, so a surprise is counted as unnamed rather than misread.
		bool IsRawQuery(const Internal::IFuncCallQuery* query)
		{
			static const void* known = nullptr;  // main thread only
			const auto* const vtable = *reinterpret_cast<const void* const* const*>(query);
			if (vtable == known) {
				return true;
			}
			const auto base = REL::Module::get().base();
			const auto* const locator = static_cast<const RE::RTTI::CompleteObjectLocator*>(vtable[-1]);
			const auto typeOffset = *reinterpret_cast<const std::uint32_t*>(reinterpret_cast<const std::byte*>(locator) + 0x0C);
			const auto* const typeName = reinterpret_cast<const char*>(base + typeOffset + 0x10);
			if (std::strcmp(typeName, ".?AVRawFuncCallQuery@Internal@BSScript@@") != 0) {
				return false;
			}
			known = vtable;
			return true;
		}

		struct Tally
		{
			std::size_t used{ 0 };
			std::uint32_t returns{ 0 };
			std::uint32_t unnamed{ 0 };

			void Count(const Message& m, std::uint32_t weight)
			{
				if (m.type == Message::Type::kReturn) {
					returns += weight;
					return;
				}
				const auto* const query = m.funcQuery.get();
				if (m.type != Message::Type::kCall || !query || !IsRawQuery(query)) {
					unnamed += weight;
					return;
				}
				const auto* const raw = static_cast<const Internal::RawFuncCallQuery*>(query);
				const void* const type = raw->objType.get();
				const char* const name = raw->name.c_str();  // interned: same text, same pointer
				auto i = ((reinterpret_cast<std::uintptr_t>(type) >> 4) * 31 + (reinterpret_cast<std::uintptr_t>(name) >> 3)) & (kSlots - 1);
				while (g_slots[i].name && (g_slots[i].type != type || g_slots[i].name != name)) {
					i = (i + 1) & (kSlots - 1);
				}
				auto& s = g_slots[i];
				if (!s.name) {
					if (!name || used >= kMaxUsed) {
						unnamed += weight;
						return;
					}
					++used;
					s.type = type;
					s.name = name;
					CopyName(s.script, raw->objType ? raw->objType->name.c_str() : nullptr);
					CopyName(s.function, name);
				}
				s.count += weight;
			}
		};
	}

	VMInspectResult VMInspector::ReadWaitingCalls(WaitingCallSample& out, std::string& error)
	{
		if (REL::Module::IsNG()) {
			error = "only known for 1.10.163";
			return VMInspectResult::Unavailable;
		}
		auto* const game = RE::GameVM::GetSingleton();
		auto* const vm = game ? static_cast<Internal::VirtualMachine*>(game->GetVM().get()) : nullptr;
		if (!vm) {
			return VMInspectResult::Busy;
		}
		std::memset(g_slots.data(), 0, sizeof(g_slots));  // also touches the memory before locking

		bool locked = false;
		for (int i = 0; i < kLockAttempts && !(locked = vm->funcQueueLock.try_lock()); ++i) {
			std::this_thread::yield();
		}
		if (!locked) {
			return VMInspectResult::Busy;  // try again at the next sample
		}
		std::atomic_ref<std::uint32_t> queueLock{ vm->funcMsgQueue.lock };
		locked = false;
		for (int i = 0; i < kLockAttempts && !locked; ++i) {
			std::uint32_t expected = 0;
			locked = queueLock.compare_exchange_strong(expected, 1);
			if (!locked) {
				std::this_thread::yield();
			}
		}
		if (!locked) {
			vm->funcQueueLock.unlock();
			return VMInspectResult::Busy;
		}

		const auto start = Clock::now();
		Tally tally;
		std::uint32_t queued = 0;
		for (auto* e = vm->funcMsgQueue.head; e && queued < BacklogCensus::kGameQueueSize; e = e->next) {
			tally.Count(*reinterpret_cast<const Message*>(e->rawElem), 1);
			++queued;
		}
		const auto& more = vm->overflowFuncMsgs;
		const auto overflow = static_cast<std::uint32_t>(more.size());
		const std::uint32_t step = overflow / kMaxOverflowRead + 1;
		for (std::uint32_t i = 0; i < overflow; i += step) {
			tally.Count(more[i], std::min(step, overflow - i));
		}
		const auto held = Clock::now() - start;
		queueLock.store(0);
		vm->funcQueueLock.unlock();

		out.queued = queued;
		out.overflow = overflow;
		out.returns = tally.returns;
		out.unnamed = tally.unnamed;
		out.lockedMs = std::chrono::duration<double, std::milli>(held).count();
		out.calls.reserve(tally.used);
		for (const auto& s : g_slots) {
			if (s.name) {
				out.calls.push_back({ s.script, s.function, s.count });
			}
		}
		return VMInspectResult::Ok;
	}
}
