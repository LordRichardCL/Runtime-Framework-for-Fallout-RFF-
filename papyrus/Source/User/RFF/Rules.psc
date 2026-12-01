Scriptname RFF:Rules Native Hidden
{Runtime Framework - data-driven rules: "when <conditions> then <actions>".

 Rule files live in Data/F4SE/Plugins/RuntimeFramework/Rules/*.json|*.csv and are merged at
 runtime, load-order aware (see docs/RULES.md). Scripts can add rules too, and can react to
 rules through the "Callback" action, delivered to receivers registered for the rule's domain:
   Function OnRuntimeRule(string asTag, Form akSubject, Form akOther, float afValue, int aiCount)}

; Adds rules from a JSON document (a rule object, an array, or {"plugin":..., "rules":[...]}).
; asOrigin groups them so they can be replaced or removed later. Returns rules accepted, -1 on error.
int Function RegisterRulesJson(string asJson, string asOrigin) native global
int Function RemoveRulesByOrigin(string asOrigin) native global
; Re-reads the rule directory (handy while authoring). Returns rules accepted.
int Function ReloadRuleFiles() native global

; Queues evaluation of a domain for akSubject on the main thread and runs matched actions.
; Fire-and-forget; use RFF:Tasks.EvaluateRulesAsync to learn which rules matched.
bool Function EvaluateRules(string asDomain, Form akSubject = None, Form akOther = None) native global

Function RegisterForRuleCallbacks(ScriptObject akReceiver, string asDomain) native global
Function UnregisterForRuleCallbacks(ScriptObject akReceiver, string asDomain) native global

int Function GetRuleCount() native global
bool Function HasRule(string asRuleId) native global
