# In-game test plan

A first test session, from cheapest to most involved. Each step says what to look at and what "good" looks like. Keep `Documents/My Games/Fallout4/F4SE/RuntimeFramework.log` open; RFF writes everything there.

## 0. Get a build

- **Easiest:** open the latest successful CI run in GitHub Actions and download the **`RuntimeFramework-mod`** artifact. It's a ready `Data/` folder.
- **Local:** see "Building" in the README. The build stages the same folder at `build-f4se/dist/Data/`.

Install it like any F4SE plugin (mod manager, or copy `Data/` over). You also need:

- **F4SE** for your runtime: 0.6.23 for 1.10.163, or 0.7.x for Next-Gen.
- **Address Library for F4SE Plugins**, matching your runtime.

## 1. Does the plugin load?

Start the game and get to the main menu, then check:

- **`F4SE/f4se.log`:** `RuntimeFramework.dll` is listed as loaded. On 1.10.163 the line comes from the Query path; on NG it comes from the version data.
- **`RuntimeFramework.log`:**
  - `Runtime Framework 0.5.0 loaded`
  - `Papyrus: native functions bound`
  - after data loads: `EventSinks: registered …` (×7), then `Runtime Framework ready: N worker threads, M rules`

A missing log means F4SE didn't load the DLL. Check the F4SE and Address Library versions first.

## 2. Self-test (one console command)

Load a save, open the console (`~`) and run:

```
cgf "RFF:Runtime.RunSelfTest"
```

Within about a second the HUD shows `RFF self-test: N/N passed`, and the log lists every check as `[PASS]` or `[FAIL]`. It covers:

- runtime and worker threads;
- the "engine event sinks" check, all 7 registered;
- Papyrus VM and F4SE interfaces, plus which runtime it detected (OG/NG);
- load order and form resolution;
- player snapshot, loaded-actor scan, world facts, inventory read;
- the data store and the rule engine evaluated against the real player;
- the event bus round trip, the worker thread and delayed tasks;
- the current main-thread load level.

**Any `[FAIL]` line is the first thing to report.** It names the subsystem and the detail.

> The Papyrus source must be compiled for `cgf` to find `RFF:Runtime`. Compile `Scripts/Source/User/RFF/*.psc` with the Creation Kit compiler, or use the compiled `.pex` files once they ship.

## 3. Events reach Papyrus

Compile `papyrus/Examples/RFFExample_CombatTracker.psc` and attach it to a start-game-enabled quest in a test ESL. Then:

1. **Get hit by an enemy.** Every 30 s the log shows `RFFExample: … actors in combat, … kills so far`. The `damageTaken` counter in `RFF:Data` grows.
2. **Kill something.** `kills` increments; `KilledBases` gains the actor base.
3. **Save, quit to the menu, and load.** The example re-arms its timer from `RFF_GameLoaded`, and registrations survive with no re-registration.
4. **Watch the HUD while fighting.** Run `cgf "RFF:Runtime.GetLoadLevel"`; it should normally read `Normal`.

## 4. Rules with no scripts

1. Copy `Data/F4SE/Plugins/RuntimeFramework/Rules/examples/example_loot.json` up one folder, into `Rules/`.
2. Run `cgf "RFF:Rules.ReloadRuleFiles"`. The log shows `example_loot.json -> 3 added …`.
3. Kill a raider of level 10 or higher. About half the time, 10mm ammo is added to the corpse, and `RFFExamples/Stats/raiderBonusDrops` counts it.
4. Copy `example_patch.csv` too and reload. The night-kill notice rule is now disabled (`1 disabled`).

## 5. Stress (the safety net)

- Start a large settlement attack, or spawn about 30 hostiles with `player.placeatme`.
- Transfer a big stack of junk between containers, then transfer it back.
- Afterwards, run `cgf "RFF:Runtime.DumpDiagnostics"` and check the log:
  - `dropped` is 0 or very small;
  - `throttled` shows rate limiting kicking in, not crashes;
  - `coalesced` is large for `ItemAdded`/`ItemRemoved`, because the transfer burst was merged;
  - the queue high-water mark stays well under capacity.
- Frame time should not change noticeably with RFF installed versus not.

## 6. What to send back

- `RuntimeFramework.log` (whole file);
- `f4se.log`;
- the self-test summary;
- the runtime you tested (1.10.163 or NG version);
- any crash log from Buffout 4.

Lines marked `VERIFY-IN-GAME` in `src/f4se` are the behaviours these steps are designed to confirm.
