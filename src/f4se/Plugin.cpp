// F4SE entry points and lifecycle wiring (the "bootstrap & initialization layer").
//
//   F4SEPlugin_Load  : config, logging, Papyrus bindings, serialization, messaging
//   kPostPostLoad    : broadcast the C API (rff_api.h) to other plugins
//   kGameDataReady   : register event sinks, game actions, load rules, start threads
//   kNewGame / load  : per-save state reset and restore (co-save callbacks)

#include "rff/CApi.h"

#include "EventSinks.h"
#include "GameActions.h"
#include "Indicator.h"
#include "Stabilization.h"
#include "Coalescing.h"
#include "Papyrus.h"
#include "Platform.h"

namespace rff::f4se
{
	namespace
	{
		// Never destroyed, on purpose: when the game exits, Windows has already ended the
		// worker threads by the time static destructors run, and joining them or taking
		// a lock one of them held could hang the exit. Files are written as we go.
		Runtime* g_runtime = nullptr;
		TaskScheduler g_scheduler;
		PapyrusSink g_sink;
		FormResolver g_forms;
		WorldProvider g_world;
		VMTuning g_vmTuning;
		VMInspector g_vmInspector;

		constexpr std::uint32_t kSerializationID = MakeTag("RFF_");
		constexpr std::uint32_t kRecordTypes[] = { kRecordSubscriptions, kRecordData, kRecordRuleCallbacks };

		std::filesystem::path PluginDir() { return std::filesystem::path("Data") / "F4SE" / "Plugins"; }

		// ------------------------------------------------------------ co-save

		void OnSave(const F4SE::SerializationInterface* s)
		{
			if (!g_runtime) {
				return;
			}
			for (const auto type : kRecordTypes) {
				const auto bytes = g_runtime->SaveRecord(type);
				if (!s->OpenRecord(type, kRecordVersion) ||
					!s->WriteRecordData(bytes.data(), static_cast<std::uint32_t>(bytes.size()))) {
					log::error("Serialization: failed to write record {:08X}", type);
				}
			}
			log::debug("Serialization: saved");
		}

		void OnLoad(const F4SE::SerializationInterface* s)
		{
			if (!g_runtime) {
				return;
			}
			auto remapForm = [s](FormID id) -> std::optional<FormID> {
				auto r = s->ResolveFormID(id);
				return r ? std::optional<FormID>(*r) : std::nullopt;
			};
			auto remapHandle = [s](VMHandle h) -> std::optional<VMHandle> {
				auto r = s->ResolveHandle(h);
				return r ? std::optional<VMHandle>(*r) : std::nullopt;
			};
			std::uint32_t type, version, length;
			while (s->GetNextRecordInfo(type, version, length)) {
				std::vector<std::uint8_t> buf(length);
				if (length && s->ReadRecordData(buf.data(), length) != length) {
					log::error("Serialization: short read on record {:08X}", type);
					continue;
				}
				if (!g_runtime->LoadRecord(type, version, buf, remapForm, remapHandle)) {
					log::error("Serialization: record {:08X} v{} could not be loaded; that state starts empty", type, version);
				}
			}
		}

		void OnRevert(const F4SE::SerializationInterface*)
		{
			if (g_runtime) {
				g_runtime->OnRevert();
				ResetPollers();
			}
		}

		// ---------------------------------------------------------- messaging

		// Optional: run the self-test shortly after a game starts or loads, so a
		// full health check needs no compiled Papyrus at all (bSelfTestOnLoad).
		void MaybeScheduleSelfTest()
		{
			if (!g_runtime || !g_runtime->GetConfig().general.selfTestOnLoad) {
				return;
			}
			g_runtime->Tasks().Schedule(std::chrono::seconds(4), [](TaskContext&) {
				GetRuntime().RunOnMainThread(papyrus::LaunchSelfTest);
			}, TaskPriority::Low);
			log::info("Self-test scheduled (bSelfTestOnLoad); results in ~5 seconds");
		}

		void OnGameDataReady()
		{
			static bool once = false;
			if (once || !g_runtime) {
				return;
			}
			once = true;
			RegisterGameActions(g_runtime->Actions());
			if (g_runtime->GetConfig().debug.enableEventSinks) {
				RegisterEventSinks();
			} else {
				log::warn("Debug: engine event sinks DISABLED by [Debug] bEnableEventSinks");
			}
			g_runtime->Start();
			if (g_runtime->GetConfig().debug.enablePollers) {
				StartPollers();
			} else {
				log::warn("Debug: pollers (combat state, weather, location, watches) DISABLED by [Debug] bEnablePollers");
			}
			g_runtime->OnDataLoaded();
			StartIndicator();
			StartStabilization();
			StartCoalescing();
			StartAnimationCoalescing();

			// Sanity checks: surface misconfiguration early and loudly in the log.
			if (!F4SE::GetTaskInterface()) {
				log::error("Sanity: F4SE task interface unavailable; Papyrus delivery will not work");
			}
			log::info("Runtime Framework ready: {} worker threads, {} rules", g_runtime->Tasks().WorkerCount(), g_runtime->Rules().Count());
		}

		// An exception must never unwind into F4SE or the engine: that ends the game.
		template <class Fn>
		void Guarded(const char* what, Fn&& fn)
		{
			try {
				fn();
			} catch (const std::exception& ex) {
				log::error("{} threw: {}", what, ex.what());
			} catch (...) {
				log::error("{} threw a non-standard exception", what);
			}
		}

		void HandleMessage(F4SE::MessagingInterface::Message* msg)
		{
			switch (msg->type) {
			case F4SE::MessagingInterface::kPostPostLoad:
				{
					// Hand our C API to every listener ("RuntimeFramework" sender).
					auto* api = const_cast<RFF_API_V1*>(GetApi());
					F4SE::GetMessagingInterface()->Dispatch(RFF_MESSAGE_INTERFACE, api, sizeof(RFF_API_V1), nullptr);
					break;
				}
			case F4SE::MessagingInterface::kGameDataReady:
				// F4SE sends kGameDataReady with data = true when loading finished, false when unloading
				if (msg->data) {
					OnGameDataReady();
				}
				break;
			case F4SE::MessagingInterface::kPreLoadGame:
				PausePollers();
				break;
			case F4SE::MessagingInterface::kNewGame:
				if (g_runtime) {
					OnGameDataReady();  // in case data-ready was missed (defensive)
					g_runtime->OnNewGame();
					ResetPollers();
					ResumePollers();
					NotifyLoaded();
					MaybeScheduleSelfTest();
				}
				break;
			case F4SE::MessagingInterface::kPostLoadGame:
				if (g_runtime) {
					g_runtime->OnPostLoadGame();
					ResumePollers();
					NotifyLoaded();
					MaybeScheduleSelfTest();
				}
				break;
			default:
				break;
			}
		}

		void OnMessage(F4SE::MessagingInterface::Message* msg)
		{
			if (msg) {
				Guarded("Lifecycle message", [msg] { HandleMessage(msg); });
			}
		}

		void OnSaveGuarded(const F4SE::SerializationInterface* s) { Guarded("Serialization: save", [s] { OnSave(s); }); }
		void OnLoadGuarded(const F4SE::SerializationInterface* s) { Guarded("Serialization: load", [s] { OnLoad(s); }); }
		void OnRevertGuarded(const F4SE::SerializationInterface* s) { Guarded("Serialization: revert", [s] { OnRevert(s); }); }

		void InitLogging()
		{
			auto dir = F4SE::log::log_directory();
			if (dir) {
				log::OpenFile(*dir / "RuntimeFramework.log");
			}
		}
	}

	Runtime& GetRuntime() { return *g_runtime; }
	bool HasRuntime() { return g_runtime != nullptr; }

	bool Load(const F4SE::LoadInterface* f4se)
	{
		F4SE::Init(f4se);
		InitLogging();

		// Environment summary: the first thing to read in any bug report.
		const auto game = f4se->RuntimeVersion();
		log::info("Runtime Framework {} | Fallout 4 {} ({}) | F4SE {}", kVersionString, game.string("."sv),
			REL::Module::IsNG() ? "Next-Gen" : "OG", f4se->F4SEVersion().string("."sv));

		// Every engine address comes from the Address Library. Without the database
		// for this exact game version, the library would show an error and close the
		// game; instead, disable RFF cleanly and keep the game running.
		const auto addressLib = std::format("Data/F4SE/Plugins/version-{}.bin", game.string("-"sv));
		if (!std::filesystem::exists(addressLib)) {
			log::error("Address Library for F4SE Plugins not found: '{}'. Install the version matching Fallout 4 {}. "
					   "Runtime Framework is DISABLED for this session; the game is unaffected.",
				addressLib, game.string("."sv));
			log::Flush();
			return false;
		}
		log::info("Address Library: {}", addressLib);

		auto config = Config::Load((PluginDir() / "RuntimeFramework.ini").string());
		config.rules.directory = (PluginDir() / "RuntimeFramework" / "Rules").string();
		log::info("Settings: indicator={} selfTestOnLoad={} eventSinks={} pollers={} papyrusDelivery={} trace='{}' ruleTriggers={}",
			config.indicator.enabled, config.general.selfTestOnLoad, config.debug.enableEventSinks, config.debug.enablePollers,
			config.debug.enablePapyrusDelivery, config.debug.traceEvents, config.rules.enableEventTriggers);
		log::info("Settings: stabilization monitor={} (feeds backpressure: {}, game limits: {}, backlog census: {}, script profile: {}) magicEffectCoalescing={} hitCoalescing={} animationCoalescing={} coalesceWhen={} "
				  "backlogRelief={} ({:.1f}/{:.1f} ms, cap {} s) runawayThrottle={} (avg {} errors/s over {} s, {:.1f}/s per target, re-flag known {}, remember across sessions {} ({} days), exclude '{}') analysisFile={} "
				  "ignoreErrorScripts='{}'",
			config.stabilization.enableMonitor, config.stabilization.feedBackpressure, config.stabilization.useGameLimits, config.stabilization.backlogCensus, config.stabilization.scriptProfile,
			config.stabilization.magicEffectCoalescing, config.stabilization.hitCoalescing, config.stabilization.animationCoalescing, config.stabilization.coalesceWhen, config.stabilization.backlogRelief,
			config.stabilization.reliefUpdateBudgetMs, config.stabilization.reliefTaskletBudgetMs, config.stabilization.reliefMaxSeconds,
			config.stabilization.runawayThrottle, config.stabilization.runawayErrorsPerSecond, config.stabilization.runawaySustainSeconds,
			config.stabilization.runawayTargetRate, config.stabilization.runawayReflagKnown, config.stabilization.runawayRememberAcrossSessions,
			config.stabilization.runawayRememberDays, config.stabilization.runawayExcludeScripts, config.stabilization.writeAnalysisFile, config.stabilization.ignoreErrorScripts);
		g_runtime = new Runtime(std::move(config));
		if (auto dir = F4SE::log::log_directory()) {
			g_runtime->SetOutputDirectory(*dir);  // RuntimeFramework_Analysis.json, RuntimeFramework_Known.json
		}

		PlatformServices services;
		services.papyrus = &g_sink;
		services.scheduler = &g_scheduler;
		services.forms = &g_forms;
		services.world = &g_world;
		services.vmTuning = &g_vmTuning;
		services.vmInspector = &g_vmInspector;
		g_runtime->Initialize(services);
		SetApiRuntime(g_runtime);

		auto* papyrus = F4SE::GetPapyrusInterface();
		if (!papyrus || !papyrus->Register(papyrus::Bind)) {
			log::error("Load: could not register Papyrus natives");
			return false;
		}

		if (auto* ser = F4SE::GetSerializationInterface()) {
			ser->SetUniqueID(kSerializationID);
			ser->SetSaveCallback(OnSaveGuarded);
			ser->SetLoadCallback(OnLoadGuarded);
			ser->SetRevertCallback(OnRevertGuarded);
		} else {
			log::error("Load: serialization interface unavailable; registrations and data will not persist");
		}

		if (auto* messaging = F4SE::GetMessagingInterface(); !messaging || !messaging->RegisterListener(OnMessage)) {
			log::error("Load: could not register F4SE message listener");
			return false;
		}

		log::info("Runtime Framework {} loaded", kVersionString);
		return true;
	}
}

// ------------------------------------------------------------------- exports
//
// One DLL serves both runtimes:
//   * OG  (1.10.163, F4SE 0.6.x) calls F4SEPlugin_Query, then F4SEPlugin_Load.
//   * NG  (1.10.984+, F4SE 0.7.x) reads F4SEPlugin_Version, then F4SEPlugin_Load.
// Addresses come from the Address Library through CommonLibF4's dual
// RelocationIDs. The one exception is the opt-in animation hook (AnimationHook.cpp),
// which is 1.10.163 only and checks what it finds first.

F4SE_EXPORT constinit auto F4SEPlugin_Version = []() noexcept {
	F4SE::PluginVersionData v{};
	v.PluginVersion({ rff::kVersionMajor, rff::kVersionMinor, rff::kVersionPatch, 0 });
	v.PluginName(rff::kPluginName);
	v.AuthorName("Runtime Framework for Fallout contributors");
	v.UsesAddressLibrary(true);
	v.UsesSigScanning(false);
	v.IsLayoutDependent(true);
	v.HasNoStructUse(false);
	v.CompatibleVersions({ F4SE::RUNTIME_LATEST });
	return v;
}();

F4SE_EXPORT bool F4SEAPI F4SEPlugin_Query(const F4SE::QueryInterface* a_f4se, F4SE::PluginInfo* a_info)
{
	a_info->infoVersion = F4SE::PluginInfo::kVersion;
	a_info->name = rff::kPluginName;
	a_info->version = static_cast<std::uint32_t>(rff::kVersionInt);

	if (a_f4se->IsEditor()) {
		return false;
	}
	// OG path only: the downgraded 1.10.163 runtime ("OG") and its neighbours.
	return a_f4se->RuntimeVersion() >= F4SE::RUNTIME_1_10_162;
}

F4SE_EXPORT bool F4SEAPI F4SEPlugin_Load(const F4SE::LoadInterface* a_f4se)
{
	try {
		return rff::f4se::Load(a_f4se);
	} catch (const std::exception& ex) {
		rff::log::error("Load: {}; Runtime Framework is disabled for this session", ex.what());
		rff::log::Flush();
	} catch (...) {
	}
	return false;
}
