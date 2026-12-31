# Event reference

Callback signature, defined as a **Function** on the registered script:

```papyrus
Function OnRuntimeEvent(string asEventType, Form akSource, Form akTarget, Form akObject, \
                        float afValue, int aiCount, int aiAux)
```

`asEventType` is the canonical name from the table below, or the event's name for events posted with `PostEvent`. When accepting registrations, names are case-insensitive, may carry an `On` prefix, and may use the listed alias.

| Event (alias) | Source | Target | Object | Value | Count | Aux keys | Engine origin |
|---|---|---|---|---|---|---|---|
| `Hit` (`CombatHit`) | aggressor | victim | weapon / spell source | damage (when hit data exists) | 1 | `projectile`, `damage`, `usesHitData` | `TESHitEvent` |
| `Death` (`CombatDeath`) | killer | victim | — | — | — | — | `TESDeathEvent` (when fully dead) |
| `EnterCombat` (`CombatStart`) | actor | combat target | — | — | 1 | — | combat poller (loaded actors, 10×/s); fires again if the target changes |
| `LeaveCombat` (`CombatEnd`) | actor | last target | — | — | 0 | — | combat poller (also when an actor unloads mid-fight) |
| `ItemAdded` (`InventoryAdd`) ⊕ | giving container (or None) | receiving container | item base | — | count | — | `TESContainerChangedEvent` |
| `ItemRemoved` (`InventoryRemove`) ⊕ | losing container | destination (or None) | item base | — | count | — | `TESContainerChangedEvent` |
| `Equip` | actor | — | item base | — | 1 | — | `TESEquipEvent` |
| `Unequip` | actor | — | item base | — | 1 | — | `TESEquipEvent` |
| `ActorCreated` (`ActorSpawned`) | actor ref | — | actor base | — | — | — | `TESInitScriptEvent` (actors only) |
| `ActorLoaded` (`ActorAttached`) | actor ref | — | cell | — | — | — | `TESObjectLoadedEvent` |
| `ActorUnloaded` (`ActorDetached`) | actor ref | — | cell | — | — | — | `TESObjectLoadedEvent` |
| `ActorValueChange` (`AVChange`) ⊕ | actor | — | ActorValue | delta | new value (rounded) | — | watch poller (`WatchActorValue`) |
| `CellEnter` | player | cell | — | — | — | — | `BGSActorCellEvent` |
| `CellLeave` | player | cell | — | — | — | — | `BGSActorCellEvent` |
| `LocationChange` | old location | new location | player | — | — | — | poller (only while someone listens) |
| `WeatherChange` | old weather | new weather | — | — | — | — | poller (only while someone listens) |
| `QuestStageSet` | — | — | quest | — | new stage | — | watch poller (`WatchQuest`): one event per newly done stage; on Next-Gen only when the highest stage changes |
| `GlobalChanged` ⊕ | — | — | global | delta | new value (rounded) | — | watch poller (`WatchGlobal`) |
| `Activate` (`Activated`) | activator | activated ref | its base form | — | — | — | `TESActivateEvent` |
| `MagicEffectApply` (`EffectApplied`) ⊕ | caster | target | magic effect | — | 1 | — | `TESMagicEffectApplyEvent` |
| `FurnitureEnter` (`SitDown`) | actor | furniture ref | furniture base | — | — | — | `TESFurnitureEvent` |
| `FurnitureExit` (`GetUp`) | actor | furniture ref | furniture base | — | — | — | `TESFurnitureEvent` |
| `SneakStart` (`EnterSneaking`) | actor | — | — | — | — | — | `TESEnterSneakingEvent` |
| `FormDeleted` | — | — | deleted form | — | — | — | `TESFormDeleteEvent`; RFF also drops the form from its caches |
| *your name* | as posted | as posted | as posted | as posted | as posted | — | `RFF:Runtime.PostEvent` / C API |

⊕ **Coalescable.** If several events with the same type, source, target and object are waiting at once (because the game is busy), they merge into one callback with summed value and count. Turn this off with `bCoalesce = false`.

**Aux data** (`aiAux`) points into a ring buffer of `iAuxSlots` entries. Read it during the callback. A handle whose slot has been reused reads as expired, returning your default value, never another event's data.

**Quest stages:** a quest's "current stage" is the *highest* one done so far, so a lower stage set later doesn't show in it. Since 0.21.0 RFF reads the stages themselves on 1.10.163 and sends one event for each that becomes done. Setting a stage that's already done sends nothing.

**Why some events are polled:** the CommonLibF4 build RFF targets has no access to an engine event for combat-state changes or quest stages. The 1.10.163 engine does have both, but reaching them would need fixed addresses. Sampling loaded actors 10 times a second costs a few microseconds and needs no hooks, so it is safe on 1.10.163 and Next-Gen alike.

**Reserved named events:** `RFF_GameLoaded` is posted after every save load, with count = runtime version. Use it to re-arm timers and watches.

## Other callbacks

```papyrus
Function OnRuntimeTimer(int aiTimerID)
Function OnRuntimeTaskComplete(int aiTaskID, int aiResult)
Function OnRuntimeRule(string asTag, Form akSubject, Form akOther, float afValue, int aiCount)
```

Define only the ones you use. A receiver that doesn't define a callback simply doesn't receive it. After `iQuarantineAfterFailures` consecutive failed deliveries the registration is removed and a warning is logged.
