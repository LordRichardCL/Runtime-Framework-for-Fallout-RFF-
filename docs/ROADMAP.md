# Status and roadmap

## Done

- **Core runtime** (engine-agnostic, unit-tested; clean under ASan, UBSan and TSan):
  - event bus, task manager, data store, caches, rule engine (JSON + CSV), safety net, persistence, C API.
- **F4SE adapter**:
  - entry points, lifecycle and co-save;
  - 9 engine event sinks and the pollers;
  - Papyrus natives for all five `RFF:*` scripts;
  - six game rule actions.
- **Papyrus API scripts**, an example mod script, example rules, documented INI, CI (Windows + Linux, sanitizers).

## Next: bring-up in game (required before a release)

1. **Compile the adapter** against a pinned CommonLibF4 revision targeting 1.10.163. Resolve every `RE-CHECK`: these are the field names, accessor names and signatures CommonLibF4 exposes for the event structs, `DispatchMethodCall`, `BindNativeMethod`, `ScriptObject` parameters, inventory lists and `TESFile`.
2. **In-game smoke test.** Use `papyrus/Examples/RFFExample_CombatTracker.psc` on a test quest. Verify:
   - each event type arrives with the documented fields;
   - registrations survive save and load;
   - `RFF_GameLoaded` fires after a load;
   - `GetDiagnostics()` matches what happened.
3. **Stress test.** Large settlement fights and container mass transfers. Confirm that the load level rises, deliveries are throttled rather than flooding the VM, nothing grows without bound, and frame time stays flat.
4. **Ship** `RuntimeFramework.esl` with the `RFF:Bootstrap` quest. This is optional: the DLL works without it.

## Planned

- **Next-Gen (1.10.984+) build:** add the `F4SEPlugin_Version` export and build against an NG-capable CommonLibF4 fork. The core needs no changes.
- **Slow-handler detection in game:** the core already supports measuring handler time. Wiring it up means passing an `IStackCallbackFunctor` to `DispatchMethodCall` and reporting the elapsed time back. It's currently off because a completion callback per event isn't free.
- **Passive stabilization for unmodified mods:** the brief's goal of improving existing mods *without* adopting the API. Today RFF helps those mods indirectly: it never adds load of its own, and it gives patch authors rules and caches that replace cloak and polling scripts. The direct version would observe the VM's own event and suspended-stack queues and apply the same backpressure to vanilla events. That requires hooking VM internals through Address Library IDs per runtime version, so it will be a separate, opt-in module with its own compatibility testing against Buffout 4. It won't land in the core.
- **More engine events:** lock picking, crafting (`TESFurnitureEvent` / workbench), activation, magic effect apply, and perk entry points. Each is one sink plus a row in `EVENTS.md`.
- **Multiplexer integration:** define the rule-feed contract (origins per merged source, hot reload) once the Multiplexer's data model is fixed. The C API already supports the needed operations.
- **MCM page:** load level, live counters, and a rule reload button, backed by `GetDiagnostics`.
