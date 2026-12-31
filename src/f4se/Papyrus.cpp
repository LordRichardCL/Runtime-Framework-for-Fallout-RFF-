// Papyrus native bindings for RFF:Runtime, RFF:Tasks, RFF:Data, RFF:Cache, RFF:Rules.
//
// Every function here is thin glue: convert Papyrus types to core types, call
// the Runtime façade, convert back. Natives are registered as callable from
// any VM thread, so nothing here touches game state directly except through
// Runtime::RunOnMainThread or read-only base-form data.

#include "Papyrus.h"

#include "rff/SelfTest.h"

#include "EventSinks.h"
#include "Platform.h"

namespace rff::f4se::papyrus
{
	void LaunchSelfTest();

	namespace
	{
		using VM = RE::BSScript::IVirtualMachine;
		// Receivers are declared as Papyrus `Var` so any script object can pass
		// `self` (CommonLibF4 cannot bind a ScriptObject parameter directly).
		using Obj = const RE::BSScript::Variable*;
		using Str = RE::BSFixedString;
		constexpr std::size_t kMaxPapyrusArray = 128;

		Runtime& RT() { return GetRuntime(); }

		Receiver ReceiverOf(Obj var)
		{
			Receiver r;
			if (!var || !var->is<RE::BSScript::Object>()) {
				return r;  // None, or not an object (e.g. an int passed by mistake)
			}
			const auto obj = RE::BSScript::get<RE::BSScript::Object>(*var);
			if (!obj) {
				return r;
			}
			r.handle = obj->GetHandle();
			if (const auto* type = obj->GetTypeInfo()) {
				r.script = ScriptNames::Intern(type->GetName());
			}
			return r;
		}

		FormID Id(const RE::TESForm* f) { return f ? f->GetFormID() : 0; }
		std::string S(const Str& s) { return std::string(s.c_str() ? s.c_str() : ""); }
		RE::TESForm* Form(FormID id) { return LookupForm(id); }

		std::vector<RE::TESForm*> Forms(const std::vector<Value>& values)
		{
			std::vector<RE::TESForm*> out;
			for (const auto& v : values) {
				if (out.size() >= kMaxPapyrusArray) {
					break;
				}
				if (v.GetKind() == Value::Kind::Form) {
					if (auto* f = Form(v.AsForm())) {
						out.push_back(f);
					}
				}
			}
			return out;
		}

		template <class T>
		std::vector<T*> Typed(const std::vector<FormID>& ids)
		{
			std::vector<T*> out;
			for (auto id : ids) {
				if (out.size() >= kMaxPapyrusArray) {
					break;
				}
				if (auto* f = LookupForm<T>(id)) {
					out.push_back(f);
				}
			}
			return out;
		}

		// ================================================================ Runtime

		std::int32_t GetVersion(std::monostate) { return kVersionInt; }
		std::int32_t GetApiVersion(std::monostate) { return kApiVersion; }
		bool IsReady(std::monostate) { return HasRuntime() && RT().IsReady(); }

		bool RegisterForEvent(std::monostate, Obj receiver, Str type)
		{
			const auto t = ParseEventType(S(type));
			const auto r = ReceiverOf(receiver);
			if (!t || !r.Valid()) {
				log::warn("Papyrus: RegisterForEvent('{}') rejected (unknown type or None receiver)", S(type));
				return false;
			}
			return RT().Events().Subscribe(r, *t, {}, ScriptNames::Name(r.script)) != 0;
		}

		bool RegisterForEventFiltered(std::monostate, Obj receiver, Str type, RE::TESForm* source, RE::TESForm* target, RE::TESForm* object)
		{
			const auto t = ParseEventType(S(type));
			const auto r = ReceiverOf(receiver);
			if (!t || !r.Valid()) {
				return false;
			}
			EventFilter f;
			f.source = Id(source);
			f.target = Id(target);
			f.object = Id(object);
			return RT().Events().Subscribe(r, *t, f, ScriptNames::Name(r.script)) != 0;
		}

		bool RegisterForNamedEvent(std::monostate, Obj receiver, Str name)
		{
			const auto r = ReceiverOf(receiver);
			if (!r.Valid()) {
				return false;
			}
			EventFilter f;
			f.customName = S(name);
			return RT().Events().Subscribe(r, EventType::Custom, f, ScriptNames::Name(r.script)) != 0;
		}

		bool UnregisterForEvent(std::monostate, Obj receiver, Str type)
		{
			const auto t = ParseEventType(S(type));
			return t && RT().Events().Unsubscribe(ReceiverOf(receiver), *t);
		}

		bool UnregisterForNamedEvent(std::monostate, Obj receiver, Str name)
		{
			EventFilter f;
			f.customName = S(name);
			return RT().Events().Unsubscribe(ReceiverOf(receiver), EventType::Custom, &f);
		}

		std::int32_t UnregisterForAllEvents(std::monostate, Obj receiver)
		{
			return static_cast<std::int32_t>(RT().Events().UnsubscribeAll(ReceiverOf(receiver)));
		}

		bool PostEvent(std::monostate, Str name, RE::TESForm* source, RE::TESForm* target, RE::TESForm* object, float value, std::int32_t count)
		{
			const auto n = S(name);
			return !n.empty() && RT().PostCustomEvent(n, Id(source), Id(target), Id(object), value, count);
		}

		float GetAuxFloat(std::monostate, std::int32_t aux, Str key, float def)
		{
			const auto v = RT().Aux().Get(static_cast<AuxStore::Handle>(aux), S(key));
			return v ? v->AsFloat(def) : def;
		}

		std::int32_t GetAuxInt(std::monostate, std::int32_t aux, Str key, std::int32_t def)
		{
			const auto v = RT().Aux().Get(static_cast<AuxStore::Handle>(aux), S(key));
			return v ? v->AsInt(def) : def;
		}

		RE::TESForm* GetAuxForm(std::monostate, std::int32_t aux, Str key)
		{
			const auto v = RT().Aux().Get(static_cast<AuxStore::Handle>(aux), S(key));
			return v ? Form(v->AsForm()) : nullptr;
		}

		Str GetAuxString(std::monostate, std::int32_t aux, Str key, Str def)
		{
			const auto v = RT().Aux().Get(static_cast<AuxStore::Handle>(aux), S(key));
			return v ? Str(v->AsString()) : def;
		}

		bool StartRuntimeTimer(std::monostate, Obj receiver, float seconds, std::int32_t id)
		{
			return RT().StartTimer(ReceiverOf(receiver), seconds, id, false);
		}

		bool StartRuntimePeriodicTimer(std::monostate, Obj receiver, float seconds, std::int32_t id)
		{
			return RT().StartTimer(ReceiverOf(receiver), seconds, id, true);
		}

		bool CancelRuntimeTimer(std::monostate, Obj receiver, std::int32_t id) { return RT().CancelTimer(ReceiverOf(receiver), id); }

		std::int32_t CancelAllRuntimeTimers(std::monostate, Obj receiver)
		{
			return static_cast<std::int32_t>(RT().CancelTimersFor(ReceiverOf(receiver)));
		}

		bool WatchActorValueNative(std::monostate, RE::Actor* actor, RE::ActorValueInfo* av, float threshold)
		{
			return WatchActorValue(Id(actor), Id(av), threshold);
		}

		bool UnwatchActorValueNative(std::monostate, RE::Actor* actor, RE::ActorValueInfo* av)
		{
			return UnwatchActorValue(Id(actor), Id(av));
		}

		bool WatchGlobalNative(std::monostate, RE::TESGlobal* g) { return WatchGlobal(Id(g)); }
		bool UnwatchGlobalNative(std::monostate, RE::TESGlobal* g) { return UnwatchGlobal(Id(g)); }
		bool WatchQuestNative(std::monostate, RE::TESQuest* q) { return WatchQuest(Id(q)); }
		bool UnwatchQuestNative(std::monostate, RE::TESQuest* q) { return UnwatchQuest(Id(q)); }

		std::vector<SelfTestCheck> HostChecks()
		{
			std::vector<SelfTestCheck> checks{
				{ "engine event sinks", [](std::string& d) {
					 const auto [ok, total] = RegisteredSinkCount();
					 d = std::format("{}/{} registered", ok, total);
					 return total > 0 && ok == total;
				 } },
				{ "pollers", [](std::string& d) {
					 if (!GetRuntime().GetConfig().debug.enablePollers) {
						 d = "off ([Debug] bEnablePollers)";
						 return true;
					 }
					 const auto n = PollCount();
					 d = std::format("{} polls since the game loaded", n);
					 return n > 0;
				 } },
				{ "papyrus VM", [](std::string& d) {
					 auto* game = RE::GameVM::GetSingleton();
					 const bool ok = game && game->GetVM();
					 d = ok ? "available" : "GameVM missing";
					 return ok;
				 } },
				{ "F4SE interfaces", [](std::string& d) {
					 const bool tasks = F4SE::GetTaskInterface() != nullptr;
					 const bool ser = F4SE::GetSerializationInterface() != nullptr;
					 d = std::format("task={} serialization={}", tasks, ser);
					 return tasks && ser;
				 } },
				{ "runtime", [](std::string& d) {
					 d = REL::Module::IsNG() ? "Next-Gen (1.10.984+)" : "OG (1.10.163)";
					 return true;
				 } },
			};
			if (REL::Module::IsNG()) {
				return checks;
			}
			// Readings that depend on 1.10.163 layouts CommonLibF4 doesn't cover.
			checks.push_back({ "quest stages", [](std::string& d) {
				const auto r = CheckQuestStages();
				d = std::format("highest done stage is the current one for {} of {} quests", r.matching, r.quests);
				return r.quests == 0 || r.matching * 2 > r.quests;  // a few mods may differ
			} });
			const auto& st = GetRuntime().GetConfig().stabilization;
			if (st.enableMonitor && st.scriptProfile) {
				checks.push_back({ "script profile", [](std::string& d) {
					const auto s = GetRuntime().ScriptTime().Stats();
					d = std::format("{} looks, {} scripts with work to do, {} not named", s.looks, s.slices, s.unnamed);
					return s.looks > 0;
				} });
				checks.push_back({ "VM update timing", [](std::string& d) {
					const auto s = GetRuntime().UpdateTimer().Stats();
					const auto& n = s.Of(UpdateKind::Normal);
					const auto frames = n.frames + s.Of(UpdateKind::BackedUp).frames + s.Of(UpdateKind::Raised).frames;
					d = std::format("{} frames, {:.2f} ms on average; {} script timers, stack memory {} of {} KB", frames, n.Average(), s.now.timers,
						s.now.stackMemory / 1024, s.now.stackMemoryLimit / 1024);
					return frames > 0;
				} });
			}
			return checks;
		}

		Str RunSelfTestNative(std::monostate)
		{
			RT().RunOnMainThread(LaunchSelfTest);
			return Str("Runtime Framework self-test started; results in RuntimeFramework.log in ~1 second");
		}

		Str GetLoadLevel(std::monostate) { return Str(LoadLevelName(RT().Backpressure().Level())); }
		Str GetDiagnostics(std::monostate) { return Str(RT().DiagnosticsReport()); }

		std::int32_t GetVMSuspendedStacks(std::monostate) { return static_cast<std::int32_t>(RT().Monitor().Stats().suspended); }
		std::int32_t GetVMRunningStacks(std::monostate) { return static_cast<std::int32_t>(RT().Monitor().Stats().running); }
		std::int32_t GetStackDumpCount(std::monostate) { return static_cast<std::int32_t>(RT().Monitor().Stats().stackDumps); }
		Str GetVMLoadLevel(std::monostate) { return Str(LoadLevelName(RT().Monitor().Level())); }
		std::int32_t GetEventStormSeconds(std::monostate) { return static_cast<std::int32_t>(RT().Storms().StormWindows()); }

		Str GetPapyrusReport(std::monostate)
		{
			if (!RT().GetConfig().stabilization.enableMonitor && RT().MagicEffectGate().Mode() == CoalesceMode::Off &&
				RT().HitGate().Mode() == CoalesceMode::Off && RT().AnimationEventGate().Mode() == CoalesceMode::Off && RT().Throttle().Mode() == CoalesceMode::Off) {
				return Str("Papyrus monitor and coalescing are off: see [Stabilization] in RuntimeFramework.ini");
			}
			const auto report = RT().StabilizationReport();
			RT().RunOnMainThread([report] {
				const auto copy = report;  // keep alive while split into views
				for (auto line : Split(copy, '\n')) {
					if (!line.empty()) {
						log::info("Stabilization: {}", line);
					}
				}
			});
			return Str(report);
		}
		void DumpDiagnostics(std::monostate) { RT().LogDiagnostics(); }

		// Console A/B test: cgf "RFF:Runtime.SetRunawayThrottleMode" "Enforce"
		Str SetRunawayThrottleMode(std::monostate, Str mode)
		{
			std::string message;
			const auto m = ParseCoalesceMode(mode.c_str() ? std::string_view(mode.c_str()) : std::string_view(), CoalesceMode::Off);
			RT().Throttle().SetMode(m, message);
			RT().RunOnMainThread([message] { RE::SendHUDMessage::ShowHUDMessage(message.c_str(), nullptr, false, false); });
			return Str(message);
		}

		// ================================================================== Tasks

		std::int32_t ScanActors(std::monostate, Obj receiver, float maxDistance, RE::BGSKeyword* keyword, RE::TESFaction* faction,
			bool onlyHostile, bool onlyInCombat, bool includeDead, std::int32_t maxResults)
		{
			ScanOptions o;
			o.maxDistance = maxDistance;
			o.requiredKeyword = Id(keyword);
			o.requiredFaction = Id(faction);
			o.onlyHostile = onlyHostile;
			o.onlyInCombat = onlyInCombat;
			o.includeDead = includeDead;
			o.maxResults = std::clamp(maxResults, 1, 4096);
			return RT().ScanActorsAsync(ReceiverOf(receiver), o);
		}

		std::int32_t FilterByKeyword(std::monostate, Obj receiver, std::vector<RE::TESForm*> forms, RE::BGSKeyword* keyword, bool keep)
		{
			if (!keyword) {
				return 0;
			}
			std::vector<FormID> ids;
			ids.reserve(forms.size());
			for (auto* f : forms) {
				if (f) {
					ids.push_back(f->GetFormID());
				}
			}
			return RT().FilterByKeywordAsync(ReceiverOf(receiver), std::move(ids), Id(keyword), keep);
		}

		std::int32_t EvaluateRulesAsync(std::monostate, Obj receiver, Str domain, RE::TESForm* subject, RE::TESForm* other, bool execute)
		{
			return RT().EvaluateRulesAsync(ReceiverOf(receiver), S(domain), Id(subject), Id(other), execute);
		}

		bool CancelTask(std::monostate, std::int32_t id) { return RT().Tasks().Cancel(id); }
		std::int32_t GetResultCount(std::monostate, std::int32_t h) { return RT().Results().Count(h); }
		RE::TESForm* GetResultForm(std::monostate, std::int32_t h, std::int32_t i) { return Form(RT().Results().At(h, i).AsForm()); }

		std::vector<RE::TESForm*> GetResultForms(std::monostate, std::int32_t h)
		{
			const auto v = RT().Results().Get(h);
			return v ? Forms(*v) : std::vector<RE::TESForm*>{};
		}

		std::int32_t GetResultInt(std::monostate, std::int32_t h, std::int32_t i, std::int32_t def)
		{
			const auto v = RT().Results().At(h, i);
			return v.IsNone() ? def : v.AsInt(def);
		}

		float GetResultFloat(std::monostate, std::int32_t h, std::int32_t i, float def)
		{
			const auto v = RT().Results().At(h, i);
			return v.IsNone() ? def : v.AsFloat(def);
		}

		Str GetResultString(std::monostate, std::int32_t h, std::int32_t i) { return Str(RT().Results().At(h, i).AsString()); }
		bool ReleaseResult(std::monostate, std::int32_t h) { return RT().Results().Release(h); }

		// =================================================================== Data

		DataStore& D() { return RT().Data(); }

		void MapSetInt(std::monostate, Str ns, Str n, Str k, std::int32_t v) { D().MapSet(S(ns), S(n), S(k), Value(v)); }
		void MapSetFloat(std::monostate, Str ns, Str n, Str k, float v) { D().MapSet(S(ns), S(n), S(k), Value(v)); }
		void MapSetString(std::monostate, Str ns, Str n, Str k, Str v) { D().MapSet(S(ns), S(n), S(k), Value(S(v))); }
		void MapSetForm(std::monostate, Str ns, Str n, Str k, RE::TESForm* v) { D().MapSet(S(ns), S(n), S(k), Value(FormRef{ Id(v) })); }
		std::int32_t MapGetInt(std::monostate, Str ns, Str n, Str k, std::int32_t def) { return D().MapGet(S(ns), S(n), S(k), Value(def)).AsInt(def); }
		float MapGetFloat(std::monostate, Str ns, Str n, Str k, float def) { return D().MapGet(S(ns), S(n), S(k), Value(def)).AsFloat(def); }

		Str MapGetString(std::monostate, Str ns, Str n, Str k, Str def)
		{
			const auto v = D().MapGet(S(ns), S(n), S(k));
			return v.IsNone() ? def : Str(v.AsString());
		}

		RE::TESForm* MapGetForm(std::monostate, Str ns, Str n, Str k) { return Form(D().MapGet(S(ns), S(n), S(k)).AsForm()); }
		std::int32_t MapAddInt(std::monostate, Str ns, Str n, Str k, std::int32_t d) { return D().MapAdd(S(ns), S(n), S(k), Value(d)).AsInt(); }
		float MapAddFloat(std::monostate, Str ns, Str n, Str k, float d) { return D().MapAdd(S(ns), S(n), S(k), Value(d)).AsFloat(); }
		bool MapHasKey(std::monostate, Str ns, Str n, Str k) { return D().MapHas(S(ns), S(n), S(k)); }
		bool MapRemoveKey(std::monostate, Str ns, Str n, Str k) { return D().MapRemove(S(ns), S(n), S(k)); }

		std::vector<Str> MapKeys(std::monostate, Str ns, Str n)
		{
			std::vector<Str> out;
			for (const auto& k : D().MapKeys(S(ns), S(n))) {
				if (out.size() >= kMaxPapyrusArray) {
					break;
				}
				out.emplace_back(k);
			}
			return out;
		}

		bool SetAddForm(std::monostate, Str ns, Str n, RE::TESForm* v) { return v && D().SetAdd(S(ns), S(n), Value(FormRef{ Id(v) })); }
		bool SetAddInt(std::monostate, Str ns, Str n, std::int32_t v) { return D().SetAdd(S(ns), S(n), Value(v)); }
		bool SetAddString(std::monostate, Str ns, Str n, Str v) { return D().SetAdd(S(ns), S(n), Value(S(v))); }
		bool SetHasForm(std::monostate, Str ns, Str n, RE::TESForm* v) { return v && D().SetHas(S(ns), S(n), Value(FormRef{ Id(v) })); }
		bool SetHasInt(std::monostate, Str ns, Str n, std::int32_t v) { return D().SetHas(S(ns), S(n), Value(v)); }
		bool SetHasString(std::monostate, Str ns, Str n, Str v) { return D().SetHas(S(ns), S(n), Value(S(v))); }
		bool SetRemoveForm(std::monostate, Str ns, Str n, RE::TESForm* v) { return v && D().SetRemove(S(ns), S(n), Value(FormRef{ Id(v) })); }
		bool SetRemoveInt(std::monostate, Str ns, Str n, std::int32_t v) { return D().SetRemove(S(ns), S(n), Value(v)); }
		bool SetRemoveString(std::monostate, Str ns, Str n, Str v) { return D().SetRemove(S(ns), S(n), Value(S(v))); }

		void ListAddForm(std::monostate, Str ns, Str n, RE::TESForm* v) { D().ListAdd(S(ns), S(n), Value(FormRef{ Id(v) })); }
		void ListAddInt(std::monostate, Str ns, Str n, std::int32_t v) { D().ListAdd(S(ns), S(n), Value(v)); }
		void ListAddFloat(std::monostate, Str ns, Str n, float v) { D().ListAdd(S(ns), S(n), Value(v)); }
		void ListAddString(std::monostate, Str ns, Str n, Str v) { D().ListAdd(S(ns), S(n), Value(S(v))); }
		RE::TESForm* ListGetForm(std::monostate, Str ns, Str n, std::int32_t i) { return Form(D().ListGet(S(ns), S(n), i).AsForm()); }

		std::int32_t ListGetInt(std::monostate, Str ns, Str n, std::int32_t i, std::int32_t def)
		{
			const auto v = D().ListGet(S(ns), S(n), i);
			return v.IsNone() ? def : v.AsInt(def);
		}

		float ListGetFloat(std::monostate, Str ns, Str n, std::int32_t i, float def)
		{
			const auto v = D().ListGet(S(ns), S(n), i);
			return v.IsNone() ? def : v.AsFloat(def);
		}

		Str ListGetString(std::monostate, Str ns, Str n, std::int32_t i, Str def)
		{
			const auto v = D().ListGet(S(ns), S(n), i);
			return v.IsNone() ? def : Str(v.AsString());
		}

		bool ListSetForm(std::monostate, Str ns, Str n, std::int32_t i, RE::TESForm* v) { return D().ListSet(S(ns), S(n), i, Value(FormRef{ Id(v) })); }
		bool ListSetInt(std::monostate, Str ns, Str n, std::int32_t i, std::int32_t v) { return D().ListSet(S(ns), S(n), i, Value(v)); }
		bool ListRemoveAt(std::monostate, Str ns, Str n, std::int32_t i) { return D().ListRemoveAt(S(ns), S(n), i); }
		std::int32_t ListFindForm(std::monostate, Str ns, Str n, RE::TESForm* v) { return D().ListFind(S(ns), S(n), Value(FormRef{ Id(v) })); }
		std::int32_t ListFindInt(std::monostate, Str ns, Str n, std::int32_t v) { return D().ListFind(S(ns), S(n), Value(v)); }

		void QueuePushForm(std::monostate, Str ns, Str n, RE::TESForm* v) { D().QueuePush(S(ns), S(n), Value(FormRef{ Id(v) })); }
		void QueuePushInt(std::monostate, Str ns, Str n, std::int32_t v) { D().QueuePush(S(ns), S(n), Value(v)); }
		void QueuePushString(std::monostate, Str ns, Str n, Str v) { D().QueuePush(S(ns), S(n), Value(S(v))); }

		RE::TESForm* QueuePopForm(std::monostate, Str ns, Str n)
		{
			const auto v = D().QueuePop(S(ns), S(n));
			return v ? Form(v->AsForm()) : nullptr;
		}

		std::int32_t QueuePopInt(std::monostate, Str ns, Str n, std::int32_t def)
		{
			const auto v = D().QueuePop(S(ns), S(n));
			return v ? v->AsInt(def) : def;
		}

		Str QueuePopString(std::monostate, Str ns, Str n, Str def)
		{
			const auto v = D().QueuePop(S(ns), S(n));
			return v ? Str(v->AsString()) : def;
		}

		RE::TESForm* QueuePeekForm(std::monostate, Str ns, Str n)
		{
			const auto v = D().QueuePeek(S(ns), S(n));
			return v ? Form(v->AsForm()) : nullptr;
		}

		std::int32_t Count(std::monostate, Str ns, Str n) { return D().Count(S(ns), S(n)); }
		bool Exists(std::monostate, Str ns, Str n) { return D().KindOf(S(ns), S(n)).has_value(); }
		std::vector<RE::TESForm*> ToFormArray(std::monostate, Str ns, Str n) { return Forms(D().Values(S(ns), S(n))); }
		bool Clear(std::monostate, Str ns, Str n) { return D().Clear(S(ns), S(n)); }
		bool Delete(std::monostate, Str ns, Str n) { return D().Delete(S(ns), S(n)); }
		std::int32_t DeleteNamespace(std::monostate, Str ns) { return static_cast<std::int32_t>(D().DeleteNamespace(S(ns))); }
		void SetTransient(std::monostate, Str ns, Str n, bool t) { D().SetTransient(S(ns), S(n), t); }

		std::vector<Str> ContainerNames(std::monostate, Str ns)
		{
			std::vector<Str> out;
			for (const auto& name : D().ContainerNames(S(ns))) {
				if (out.size() >= kMaxPapyrusArray) {
					break;
				}
				out.emplace_back(name);
			}
			return out;
		}

		// ================================================================== Cache

		std::optional<ActorState> St(RE::Actor* a) { return a ? RT().ActorCache().Get(a->GetFormID()) : std::nullopt; }

		// Reads one field of the cached state, or `def` for unknown actors.
		template <class T>
		T Field(RE::Actor* a, T ActorState::*member, T def)
		{
			const auto s = St(a);
			return s ? (*s).*member : def;
		}

		bool IsKnown(std::monostate, RE::Actor* a) { return St(a).has_value(); }
		bool IsInCombat(std::monostate, RE::Actor* a) { return Field(a, &ActorState::inCombat, false); }
		RE::Actor* GetCombatTarget(std::monostate, RE::Actor* a) { return LookupForm<RE::Actor>(Field<FormID>(a, &ActorState::combatTarget, 0)); }
		RE::Actor* GetLastAttacker(std::monostate, RE::Actor* a) { return LookupForm<RE::Actor>(Field<FormID>(a, &ActorState::lastAttacker, 0)); }
		RE::TESForm* GetLastWeapon(std::monostate, RE::Actor* a) { return Form(Field<FormID>(a, &ActorState::lastWeapon, 0)); }
		RE::Actor* GetKiller(std::monostate, RE::Actor* a) { return LookupForm<RE::Actor>(Field<FormID>(a, &ActorState::killer, 0)); }
		float GetDamageTaken(std::monostate, RE::Actor* a) { return Field(a, &ActorState::damageTaken, 0.0f); }
		std::int32_t GetHitsTaken(std::monostate, RE::Actor* a) { return static_cast<std::int32_t>(Field<std::uint32_t>(a, &ActorState::hitsTaken, 0)); }
		std::int32_t GetHitsDealt(std::monostate, RE::Actor* a) { return static_cast<std::int32_t>(Field<std::uint32_t>(a, &ActorState::hitsDealt, 0)); }

		float GetSecondsSinceLastHit(std::monostate, RE::Actor* a)
		{
			const auto s = St(a);
			if (!s || s->lastHit == TimePoint{}) {
				return -1.0f;
			}
			return std::chrono::duration<float>(Clock::now() - s->lastHit).count();
		}

		std::vector<RE::Actor*> GetActorsInCombat(std::monostate) { return Typed<RE::Actor>(RT().ActorCache().ActorsInCombat()); }
		std::vector<RE::Actor*> GetLoadedActors(std::monostate) { return Typed<RE::Actor>(RT().ActorCache().LoadedActors()); }

		bool TrackInventory(std::monostate, RE::TESObjectREFR* ref)
		{
			if (!ref) {
				return false;
			}
			const auto id = ref->GetFormID();
			RT().RunOnMainThread([id] {
				auto& rt = GetRuntime();
				if (auto* world = rt.Services().world) {
					rt.Inventory().Seed(id, world->GetInventory(id));
				}
			});
			return true;
		}

		void UntrackInventory(std::monostate, RE::TESObjectREFR* ref)
		{
			if (ref) {
				RT().Inventory().Untrack(ref->GetFormID());
			}
		}

		std::int32_t GetItemCount(std::monostate, RE::TESObjectREFR* ref, RE::TESForm* item)
		{
			return ref && item ? RT().Inventory().Count(ref->GetFormID(), item->GetFormID()) : -1;
		}

		bool HasKeyword(std::monostate, RE::TESForm* form, RE::BGSKeyword* kw)
		{
			if (!form || !kw) {
				return false;
			}
			// Base-form keyword lists are immutable data, safe to read from VM threads.
			const auto list = RT().KeywordCache().GetOrLoad(form->GetFormID(), [](FormID id) {
				return GetRuntime().Services().world ? GetRuntime().Services().world->GetKeywords(id) : std::vector<FormID>{};
			});
			return std::binary_search(list.begin(), list.end(), kw->GetFormID());
		}

		// ================================================================== Rules

		std::int32_t RegisterRulesJson(std::monostate, Str json, Str origin)
		{
			auto o = S(origin);
			if (o.empty()) {
				o = "papyrus";
			}
			RT().Rules().RemoveByOrigin(o);
			const auto r = RT().LoadRulesJson(S(json), o);
			if (r.added + r.overrode + r.tombstoned + r.shadowed == 0 && !r.errors.empty()) {
				return -1;
			}
			return static_cast<std::int32_t>(r.added + r.overrode + r.tombstoned);
		}

		std::int32_t RemoveRulesByOrigin(std::monostate, Str origin) { return static_cast<std::int32_t>(RT().Rules().RemoveByOrigin(S(origin))); }

		std::int32_t ReloadRuleFiles(std::monostate)
		{
			const auto r = RT().ReloadRuleFiles();
			log::info("Papyrus: rule files reloaded: {}", r.Summary());
			return static_cast<std::int32_t>(r.added + r.overrode);
		}

		bool EvaluateRules(std::monostate, Str domain, RE::TESForm* subject, RE::TESForm* other)
		{
			auto d = S(domain);
			if (d.empty()) {
				return false;
			}
			RT().RunOnMainThread([d = std::move(d), s = Id(subject), o = Id(other)] { GetRuntime().EvaluateRulesNow(d, s, o, true); });
			return true;
		}

		void RegisterForRuleCallbacks(std::monostate, Obj receiver, Str domain) { RT().RegisterRuleCallback(ReceiverOf(receiver), S(domain)); }
		void UnregisterForRuleCallbacks(std::monostate, Obj receiver, Str domain) { RT().UnregisterRuleCallback(ReceiverOf(receiver), S(domain)); }
		std::int32_t GetRuleCount(std::monostate) { return static_cast<std::int32_t>(RT().Rules().Count()); }

		bool HasRule(std::monostate, Str id)
		{
			const auto r = RT().Rules().Find(S(id));
			return r && !r->disabled;
		}
	}

	void LaunchSelfTest()
	{
		RunSelfTest(GetRuntime(), HostChecks(), [](const SelfTestReport& r) {
			const auto summary = r.Summary() + (r.AllPassed() ? "" : " - see RuntimeFramework.log");
			RE::SendHUDMessage::ShowHUDMessage(summary.c_str(), nullptr, false, false);
		});
	}

	bool Bind(VM* vm)
	{
		if (!vm) {
			return false;
		}
#define RFF_BIND(script, name, fn) vm->BindNativeMethod(std::string_view(script), std::string_view(name), fn, true)

		RFF_BIND("RFF:Runtime", "GetVersion", GetVersion);
		RFF_BIND("RFF:Runtime", "GetApiVersion", GetApiVersion);
		RFF_BIND("RFF:Runtime", "IsReady", IsReady);
		RFF_BIND("RFF:Runtime", "RegisterForEvent", RegisterForEvent);
		RFF_BIND("RFF:Runtime", "RegisterForEventFiltered", RegisterForEventFiltered);
		RFF_BIND("RFF:Runtime", "RegisterForNamedEvent", RegisterForNamedEvent);
		RFF_BIND("RFF:Runtime", "UnregisterForEvent", UnregisterForEvent);
		RFF_BIND("RFF:Runtime", "UnregisterForNamedEvent", UnregisterForNamedEvent);
		RFF_BIND("RFF:Runtime", "UnregisterForAllEvents", UnregisterForAllEvents);
		RFF_BIND("RFF:Runtime", "PostEvent", PostEvent);
		RFF_BIND("RFF:Runtime", "GetAuxFloat", GetAuxFloat);
		RFF_BIND("RFF:Runtime", "GetAuxInt", GetAuxInt);
		RFF_BIND("RFF:Runtime", "GetAuxForm", GetAuxForm);
		RFF_BIND("RFF:Runtime", "GetAuxString", GetAuxString);
		RFF_BIND("RFF:Runtime", "StartRuntimeTimer", StartRuntimeTimer);
		RFF_BIND("RFF:Runtime", "StartRuntimePeriodicTimer", StartRuntimePeriodicTimer);
		RFF_BIND("RFF:Runtime", "CancelRuntimeTimer", CancelRuntimeTimer);
		RFF_BIND("RFF:Runtime", "CancelAllRuntimeTimers", CancelAllRuntimeTimers);
		RFF_BIND("RFF:Runtime", "WatchActorValue", WatchActorValueNative);
		RFF_BIND("RFF:Runtime", "UnwatchActorValue", UnwatchActorValueNative);
		RFF_BIND("RFF:Runtime", "WatchGlobal", WatchGlobalNative);
		RFF_BIND("RFF:Runtime", "UnwatchGlobal", UnwatchGlobalNative);
		RFF_BIND("RFF:Runtime", "WatchQuest", WatchQuestNative);
		RFF_BIND("RFF:Runtime", "UnwatchQuest", UnwatchQuestNative);
		RFF_BIND("RFF:Runtime", "RunSelfTest", RunSelfTestNative);
		RFF_BIND("RFF:Runtime", "GetLoadLevel", GetLoadLevel);
		RFF_BIND("RFF:Runtime", "GetDiagnostics", GetDiagnostics);
		RFF_BIND("RFF:Runtime", "GetPapyrusReport", GetPapyrusReport);
		RFF_BIND("RFF:Runtime", "SetRunawayThrottleMode", SetRunawayThrottleMode);
		RFF_BIND("RFF:Runtime", "GetVMSuspendedStacks", GetVMSuspendedStacks);
		RFF_BIND("RFF:Runtime", "GetVMRunningStacks", GetVMRunningStacks);
		RFF_BIND("RFF:Runtime", "GetStackDumpCount", GetStackDumpCount);
		RFF_BIND("RFF:Runtime", "GetVMLoadLevel", GetVMLoadLevel);
		RFF_BIND("RFF:Runtime", "GetEventStormSeconds", GetEventStormSeconds);
		RFF_BIND("RFF:Runtime", "DumpDiagnostics", DumpDiagnostics);

		RFF_BIND("RFF:Tasks", "ScanActors", ScanActors);
		RFF_BIND("RFF:Tasks", "FilterByKeyword", FilterByKeyword);
		RFF_BIND("RFF:Tasks", "EvaluateRulesAsync", EvaluateRulesAsync);
		RFF_BIND("RFF:Tasks", "Cancel", CancelTask);
		RFF_BIND("RFF:Tasks", "GetResultCount", GetResultCount);
		RFF_BIND("RFF:Tasks", "GetResultForm", GetResultForm);
		RFF_BIND("RFF:Tasks", "GetResultForms", GetResultForms);
		RFF_BIND("RFF:Tasks", "GetResultInt", GetResultInt);
		RFF_BIND("RFF:Tasks", "GetResultFloat", GetResultFloat);
		RFF_BIND("RFF:Tasks", "GetResultString", GetResultString);
		RFF_BIND("RFF:Tasks", "ReleaseResult", ReleaseResult);

		RFF_BIND("RFF:Data", "MapSetInt", MapSetInt);
		RFF_BIND("RFF:Data", "MapSetFloat", MapSetFloat);
		RFF_BIND("RFF:Data", "MapSetString", MapSetString);
		RFF_BIND("RFF:Data", "MapSetForm", MapSetForm);
		RFF_BIND("RFF:Data", "MapGetInt", MapGetInt);
		RFF_BIND("RFF:Data", "MapGetFloat", MapGetFloat);
		RFF_BIND("RFF:Data", "MapGetString", MapGetString);
		RFF_BIND("RFF:Data", "MapGetForm", MapGetForm);
		RFF_BIND("RFF:Data", "MapAddInt", MapAddInt);
		RFF_BIND("RFF:Data", "MapAddFloat", MapAddFloat);
		RFF_BIND("RFF:Data", "MapHasKey", MapHasKey);
		RFF_BIND("RFF:Data", "MapRemoveKey", MapRemoveKey);
		RFF_BIND("RFF:Data", "MapKeys", MapKeys);
		RFF_BIND("RFF:Data", "SetAddForm", SetAddForm);
		RFF_BIND("RFF:Data", "SetAddInt", SetAddInt);
		RFF_BIND("RFF:Data", "SetAddString", SetAddString);
		RFF_BIND("RFF:Data", "SetHasForm", SetHasForm);
		RFF_BIND("RFF:Data", "SetHasInt", SetHasInt);
		RFF_BIND("RFF:Data", "SetHasString", SetHasString);
		RFF_BIND("RFF:Data", "SetRemoveForm", SetRemoveForm);
		RFF_BIND("RFF:Data", "SetRemoveInt", SetRemoveInt);
		RFF_BIND("RFF:Data", "SetRemoveString", SetRemoveString);
		RFF_BIND("RFF:Data", "ListAddForm", ListAddForm);
		RFF_BIND("RFF:Data", "ListAddInt", ListAddInt);
		RFF_BIND("RFF:Data", "ListAddFloat", ListAddFloat);
		RFF_BIND("RFF:Data", "ListAddString", ListAddString);
		RFF_BIND("RFF:Data", "ListGetForm", ListGetForm);
		RFF_BIND("RFF:Data", "ListGetInt", ListGetInt);
		RFF_BIND("RFF:Data", "ListGetFloat", ListGetFloat);
		RFF_BIND("RFF:Data", "ListGetString", ListGetString);
		RFF_BIND("RFF:Data", "ListSetForm", ListSetForm);
		RFF_BIND("RFF:Data", "ListSetInt", ListSetInt);
		RFF_BIND("RFF:Data", "ListRemoveAt", ListRemoveAt);
		RFF_BIND("RFF:Data", "ListFindForm", ListFindForm);
		RFF_BIND("RFF:Data", "ListFindInt", ListFindInt);
		RFF_BIND("RFF:Data", "QueuePushForm", QueuePushForm);
		RFF_BIND("RFF:Data", "QueuePushInt", QueuePushInt);
		RFF_BIND("RFF:Data", "QueuePushString", QueuePushString);
		RFF_BIND("RFF:Data", "QueuePopForm", QueuePopForm);
		RFF_BIND("RFF:Data", "QueuePopInt", QueuePopInt);
		RFF_BIND("RFF:Data", "QueuePopString", QueuePopString);
		RFF_BIND("RFF:Data", "QueuePeekForm", QueuePeekForm);
		RFF_BIND("RFF:Data", "Count", Count);
		RFF_BIND("RFF:Data", "Exists", Exists);
		RFF_BIND("RFF:Data", "ToFormArray", ToFormArray);
		RFF_BIND("RFF:Data", "Clear", Clear);
		RFF_BIND("RFF:Data", "Delete", Delete);
		RFF_BIND("RFF:Data", "DeleteNamespace", DeleteNamespace);
		RFF_BIND("RFF:Data", "SetTransient", SetTransient);
		RFF_BIND("RFF:Data", "ContainerNames", ContainerNames);

		RFF_BIND("RFF:Cache", "IsKnown", IsKnown);
		RFF_BIND("RFF:Cache", "IsInCombat", IsInCombat);
		RFF_BIND("RFF:Cache", "GetCombatTarget", GetCombatTarget);
		RFF_BIND("RFF:Cache", "GetLastAttacker", GetLastAttacker);
		RFF_BIND("RFF:Cache", "GetLastWeapon", GetLastWeapon);
		RFF_BIND("RFF:Cache", "GetKiller", GetKiller);
		RFF_BIND("RFF:Cache", "GetDamageTaken", GetDamageTaken);
		RFF_BIND("RFF:Cache", "GetHitsTaken", GetHitsTaken);
		RFF_BIND("RFF:Cache", "GetHitsDealt", GetHitsDealt);
		RFF_BIND("RFF:Cache", "GetSecondsSinceLastHit", GetSecondsSinceLastHit);
		RFF_BIND("RFF:Cache", "GetActorsInCombat", GetActorsInCombat);
		RFF_BIND("RFF:Cache", "GetLoadedActors", GetLoadedActors);
		RFF_BIND("RFF:Cache", "TrackInventory", TrackInventory);
		RFF_BIND("RFF:Cache", "UntrackInventory", UntrackInventory);
		RFF_BIND("RFF:Cache", "GetItemCount", GetItemCount);
		RFF_BIND("RFF:Cache", "HasKeyword", HasKeyword);

		RFF_BIND("RFF:Rules", "RegisterRulesJson", RegisterRulesJson);
		RFF_BIND("RFF:Rules", "RemoveRulesByOrigin", RemoveRulesByOrigin);
		RFF_BIND("RFF:Rules", "ReloadRuleFiles", ReloadRuleFiles);
		RFF_BIND("RFF:Rules", "EvaluateRules", EvaluateRules);
		RFF_BIND("RFF:Rules", "RegisterForRuleCallbacks", RegisterForRuleCallbacks);
		RFF_BIND("RFF:Rules", "UnregisterForRuleCallbacks", UnregisterForRuleCallbacks);
		RFF_BIND("RFF:Rules", "GetRuleCount", GetRuleCount);
		RFF_BIND("RFF:Rules", "HasRule", HasRule);
#undef RFF_BIND

		log::info("Papyrus: native functions bound");
		return true;
	}
}
