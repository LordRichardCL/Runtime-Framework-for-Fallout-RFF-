// Implementation of the C API in rff_api.h on top of the Runtime façade.

#include "rff/CApi.h"

#include <atomic>
#include <cstring>

#include "rff/Log.h"
#include "rff/Runtime.h"

namespace rff
{
	namespace
	{
		std::atomic<Runtime*> g_runtime{ nullptr };

		Runtime* RT() { return g_runtime.load(std::memory_order_acquire); }

		std::string_view S(const char* s) { return s ? std::string_view(s) : std::string_view(); }

		struct ActionOpaque
		{
			const RuleActionContext* ctx;
		};

		// ---- events
		int PublishEvent(uint32_t type, RFF_FormID source, RFF_FormID target, RFF_FormID object, float value, int32_t count)
		{
			auto* rt = RT();
			if (!rt || type >= static_cast<uint32_t>(EventType::kCount) || type == static_cast<uint32_t>(EventType::Custom)) {
				return 0;
			}
			Event e;
			e.type = static_cast<EventType>(type);
			e.source = source;
			e.target = target;
			e.object = object;
			e.value = value;
			e.count = count;
			return rt->Events().Publish(e) ? 1 : 0;
		}

		int PublishCustomEvent(const char* name, RFF_FormID source, RFF_FormID target, RFF_FormID object, float value, int32_t count)
		{
			auto* rt = RT();
			return rt && name && rt->PostCustomEvent(name, source, target, object, value, count) ? 1 : 0;
		}

		uint32_t AddObserver(RFF_ObserverFn fn, void* user)
		{
			auto* rt = RT();
			if (!rt || !fn) {
				return 0;
			}
			return rt->Events().AddObserver([rt, fn, user](const Event& e) {
				std::string custom = e.type == EventType::Custom ? rt->Events().CustomName(e.custom) : std::string();
				RFF_Event ce{ static_cast<uint32_t>(e.type), e.source, e.target, e.object, e.value, e.count, e.merged,
					custom.empty() ? nullptr : custom.c_str() };
				fn(&ce, user);
			});
		}

		void RemoveObserver(uint32_t id)
		{
			if (auto* rt = RT()) {
				rt->Events().RemoveObserver(id);
			}
		}

		// ---- tasks
		RFF_TaskId SubmitTask(RFF_TaskFn fn, void* user, int priority)
		{
			auto* rt = RT();
			if (!rt || !fn) {
				return 0;
			}
			const auto prio = static_cast<TaskPriority>(std::clamp(priority, 0, 2));
			return rt->Tasks().Submit([fn, user](TaskContext& ctx) { fn(ctx.Id(), user); }, prio);
		}

		RFF_TaskId ScheduleTask(RFF_TaskFn fn, void* user, uint32_t delayMs, uint32_t periodMs)
		{
			auto* rt = RT();
			if (!rt || !fn) {
				return 0;
			}
			auto body = [fn, user](TaskContext& ctx) { fn(ctx.Id(), user); };
			if (periodMs > 0) {
				return rt->Tasks().SchedulePeriodic(std::chrono::milliseconds(periodMs), body, TaskPriority::Normal,
					std::chrono::milliseconds(delayMs));
			}
			return rt->Tasks().Schedule(std::chrono::milliseconds(delayMs), body);
		}

		int CancelTask(RFF_TaskId id)
		{
			auto* rt = RT();
			return rt && rt->Tasks().Cancel(id) ? 1 : 0;
		}

		// ---- rules
		int32_t LoadRulesJson(const char* json, const char* origin, const char* plugin)
		{
			auto* rt = RT();
			if (!rt || !json) {
				return -1;
			}
			const auto originName = origin ? std::string(origin) : std::string("api");
			rt->Rules().RemoveByOrigin(originName);
			const auto r = rt->LoadRulesJson(json, originName, S(plugin));
			if (r.added + r.overrode + r.tombstoned + r.shadowed == 0 && !r.errors.empty()) {
				return -1;
			}
			return static_cast<int32_t>(r.added + r.overrode + r.tombstoned);
		}

		int32_t RemoveRulesByOrigin(const char* origin)
		{
			auto* rt = RT();
			return rt && origin ? static_cast<int32_t>(rt->Rules().RemoveByOrigin(origin)) : 0;
		}

		int RegisterAction(const char* name, RFF_ActionFn fn, void* user)
		{
			auto* rt = RT();
			if (!rt || !name || !fn) {
				return 0;
			}
			rt->Actions().Register(name, [fn, user](const RuleActionContext& ctx) {
				ActionOpaque op{ &ctx };
				RFF_ActionCall call{ ctx.rule.id.c_str(), ctx.action.name.c_str(), ctx.subject, ctx.target, &op };
				return fn(&call, user) != 0;
			});
			return 1;
		}

		Value Param(const void* opaque, const char* key)
		{
			if (!opaque || !key) {
				return {};
			}
			const auto* ctx = static_cast<const ActionOpaque*>(opaque)->ctx;
			return ctx->action.Param(key, ctx->facts);
		}

		int32_t ActionParamInt(const void* o, const char* key, int32_t def)
		{
			const auto v = Param(o, key);
			return v.IsNone() ? def : v.AsInt(def);
		}

		float ActionParamFloat(const void* o, const char* key, float def)
		{
			const auto v = Param(o, key);
			return v.IsNone() ? def : v.AsFloat(def);
		}

		RFF_FormID ActionParamForm(const void* o, const char* key, RFF_FormID def)
		{
			const auto v = Param(o, key);
			return v.IsNone() ? def : v.AsForm(def);
		}

		uint32_t ActionParamString(const void* o, const char* key, char* buf, uint32_t bufSize)
		{
			const auto s = Param(o, key).AsString();
			if (buf && bufSize) {
				const auto n = std::min<std::size_t>(s.size(), bufSize - 1);
				std::memcpy(buf, s.data(), n);
				buf[n] = '\0';
			}
			return static_cast<uint32_t>(s.size());
		}

		// ---- data
		void MapSetInt(const char* ns, const char* n, const char* k, int32_t v)
		{
			if (auto* rt = RT()) {
				rt->Data().MapSet(S(ns), S(n), S(k), Value(v));
			}
		}
		void MapSetFloat(const char* ns, const char* n, const char* k, float v)
		{
			if (auto* rt = RT()) {
				rt->Data().MapSet(S(ns), S(n), S(k), Value(v));
			}
		}
		void MapSetForm(const char* ns, const char* n, const char* k, RFF_FormID v)
		{
			if (auto* rt = RT()) {
				rt->Data().MapSet(S(ns), S(n), S(k), Value(FormRef{ v }));
			}
		}
		void MapSetString(const char* ns, const char* n, const char* k, const char* v)
		{
			if (auto* rt = RT()) {
				rt->Data().MapSet(S(ns), S(n), S(k), Value(S(v)));
			}
		}
		int32_t MapGetInt(const char* ns, const char* n, const char* k, int32_t def)
		{
			auto* rt = RT();
			return rt ? rt->Data().MapGet(S(ns), S(n), S(k), Value(def)).AsInt(def) : def;
		}
		float MapGetFloat(const char* ns, const char* n, const char* k, float def)
		{
			auto* rt = RT();
			return rt ? rt->Data().MapGet(S(ns), S(n), S(k), Value(def)).AsFloat(def) : def;
		}
		RFF_FormID MapGetForm(const char* ns, const char* n, const char* k, RFF_FormID def)
		{
			auto* rt = RT();
			return rt ? rt->Data().MapGet(S(ns), S(n), S(k), Value(FormRef{ def })).AsForm(def) : def;
		}
		int SetAddForm(const char* ns, const char* n, RFF_FormID v)
		{
			auto* rt = RT();
			return rt && rt->Data().SetAdd(S(ns), S(n), Value(FormRef{ v })) ? 1 : 0;
		}
		int SetHasForm(const char* ns, const char* n, RFF_FormID v)
		{
			auto* rt = RT();
			return rt && rt->Data().SetHas(S(ns), S(n), Value(FormRef{ v })) ? 1 : 0;
		}

		// ---- caches
		int IsActorInCombat(RFF_FormID actor)
		{
			auto* rt = RT();
			if (!rt) {
				return -1;
			}
			const auto s = rt->ActorCache().Get(actor);
			return s ? (s->inCombat ? 1 : 0) : -1;
		}
		RFF_FormID GetLastAttacker(RFF_FormID actor)
		{
			auto* rt = RT();
			if (!rt) {
				return 0;
			}
			const auto s = rt->ActorCache().Get(actor);
			return s ? s->lastAttacker : 0;
		}

		const RFF_API_V1 g_api{
			sizeof(RFF_API_V1),
			RFF_API_VERSION,
			kVersionInt,
			&PublishEvent,
			&PublishCustomEvent,
			&AddObserver,
			&RemoveObserver,
			&SubmitTask,
			&ScheduleTask,
			&CancelTask,
			&LoadRulesJson,
			&RemoveRulesByOrigin,
			&RegisterAction,
			&ActionParamInt,
			&ActionParamFloat,
			&ActionParamForm,
			&ActionParamString,
			&MapSetInt,
			&MapSetFloat,
			&MapSetForm,
			&MapSetString,
			&MapGetInt,
			&MapGetFloat,
			&MapGetForm,
			&SetAddForm,
			&SetHasForm,
			&IsActorInCombat,
			&GetLastAttacker,
		};
	}

	void SetApiRuntime(Runtime* runtime) noexcept { g_runtime.store(runtime, std::memory_order_release); }

	const RFF_API_V1* GetApi() noexcept { return &g_api; }
}
