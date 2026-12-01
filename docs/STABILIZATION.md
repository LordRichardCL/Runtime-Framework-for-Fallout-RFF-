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

- **Measures real VM load.** The smoothed suspended-stack count drives a Normal / Elevated / Critical level, with hysteresis; the thresholds are configurable.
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

## Phase 2: Active mitigation (planned; needs phase 1 data)

Each part will be a separate INI switch, off by default, and tested against Buffout 4, MCM and common script-heavy mods.

1. **Event storm damping for vanilla events.** When the VM is Elevated or Critical, coalesce repeated high-frequency vanilla events (`OnHit`, `OnItemAdded`, `OnMagicEffectApply`) per script object. This uses the same coalescing logic RFF's own bus already uses. It requires hooking the VM's event dispatch (`SendEvent`), through Address Library IDs for both runtimes.
2. **Per-script rate limits for flagged scripts.** Scripts the monitor identifies as runaway (sustained error spam, repeated presence in dumped stacks) get their *event deliveries* rate-limited. They're never stopped; their events are only spread out.
3. **Dump prevention.** As suspended stacks approach the dump threshold, defer non-critical events (only the coalescable ones above) until the backlog drains.
4. **Reporting first.** Before any of the above acts in a session, it will log what it *would* have done (a "dry run" mode). That way the benefit and the risk are visible on a real modlist before anything changes.

**What phase 2 will deliberately not do:**

- terminate, skip or alter script code;
- drop events that carry state, such as quest stages or `OnDeath`;
- touch scripts that aren't misbehaving.

## Why measure first

A wrong intervention here is worse than none: coalescing an event a quest relies on, or delaying the wrong script, can break a playthrough. The phase 1 data, meaning which scripts dump and which events dominate under load on real modlists, decides which phase 2 mitigations are worth building and where their thresholds belong.
