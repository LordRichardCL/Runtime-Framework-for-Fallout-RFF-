Scriptname RFF:Tasks Native Hidden
{Runtime Framework - async native jobs.

 Each job returns a task id (> 0) immediately and later calls, on the receiver:
   Function OnRuntimeTaskComplete(int aiTaskID, int aiResult)
 aiResult is a result handle: read it with the Get* functions below, then ReleaseResult.
 Unreleased results expire after iResultTtlSeconds (default 120).

 Inputs are captured on the main thread in one native pass, the heavy part runs on worker
 threads, so a scan of every loaded actor costs Papyrus a single call.}

; Loaded actors around the player, nearest first. Results are Actors.
int Function ScanActors(ScriptObject akReceiver, float afMaxDistance = 0.0, Keyword akKeyword = None, Faction akFaction = None, bool abOnlyHostile = false, bool abOnlyInCombat = false, bool abIncludeDead = false, int aiMaxResults = 128) native global

; Keeps (or drops, with abKeepMatches = false) forms carrying the keyword. References are
; checked through their base object. Results are Forms.
int Function FilterByKeyword(ScriptObject akReceiver, Form[] akForms, Keyword akKeyword, bool abKeepMatches = true) native global

; Evaluates a rule domain (see RFF:Rules) for a subject. Results are matched rule ids (strings).
; abExecute = true also runs the matched rules' actions on the main thread.
int Function EvaluateRulesAsync(ScriptObject akReceiver, string asDomain, Form akSubject = None, Form akOther = None, bool abExecute = true) native global

bool Function Cancel(int aiTaskID) native global

; ---- results
int Function GetResultCount(int aiResult) native global   ; -1 if expired/invalid
Form Function GetResultForm(int aiResult, int aiIndex) native global
Form[] Function GetResultForms(int aiResult) native global ; up to 128 entries (Papyrus array limit)
int Function GetResultInt(int aiResult, int aiIndex, int aiDefault = 0) native global
float Function GetResultFloat(int aiResult, int aiIndex, float afDefault = 0.0) native global
string Function GetResultString(int aiResult, int aiIndex) native global
bool Function ReleaseResult(int aiResult) native global
