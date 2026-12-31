# Analysis files and offline replay

Since 0.13.0, RFF writes what it has learned about the session to JSON files next to `RuntimeFramework.log` (the F4SE log folder, usually `Documents\My Games\Fallout4\F4SE`). These files feed the planned additions: the MCM page, the Multiplexer feed and future detectors. They read one stable file instead of parsing the human log.

| File | Written | Switch |
|---|---|---|
| `RuntimeFramework_Analysis.json` | Every 60 s (atomically: written to a `.tmp` file, then renamed). The game gives plugins no reliable exit signal, so the last minute may be missing | `bWriteAnalysisFile` (default on) |
| `RuntimeFramework_Analysis_Previous.json` | At startup: the last session's analysis file, renamed. After a crash and a restart, the crashed session is here (0.14.0) | same |
| `RuntimeFramework_Known.json` | Within 10 s of a change in the known runaway scripts or the A/B totals | `bRunawayRememberAcrossSessions` (default on) |

The files carry `"schema": 1`. Fields are only added within a schema version. A rename or removal bumps it, and a reader should ignore an unknown schema.

## `RuntimeFramework_Known.json`: runaway scripts across sessions

```json
{
  "schema": 1,
  "comment": "Scripts RFF caught in a runaway error loop; ...",
  "known": [
    { "script": "followersscript", "event": "OnHit", "flags": 5, "lastFlagged": 1797889280 }
  ],
  "ab": {
    "settings": "10 errors/s over 10 s, clear 30 s, 2.00/s per target, reflag known, all hits and aliases",
    "sessions": 3,
    "dryRun":  { "episodes": 7, "errors": 1400, "flaggedSeconds": 310, "hits": 280, "heldBack": 190 },
    "enforce": { "episodes": 7, "errors": 420, "flaggedSeconds": 290, "hits": 270, "heldBack": 186 }
  }
}
```

At startup RFF loads this file and treats each script as already flagged once. With `bRunawayReflagKnown` on, the script then re-flags on the **first** second of its first burst in the new session, not after the 10 s window. Entries not flagged for `iRunawayRememberDays` (default 30) are dropped. **Delete the file to forget every script, and the A/B totals.** Excluding a script with `sRunawayExcludeScripts` still wins over this file.

`ab` (0.14.0) holds the Alternate A/B totals over all sessions. Only sessions on `sRunawayThrottle = Alternate` add to it. If the thresholds in `settings` change, the old totals aren't comparable and are dropped. Totals from 0.14.0 are dropped too: it left special hits (power, sneak, blocked...) out of `hits` but counted their errors. The numbers above are made up.

The report and `abAllSessions.verdict` give a verdict once each mode has at least 100 hits and 5 episodes: `EnforceHelps` (at least 20% fewer errors per hit), `EnforceWorse` (at least 20% more) or `NoClearDifference`. Before that it's `NotEnoughData`. These limits are a rule of thumb, not a statistical test.

## `RuntimeFramework_Analysis.json`: the session snapshot

| Section | Contents | Who it's for |
|---|---|---|
| `origin`, `writtenUnix`, `sessionStartUnix` | `"game"` or `"replay"`, plus timestamps | Every reader |
| `vm` | VM load level, running/suspended stacks (current and peak, plus average suspended), time over the game's own limit (0.16.0), stack dumps, errors, warnings, `messages`, `analysedMessages`, error rate and peak, `errorFlood` | MCM page, indicator history |
| `scripts[]` | Top 25 scripts by errors: errors, warnings, errors in stack dumps, last function/message/object, `ignored`, and `objectForm`/`objectFormPlugin` parsed from the object text | MCM page, Multiplexer feed |
| `storms` | `stormSeconds`, plus `top[]` storm targets with event, deliveries, would-deliver, peak per second, reduction and the dominant object/source with their plugins | Future detectors |
| `backlog` | What waited while the VM was backed up (0.18.0): `samples`, `waiting` (added up over the samples), `peakWaiting`, `peakOverflow`, `functions[]` (per function name) and `calls[]` (per script and function, with `peak` and `samples`), and since 0.19.0 `suspended`, `peakSuspended`, `suspendedOnMemory` and `busyObjects[]` (the objects suspended stacks wait for, with their plugin). Missing if the VM never backed up | Finding the script behind a backlog |
| `vmUpdate` | How long the VM's update takes per frame (0.21.0, 1.10.163 only): `normal`, `backedUp` and `budgetRaised`, each with `frames`, `averageMs`, `within95Ms`, `maxMs`; `longUpdates` (over 100 ms, left out of the rest) and `longestMs`; `registrations` and `peakRegistrations` (`timers`, `distance`, `lineOfSight`, `stackMemoryBytes`); `stackMemoryLimitBytes` | Whether the VM uses its whole budget |
| `scriptTime` | Which scripts have work to do (0.21.0, 1.10.163 only): `looks`, `slices` (added up over the looks), `cutOff`, `slicesBackedUp`, `averagePerFrame`, `peak`, and `top[]` per script and function | Finding scripts that use the most time |
| `runaway` | Mode, `alternate`, thresholds, `flags`, `episodes`, `byMode[]` (errors, flagged seconds, hits, held back, `errorsPerHit` or `null`), `abAllSessions` (the A/B over all sessions, with `change` and `verdict`), `recentFlags[]`, `closestUnflagged`, `known[]` (with `seenThisSession`) | A/B verdicts, MCM page |
| `plugins[]` | One row per plugin: script errors and warnings, storm events and would-deliver, and the scripts involved | **The Multiplexer feed:** which source plugins misbehave, so a merge can be checked or a plugin left out |

Notes:

- `objectFormPlugin` is looked up from `objectForm` in the running game's load order; replays leave it `null`.
- `plugins[]` is built from the top 25 scripts and storms. A script's errors all go to the plugin of the last object it failed on, so a script attached to objects from several plugins is credited to one of them.
- Text that isn't valid UTF-8 (accented names from the game) is written as Latin-1 escapes, so the file always parses.
- Numbers that aren't defined, such as errors per hit with no hits, are `null`, not 0.
- `recentFlags[].seconds` runs from the flag to the last error while flagged. A first flag lands late in a burst, so short values are normal.

## `rff_replay`: the throttle on a recorded log

`rff_replay` feeds a recorded `Papyrus.0.log` through the same monitor and runaway-throttle code the game uses. Use it to tune thresholds, or to check a change, without playing a session.

```bash
cmake --build build --target rff_replay
```

```bash
./build/rff_replay Papyrus.0.log --throttle Alternate
```

Options:

- `--ini RuntimeFramework.ini` uses your settings; the defaults are used otherwise.
- `--throttle DryRun|Enforce|Alternate` overrides the mode.
- `--rate N` overrides `iRunawayErrorsPerSecond`.
- `--known RuntimeFramework_Known.json` starts from remembered scripts.
- `--json out.json` writes the analysis file (`"origin": "replay"`).
- `--quiet` hides info lines (unflags included) and keeps warnings, such as flags, plus the reports.

The tool ticks through quiet stretches second by second, as the game's maintenance tick and hits would, so unflags land at the right time. It can't replay deliveries: the log has no hits that *weren't* errors, so `hits`, `heldBack` and `errorsPerHit` stay 0 or `null`. Its output answers "when would it flag, and for how long", not "did Enforce help".

`tests/data/papyrus_sample.log` is a synthetic log with two follower-loop bursts. CTest runs the replay on it (`rff_replay_sample`).
