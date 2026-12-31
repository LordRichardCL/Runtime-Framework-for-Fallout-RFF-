# Status and roadmap

## Done

- **Core runtime** (engine-agnostic; 163 unit tests; clean under ASan, UBSan and TSan):
  - event bus, task manager, data store, caches, rule engine (JSON + CSV), safety net, persistence, C API;
  - in-game self-test logic.
- **F4SE adapter** on [alandtse/CommonLibF4](https://github.com/alandtse/CommonLibF4), pinned as a submodule:
  - one DLL for OG 1.10.163 and NG 1.10.984+;
  - 12 engine event sinks, plus pollers for combat state, weather, location and watches;
  - Papyrus natives for all five `RFF:*` scripts, and 6 game rule actions;
  - the HUD status indicator.
- **Verification without a game:**
  - every adapter file type-checks against the real headers (`tools/check_adapter.sh`, in CI);
  - the DLL builds with MSVC in CI;
  - every relocated engine call has an address for both runtimes (OG-only ones are wrapped in `Compat.h`);
  - `rff_replay` runs a recorded `Papyrus.0.log` through the monitor and throttle ([ANALYSIS.md](ANALYSIS.md)).
- **In game, ten test sessions on OG with a roughly 400-plugin Sim Settlements 2 load order:** the plugin loads, the self-test passes, and events reach Papyrus. Findings are in [STABILIZATION.md](STABILIZATION.md).
- **Code review (0.15.0):**
  - the pollers no longer stop for the session when a save loads while a poll is queued (before, `EnterCombat`, `LeaveCombat`, weather, location and watches could all go quiet). The self-test now checks them;
  - only the game's own event handlers are inspected when the `OnHit` / `OnMagicEffectApply` proxies are installed, never another plugin's;
  - errors per hit counts special hits; ini typos are logged; exceptions can't escape into the game; nothing is torn down while the game exits.
- **Passive stabilization** ([STABILIZATION.md](STABILIZATION.md)):
  - phase 1, the Papyrus Health Monitor;
  - the phase 2 storm dry run;
  - `OnMagicEffectApply` and `OnHit` coalescing;
  - backlog relief;
  - phase 2e, runaway-script rate limits with Alternate A/B. Flagged scripts are remembered across sessions (0.13.0).
- **Analysis output** (0.13.0): `RuntimeFramework_Analysis.json`, a versioned snapshot of what RFF learned, for the readers below ([ANALYSIS.md](ANALYSIS.md)).

## Now: is the runaway throttle worth having?

In the tenth session the follower `OnHit` loop came in 2–6 s bursts, and the throttle flagged too late to act. 0.12.0 re-flags known scripts on their first second, and 0.13.0 carries that over to the next session. 0.14.0 adds the `Alternate` totals up over sessions and prints a verdict on **errors per hit** once each mode has 100 hits and 5 episodes:

- **Enforce clearly lower:** keep the throttle and consider making `Enforce` the default.
- **No difference:** the loop costs per registration rather than per delivery, so spreading hits out can't help. Then the throttle stays as a reporting tool and the fix belongs in the mod (or, here, the Multiplexer's merge).

## Next: readers of the analysis file

These read `RuntimeFramework_Analysis.json` (or `GetDiagnostics` live), so each is independent of the others:

1. **MCM page:** load level, live counters, top scripts, runaway flags and A/B result, plus buttons for rule reload and the throttle mode. It needs the `RuntimeFramework.esl` + `RFF:Bootstrap` quest shipped with compiled `.pex` scripts.
2. **Multiplexer feed:** `plugins[]` names the source plugins whose scripts error or storm. The contract to define with the Multiplexer: map a merged plugin's forms back to its sources, so a merged `Dummy_Plugin_NN.esp` row is attributed to the original addons, plus hot reload of rule origins. The C API already supports the needed operations.
3. **Cross-session trends:** the previous session's file is kept (0.14.0). Next is comparing the two, so a script that errors more after an update or a merge stands out.

## Unlocked by the 1.10.163 decompilation

See [ENGINE_NOTES.md](ENGINE_NOTES.md). Built in 0.16.0 to 0.21.0, not yet tested in game:

- the load level uses the game's own limits (200 running / 100 suspended stacks);
- backlog relief measures itself: `Alternate` compares backlogs with and without the raised budget, over sessions (0.17.0);
- backlog relief starts from those limits, about 4 s before the game would dump stacks, and copes with another mod writing the same setting;
- registrations on quest aliases are counted, merged and throttled like the target's own (1.10.163 only);
- the backlog census names the script calls that are waiting while the VM is backed up (0.18.0), and the busy objects that suspended stacks wait for (0.19.0; both 1.10.163 only);
- `OnAnimationEvent` repeats can be merged like `OnHit`'s, with stricter rules (`sAnimationCoalescing`, 0.20.0, 1.10.163 only);
- the script profile names the scripts that use the VM's time and measures the VM's update per frame (0.21.0, 1.10.163 only).

0.21.0 also fixed three things the decompilation showed RFF had wrong: `ModActorValue` in rules used a modifier the game removes again, `SetGlobal` could change constants, and `WatchQuest` missed stages set below a quest's highest one.

Next: **per-script throttling**, holding back only the flagged script's delivery instead of every script registered on the target. It changes how events are delivered, so it comes after 0.21.0 is confirmed in game, and needs a separate check on Next-Gen.

Candidate: **a fair overflow list**. Past 1,024 waiting calls the game answers the newest first, so some events wait until the end of the backlog. Taking them oldest first would fix that, but it changes the VM's own queue. The census shows whether it happens often enough to be worth it.

## Later

- **Slow-handler detection in game.** The core already supports measuring handler time. Wiring it up means passing an `IStackCallbackFunctor` to `DispatchMethodCall` and reporting the elapsed time back. It's off for now because a completion callback per event isn't free. It would add a `slowHandlers[]` section to the analysis file.
- **VM dispatch hook module.** Throttling events other than `OnHit` and `OnMagicEffectApply`, and loops driven by timers or quests, means hooking the VM's `SendEvent` and suspended-stack queues through Address Library IDs for each runtime. It will be a separate, opt-in module, tested against Buffout 4, and it won't land in the core.
- **Dump prevention, step 2:** defer events until the backlog drains, if the relief data shows it's needed.
- **More engine events:** lock picking and perk entry points, each one sink plus a row in `EVENTS.md`.
- **A `CastSpell` rule action.** It's on hold: CommonLibF4 has no verified Next-Gen address for `SpellItem::Cast`, and guessing one would crash. Until then, rules can cast through the `Callback` action and Papyrus's `Spell.Cast`.
- **Next-Gen test session:** the DLL supports NG, but every session so far ran on OG.
