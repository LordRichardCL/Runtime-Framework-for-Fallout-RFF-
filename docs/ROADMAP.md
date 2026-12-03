# Status and roadmap

## Done

- **Core runtime** (engine-agnostic; 101 unit tests; clean under ASan, UBSan and TSan):
  - event bus, task manager, data store, caches, rule engine (JSON + CSV), safety net, persistence, C API;
  - in-game self-test logic.
- **F4SE adapter** on [alandtse/CommonLibF4](https://github.com/alandtse/CommonLibF4), pinned as a submodule:
  - one DLL for OG 1.10.163 and NG 1.10.984+;
  - 12 engine event sinks, plus pollers for combat state, weather, location and watches;
  - Papyrus natives for all five `RFF:*` scripts, and 6 game rule actions.
- **Verification without a game:**
  - every adapter file type-checks against the real headers (`tools/check_adapter.sh`, in CI);
  - the DLL builds with MSVC in CI;
  - every relocated engine call has an address for both runtimes (OG-only ones are wrapped in `Compat.h`).
- **Papyrus API scripts**, an example mod script, example rules, documented INI, [in-game test plan](TESTING.md).

## Next: first in-game session

Follow [TESTING.md](TESTING.md):

1. The plugin loads.
2. The self-test passes.
3. Events reach Papyrus and survive save and load.
4. Rules fire with no scripts.
5. The stress test stays flat.

Then ship `RuntimeFramework.esl` with the `RFF:Bootstrap` quest and compiled `.pex` scripts.

## Planned

- **Slow-handler detection in game:** the core already supports measuring handler time. Wiring it up means passing an `IStackCallbackFunctor` to `DispatchMethodCall` and reporting the elapsed time back. It's currently off because a completion callback per event isn't free.
- **Passive stabilization for unmodified mods.** Phase 1 (the read-only Papyrus Health Monitor), the phase 2 dry run (event storm detection) and phase 2 OnMagicEffectApply and OnHit coalescing (opt-in, DryRun or Enforce, by default only while the VM is under load) and backlog relief (a temporarily raised Papyrus budget while the VM is backed up) are implemented; see [STABILIZATION.md](STABILIZATION.md). Phase 2 (active, opt-in mitigation) is designed there. The original plan: the brief's goal of improving existing mods *without* adopting the API. Today RFF helps those mods indirectly: it never adds load of its own, and it gives patch authors rules and caches that replace cloak and polling scripts. The direct version would observe the VM's own event and suspended-stack queues and apply the same backpressure to vanilla events. That requires hooking VM internals through Address Library IDs per runtime version, so it will be a separate, opt-in module with its own compatibility testing against Buffout 4. It won't land in the core.
- **More engine events.** Activation, magic effect apply, furniture, sneaking and form deletion were added in 0.6. Still to come: lock picking and perk entry points, each one sink plus a row in `EVENTS.md`.
- **A `CastSpell` rule action.** It's on hold: CommonLibF4 has no verified Next-Gen address for `SpellItem::Cast`, and guessing one would crash. Until then, rules can cast through the `Callback` action and Papyrus's `Spell.Cast`.
- **Multiplexer integration:** define the rule-feed contract (origins per merged source, hot reload) once the Multiplexer's data model is fixed. The C API already supports the needed operations.
- **MCM page:** load level, live counters, and a rule reload button, backed by `GetDiagnostics`.
