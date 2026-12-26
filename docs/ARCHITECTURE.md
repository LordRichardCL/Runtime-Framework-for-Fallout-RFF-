# Architecture

RFF is a **parallel runtime**. Engine events and Papyrus requests enter it, it does its work on its own threads, and it hands results back to Papyrus on the main thread at a rate the game can absorb. It never runs Papyrus code itself and never blocks the VM.

## Layers

```
┌──────────────────────────────────────────────────────────────────────────┐
│ Papyrus API scripts  RFF:Runtime  RFF:Tasks  RFF:Data  RFF:Cache  RFF:Rules│
├──────────────────────────────────────────────────────────────────────────┤
│ F4SE adapter (src/f4se) — the only engine-specific code                    │
│   Plugin.cpp     entry points, lifecycle, co-save, C API broadcast         │
│   EventSinks.cpp BSTEventSink<T> → rff::Event                              │
│   Pollers.cpp    combat state, weather, location, watched AVs/globals/quests│
│   Compat.h       dual-runtime wrappers for OG-only library accessors       │
│   Platform.cpp   IPapyrusSink, IMainThreadScheduler, IFormResolver,        │
│                  IWorldProvider implementations                            │
│   GameActions    AddItem, RemoveItem, Mod/SetActorValue, SetGlobal, Notify │
│   Papyrus.cpp    native bindings                                           │
├──────────────────────────────────────────────────────────────────────────┤
│ Core (include/rff, src/core) — engine-agnostic, unit-tested                │
│   Runtime (façade)  EventBus  TaskManager  DataStore  Caches  RuleEngine   │
│   Safety (TokenBucket, BackpressureMonitor, Profiler)  Config  Log  C API  │
└──────────────────────────────────────────────────────────────────────────┘
```

The core uses only 32-bit FormIDs, 64-bit VM handles and the interfaces in `Platform.h`. That is what lets every algorithm below be tested without the game, and it keeps the code that must change for a new game version small and in one place.

## Threads

| Thread | Owner | Does |
|---|---|---|
| Hook threads | engine | Event sinks copy IDs into an `Event` POD and `Publish` it (~45 ns). |
| Dispatcher | `EventBus` | Drains the queue, runs observers, coalesces, fans out, applies rate limits. |
| Workers (N) | `TaskManager` | Async jobs, timers, periodic maintenance. N = hardware threads − 2, from 1 to 8. |
| Timer | `TaskManager` | Moves due delayed or periodic tasks to the ready queue. |
| Main thread | engine | `Runtime::Pump()`, posted through the F4SE task interface: Papyrus delivery, world snapshots, rule actions. |
| VM threads | engine | Papyrus natives call into the façade. Everything they touch is thread-safe. |

**Rule of thumb:** game objects are read or written only on the main thread. The exceptions are immutable base-form data such as keyword lists. Workers operate on snapshots.

## Event flow and its guarantees

```
Publish ─► EventQueue (bounded ring, sequence numbers assigned under lock)
        ─► dispatcher: observers (ActorStateCache, InventoryCache, rule triggers)
        ─► pending list (coalescing index; bounded by iBacklogCapacity)
        ─► fan-out: per-subscription filter + token bucket ─► outbound deliveries
        ─► main-thread pump: budget = iMaxDeliveriesPerPump × load scale ─► IPapyrusSink
```

- **Ordered.** Sequence numbers are assigned under the queue lock, and the pending list, the outbound queue and the pump are all FIFO, so any receiver sees events in publish order. A coalesced event is delivered at the position of its *first* occurrence and carries the summed value/count plus `merged`.
- **No silent drops.** Every event ends in exactly one counted bucket: delivered, coalesced, throttled (rate limit), dropped (queue or backlog full, logged at most once per second), or no-subscribers. `RFF:Runtime.GetDiagnostics()` shows them per type.
- **Throttling and batching.** Each subscription has a token bucket (`fSubscriberRate`/`fSubscriberBurst`). The pump releases at most a fixed budget per frame. Fan-out stops when the outbound buffer holds two pumps' worth, so a backlog waits in the pending list, where bursts can still be coalesced, instead of piling up as per-receiver copies.
- **Backpressure.** When the dispatcher has work it posts one pump task, and the pump measures how long that task waited for the main thread. That latency (EWMA, with hysteresis) sets the load level to Normal, Elevated or Critical, which scales the per-frame budget to 100%, 40% or 10%. The measure is the same on every game version and needs no hooks into VM internals.
- **Isolation.** A receiver whose object was deleted is removed. A receiver that is not bound right now (an unloaded reference) is skipped, which is not a failure. A receiver that keeps failing is quarantined after `iQuarantineAfterFailures`. Because the budget is fixed, one receiver can't stall the others.
- **Receivers** are identified by *(VM handle, script name)*. Several scripts on one object are independent, and the VM needs the script name to route `OnRuntimeEvent`. Script names are interned at runtime and persisted by name.

## Async tasks

`TaskManager` is a priority thread pool (High/Normal/Low, FIFO within a priority) plus a timer thread for delayed and periodic work. Periodic tasks never overlap themselves: if a run is still executing when the next one is due, that tick is skipped and counted. Exceptions are caught, logged and counted. Cancellation is cooperative (`TaskContext::Cancelled()`).

A Papyrus-facing job runs in three hops:

1. **Main thread:** capture a snapshot (`IWorldProvider::CaptureLoadedActors`, keyword lists, and so on). This is one native pass, which costs far less than the equivalent Papyrus loop.
2. **Worker:** filter, sort, evaluate.
3. **Pump:** put the result in the `ResultStore` and deliver `OnRuntimeTaskComplete(taskId, resultHandle)`.

Results expire after `iResultTtlSeconds` if they are never released.

## Data and caches

- `DataStore`: containers keyed by `(namespace, name)`, each with its own shared mutex. Keys and string values are case-insensitive, matching Papyrus. Forms are stored as `FormRef`, so an int is never mistaken for a form. On load, FormIDs are remapped through F4SE. Elements whose plugin was removed are dropped, never kept as dangling IDs.
- `ActorStateCache`: combat and lifecycle state, kept current by bus observers. It is bounded, and unloaded actors that aren't in combat are evicted first.
- `InventoryCache`: seeded once from the game, then updated from `ItemAdded`/`ItemRemoved` events.
- `FormListCache`: immutable per-base-form lists (keywords), loaded lazily and safe to read on any thread.

## Rules

A rule is `{ id, domain | trigger, priority, exclusive, plugin, when, then }`. See [RULES.md](RULES.md).

- **Merging:** rules are keyed by id. The definition from the later-loading plugin wins, and on a tie the later registration wins. `"disabled": true` is a tombstone. Rules from plugins that aren't loaded are skipped. All of this happens at runtime, so two mods never fight over an ESP record.
- **Evaluation** runs lock-free against an immutable index snapshot (copy-on-write), so it is safe on workers. **Actions** run on the main thread through the `ActionRegistry`. The core registers `SetData`, `AddData`, `AddToSet`, `PostEvent`, `Log` and `Callback`. The adapter adds `AddItem`, `RemoveItem`, `ModActorValue`, `SetActorValue`, `SetGlobal` and `Notify`. Native plugins can register more through the C API.
- **Triggers:** a rule with `"trigger": "Death"` is evaluated automatically when that event fires. The dispatcher observer checks an atomic per-type flag, so events with no trigger rules cost nothing. Trigger evaluation is rate-limited per event type, then facts are gathered and actions run on the main thread.

## Persistence

Three co-save records, all versioned:

| Record | Holds |
|---|---|
| `SUBS` | Event subscriptions: handle, script name, type by name, filters, owner |
| `DATA` | Non-transient containers |
| `RCBK` | Rule callback receivers |

Handles and FormIDs are remapped on load, so load-order changes and removed plugins are handled. Timers and watches are intentionally *not* saved: after loading, the runtime posts the named event `RFF_GameLoaded` so scripts can re-arm them in one place.

## Compatibility stance

- By default, no engine code is patched and no VM internals are hooked. The one exception is opt-in: `sAnimationCoalescing` replaces one vtable pointer (1.10.163 only, see [STABILIZATION.md](STABILIZATION.md)). Everything goes through public F4SE interfaces and CommonLibF4 types, so the plugin coexists with Buffout 4, PapyrusUtil-style libraries, MCM and anything else that does the same.
- One DLL serves both the 1.10.163 runtime (the "OG" version that downgraders restore, loaded through `F4SEPlugin_Query`) and Next-Gen 1.10.984+ (loaded through `F4SEPlugin_Version`). [alandtse/CommonLibF4](https://github.com/alandtse/CommonLibF4) resolves every engine address per runtime from the Address Library. The few upstream accessors that only carry an OG address are wrapped in `src/f4se/Compat.h`.
- Combat-state changes and quest stages are sampled on the main thread (10×/s, a few microseconds) rather than taken from engine events. That library has no usable dual-runtime event source for them, and sampling needs no hooks.
- Older hardware is respected: worker count scales down to one, all buffers are bounded, and the per-frame budget shrinks automatically when the main thread is struggling.
