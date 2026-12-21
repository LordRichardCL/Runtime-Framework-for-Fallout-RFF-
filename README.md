# Runtime Framework for Fallout 4 (RFF)

A parallel runtime that sits next to Papyrus and the engine. It does not replace Papyrus; it adds:

- **reliable, ordered events**, delivered to any script with one registration call and no cloak spells or polling;
- **async native work**: actor scans, filtering, rule evaluation and real-time timers, run on worker threads;
- **fast shared native data**: maps, sets, lists and queues, thread-safe and saved in the co-save;
- **data-driven rules**: JSON/CSV "when → then" rules, merged at runtime in load order, with no ESP conflicts;
- **a safety net**: rate limits, backpressure, coalescing and quarantine, so one bad script or an event storm cannot flood the VM.

The design comes from the project brief (*Fallout 4 Runtime Extension Framework*): one complete architecture, built in vertical slices. All five slices have a first implementation in this repository.

| Slice | Contents | Status |
|---|---|---|
| 1 | Combat events, event bus, basic async tasks | ✅ core + adapter |
| 2 | Inventory and actor lifecycle events | ✅ core + adapter |
| 3 | Caching and native data structures | ✅ core + adapter |
| 4 | Rule engine, data-driven logic | ✅ core + adapter |
| 5 | Safety net and diagnostics | ✅ core + adapter |

> **Status.** The engine-agnostic **core** (`include/rff`, `src/core`) is covered by 109 unit tests. They pass on GCC and Clang and are clean under AddressSanitizer, UndefinedBehaviorSanitizer and ThreadSanitizer.
>
> The **F4SE adapter** (`src/f4se`) targets [alandtse/CommonLibF4](https://github.com/alandtse/CommonLibF4) (MIT), pinned as a submodule. One DLL supports both **1.10.163 (OG / downgraded)** and **1.10.984+ (Next-Gen)**. Two checks run on every push:
>
> - every adapter file is type-checked against the real library headers (`tools/check_adapter.sh`);
> - CI builds the actual DLL with MSVC.
>
> Every engine function it calls has an address for both runtimes. The adapter has **not yet been run in game**; [docs/TESTING.md](docs/TESTING.md) is the test plan, starting with a one-command self-test.

## For mod authors

```papyrus
Scriptname MyMod:Tracker extends Quest

Event OnQuestInit()
    RFF:Runtime.RegisterForEvent(self, "Death")
    RFF:Runtime.RegisterForEventFiltered(self, "Hit", akTarget = Game.GetPlayer())
EndEvent

; Define as a Function. Called in order, at a rate the game can absorb.
Function OnRuntimeEvent(string asEventType, Form akSource, Form akTarget, Form akObject, \
                        float afValue, int aiCount, int aiAux)
    if asEventType == "Hit"
        RFF:Data.MapAddFloat("MyMod", "Stats", "damageTaken", afValue)
    endif
EndFunction
```

What you get:

| Script | What it's for |
|---|---|
| `RFF:Runtime` | Event registration (24 engine events plus your own named events), real-time timers, watches on actor values, globals and quests, diagnostics, `RunSelfTest` |
| `RFF:Tasks` | `ScanActors`, `FilterByKeyword`, `EvaluateRulesAsync`: the work runs on native threads and the result arrives in `OnRuntimeTaskComplete` |
| `RFF:Data` | Named Map/Set/List/Queue containers shared across scripts and mods, atomic counters, saved with the game |
| `RFF:Cache` | `IsInCombat`, `GetLastAttacker`, `GetActorsInCombat`, `GetItemCount`…, all kept up to date by the event bus |
| `RFF:Rules` | Add rules from Papyrus, evaluate a domain, receive `OnRuntimeRule` callbacks |

**For every mod, with no API adoption:** the opt-in [Papyrus Health Monitor](docs/STABILIZATION.md) (passive stabilization, phase 1). It watches the VM's own statistics and error log, detects stack dumps as they happen, and names the scripts responsible. What it learns is also written to a JSON file for tools ([docs/ANALYSIS.md](docs/ANALYSIS.md)).

- Full event field reference: [docs/EVENTS.md](docs/EVENTS.md)
- Rule format: [docs/RULES.md](docs/RULES.md)
- A complete example script: [`papyrus/Examples/RFFExample_CombatTracker.psc`](papyrus/Examples/RFFExample_CombatTracker.psc)

You don't have to adopt the API. Rules in `Data/F4SE/Plugins/RuntimeFramework/Rules/` add behaviour on their own, with no scripts and no ESP edits:

```json
{ "plugin": "MyMod.esp", "rules": [ {
    "id": "mymod.raider_ammo", "trigger": "Death", "chance": 0.5,
    "when": [ { "fact": "subject.factions", "op": "contains", "value": "Fallout4.esm|0x01CBED" } ],
    "then": [ { "action": "AddItem", "form": "Fallout4.esm|0x01F276", "count": 24 } ]
} ] }
```

## For native plugin authors (e.g. the Multiplexer)

Copy [`include/rff_api.h`](include/rff_api.h); it is a plain C ABI with no link dependency. Listen for F4SE messages from `"RuntimeFramework"`; the `RFF_MESSAGE_INTERFACE` message carries a `const RFF_API_V1*`. With it you can publish events, add native observers, submit tasks, feed rules (`LoadRulesJson` with an origin and a plugin for load-order merging), register new rule actions, and read and write the data layer.

**The Multiplexer is the data brain; RFF is the execution engine.** The Multiplexer merges data and hands RFF finished rules. RFF evaluates them asynchronously, fires them from reliable events and runs their actions on the main thread.

## Architecture in one picture

```
 engine event sinks ──Publish──► EventQueue ──► dispatcher thread ───────────────► outbound
 (hook threads, ~44 ns each)    (bounded,     observers: caches, rule triggers     deliveries
                                 ordered)     coalescing, per-receiver rate limit      │
                                                                                       ▼
 Papyrus natives ──► Runtime façade ──► TaskManager workers ──► results ──► main-thread pump
 (any VM thread)      data / rules / caches                       (budget scaled by measured
                                                                    main-thread latency) ──► Papyrus
```

Details and the reasons behind each choice are in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

Measured core overhead (Release build, `rff_bench`, Linux x64; this is the framework's own cost, not Papyrus):

| Operation | Cost |
|---|---|
| Publish from an engine hook | ~45 ns/event |
| Dispatch + deliver to the sink | ~0.3 µs/event |
| Evaluate a 200-rule domain (2 conditions each) | ~17 µs |
| Data set lookup with 200k elements | ~0.25 µs |

## Trying it in game

1. Download the **`RuntimeFramework-mod`** artifact from the latest CI run, or build it yourself (below).
2. Install it alongside F4SE and Address Library.
3. Load a save. A status label appears in the **top-right of the HUD** (`RFF 0.14.0 | OK | …`, green when healthy). A built-in self-test also runs automatically and reports `N/N passed`.

Every setting, including the indicator's position, colours and contents, is documented in [`config/RuntimeFramework.ini`](config/RuntimeFramework.ini).

[docs/TESTING.md](docs/TESTING.md) has the full checklist.

## Building

Core and tests, on any platform:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
```

```bash
cmake --build build --parallel
```

```bash
ctest --test-dir build --output-on-failure
```

F4SE plugin (Windows, Visual Studio 2022, [vcpkg](https://github.com/microsoft/vcpkg) with `VCPKG_ROOT` set):

```bash
git submodule update --init --recursive
```

```bash
cmake --preset f4se
```

```bash
cmake --build --preset f4se
```

The build stages an installable mod at `build-f4se/dist/Data/`: the DLL and PDB, the INI, the example rules and the Papyrus sources. Compile the `.psc` files with the Creation Kit's Papyrus compiler. `RFF:Bootstrap` goes on an optional start-game-enabled quest in a small ESL.

Type-check the adapter on Linux without MSVC:

```bash
tools/check_adapter.sh
```

## Repository layout

```
include/rff/        core public headers (engine-agnostic)
include/rff_api.h   C ABI for other native plugins
src/core/           core implementation
src/f4se/           F4SE adapter: entry point, event sinks, pollers, Papyrus natives, game actions, Compat.h
extern/CommonLibF4  pinned alandtse/CommonLibF4 (OG + NG from one DLL)
tools/              check_adapter.sh (type-checks src/f4se on Linux); papyrus/ (Caprica flags + compile-only stubs);
                    replay/ (rff_replay: a Papyrus.0.log through the monitor and throttle)
papyrus/Source/     RFF:* Papyrus API scripts;  papyrus/Examples/: sample mod script
config/             RuntimeFramework.ini (documented defaults)
data/rules/         example rule files (validated by the test suite)
tests/  bench/      unit tests (no external deps) and micro-benchmarks
docs/               architecture, events, rules, stabilization, analysis files, testing plan, roadmap
```
