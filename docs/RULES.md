# Rules

Rules let mods add behaviour as data. RFF loads every `*.json` and `*.csv` file in `Data/F4SE/Plugins/RuntimeFramework/Rules/`, in file-name order, at startup. Rules can also come from Papyrus (`RFF:Rules.RegisterRulesJson`) or from native plugins (`RFF_API_V1::LoadRulesJson`).

## JSON

A file can contain a single rule object, an array of rules, or `{ "plugin": "MyMod.esp", "rules": [ ... ] }`. Comments (`//`, `/* */`) and trailing commas are allowed.

| Field | Meaning |
|---|---|
| `id` | **Required.** Unique key; also used for overrides. Case-insensitive. |
| `domain` | Group evaluated together, e.g. `"loot"`. Needed unless `trigger` is set. |
| `trigger` | Event name (`"Death"`, `"Hit"`, …). The rule runs automatically when that event fires; `domain` defaults to the event name. |
| `priority` | Higher runs first (default 0). |
| `exclusive` | When it matches, lower-priority rules in the same evaluation are skipped. |
| `plugin` | Attributes the rule to a plugin. If the plugin isn't loaded, the rule is skipped. Its load order decides overrides. |
| `chance` | Shorthand for an extra `{ "chance": p }` condition. |
| `disabled` | `true` makes this a tombstone that removes the rule with this id. |
| `when` | A condition, or an array of conditions (all must hold). |
| `then` | **Required.** An array of actions. |

### Conditions

```json
{ "fact": "subject.level", "op": ">=", "value": 10 }
{ "fact": "subject.keywords", "op": "contains", "value": "Fallout4.esm|0x013794" }
{ "fact": "world.location", "op": "in", "value": ["Fallout4.esm|0x0001F228", "Fallout4.esm|0x00019EFF"] }
{ "any": [ ... ] }   { "all": [ ... ] }   { "not": { ... } }   { "chance": 0.25 }
```

Operators: `==` `!=` `<` `<=` `>` `>=`, `contains` (a multi-valued fact holds *all* the given values), `notContains` (holds *none* of them), `in`, `notIn`, `exists`, `missing`. A comparison against a missing fact is false, except `!=`, `notContains` and `notIn`, which are true.

Values: numbers, `true`/`false`, strings (case-insensitive), and form references written as `"Plugin.esp|0xLOCALID"` (or `"0xLOCALID|Plugin.esp"`). Light plugins work too. `"@EditorID"` works for the form types the game keeps editor IDs for. An int never equals a form, so always write forms as references.

### Facts

| Prefix | Facts |
|---|---|
| `subject.` / `other.` | `ref`, `base`, `race`, `cell`, `level`, `healthPct`, `dead`, `inCombat`, `hostile`, `isPlayer`, `distance`, `keywords`*, `factions`* |
| `world.` | `cell`, `interior`, `location`, `location.keywords`*, `weather`, `hour`, `day` |
| `player.` | `ref`, `level` |
| `event.` (triggers only) | `type`, `source`, `target`, `object`, `object.keywords`*, `value`, `count` |

\* multi-valued; use `contains` / `notContains`.

For **triggered** rules, `subject` is the event's target if it has one, otherwise its source. `other` is the remaining party. For `Death`, that makes `subject` the victim and `other` the killer.

### Actions

Each action is `{ "action": "Name", ...params }`. A string param that starts with `$` reads a fact, for example `"ref": "$other.ref"`. Unless a `ref` param says otherwise, actions apply to the subject.

| Action | Params |
|---|---|
| `AddItem` | `form`, `count`=1, `ref`? |
| `RemoveItem` | `form`, `count`=1, `ref`? |
| `ModActorValue` / `SetActorValue` | `av` (ActorValue form), `value`, `ref`? `ModActorValue` works like the Papyrus function: the change is permanent and saved |
| `SetGlobal` | `form`, `value`. Refused for a global marked constant, as in Papyrus |
| `Notify` | `text` |
| `SetData` / `AddData` | `namespace`, `map`, `key`, `value` / `amount`=1 |
| `AddToSet` | `namespace`, `set`, `value`=subject |
| `PostEvent` | `name`=rule id, `object`, `value`, `count` |
| `Callback` | `tag`=rule id, `value`, `count`. Calls `OnRuntimeRule` on every script registered for the rule's domain. |
| `Log` | `text` |

## CSV

The first row is a header. Columns can appear in any order: `id, domain, trigger, priority, exclusive, plugin, when, then, disabled`. Lines starting with `#` are comments. Quote any cell that contains a comma.

- `when`: `fact op value` terms joined with `&&`. Prefix a term with `!` to negate it; use `chance 0.25` for randomness; separate multiple values with `;` (for `in`).
- `then`: `Name(key=value; key=value)` joined with `&&`.

```csv
id,domain,priority,plugin,when,then
mymod.bonus,loot,5,MyMod.esp,"subject.level >= 10 && chance 0.2","AddItem(form=Fallout4.esm|0x01F276; count=30) && Log(text='bonus')"
```

## Overrides, step by step

1. Every definition is keyed by `id`.
2. A definition from a plugin that loads later replaces an earlier one. Unattributed rules (no `plugin`) rank below every plugin.
3. On a tie, the definition registered last wins.
4. A winning `"disabled": true` removes the rule.

The shipped `data/rules/example_patch.csv` disables a rule from `example_loot.json` this way.

`RFF:Rules.ReloadRuleFiles()` re-reads the directory without restarting the game, which is handy while authoring. Load results and every rejected rule, with file and line, are written to `RuntimeFramework.log`.
