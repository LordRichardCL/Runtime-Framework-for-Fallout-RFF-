# Passive stabilization

The goal: make **existing, unmodified mods** more stable. That means less script lag, fewer stack dumps and fewer event storms, without those mods using RFF's API.

This is the riskiest part of RFF, because it acts on scripts from mods that never asked for it. So it's built in phases. Each phase is opt-in and individually switchable, and it is only enabled by default once in-game data shows it helps and is safe.

## Phase 1: Papyrus Health Monitor (implemented)

The monitor is **read-only** and has no hooks. It subscribes to two events the Papyrus VM itself publishes, through the VM's own observer API (`IVirtualMachine::RegisterForStatsEvent` / `RegisterForLogEvent`):

| VM event | What RFF learns |
|---|---|
| `StatsEvent` | Running stacks and **suspended stacks**: the backlog that becomes script lag and, past the engine's threshold, a stack dump. Also pending function messages and detached objects. |
| `LogEvent` | Every Papyrus error and warning, with its stack trace, plus the "suspended stack count is over our warning threshold, dumping stacks" message. |

What it does with that:

- **Measures real VM load.** The smoothed suspended-stack count drives a Normal / Elevated / Critical level, with hysteresis; the thresholds are configurable. Since 0.16.0 the VM is also at least Elevated while it's over the game's own limit (more than 200 running or 100 suspended stacks) for 1 s in a row (`bVMUseGameLimits`).
- **Detects stack dumps as they happen**, logs them, and lists the scripts whose stacks were dumped.
- **Attributes errors to scripts.** Each error is charged to the innermost script on its stack (e.g. `MyMod:CompanionAliasScript.OnHit()`), so the report names the *mods* responsible.
- **Throttles RFF's own deliveries** (`bFeedBackpressure`). When the VM is stressed, RFF releases fewer of its own Papyrus callbacks, so it never adds to the problem. Other mods are not touched.
- **Writes the full report automatically** about 3 seconds after any stack dump.
- **Exposes live VM health to Papyrus:** `GetVMSuspendedStacks`, `GetVMRunningStacks`, `GetStackDumpCount`, `GetVMLoadLevel` and `GetEventStormSeconds`.
- **Reports it:**
  - the indicator shows `| VM 12/3 dumps 1`, and a `STACK DUMP` state for a minute after a dump;
  - the console command `cgf "RFF:Runtime.GetPapyrusReport"`;
  - periodic `Stabilization:` summaries in the log;
  - a section in `GetDiagnostics()`.

### Backlog census (0.18.0, busy objects since 0.19.0)

`StatsEvent` says how many calls wait, not whose. While the VM is backed up (Elevated or Critical, with at least 100 calls waiting), RFF looks at the game's own queue of waiting calls every 2 s and counts them per script and function:

```
Backlog census: 14 look(s) at the waiting script calls while the VM was backed up; most at once: 12804 waiting calls, 474 suspended stacks
  up to 11780 were past the game's 1024-call queue (in 9 of 14 looks); the game answers those last, newest first
  what waits: OnHit 71%, OnTimer 12%, results on their way back to a script 9%
   64.2%  SomeMod:CombatScript.OnHit  (at most 8112 at once, in 14 look(s))
  suspended stacks wait for these busy objects (an object runs one script call at a time):
   91.0%  SomeQuest (0A001234) [SomeMod.esp]  somequestscript.OnAnimationEvent  (at most 474 at once, in 9 look(s))
```

(The numbers above are an example.) A high `OnHit` share means the hit coalescing and throttle modes have something to gain; a high share of timers or custom functions means they don't.

- **Read-only.** It takes the same locks as the game, counts, and lets go, and gives up if the VM is busy. Since 0.19.0 it runs on the VM's own thread at the end of its update, when no script is running.
- **Bounded.** At most about 4,100 entries per look (larger backlogs are sampled evenly), and never more than 0.1% of the time.
- **1.10.163 only.** Elsewhere the report says it's not available.
- **It covers waiting calls and suspended stacks**, not scripts that are running or sleeping (`Utility.Wait`).
- `bBacklogCensus = false` turns it off.
- `python3 tools/stackdump.py Papyrus.0.log` gives a similar summary from the stack dumps in any log.

### Script profile and VM timing (0.21.0)

The census only looks while the VM is backed up, and at what waits. The script profile answers the everyday question: **which scripts use the time?** In normal play the game gives every script with work to do one slice of up to 100 instructions per frame. Up to 10 times a second, RFF reads the game's list of those scripts and counts them per function:

```
Papyrus VM: its update takes 0.31 ms per frame on average, 95% within 0.50 ms, longest 6.20 ms (41200 frames)
Papyrus VM: while backed up, 2.10 ms per frame on average, 95% within 3.00 ms, longest 7.90 ms (310 frames)
Papyrus VM: checked every frame before scripts run: 412 script timers (most 460), 38 distance (most 51) and 6 line-of-sight (most 9) registrations; stack memory 96 KB (most 310 KB, limit 512 KB)
Script time: 9120 looks; 3.4 scripts had work to do per frame on average, most 214 (each gets one slice of up to 100 instructions per frame)
   31.0%  SomeMod:Scanner.UpdateAll  (busy in 88% of looks, at most 2 at once; 97% cut off mid-work)
   12.5%  OtherMod:Poll.OnTimer  (busy in 41% of looks, at most 3 at once; 0% cut off mid-work)
  while the VM was backed up: SomeQuest.OnAnimationEvent 74%, SomeMod:Scanner.UpdateAll 6%
```

(The numbers above are an example.) How to read it:

- **Share** is the function's part of all slices counted. It says who uses the VM most, not that something is wrong.
- **Cut off mid-work** means the script reached the end of its 100 instructions with more to do. A high value marks heavy calculation. Such a script runs at the speed of the frame rate, and no Papyrus budget changes that. A low value means it does little each time, or mostly waits for the game.
- **The update time** covers starting calls, resuming scripts and cleaning up, which is what `fUpdateBudgetMS` limits. If it's close to your budget while the VM is backed up, a higher budget can help. If it's well below, the VM is waiting for something else, such as a busy object. The scripts' own instructions run after it and aren't included.
- **Registrations** are checked before any script runs, out of the same budget.

Read-only, 1.10.163 only, and the game's list is never held for more than 0.1% of the time. Updates over 100 ms (loading screens) are counted separately. `bScriptProfile = false` turns it off. The game has its own script profiler, but that one writes every call to a text log.

**Safety properties:**

- It doesn't change script execution.
- It costs a mutex and a few arithmetic operations per stats event.
- Error-text parsing is capped at `iMaxLogParsePerSecond`; beyond that, errors are only counted, so a broken modlist logging thousands of errors a second can't make the monitor a load problem itself.
- Everything is guarded against exceptions.

Turn it on with `[Stabilization] bEnablePapyrusMonitor = true`.

## Phase 2 dry run: event storm detection (implemented)

This step needs no hooks either. The engine events RFF already receives (hits, magic effects, item transfers, activations and equips) are the same events the VM fans out to scripts as `OnHit`, `OnMagicEffectApply`, `OnItemAdded` and so on.

The storm detector finds **storms**: at least `iStormThreshold` events per second on one target, the classic cause of script lag. For each storm it computes what phase 2's coalescing *would* deliver if identical (source, object) events within 100 ms were merged. Distinct attackers or items are never merged.

The report section reads like this:

```
Event storms (phase 2 dry run, nothing changed): 14 storm-seconds, 5210 events; coalescing would deliver 640 (88% fewer)
  Hit               on 0x0001A2B3: peak  340/s over   9 s,   3020 events ->    210 (93% fewer)
  MagicEffectApply  on 0x00000014: peak  120/s over   5 s,   2190 events ->    430 (80% fewer)
```

This turns "phase 2 would help" from a guess into a number for each modlist. It's on with the monitor (`bStormDryRun`).

## Phase 2, part 1: OnMagicEffectApply coalescing (implemented, opt-in)

**How the event reaches Papyrus.** The engine raises `TESMagicEffectApplyEvent` for every application. One of that event source's sinks is `GameScript::CombatEventHandler`. It looks the target up in its registration map, which holds the scripts that called `RegisterForMagicEffectApplyEvent`, and dispatches `OnMagicEffectApply` to them.

These registrations are **single-shot**: a script gets one event, then must register again. So **only applications on targets with registered scripts reach Papyrus**. The phase 2 dry run counted engine applications, which is an upper bound, not the Papyrus cost.

**What RFF does.** `[Stabilization] sMagicEffectCoalescing = DryRun | Enforce` wraps that one sink. RFF finds `CombatEventHandler` among the event source's sinks by its RTTI type, which has dual-runtime IDs, and swaps in a proxy under the source's lock. No code or vtable is patched. The proxy forwards every event to the original handler, except a **repeat**: the same target, effect and caster within `iCoalesceWindowMs` (default 100 ms) that would reach Papyrus.

| Guarantee | How |
|---|---|
| A script never misses the first application | The first event per (target, effect, caster) in each window always passes |
| Different things are never merged | Distinct targets, effects and casters always pass |
| Gameplay is unchanged | Only the script event is skipped; the effect itself is applied by the engine as usual, and other sinks (including RFF's own) still see every application |
| Opt-outs | `sCoalesceExcludeEffects` always delivers the effects listed |
| Fails safe | If the handler can't be identified, nothing is installed. Any error inside the proxy delivers normally. Memory overflow makes the gate forget, which only makes it more permissive |
| Measured first | `DryRun` installs the proxy but never suppresses. It reports applications, how many reached Papyrus, and how many repeats it *would* suppress |

The report section looks like this in `GetPapyrusReport` and the logs. The numbers below are an illustrative format example, not measured data:

```
OnMagicEffectApply coalescing (DryRun, 100 ms window): 2048465 applications, 1210 reached Papyrus (0.1%), 840 repeats in window (69.4% of Papyrus deliveries), 840 would be suppressed
```

**Recommended path:**

1. Run with `DryRun`.
2. If "reached Papyrus" is meaningful and the repeats are a large share of it, switch to `Enforce`.
3. If any mod misbehaves, add its effect to `sCoalesceExcludeEffects`, or go back to `Off`.

## Phase 2, part 2: OnHit coalescing and load-aware coalescing (implemented, opt-in)

**OnHit.** `GameScript::CombatEventHandler` also handles `TESHitEvent`, the source of Papyrus `OnHit`. `RegisterForHitEvent` registrations are single-shot too, so the same proxy technique applies, through a second, independent gate: `sHitCoalescing = DryRun | Enforce`.

| | OnHit |
|---|---|
| Repeat | Same target, weapon/spell (`sourceFormID`) and attacker within `iCoalesceWindowMs` |
| Typical storms | Shotgun pellets, automatic fire, explosions and area effects hitting the same actor |
| Never merged | Power, sneak, bash and timed-bash attacks, blocked hits, killing blows. These carry distinct facts in `OnHit`'s parameters, so they bypass the gate and are always delivered (and counted as "never coalesced") |
| Opt-outs | `sHitCoalesceExcludeSources` (weapons or spells) |
| Unchanged | Damage, the hit itself and every other sink (including RFF's own `Hit` event) |

**Load-aware coalescing (`sCoalesceWhen`).** This is the "only when the VM is stressed" part of the plan. It applies to all three gates:

- `UnderLoad` (the default): a repeat is only skipped while the Papyrus monitor sees the VM as Elevated or Critical. While the VM keeps up, scripts get every event exactly as without RFF. Under load, the repeats are what gets cut first, before they become suspended stacks.
- `Always`: every repeat is skipped, regardless of load.

`UnderLoad` needs `bEnablePapyrusMonitor = true`; without the monitor the VM never counts as loaded, so nothing is skipped (RFF logs a warning). In DryRun the report shows what this setting *would* skip, how many repeats passed because the VM was Normal, and the per-second total of all repeats. The verdict judges that total, so it stays meaningful whatever the load was during the session.

## Phase 2, part 3: OnAnimationEvent coalescing (0.20.0, opt-in, 1.10.163 only)

Two of the four stack dumps we have in full were one quest script flooded with animation events: 324 waiting `WeaponFire` calls in one, 91 `initiateStart` and 40 `WeaponFire` in the other. A script object runs one call at a time, so each waits for the one before it. `sAnimationCoalescing = DryRun | Enforce` merges the repeats.

| | OnAnimationEvent |
|---|---|
| Repeat | The same event name from the same actor within `iCoalesceWindowMs`, **with no other event a script listens to in between** |
| Never merged | Events a script is paused on (`WaitForAnimationEvent`, `PlayAnimationAndWait`), and the engine's `GraphDeleting` |
| Opt-outs | `sAnimationCoalesceExcludeEvents` (event names) |
| Unchanged | The animation, the shot, and every other listener |

**This one has a real cost, unlike the other two.** `OnHit` registrations end after one event, so a script never expected the repeats. Animation registrations stay active, so a skipped event is one the script never hears about. For a script that reacts to a state that's harmless, since the event it got just before was identical. A script that *counts* events, such as shots fired, can count too few. With `sCoalesceWhen = UnderLoad` that can only happen while the VM is backed up.

**How it hooks in.** The game makes one listener per actor, so there's no single sink to wrap. RFF replaces one function pointer in that class's vtable, and only if it still points to the game's own function and that function matches what we expect. Otherwise nothing is installed, and the log says so.

```
OnAnimationEvent coalescing (DryRun, only under VM load, 100 ms window): 5210 events, 480 with a script listening, 420 repeats, 400 would be suppressed, 20 passed while the VM was Normal
  WeaponFire on 0x00000014: 420 repeats
```

The numbers illustrate the format; they're not measured data.

## Phase 2d: backlog relief, the dump-prevention step (implemented, opt-in)

The first session's only real stack dump came at save load: suspended stacks went from about 70 to 1,309. That's a burst, not a broken script. The VM was simply given more work than its per-frame time allows.

The VM's per-frame time is a game setting: `[Papyrus] fUpdateBudgetMS`, 1.2 ms by default. (`fExtraTaskletBudgetMS` belongs to it, but the game only uses that one in menus and while paused.) `sBacklogRelief = Enforce` raises both, to 4 ms by default, while the monitor sees the VM as Elevated or Critical, and restores the original values when it's back to Normal.

| Property | How |
|---|---|
| No hooks | Two floats in the game's INI setting collection are changed on the main thread |
| Bounded cost | Extra frame time only during a backlog, capped per episode at `iReliefMaxSeconds` (default 60 s). A backlog that outlasts that isn't a burst, so the original budget comes back |
| Respects the user | Never lowers a value you set yourself. It uses the main INI collection, never `Fallout4Prefs.ini`, so nothing is written back to your files |
| Shares the setting (0.16.0) | If another mod changes the budget while it's raised, RFF raises it again (checked once a frame) and restores that mod's latest value at the end. The report says how often it happened |
| Visible | Log lines when the budget is raised or restored; the current values; `+budget` on the indicator; a report section |
| Fails safe | If the settings can't be found, or your own values already meet the relief values (many setups run 2.4 ms, some 8 ms), relief reports `NOT ACTING` with the reason and keeps measuring |

**On OG the engine reads `fUpdateBudgetMS` every frame**, according to the 1.10.163 decompilation ([ENGINE_NOTES.md](ENGINE_NOTES.md)), so raising it should work. An earlier version of this page concluded the opposite. How much it helps in game is still unmeasured, and another mod that writes the same setting may still win the race within a frame. That's why relief measures its own effect. Every **backlog episode** (Normal, then Elevated/Critical, then Normal) is recorded with its duration, peak and **drain rate**: stacks cleared per second from the peak to the end. Since 0.16.0 these count all running stacks, which include the suspended ones, so don't compare them with drain rates from older versions.

```
Backlog relief (DryRun, Papyrus budget raised to 4.0/4.0 ms while Elevated or Critical, cap 60 s): 2 backlog episodes, longest 41.2 s, peak 1309 stacks; budget would have been raised for 52.0 s in total
  average drain rate 31 stacks/s over 2 episodes (compare DryRun vs Enforce sessions: faster = relief helps)
  at +0.4 min: 41.2 s (Critical), 260 -> peak 1309 -> 180 stacks, drain 29/s, boost 41.2 s
```

The numbers above illustrate the format; they're not measured data. 

**Does it help? `sBacklogRelief = Alternate` (0.17.0)** answers that without comparing sessions by hand. It raises the budget for some backlogs and leaves others alone; whichever kind has fewer measurements goes next. For each it measures how fast the backlog fell from its peak to half of it, and adds that up over sessions in `RuntimeFramework_Relief.json`. After 5 backlogs of each kind the report gives a verdict; a difference under 20% counts as none, and backlogs of very different sizes aren't compared. Delete the file after changing your `[Papyrus]` budget, since the comparison starts from it.

The report also shows the current budget, and whether another mod moved it during the session.

## Phase 2e: rate limits for runaway scripts (implemented, opt-in)

The in-game data showed what actually costs VM time on a big modlist: not event storms, but **scripts failing in a loop**. One example: an `OnHit` handler re-registered for hits on about 10 targets each time it ran, some of them `None`, so every delivered hit cost about 10 Papyrus errors (thousands per session).

**Detection is per script.** When an error's stack contains an `OnHit` or `OnMagicEffectApply` frame, the error is charged to that frame's script, which is the event's receiver. A script is **flagged** when its handler errors average `iRunawayErrorsPerSecond` (default 10) per second over a rolling window of `iRunawaySustainSeconds` (10, max 60) seconds, with errors in at least 3 of every 10 of those seconds, so a 1-2 s spike can't flag on its own. A script flagged once is remembered for the session (`bRunawayReflagKnown`, default on): its next burst re-flags it on the first second with `iRunawayErrorsPerSecond` errors, about one hit, so the throttle acts from the start of every later fight. It's unflagged once the window has stayed below the rate for `iRunawayClearSeconds` (30). Flags and unflags are logged. (Before 0.10.3 it needed the rate in every one of 10 seconds in a row; a real loop is bursty, about 10 errors per hit, and never met that. See the sixth session below.)

**Alternate (A/B) mode.** `sRunawayThrottle = Alternate` starts on DryRun and switches mode each time a new flag starts while nothing else is flagged: DryRun, Enforce, DryRun, and so on. One session then compares both modes on similar fights, and the report's "while flagged, by mode" line gives errors/s and the number of flags for each. Switching from the console (`SetRunawayThrottleMode`) fixes the mode and stops alternating.

**While a script is flagged,** deliveries of that event are limited to `fRunawayTargetRate` (2) per second **per target**, through the same `CombatEventHandler` proxy coalescing uses. These registrations are single-shot, so a held-back event doesn't use up the registration and the script receives the next one: events are spread out, never stopped. Damage and effects are unchanged. Special hits (power, sneak, bash, blocked, killing blows) always pass.

| | |
|---|---|
| Precision | The script is identified exactly. The *limit*, though, applies per target: CommonLibF4 leaves the engine's registration lists undefined, so RFF doesn't deliver to one receiver and not another yet (their layout is now known: [ENGINE_NOTES.md](ENGINE_NOTES.md)). Other scripts registered on the same target are spread out too, but only while a runaway is flagged |
| Opt-outs | `sRunawayExcludeScripts` (never flagged). `sIgnoreErrorScripts` doesn't exclude anything from this; it only hides a script from the error rate |
| Measured first | `DryRun` flags and reports how many deliveries it would hold back, but holds none |
| Judged by outcome | The report compares DryRun and Enforce while flagged, by **errors per hit** (the fair number: it evens out how big each fight was) and errors per second. Fewer errors per hit on Enforce means the throttle reduced the loop |
| Visible | The indicator shows `runaway N` (DryRun) or `throttling N` (Enforce) while scripts are flagged |
| Same-session A/B | `cgf "RFF:Runtime.SetRunawayThrottleMode" "Enforce"` (or `"DryRun"`) switches mode mid-game. The report then gives errors/s while flagged **per mode**, which removes the save-to-save noise of comparing two sessions |
| Where it can't help | Error loops not driven by these two events (e.g. a timer or a quest loop) are reported, not throttled |

**Across sessions (0.13.0).** Flagged scripts are saved to `RuntimeFramework_Known.json` (`bRunawayRememberAcrossSessions`, default on) and loaded at the next start, so the first burst of a new session is caught on its first second too. Entries expire after `iRunawayRememberDays` (30). Delete the file to forget them. The report lists remembered scripts that haven't errored yet. The file format, the analysis file and the offline replay tool are in [ANALYSIS.md](ANALYSIS.md).

**A/B totals over sessions (0.14.0).** The Alternate comparison is added up across sessions, since one session has too few hits (about 20 per mode in the tenth). The report's `A/B over N sessions` line gives errors per hit for both modes and a verdict once there's enough data. A session starts with whichever mode is behind. Changing a throttle threshold starts the totals over. So does updating to 0.15.0, which counts special hits too: they always pass, but their errors were counted without them, so errors per hit came out too high.

## Known error loops (`sIgnoreErrorScripts`)

Some error loops are known and accepted: a mod you're working on, a merged or redirected setup. They kept the indicator on `ERROR FLOOD` and buried everything else. `sIgnoreErrorScripts` takes a comma list of script names (a trailing `*` matches a prefix). Those scripts are still counted and listed in the report, marked `[ignored]`, but they don't count toward the error rate or the flood state.

Errors above the parse cap (`iMaxLogParsePerSecond`) carry no text, so they can't be attributed one by one. The ignored share of each second is estimated from the share among the analysed messages, and the report shows it as `+N/s from ignored scripts`.

## Findings from the tenth in-game session (0.11.3, Alternate, about 45 minutes)

- **Four flags, and a second runaway script:** `followersscript` (`OnHit`, 1,105 errors, mostly `None: is not a valid OnHit target`, peak 169/s) alongside SS2 `followermanager` (590). They fire together, in **short bursts, one per fight moment: 2 to 6 seconds** (for example 507 errors in 4 s at 22:45:41), separated by 4 s to 10 minutes.
- **The throttle acted too late to matter:** a first flag could only land as a burst ended (it needed errors in 5 of 10 seconds), then cleared after 30 quiet seconds, before the next burst. Only 3 hits were held back all session. The A/B numbers (DryRun 1.9 vs Enforce 2.7 errors per hit, about 20 hits each) are too small to mean anything.
- **Fixed in 0.12.0:** a script flagged once is remembered for the session and re-flags on the first second of its next burst (`bRunawayReflagKnown`); the first detection needs errors in 3 of 10 seconds instead of 5, so a 4-second fight burst is caught while a 1-2 s spike still isn't. Replaying the session: every burst after the first is flagged within a second, each an A/B episode.

## Findings from the ninth in-game session (0.11.1, Alternate)

- **The first real flag:** `followermanager` was flagged at 20:59:53 (episode 1, DryRun) and cleared at 21:00:14. The loop is one fight's worth: 360 errors between 20:59:31 and 21:00:05, then 40 more at 21:07. While flagged, 7 of 36 OnHit deliveries would have been held back.
- **Two detection bugs, fixed in 0.11.2:**
  - The window was judged only when its last busy second closed. If the spell began in the second a flag cleared (or on a fresh track), it held 9 seconds then, and the quiet seconds that would have completed it were added after the check. The fight's main spell (about 200 errors over 9 s, shown as "closest to flagging: avg 20.0 errors/s, errors in 9 of those seconds") never flagged. Seconds not yet in the window now count as quiet, so the window is judged as soon as its errors are in.
  - Finished seconds closed only on the next error or the 10 s maintenance tick, so a flag could start up to 10 s after the spell. OnHit deliveries now close them (at most once a second): the flag starts on the next hit.
  - Idle scripts are now actually dropped from tracking (the check never fired before).
- Replaying the session through 0.11.2 flags the fight at its start and covers it until the loop stops.

## Findings from the eighth in-game session (0.11.0, Alternate, ended by an unrelated crash)

- **No runaway flagged, correctly.** The SS2 OnHit loop came in two bursts: 110 errors in 2 s (22:24:14), then 60 over 6 s. The busiest window averaged 11/s but had errors in only 2 of its 10 seconds, so the one-burst rule held it back. Since 0.11.1 the report prints this as "closest to flagging", so near misses can be read without replaying the Papyrus log.

## Findings from the seventh in-game session (0.10.3, new game, runaway throttle on DryRun)

- **No runaway was flagged, correctly:** the SS2 OnHit loop barely ran in this new game (151 errors in 55 minutes, never more than 10 in one second). Replaying the log at 10/s or 20/s flags nothing either.
- **The self-test reported 19/20** because the actor scan found 0 actors during the new-game intro, before the player is in any cell. Since 0.10.4 that counts as a pass with a note.

## Findings from the sixth in-game session (0.10.2, runaway throttle on DryRun, game INI 2.4/2.4 ms)

- **The throttle never flagged the SS2 `followermanager` OnHit loop, although the loop ran.** The Papyrus log has 6,591 `None: is not a valid OnHit target` errors from its `OnHit` handler, spread over 454 seconds. They come in bursts of about 10 per hit: per-second counts of 10 to 40 with quiet seconds in between. The rule then was 20/s in each of 10 seconds in a row; the longest such run was 8 s. Replaying this log through the detector: the old rule flags twice for about 60 s in total, while the 0.10.3 rule (average 10/s over 10 s, errors in at least half the seconds) flags it 7 s after the loop starts and covers about 750 s. The only other OnHit handlers with errors (`CF_Combat_Script` 23, `BlockingOverhaul_Script` 1) stay far below it.
- **The detection works through `sIgnoreErrorScripts`:** an ignored script is only hidden from the error rate; its handler errors still reach the throttle (as designed).
- **The first stack dump (23:21:51) was a different kind:** "Count of running stacks is over our warning threshold" (4,885 running, 4,781 pending messages), during a save straight after the second load. It was filled by SS2 empire setup (`empiremanager._AddWorkshopToEmpire` → `empiredata.UpdateResourceNetworks`, about 1,800 stacks), which belongs to the Multiplexer project, not to anything RFF gates.
- **Magic-effect storms** now come mostly from `REPUTATION` (index changed to 0x31), `CPD_redux.esp` and `PowerArmorT49.esp`. Coalescing stayed Off; the dry-run estimate was 75% fewer deliveries.

## Findings from the fifth in-game session (0.9.2, relief on Enforce, game INI 2.4/2.4 ms)

A save load, about 12 minutes; the log was complete this time (the 10 s flush worked).

- **Relief ran correctly:** one backlog episode (peak 288 suspended stacks, 2.2 s), budget raised and restored on time.
- **But the setting it changed is not the budget the VM reports using.** At startup the VM logs `Update budget: 2.400000ms (Extra tasklet budget: 2.400000ms ...)`. At runtime, the setting RFF found reads `fUpdateBudgetMS=0.90`, `fExtraTaskletBudgetMS=2.40`. If the VM read `fUpdateBudgetMS` every frame, it would be running at 0.9 ms, not the 2.4 ms it reported. So the VM most likely takes its own copy at startup, and changing the setting afterwards probably does nothing (why it reads 0.90 is unknown; possibly another mod or plugin).
- The one episode was too small to compare with the baseline's (288 versus 1,400–1,800 peak), so the drain-rate test doesn't settle it either way. Drain rate also grows with backlog size, so only episodes of similar size are comparable.
- **Correction (0.15.1): the conclusion above and the verdict below were wrong.** According to the decompiled 1.10.163 code, the engine reads `fUpdateBudgetMS` every frame, and it's the same setting RFF writes ([ENGINE_NOTES.md](ENGINE_NOTES.md)). The game itself never writes the setting, so another mod set the 0.90. It may be High FPS Physics Fix, which is installed here and has an option to scale the Papyrus budget with frame rate; that isn't checked against its config. If it is the cause, it can also overwrite RFF's raised value. Relief needs a new test.
- **Verdict at the time: backlog relief is not a reliable lever as implemented.** Keep `sBacklogRelief = Off` (or `DryRun` for the episode measurements), and set the budget you want in the game INI, which the VM does read at startup. Raising the VM's real budget at runtime would need the value the engine passes to `IVirtualMachine::Update` each frame, which isn't exposed by CommonLibF4; that would mean a hook, so it's out of scope for the hook-free phase 2.
- `sIgnoreErrorScripts` worked for both SS2 scripts (error rate 0/s, +30/s from ignored scripts). OnHit verdict again "little to gain" (4.4 repeats/s, none while under load).

## Findings from the fourth in-game session (0.9.1, relief on Enforce)

A save load, about 8 minutes until a crash caused by another mod.

- **No relief data.** The VM never backed up: peak 46 suspended stacks, no dumps, no backlog episodes. This save loaded without the burst a new game produces. The Papyrus log also shows the engine's own `Load screen budget: 2000 ms`: during the load screen the VM already has ample time, so relief can only matter after it.
- **The log lost its last 5 minutes in the crash.** The writer flushed only when a new line arrived, so the end of a report stayed buffered until the crash. Fixed in 0.9.2: the log is flushed every 10 s as well.
- **An OnHit error loop.** 3,320 `None: is not a valid OnHit target` errors (95.8% of attributed errors) came from `simsettlementsv2:quests:followermanager.OnHit()`. Each hit it receives re-registers for hit events on about 10 targets, and some are `None`, so every delivered hit costs about 10 errors. OnHit reached Papyrus 1,380 times in 1.8 min, and 49% of those were repeats within 100 ms. This is the first case where OnHit coalescing has a real target, but only while the VM is Normal, so `UnderLoad` doesn't act on it. The compiled script reports its source as `followersscript.psc`, which is worth checking against the Multiplexer's script redirection.

## Findings from the third in-game session (0.9.0, relief and OnHit in DryRun, Papyrus budget 2.4/2.4 ms)

A new game on 1.10.163, about 46 minutes.

| Measured | Value |
|---|---|
| Self-test | 20/20 passed |
| Backlog episodes (baseline for relief) | 3: at new-game start (14.5 s, peak 1,473), and two later (48.2 s, peak 1,854; 3.1 s, peak 1,459). All reached Critical |
| Average drain rate at 2.4 ms | **399 stacks/s** (90, 573 and 534 per episode). This is the number an Enforce session must beat |
| Real stack dumps | 3 (one per burst). RFF reported **58**: see below |
| OnHit | 8,711 hits, 21% reached Papyrus, 1,303 repeats (one weapon/source made 1,268 of them), all while the VM was Normal. Verdict: little to gain (0.75 repeats/s over the session) |
| `sIgnoreErrorScripts` | Worked: the settlement manager is marked `[ignored]` and no longer drives the error rate |
| Event storms | Cloak-style effects from `REPUTATION.esm` and `KARMA.esm`, cast by the player on vanilla actors, about 130–170/s each. Same pattern as before; scripts barely see them |

**Bug found and fixed (0.9.1).** A dump is one header plus one `Dumping stack N:` message per suspended stack (37 in 2 ms here). Each of those messages was counted as a new dump, and each scheduled its own full report: 2,832 of the log's 3,504 lines were duplicate reports. Now the messages within one dump count once, and one report is written per dump.

## Findings from the second in-game session (0.7.0, coalescing in DryRun)

Same setup as before, about 31 minutes, `sMagicEffectCoalescing = DryRun`.

| Measured | Value |
|---|---|
| Proxy installed on 1.10.163 | Yes: `CombatEventHandler` was found by RTTI and wrapped |
| Magic-effect applications | 509,810 (about 354 per second) |
| Of those, reached Papyrus | **3,983 (0.8%)** |
| Repeats Enforce would have suppressed | 1,828, about **1.3 per second** |
| Storm source | Cloak-style effects from `REPUTATION.esm` (`0x2F0004FA`, `0x2F000363`), applied by and to refs in one plugin at 40–100 per second each |
| Stack dumps | None; the VM was briefly Elevated twice (peak 653 suspended stacks) |
| SS2 error loop | Still active: 2,700–6,900 errors per second, 100% from `settlementmanager.ConfigureSettlementDataStore()` |

**Verdict: OnMagicEffectApply coalescing is not worth enforcing on this setup.** The storm is native engine work; scripts see less than 1% of it, and the gate would save about one script event per second. DryRun did its job: it stopped an intervention that had nothing to gain. The report now prints this verdict automatically after 5 minutes of data.

**The SS2 error loop has a known cause.** The add-ons on this setup are compiled into fewer plugins, with redirection, by a separate tool (the Multiplexer project). The loop and the `Property iType ... incorrect type` errors on add-on items are a side effect of that, not a modlist fault RFF should act on. This is why `sIgnoreErrorScripts` exists.

**RFF changes from this session (0.7.1):**

- Log timestamps are in local time, matching `Papyrus.0.log` and `f4se.log`.
- The log is flushed at least every 5 seconds, so a copy taken mid-game is complete.
- Coalescing reports include rates (per second) and a verdict.
- Error attribution names the object the failing frame ran on.

## Phase 2: Remaining active mitigation (planned)

Each part will be a separate INI switch, off by default, and tested against Buffout 4, MCM and common script-heavy mods.

1. **Event storm damping for the remaining vanilla events.** `OnMagicEffectApply` and `OnHit` are done (above), without hooks. `OnItemAdded`/`OnItemRemoved` go through a different path (inventory event filters per script), and the rest would need the VM's event dispatch (`SendEvent`) hooked through Address Library IDs for both runtimes.
2. **Per-script rate limits for flagged scripts.** Done for `OnHit` and `OnMagicEffectApply` (phase 2e, above). Other events would need the VM's dispatch hooked.
3. **Dump prevention.** The first step, backlog relief, is done (above). Coalescing can already restrict itself to loaded periods (`sCoalesceWhen = UnderLoad`). Deferring events until the backlog drains would come next, if the relief data shows it's needed.
4. **Reporting first.** Before any of the above acts in a session, it will log what it *would* have done (a "dry run" mode). That way the benefit and the risk are visible on a real modlist before anything changes.

**What phase 2 will deliberately not do:**

- terminate, skip or alter script code;
- drop events that carry state, such as quest stages or `OnDeath`;
- touch scripts that aren't misbehaving.

## Findings from the first in-game session

The session: Fallout 4 1.10.163 (OG), about 98 minutes, a load order of roughly 400 plugins with Sim Settlements 2 and many of its add-ons, monitor on.

| Measured | Value | What it means |
|---|---|---|
| Self-test | 20/20 passed | Every subsystem works on OG |
| Engine events through RFF | 2.08 million | Queue high-water mark 33 of 16,384; zero dropped; frame load Normal throughout |
| Papyrus errors | **37.4 million** (about 6,300 per second) | An **error loop**. Of the parsed errors, almost all came from `simsettlementsv2:quests:settlementmanager.ConfigureSettlementDataStore()`: "Cannot access an element of a None array" |
| `MagicEffectApply` | 2.05 million (98.6% of all events) | Constant re-application around 64 per second on a cluster of refs from one plugin (load-order index 0x3B), sustained for 20+ minutes |
| Storm dry run | 66% fewer deliveries overall, 83–97% on load-time bursts | Coalescing has a large, measurable effect on this modlist |
| Suspended stacks | Baseline about 70, peak 1,309 at save load | One real stack dump at load. The old Elevated threshold (100) sat too close to normal and flapped |

**Changes made from this data (0.6.1):**

- Default thresholds are now 250 (Elevated) and 700 (Critical).
- Error floods are detected (`iErrorFloodPerSecond`), shown on the indicator (`ERROR FLOOD`, `err 6.3k/s`), and reported with each script's share of the errors.
- The report shows how many messages were analysed versus only counted.
- Stack-dump detection requires the dump phrase. A second "dump" was flagged at 7 suspended stacks, so the triggering message is now logged too.
- Storm reports name the dominant effect or item, its source, and the plugins involved.
- Periodic summaries default to every 300 seconds and are never logged twice alongside the profiling report.

**What it means for phase 2:**

1. **`OnMagicEffectApply` coalescing is the top candidate.** It dominates event volume and coalesces well.
2. **Error loops can't be fixed by coalescing.** A script failing 6,300 times a second needs the mod fixed, or the bad data cleaned up. RFF's job there is to name it precisely, which it now does.
3. Load-time bursts (peaks of 1,300 suspended stacks) are the second candidate, through dump prevention.

## Why measure first

A wrong intervention here is worse than none: coalescing an event a quest relies on, or delaying the wrong script, can break a playthrough. The phase 1 data, meaning which scripts dump and which events dominate under load on real modlists, decides which phase 2 mitigations are worth building and where their thresholds belong.
