// Passive stabilization, phase 1: feed the Papyrus Health Monitor from the VM's
// published events. Both subscriptions go through IVirtualMachine virtuals
// (RegisterForStatsEvent / RegisterForLogEvent) — the VM's own observer API,
// not hooks — so nothing about script execution changes.

#include "Stabilization.h"

#include "Platform.h"

namespace rff::f4se
{
	namespace
	{
		using Control = RE::BSEventNotifyControl;
		namespace Script = RE::BSScript;

		struct StatsSink final : RE::BSTEventSink<Script::StatsEvent>
		{
			Control ProcessEvent(const Script::StatsEvent& e, RE::BSTEventSource<Script::StatsEvent>*) override
			{
				try {
					if (HasRuntime()) {
						GetRuntime().OnVMStats(e.runningStacksCount, e.suspendedStacksCount, e.functionMsgCount, e.detachedObjectCount);
					}
				} catch (...) {
				}
				return Control::kContinue;
			}
		};

		struct LogSink final : RE::BSTEventSink<Script::LogEvent>
		{
			Control ProcessEvent(const Script::LogEvent& e, RE::BSTEventSource<Script::LogEvent>*) override
			{
				try {
					if (!HasRuntime()) {
						return Control::kContinue;
					}
					LogSeverity sev = LogSeverity::Info;
					switch (e.severity) {
					case Script::ErrorLogger::Severity::kWarning:
						sev = LogSeverity::Warning;
						break;
					case Script::ErrorLogger::Severity::kError:
						sev = LogSeverity::Error;
						break;
					case Script::ErrorLogger::Severity::kFatal:
						sev = LogSeverity::Fatal;
						break;
					default:
						break;
					}
					// A broken modlist can log thousands of errors per second. Above the
					// cap we still count them, but skip building the message text.
					if (WithinParseBudget()) {
						RE::BSFixedString msg;
						e.errorMsg.GetErrorMsg(msg);
						GetRuntime().OnVMLog(sev, msg.c_str() ? std::string_view(msg.c_str()) : std::string_view());
					} else {
						GetRuntime().OnVMLog(sev, {});
					}
				} catch (...) {
				}
				return Control::kContinue;
			}

			// Fixed one-second windows; lock-free since the VM logs from several threads.
			bool WithinParseBudget()
			{
				const auto now = std::chrono::duration_cast<std::chrono::seconds>(Clock::now().time_since_epoch()).count();
				auto start = windowStart.load(std::memory_order_relaxed);
				if (now != start && windowStart.compare_exchange_strong(start, now, std::memory_order_relaxed)) {
					count.store(0, std::memory_order_relaxed);
				}
				return count.fetch_add(1, std::memory_order_relaxed) < GetRuntime().GetConfig().stabilization.maxLogParsePerSecond;
			}

			std::atomic<std::int64_t> windowStart{ 0 };
			std::atomic<std::uint32_t> count{ 0 };
		};
	}

	void StartStabilization()
	{
		static bool started = false;
		if (started || !HasRuntime() || !GetRuntime().GetConfig().stabilization.enableMonitor) {
			return;
		}
		auto* game = RE::GameVM::GetSingleton();
		auto vm = game ? game->GetVM() : nullptr;
		if (!vm) {
			log::warn("Stabilization: Papyrus VM unavailable; monitor not started");
			return;
		}
		static StatsSink stats;
		static LogSink logs;
		vm->RegisterForStatsEvent(&stats);
		vm->RegisterForLogEvent(&logs);
		started = true;
		const auto& c = GetRuntime().GetConfig().stabilization;
		log::info("Stabilization: Papyrus monitor started (read-only; elevated at {} / critical at {} suspended stacks, or over the game's own limit: {}; feeds backpressure: {})",
			c.elevatedSuspended, c.criticalSuspended, c.useGameLimits, c.feedBackpressure);
	}
}
