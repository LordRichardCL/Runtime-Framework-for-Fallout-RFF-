# Analysis files and offline replay

Since 0.13.0, RFF writes what it has learned about the session to two JSON files next to `RuntimeFramework.log` (the F4SE log folder, usually `Documents\My Games\Fallout4\F4SE`). These files feed the planned additions: the MCM page, the Multiplexer feed and future detectors. They read one stable file instead of parsing the human log.

| File | Written | Switch |
|---|---|---|
| `RuntimeFramework_Analysis.json` | Every 60 s and at shutdown (atomically: written to a `.tmp` file, then renamed) | `bWriteAnalysisFile` (default on) |
| `RuntimeFramework_Known.json` | When the set of known runaway scripts changes, and at shutdown | `bRunawayRememberAcrossSessions` (default on) |

Both files carry `"schema": 1`. Fields are only added within a schema version. A rename or removal bumps it, and a reader should ignore an unknown schema.

## `RuntimeFramework_Known.json`: runaway scripts across sessions

```json
{
  "schema": 1,
  "comment": "Scripts RFF caught in a runaway error loop; ...",
  "known": [
    { "script": "followersscript", "event": "OnHit", "flags": 5, "lastFlaggedUnix": 1797889280 }
  ]
}
```

At startup RFF loads this file and treats each script as already flagged once. With `bRunawayReflagKnown` on, the script then re-flags on the **first** second of its first burst in the new session, not after the 10 s window. Entries not flagged for `iRunawayRememberDays` (default 30) are dropped. **Delete the file to forget every script.** Excluding a script with `sRunawayExcludeScripts` still wins over this file.

## `RuntimeFramework_Analysis.json`: the session snapshot

| Section | Contents | Who it's for |
|---|---|---|
| `origin`, `writtenUnix`, `sessionStartUnix` | `"game"` or `"replay"`, plus timestamps | Every reader |
| `vm` | VM load level, running/suspended stacks (current, average and peak), stack dumps, errors, warnings, `messages`, `analysedMessages`, error rate and peak, `errorFlood` | MCM page, indicator history |
| `scripts[]` | Top 25 scripts by errors: errors, warnings, errors in stack dumps, last function/message/object, `ignored`, and `objectForm`/`objectFormPlugin` parsed from the object text | MCM page, Multiplexer feed |
| `storms` | `stormSeconds`, plus `top[]` storm targets with event, deliveries, would-deliver, peak per second, reduction and the dominant object/source with their plugins | Future detectors |
| `runaway` | Mode, `alternate`, thresholds, `flags`, `episodes`, `byMode[]` (errors, flagged seconds, hits, held back, `errorsPerHit` or `null`), `recentFlags[]`, `closestUnflagged`, `known[]` (with `seenThisSession`) | A/B verdicts, MCM page |
| `plugins[]` | One row per plugin: script errors and warnings, storm events and would-deliver, and the scripts involved | **The Multiplexer feed:** which source plugins misbehave, so a merge can be checked or a plugin left out |

Notes:

- `objectFormPlugin` is looked up from `objectForm` in the running game's load order; replays leave it `null`.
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
