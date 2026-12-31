# In-game test plan

A first test session, from cheapest to most involved. Each step says what to look at and what "good" looks like. Keep `Documents/My Games/Fallout4/F4SE/RuntimeFramework.log` open; RFF writes everything there.

## 0. Get a build

- **Easiest:** open the latest successful CI run in GitHub Actions and download the **`RuntimeFramework-mod`** artifact. It contains:
  - `Data/`: the DLL and PDB, the INI, example rules, the Papyrus sources, and the **compiled API scripts** `Data/Scripts/RFF/*.pex` (built with Caprica). No Creation Kit is needed for the console commands.
  - The example script (`papyrus/Examples`) ships as source only; compile it in the CK along with the test quest you attach it to.
- **Local:** see "Building" in the README. The build stages the same folder at `build-f4se/dist/Data/`.

Install it like any F4SE plugin (mod manager, or copy `Data/` over). You also need:

- **F4SE** for your runtime: 0.6.23 for 1.10.163, or 0.7.x for Next-Gen.
- **Address Library for F4SE Plugins**, matching your runtime.

## 1. Does the plugin load? (zero setup)

With the shipped INI, just load a save (or start a new game). Within about 5 seconds you should see:

1. **A HUD notification:** `Runtime Framework 0.21.0 active (1.10.163)` (or `Next-Gen`).
2. **A status label in the top-right corner of the HUD,** for example `RFF 0.21.0 | OK | Normal | 12 ev/s | last Hit | test 16/16`:
   - **green** means healthy;
   - **amber** means busy, still starting, or a failed self-test check (`CHECK LOG`);
   - **red** means overloaded.

   `ev/s` and `last …` change as things happen around you (combat, looting, walking into a new cell), which shows the event pipeline is live.
3. **A HUD message from the self-test,** which runs automatically: `RFF self-test: N/N passed`.

The self-test checks:

- the runtime and worker threads;
- all 12 engine event sinks registered;
- the pollers (combat state, weather, location, watches) running since the save loaded;
- on 1.10.163, quest stages: what RFF reads matches every quest's own current stage. With the Papyrus monitor on, also that the script profile and the VM timing receive data;
- the Papyrus VM and F4SE interfaces, plus which runtime it detected;
- load order and form resolution;
- the player snapshot, loaded-actor scan, world facts and inventory read;
- the data store, and the rule engine evaluated against the real player;
- the event bus round trip, the worker thread and delayed tasks;
- the main-thread load level.

**Any `[FAIL]` line in `RuntimeFramework.log` is the first thing to report.** The log also confirms each stage of startup:

- `Runtime Framework 0.21.0 loaded`
- `Papyrus: native functions bound`
- `EventSinks: registered …` (×12)
- `Runtime Framework ready: …`
- `Indicator: attached to HUDMenu …`

**If nothing at all appears**, F4SE didn't load the DLL. Check `F4SE/f4se.log`, and confirm the F4SE and Address Library versions match your game.

**If the notification appears but there's no corner label**, the font didn't resolve. In the INI's `[Indicator]` section, try `sFont = $MAIN_Font`, or `bEmbedFonts = false`. You can also move the label (`sPosition`, `iMarginX`/`iMarginY`) if another HUD mod sits there.

**To watch events in the log live**, set `[Debug] sTraceEvents = Hit,Death,ItemAdded`. Each event becomes a `Trace:` line with its forms and values, capped at 20 per second.

**If something misbehaves** (stutter, a crash, odd behaviour), use the `[Debug]` kill switches in the INI to find which part is involved:

- `bEnableEventSinks` turns off the engine event hooks;
- `bEnablePollers` turns off combat, weather and location sampling, and watches;
- `bEnablePapyrusDelivery` stops script callbacks; events still reach caches and rules.

Turn them off one at a time, then tell me which one made the difference.

**If the log says `Address Library for F4SE Plugins not found`**, install the Address Library version matching your game. RFF disables itself for that session instead of closing the game.

Once everything passes, set `bSelfTestOnLoad = false`. Set `[Indicator] bEnabled = false` too if you don't want the label.

## 2. Self-test on demand (console)

The compiled scripts (`Data/Scripts/RFF/*.pex`) are in the CI package. In the console:

```
cgf "RFF:Runtime.RunSelfTest"
```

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

## 5b. Optional: Papyrus Health Monitor (passive stabilization, phase 1)

Once steps 1 and 2 pass, set `[Stabilization] bEnablePapyrusMonitor = true` and play normally for a while. The monitor is read-only; it changes nothing about how scripts run.

- **The indicator** gains `| VM running/suspended`. Suspended stacks that stay high mean the VM is behind; that's where script lag comes from. After a stack dump it shows `STACK DUMP` and a dump count.
- **`cgf "RFF:Runtime.GetPapyrusReport"`** prints, and logs, the VM load and the scripts causing the most errors and appearing in dumps. Those names tell us which mods are responsible.
- **The log** gets a `Stabilization:` summary whenever something happened. After a stack dump, the full report is written automatically about 3 seconds later.
- **Event storms (phase 2 dry run):** the report lists bursts like `Hit on 0x0001A2B3: peak 340/s … (88% fewer)`, showing how much phase 2 *would* reduce them. Nothing is changed. A big fight or a mass item transfer is a good way to produce some.

- **Script time (0.21.0, 1.10.163 only):** the report names the scripts that use the most time, and shows how long the VM's update takes per frame. See [STABILIZATION.md](STABILIZATION.md) for how to read it.

This data is what phase 2 (active mitigation, see `STABILIZATION.md`) will be designed from. Please include the report in your feedback.

## 5c. Optional: OnMagicEffectApply coalescing (phase 2)

1. Set `[Stabilization] sMagicEffectCoalescing = DryRun`, play for a while (fights, cloak-heavy areas), and run `cgf "RFF:Runtime.GetPapyrusReport"`.
   - The log should show `Coalescing: OnMagicEffectApply coalescing active in DryRun mode`. A message saying the handler was not found means nothing was installed; please report it.
   - The report's `OnMagicEffectApply coalescing` line shows how many applications **actually reached Papyrus**, and how many repeats Enforce would skip.
2. Only if those numbers look worthwhile, try `Enforce`. Then watch for any mod behaving differently, especially anything reacting to effects being applied. If something does, note the effect and add it to `sCoalesceExcludeEffects`, or switch back to `Off`.

## 6. What to send back

- `RuntimeFramework.log` (whole file);
- `f4se.log`;
- the self-test summary;
- the runtime you tested (1.10.163 or NG version);
- any crash log from Buffout 4.

Lines marked `VERIFY-IN-GAME` in `src/f4se` are the behaviours these steps are designed to confirm.
