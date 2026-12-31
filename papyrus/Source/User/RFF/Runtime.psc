Scriptname RFF:Runtime Native Hidden
{Runtime Framework for Fallout 4 - core API: version, event bus, timers, watches, diagnostics.

 RECEIVING EVENTS
 Any script (Quest, ReferenceAlias, ObjectReference, ActiveMagicEffect...) can receive
 events. Register it, then define the callback FUNCTION (not Event) on that script:

   Function OnRuntimeEvent(string asEventType, Form akSource, Form akTarget, Form akObject, \
                           float afValue, int aiCount, int aiAux)
   EndFunction

 Field meaning per event type is listed in docs/EVENTS.md. aiAux is a handle to extra
 detail (e.g. projectile on Hit) readable with GetAuxFloat/GetAuxForm/... for a short time.

 Callbacks for other features (define only the ones you use):
   Function OnRuntimeTimer(int aiTimerID)
   Function OnRuntimeTaskComplete(int aiTaskID, int aiResult)          ; see RFF:Tasks
   Function OnRuntimeRule(string asTag, Form akSubject, Form akOther, float afValue, int aiCount) ; see RFF:Rules

 Registrations and RFF:Data containers are saved with the game. Timers and watches are
 not: re-arm them when you receive the named event "RFF_GameLoaded".}

; ----------------------------------------------------------------------------- info

; Runtime version as MMmmpp (0.5.0 -> 500). 0 means the plugin is not installed.
int Function GetVersion() native global
; Papyrus API contract version. Bumped only on breaking changes.
int Function GetApiVersion() native global
; True once game data is loaded and the runtime is fully initialized.
bool Function IsReady() native global

; True if RFF is installed and at least the given version (MMmmpp).
bool Function IsInstalled(int aiMinVersion = 0) global
	return GetVersion() >= aiMinVersion && GetVersion() > 0
EndFunction

; ------------------------------------------------------------------------- event bus

; Event types: Hit, Death, EnterCombat, LeaveCombat, ItemAdded, ItemRemoved, Equip, Unequip,
; ActorCreated, ActorLoaded, ActorUnloaded, ActorValueChange, CellEnter, CellLeave,
; LocationChange, WeatherChange, QuestStageSet, GlobalChanged, Activate, MagicEffectApply,
; FurnitureEnter, FurnitureExit, SneakStart, FormDeleted.
; "On" prefixes and aliases ("OnHit", "CombatHit") are accepted.
; Registering twice is harmless. Returns false for unknown event types.
bool Function RegisterForEvent(Var akReceiver, string asEventType) native global

; Only deliver events whose source/target/object match (None = any).
bool Function RegisterForEventFiltered(Var akReceiver, string asEventType, Form akSource = None, Form akTarget = None, Form akObject = None) native global

; Receive mod-defined events posted with PostEvent (asName = "" receives all of them).
bool Function RegisterForNamedEvent(Var akReceiver, string asName) native global

bool Function UnregisterForEvent(Var akReceiver, string asEventType) native global
bool Function UnregisterForNamedEvent(Var akReceiver, string asName) native global
; Removes every event registration of this receiver. Returns how many were removed.
int Function UnregisterForAllEvents(Var akReceiver) native global

; Publish a mod-defined event. Delivered as OnRuntimeEvent(asName, ...) to receivers of
; RegisterForNamedEvent, ordered with all other events, rate-limited like everything else.
bool Function PostEvent(string asName, Form akSource = None, Form akTarget = None, Form akObject = None, float afValue = 0.0, int aiCount = 0) native global

; Extra event detail (aiAux of OnRuntimeEvent). Valid until the aux ring wraps (~8192 events).
float Function GetAuxFloat(int aiAux, string asKey, float afDefault = 0.0) native global
int Function GetAuxInt(int aiAux, string asKey, int aiDefault = 0) native global
Form Function GetAuxForm(int aiAux, string asKey) native global
string Function GetAuxString(int aiAux, string asKey, string asDefault = "") native global

; --------------------------------------------------------------------------- timers
; Real-time timers independent of script frame budget. Re-starting an id replaces it.
; Delivered as OnRuntimeTimer(aiTimerID). Not saved: re-arm on "RFF_GameLoaded".

bool Function StartRuntimeTimer(Var akReceiver, float afSeconds, int aiTimerID = 0) native global
bool Function StartRuntimePeriodicTimer(Var akReceiver, float afInterval, int aiTimerID = 0) native global
bool Function CancelRuntimeTimer(Var akReceiver, int aiTimerID = 0) native global
int Function CancelAllRuntimeTimers(Var akReceiver) native global

; --------------------------------------------------------------------------- watches
; Turn state without engine events into events (sampled 10x per second on the main thread).

; Fires ActorValueChange (source = actor, object = AV, value = delta, count = new value rounded)
; when the value moved by at least afThreshold.
bool Function WatchActorValue(Actor akActor, ActorValue akAV, float afThreshold = 1.0) native global
bool Function UnwatchActorValue(Actor akActor, ActorValue akAV) native global
; Fires GlobalChanged (object = global, value = delta, count = new value rounded).
bool Function WatchGlobal(GlobalVariable akGlobal) native global
bool Function UnwatchGlobal(GlobalVariable akGlobal) native global
; Fires QuestStageSet (object = quest, count = new stage) when a stage is set. On 1.10.163 that
; includes stages below the quest's current (highest) one; on Next-Gen only a new highest stage.
bool Function WatchQuest(Quest akQuest) native global
bool Function UnwatchQuest(Quest akQuest) native global

; ----------------------------------------------------------------------- diagnostics

; "Normal", "Elevated" or "Critical": how busy the main thread / VM currently is.
string Function GetLoadLevel() native global
; Multi-line report: queues, throttling, drops, task and cache stats.
string Function GetDiagnostics() native global
; Writes the report to Documents/My Games/Fallout4/F4SE/RuntimeFramework.log
Function DumpDiagnostics() native global
; Papyrus Health Monitor ([Stabilization] bEnablePapyrusMonitor): VM load, stack dumps and the
; scripts causing the most errors. Also written to the log.  Console: cgf "RFF:Runtime.GetPapyrusReport"
string Function GetPapyrusReport() native global
; Switch the runaway throttle between "DryRun" and "Enforce" mid-game, for an A/B test in one
; session; the report then shows errors/s while flagged for each mode. Returns a message.
; Console:  cgf "RFF:Runtime.SetRunawayThrottleMode" "Enforce"
string Function SetRunawayThrottleMode(string asMode) native global
; Live VM health from the monitor (0 / "Normal" while the monitor is off).
int Function GetVMSuspendedStacks() native global
int Function GetVMRunningStacks() native global
int Function GetStackDumpCount() native global
string Function GetVMLoadLevel() native global
; Seconds in which an event storm was seen (phase 2 dry run).
int Function GetEventStormSeconds() native global
; Checks every subsystem against the live game; PASS/FAIL lines go to the log and a summary to
; the HUD about a second later. From the console:  cgf "RFF:Runtime.RunSelfTest"
string Function RunSelfTest() native global
