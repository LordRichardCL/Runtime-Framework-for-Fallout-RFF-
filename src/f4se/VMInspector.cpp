// Backlog census and script profile, the reading side: counts the calls waiting in the
// Papyrus VM's queue per script and function, the suspended stacks per object they wait
// for, and the scripts about to get a slice of the frame.
//
// Every waiting call sits in VirtualMachine::funcMsgQueue (1024 entries) or, once that
// is full, in overflowFuncMsgs. The VM adds and takes calls while holding funcQueueLock
// and then the queue's own lock; this takes the same two in the same order. An entry
// keeps its script type and function name alive while it is queued, so both can be read
// for as long as the locks are held. Suspended stacks sit in two queues with an overflow
// list each, all guarded by suspendQueueLock.
//
// The scripts with work to do sit in vmTasks, also guarded by funcQueueLock. A script is
// only in that list between two slices, so what it points to can't change while the lock
// is held.
//
// Runs on the thread that updates the VM, from the statistics event at the end of its
// update. The game hands scripts to its worker threads after that and waits for them
// before the next update, so no script is running meanwhile. Nothing is changed. See
// docs/ENGINE_NOTES.md.

#include "Platform.h"

#include <cstddef>
#include <cstring>
#include <mutex>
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
		static_assert(offsetof(Internal::VirtualMachine, vmTasks) == 0x82A0);
		static_assert(offsetof(Internal::CodeTasklet, stack) == 0x10);
		static_assert(offsetof(Internal::CodeTasklet, resumeReason) == 0x28);
		static_assert(offsetof(RE::BSScript::StackFrame, owningFunction) == 0x10);
		static_assert(offsetof(Internal::VirtualMachine, suspendQueueLock) == 0xBD30);
		static_assert(offsetof(Internal::VirtualMachine, stacksToResume) == 0xBD38);
		static_assert(offsetof(Internal::VirtualMachine, stacksToSuspendOverflow) == 0xBD50);
		static_assert(offsetof(RE::BSScript::Stack, top) == 0x60);
		static_assert(offsetof(RE::BSScript::Stack, state) == 0x68);
		static_assert(offsetof(RE::BSScript::StackFrame, previousFrame) == 0x08);
		static_assert(offsetof(RE::BSScript::StackFrame, self) == 0x28);
		static_assert(offsetof(Internal::RawFuncCallQuery, objType) == 0x18);
		static_assert(offsetof(Internal::RawFuncCallQuery, name) == 0x20);

		constexpr std::size_t kSlots = 512;             // power of two
		constexpr std::size_t kMaxUsed = 384;           // keeps probing short
		constexpr std::uint32_t kMaxOverflowRead = 3072;  // beyond this, every n-th entry stands for n
		constexpr std::uint32_t kMaxSuspendedRead = 3000;
		constexpr std::uint32_t kSuspendRing = 256;       // slots in each queue's ring
		constexpr std::size_t kMaxBusy = 64;              // object + function pairs per look
		constexpr std::size_t kActiveSlots = 256;         // power of two
		constexpr std::size_t kMaxActive = 192;           // different functions per look
		constexpr std::uint32_t kMaxActiveRead = 2048;
		constexpr int kLockAttempts = 200;

		struct Slot
		{
			const void* type;
			const void* name;
			std::uint32_t count;
			char script[96];
			char function[64];
		};
		std::array<Slot, kSlots> g_slots;  // one look at a time (g_busy)
		std::mutex g_busy;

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
			static const void* known = nullptr;  // one look at a time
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

	namespace
	{
		using ScriptObject = RE::BSScript::Object;

		struct Busy
		{
			const void* object;
			const void* name;
			std::size_t handle;
			std::uint32_t count;
			char script[96];
			char function[64];
		};
		std::array<Busy, kMaxBusy> g_busyObjects;  // one look at a time

		struct SuspendedTally
		{
			std::size_t used{ 0 };
			std::uint32_t total{ 0 };
			std::uint32_t onMemory{ 0 };

			// `self` is locked by another stack; `name` is what this one wants to do on it.
			void Blocked(const RE::BSScript::Variable& self, const char* name, std::uint32_t weight)
			{
				if (!self.is<ScriptObject>()) {
					return;
				}
				const auto object = RE::BSScript::get<ScriptObject>(self);
				if (!object || !name) {
					return;
				}
				for (std::size_t i = 0; i < used; ++i) {
					if (g_busyObjects[i].object == object.get() && g_busyObjects[i].name == name) {
						g_busyObjects[i].count += weight;
						return;
					}
				}
				if (used == kMaxBusy) {
					return;  // still in the total
				}
				auto& b = g_busyObjects[used++];
				b.object = object.get();
				b.name = name;
				b.handle = object->handle;
				b.count = weight;
				CopyName(b.script, object->type ? object->type->name.c_str() : nullptr);
				CopyName(b.function, name);
			}

			void Count(const Internal::SuspendedStack& s, std::uint32_t weight)
			{
				using State = RE::BSScript::Stack::State;
				const auto* const stack = s.stack.get();
				if (!stack) {
					return;
				}
				total += weight;
				const auto state = stack->state.get();
				if (state == State::kWaitingOnMemory) {
					onMemory += weight;
				} else if (state == State::kWaitingInOtherStackForCall) {
					if (const auto* const q = s.funcCallQuery.get(); q && IsRawQuery(q)) {
						const auto* const raw = static_cast<const Internal::RawFuncCallQuery*>(q);
						Blocked(raw->self, raw->name.c_str(), weight);
					}
				} else if (state == State::kWaitingInOtherStackForReturn || state == State::kWaitingInOtherStackForReturnNoPop) {
					// The call is done; its caller's object is busy. The finished frame is still on top unless popped.
					const auto* frame = stack->top;
					if (frame && state == State::kWaitingInOtherStackForReturn) {
						frame = frame->previousFrame;
					}
					if (frame && frame->owningFunction) {
						Blocked(frame->self, frame->owningFunction->GetName().c_str(), weight);
					}
				}
			}

			template <class Queue>
			void CountQueue(const Queue* queue)
			{
				const auto* const ring = queue && queue->locklessQueue ? &queue->locklessQueue->queued : nullptr;
				if (!ring) {
					return;
				}
				const std::uint32_t first = ring->start;
				const std::uint32_t n = (ring->end - first) & (kSuspendRing - 1);
				for (std::uint32_t i = 0; i < n; ++i) {
					if (const auto* const entry = ring->data[(first + i) & (kSuspendRing - 1)]) {
						Count(*entry, 1);
					}
				}
			}

			template <class Array>
			void CountOverflow(const Array* list)
			{
				const std::uint32_t n = list ? static_cast<std::uint32_t>(list->size()) : 0;
				const std::uint32_t step = n / kMaxSuspendedRead + 1;
				for (std::uint32_t i = 0; i < n; i += step) {
					Count((*list)[i], std::min(step, n - i));
				}
			}
		};

		bool TryLock(RE::BSSpinLock& lock)
		{
			for (int i = 0; i < kLockAttempts; ++i) {
				if (lock.try_lock()) {
					return true;
				}
				std::this_thread::yield();
			}
			return false;
		}

		void ReadSuspended(Internal::VirtualMachine& vm, WaitingCallSample& out)
		{
			if (!TryLock(vm.suspendQueueLock)) {
				return;
			}
			const auto start = Clock::now();
			SuspendedTally tally;
			tally.CountQueue(vm.stacksToSuspend);
			tally.CountQueue(vm.stacksToResume);
			tally.CountOverflow(vm.stacksToSuspendOverflow);
			tally.CountOverflow(vm.stacksToResumeOverflow);
			const auto held = Clock::now() - start;
			vm.suspendQueueLock.unlock();

			out.suspended = tally.total;
			out.suspendedOnMemory = tally.onMemory;
			out.lockedMs += std::chrono::duration<double, std::milli>(held).count();
			// The game's own text for a script object: editor ID and form ID, alias, effect...
			auto& policy = vm.GetObjectHandlePolicy();
			out.blocked.reserve(tally.used);
			for (std::size_t i = 0; i < tally.used; ++i) {
				const auto& b = g_busyObjects[i];
				RE::BSFixedString text;
				policy.ConvertHandleToString(b.handle, text);
				out.blocked.push_back({ text.c_str(), b.script, b.function, b.count });
			}
		}
	}

	namespace
	{
		struct Active
		{
			const void* function;
			std::uint32_t count;
			std::uint32_t cutOff;
			char script[96];
			char name[64];
		};
		std::array<Active, kActiveSlots> g_active;  // one look at a time (g_busy)

		Internal::VirtualMachine* KnownVM(VMInspectResult& why, std::string& error)
		{
			if (REL::Module::IsNG()) {
				error = "only known for 1.10.163";
				why = VMInspectResult::Unavailable;
				return nullptr;
			}
			why = VMInspectResult::Busy;
			auto* const game = RE::GameVM::GetSingleton();
			return game ? static_cast<Internal::VirtualMachine*>(game->GetVM().get()) : nullptr;
		}
	}

	VMInspectResult VMInspector::ReadActiveScripts(ActiveScriptSample& out, std::string& error)
	{
		VMInspectResult why{};
		auto* const vm = KnownVM(why, error);
		if (!vm) {
			return why;
		}
		const std::unique_lock one(g_busy, std::try_to_lock);
		if (!one) {
			return VMInspectResult::Busy;
		}
		std::memset(g_active.data(), 0, sizeof(g_active));  // also touches the memory before locking
		if (!TryLock(vm->funcQueueLock)) {
			return VMInspectResult::Busy;  // try again at the next frame
		}

		using Reason = Internal::CodeTasklet::ResumeReason;
		const auto start = Clock::now();
		const auto& tasks = vm->vmTasks;
		const auto total = static_cast<std::uint32_t>(tasks.size());
		const std::uint32_t step = total / kMaxActiveRead + 1;  // beyond this, every n-th entry stands for n
		std::size_t used = 0;
		std::uint32_t unnamed = 0;
		for (std::uint32_t i = 0; i < total; i += step) {
			const std::uint32_t weight = std::min(step, total - i);
			const auto* const task = tasks[i];
			const auto* const frame = task && task->stack ? task->stack->top : nullptr;
			const auto* const function = frame ? frame->owningFunction.get() : nullptr;
			if (!function) {
				unnamed += weight;
				continue;
			}
			auto slot = (reinterpret_cast<std::uintptr_t>(function) >> 4) & (kActiveSlots - 1);
			while (g_active[slot].function && g_active[slot].function != function) {
				slot = (slot + 1) & (kActiveSlots - 1);
			}
			auto& a = g_active[slot];
			if (!a.function) {
				if (used >= kMaxActive) {
					unnamed += weight;
					continue;
				}
				++used;
				a.function = function;
				CopyName(a.script, function->GetObjectTypeName().c_str());
				CopyName(a.name, function->GetName().c_str());
			}
			a.count += weight;
			// Set when a script reaches the end of its slice with instructions left.
			if (task->resumeReason.get() == Reason::kNotResumingNoIncrement) {
				a.cutOff += weight;
			}
		}
		const auto held = Clock::now() - start;
		vm->funcQueueLock.unlock();

		out.total = total;
		out.unnamed = unnamed;
		out.lockedMs = std::chrono::duration<double, std::milli>(held).count();
		out.scripts.reserve(used);
		for (const auto& a : g_active) {
			if (a.function) {
				out.scripts.push_back({ a.script, a.name, a.count, a.cutOff });
			}
		}
		return VMInspectResult::Ok;
	}

	VMInspectResult VMInspector::ReadWaitingCalls(WaitingCallSample& out, std::string& error)
	{
		VMInspectResult why{};
		auto* const vm = KnownVM(why, error);
		if (!vm) {
			return why;
		}
		const std::unique_lock one(g_busy, std::try_to_lock);
		if (!one) {
			return VMInspectResult::Busy;
		}
		std::memset(g_slots.data(), 0, sizeof(g_slots));  // also touches the memory before locking

		if (!TryLock(vm->funcQueueLock)) {
			return VMInspectResult::Busy;  // try again at the next sample
		}
		std::atomic_ref<std::uint32_t> queueLock{ vm->funcMsgQueue.lock };
		bool locked = false;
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
		ReadSuspended(*vm, out);
		return VMInspectResult::Ok;
	}
}
