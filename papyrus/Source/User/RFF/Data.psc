Scriptname RFF:Data Native Hidden
{Runtime Framework - native containers shared across scripts and mods.

 Containers are addressed by (namespace, name); use your mod name as the namespace.
 Kinds: Map (string key -> value), Set (unique values), List (indexed), Queue (FIFO).
 A container is created on first write and keeps its kind; using it as another kind fails.
 Everything is thread-safe and saved in the co-save unless marked transient.
 Keys and string values compare case-insensitively, like Papyrus strings.}

; ---- Map
Function MapSetInt(string asNs, string asName, string asKey, int aiValue) native global
Function MapSetFloat(string asNs, string asName, string asKey, float afValue) native global
Function MapSetString(string asNs, string asName, string asKey, string asValue) native global
Function MapSetForm(string asNs, string asName, string asKey, Form akValue) native global
int Function MapGetInt(string asNs, string asName, string asKey, int aiDefault = 0) native global
float Function MapGetFloat(string asNs, string asName, string asKey, float afDefault = 0.0) native global
string Function MapGetString(string asNs, string asName, string asKey, string asDefault = "") native global
Form Function MapGetForm(string asNs, string asName, string asKey) native global
; Atomic increment; returns the new value. Safe when many scripts update the same key.
int Function MapAddInt(string asNs, string asName, string asKey, int aiDelta = 1) native global
float Function MapAddFloat(string asNs, string asName, string asKey, float afDelta) native global
bool Function MapHasKey(string asNs, string asName, string asKey) native global
bool Function MapRemoveKey(string asNs, string asName, string asKey) native global
string[] Function MapKeys(string asNs, string asName) native global

; ---- Set
bool Function SetAddForm(string asNs, string asName, Form akValue) native global
bool Function SetAddInt(string asNs, string asName, int aiValue) native global
bool Function SetAddString(string asNs, string asName, string asValue) native global
bool Function SetHasForm(string asNs, string asName, Form akValue) native global
bool Function SetHasInt(string asNs, string asName, int aiValue) native global
bool Function SetHasString(string asNs, string asName, string asValue) native global
bool Function SetRemoveForm(string asNs, string asName, Form akValue) native global
bool Function SetRemoveInt(string asNs, string asName, int aiValue) native global
bool Function SetRemoveString(string asNs, string asName, string asValue) native global

; ---- List
Function ListAddForm(string asNs, string asName, Form akValue) native global
Function ListAddInt(string asNs, string asName, int aiValue) native global
Function ListAddFloat(string asNs, string asName, float afValue) native global
Function ListAddString(string asNs, string asName, string asValue) native global
Form Function ListGetForm(string asNs, string asName, int aiIndex) native global
int Function ListGetInt(string asNs, string asName, int aiIndex, int aiDefault = 0) native global
float Function ListGetFloat(string asNs, string asName, int aiIndex, float afDefault = 0.0) native global
string Function ListGetString(string asNs, string asName, int aiIndex, string asDefault = "") native global
bool Function ListSetForm(string asNs, string asName, int aiIndex, Form akValue) native global
bool Function ListSetInt(string asNs, string asName, int aiIndex, int aiValue) native global
bool Function ListRemoveAt(string asNs, string asName, int aiIndex) native global
int Function ListFindForm(string asNs, string asName, Form akValue) native global
int Function ListFindInt(string asNs, string asName, int aiValue) native global

; ---- Queue
Function QueuePushForm(string asNs, string asName, Form akValue) native global
Function QueuePushInt(string asNs, string asName, int aiValue) native global
Function QueuePushString(string asNs, string asName, string asValue) native global
Form Function QueuePopForm(string asNs, string asName) native global
int Function QueuePopInt(string asNs, string asName, int aiDefault = 0) native global
string Function QueuePopString(string asNs, string asName, string asDefault = "") native global
Form Function QueuePeekForm(string asNs, string asName) native global

; ---- Any container
; Element count, or -1 if the container doesn't exist.
int Function Count(string asNs, string asName) native global
bool Function Exists(string asNs, string asName) native global
; Form values of any container kind (Map: in key order). Up to 128 entries.
Form[] Function ToFormArray(string asNs, string asName) native global
bool Function Clear(string asNs, string asName) native global
bool Function Delete(string asNs, string asName) native global
int Function DeleteNamespace(string asNs) native global
; Transient containers are not written to the save.
Function SetTransient(string asNs, string asName, bool abTransient = true) native global
string[] Function ContainerNames(string asNs) native global
