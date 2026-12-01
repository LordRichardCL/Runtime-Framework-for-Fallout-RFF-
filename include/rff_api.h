/*
 * Runtime Framework for Fallout (RFF) — native C API, version 1.
 *
 * For other F4SE plugins (e.g. the Multiplexer). Header-only consumer side:
 * copy this file into your project; no link dependency on RFF is required.
 *
 * How to obtain the interface:
 *   In your F4SE message listener for "RuntimeFramework", handle message type
 *   RFF_MESSAGE_INTERFACE. Its data pointer is `const RFF_API_V1*`.
 *   Register the listener during F4SEPlugin_Load:
 *       messaging->RegisterListener(handle, "RuntimeFramework", OnRFFMessage);
 *   RFF broadcasts the interface after kPostPostLoad.
 *
 * Threading: every function is thread-safe unless noted. Callbacks run on the
 * thread stated in their comment and must not block.
 *
 * ABI rules: the struct only grows. Check `size` before using fields appended
 * after the version you compiled against.
 */
#ifndef RFF_API_H
#define RFF_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RFF_MESSAGE_INTERFACE 0x52464631u /* 'RFF1' */
#define RFF_API_VERSION 1

typedef uint32_t RFF_FormID;
typedef int32_t RFF_TaskId;

typedef enum RFF_EventType
{
	RFF_EVENT_HIT = 0,
	RFF_EVENT_DEATH,
	RFF_EVENT_ENTER_COMBAT,
	RFF_EVENT_LEAVE_COMBAT,
	RFF_EVENT_ITEM_ADDED,
	RFF_EVENT_ITEM_REMOVED,
	RFF_EVENT_EQUIP,
	RFF_EVENT_UNEQUIP,
	RFF_EVENT_ACTOR_CREATED,
	RFF_EVENT_ACTOR_LOADED,
	RFF_EVENT_ACTOR_UNLOADED,
	RFF_EVENT_ACTOR_VALUE_CHANGE,
	RFF_EVENT_CELL_ENTER,
	RFF_EVENT_CELL_LEAVE,
	RFF_EVENT_LOCATION_CHANGE,
	RFF_EVENT_WEATHER_CHANGE,
	RFF_EVENT_QUEST_STAGE_SET,
	RFF_EVENT_GLOBAL_CHANGED,
	RFF_EVENT_CUSTOM,
	/* added in runtime 0.6 (API v1, additive) */
	RFF_EVENT_ACTIVATE,
	RFF_EVENT_MAGIC_EFFECT_APPLY,
	RFF_EVENT_FURNITURE_ENTER,
	RFF_EVENT_FURNITURE_EXIT,
	RFF_EVENT_SNEAK_START,
	RFF_EVENT_FORM_DELETED
} RFF_EventType;

typedef struct RFF_Event
{
	uint32_t type; /* RFF_EventType */
	RFF_FormID source;
	RFF_FormID target;
	RFF_FormID object;
	float value;
	int32_t count;
	uint32_t merged;    /* >1 when coalesced */
	const char* custom; /* custom event name, NULL otherwise; valid during the callback only */
} RFF_Event;

/* Native observer: runs on the RFF dispatcher thread for every event. Keep it fast. */
typedef void (*RFF_ObserverFn)(const RFF_Event* event, void* user);

/* Async work: runs on an RFF worker thread. */
typedef void (*RFF_TaskFn)(RFF_TaskId id, void* user);

/* Rule action: runs on the game main thread. Return non-zero on success. */
typedef struct RFF_ActionCall
{
	const char* ruleId;
	const char* actionName;
	RFF_FormID subject;
	RFF_FormID target;
	const void* opaque; /* pass to the param getters below */
} RFF_ActionCall;
typedef int (*RFF_ActionFn)(const RFF_ActionCall* call, void* user);

typedef struct RFF_API_V1
{
	uint32_t size;        /* sizeof(RFF_API_V1) as built by RFF */
	uint32_t apiVersion;  /* RFF_API_VERSION */
	int32_t runtimeVersion; /* MMmmpp */

	/* ---- events ---- */
	int (*PublishEvent)(uint32_t type, RFF_FormID source, RFF_FormID target, RFF_FormID object, float value, int32_t count);
	int (*PublishCustomEvent)(const char* name, RFF_FormID source, RFF_FormID target, RFF_FormID object, float value, int32_t count);
	uint32_t (*AddObserver)(RFF_ObserverFn fn, void* user); /* returns observer id */
	void (*RemoveObserver)(uint32_t id);

	/* ---- tasks ---- */
	RFF_TaskId (*SubmitTask)(RFF_TaskFn fn, void* user, int priority /* 0 high, 1 normal, 2 low */);
	RFF_TaskId (*ScheduleTask)(RFF_TaskFn fn, void* user, uint32_t delayMs, uint32_t periodMs /* 0 = one-shot */);
	int (*CancelTask)(RFF_TaskId id);

	/* ---- rules ---- */
	/* Loads rules from a JSON document. `origin` identifies the source for reloads;
	   `plugin` attributes rules for load-order-aware overrides (may be NULL).
	   Returns the number of rules accepted, or -1 on parse error. */
	int32_t (*LoadRulesJson)(const char* json, const char* origin, const char* plugin);
	int32_t (*RemoveRulesByOrigin)(const char* origin);
	int (*RegisterAction)(const char* name, RFF_ActionFn fn, void* user);
	/* Parameter getters for use inside an RFF_ActionFn. */
	int32_t (*ActionParamInt)(const void* opaque, const char* key, int32_t def);
	float (*ActionParamFloat)(const void* opaque, const char* key, float def);
	RFF_FormID (*ActionParamForm)(const void* opaque, const char* key, RFF_FormID def);
	/* Copies a string param into buf (always NUL-terminated); returns full length. */
	uint32_t (*ActionParamString)(const void* opaque, const char* key, char* buf, uint32_t bufSize);

	/* ---- data layer (namespace, container, key) ---- */
	void (*MapSetInt)(const char* ns, const char* name, const char* key, int32_t v);
	void (*MapSetFloat)(const char* ns, const char* name, const char* key, float v);
	void (*MapSetForm)(const char* ns, const char* name, const char* key, RFF_FormID v);
	void (*MapSetString)(const char* ns, const char* name, const char* key, const char* v);
	int32_t (*MapGetInt)(const char* ns, const char* name, const char* key, int32_t def);
	float (*MapGetFloat)(const char* ns, const char* name, const char* key, float def);
	RFF_FormID (*MapGetForm)(const char* ns, const char* name, const char* key, RFF_FormID def);
	int (*SetAddForm)(const char* ns, const char* name, RFF_FormID v);
	int (*SetHasForm)(const char* ns, const char* name, RFF_FormID v);

	/* ---- caches ---- */
	int (*IsActorInCombat)(RFF_FormID actor); /* -1 unknown */
	RFF_FormID (*GetLastAttacker)(RFF_FormID actor);
} RFF_API_V1;

#ifdef __cplusplus
}
#endif

#endif /* RFF_API_H */
