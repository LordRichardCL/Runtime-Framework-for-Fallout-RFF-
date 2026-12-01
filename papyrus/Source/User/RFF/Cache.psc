Scriptname RFF:Cache Native Hidden
{Runtime Framework - answers maintained by the event bus, so you don't have to poll.

 Actor state is tracked for every actor that has fired a combat/lifecycle event since it
 loaded. Functions return a neutral value (false / None / 0) for actors never seen.}

bool Function IsKnown(Actor akActor) native global
bool Function IsInCombat(Actor akActor) native global
Actor Function GetCombatTarget(Actor akActor) native global
Actor Function GetLastAttacker(Actor akActor) native global
Form Function GetLastWeapon(Actor akActor) native global
Actor Function GetKiller(Actor akActor) native global
; Total damage taken since the actor last loaded.
float Function GetDamageTaken(Actor akActor) native global
int Function GetHitsTaken(Actor akActor) native global
int Function GetHitsDealt(Actor akActor) native global
; Seconds since the actor was last hit, or -1.0 if never.
float Function GetSecondsSinceLastHit(Actor akActor) native global
; Every known actor currently in combat (no cloak spell needed). Up to 128.
Actor[] Function GetActorsInCombat() native global
Actor[] Function GetLoadedActors() native global

; Starts tracking a container (snapshot happens on the next frame). From then on its
; contents are maintained from ItemAdded/ItemRemoved events with no further game calls.
bool Function TrackInventory(ObjectReference akContainer) native global
Function UntrackInventory(ObjectReference akContainer) native global
; Count of akItem in a tracked container, or -1 if the container isn't tracked (yet).
int Function GetItemCount(ObjectReference akContainer, Form akItem) native global

; Keyword test on a base form (references use their base object). Cached after first use.
bool Function HasKeyword(Form akForm, Keyword akKeyword) native global
