Scriptname RFF:Bootstrap extends Quest
{Optional bootstrap quest for RuntimeFramework.esl (start game enabled, run once: off).

 The native plugin initializes itself; this quest exists so that load-order tools and
 players can see RFF is active, and to warn loudly when the DLL is missing or outdated
 (for example after a game update that F4SE doesn't support yet).}

int Property MinimumVersion = 500 Auto Const
{Lowest runtime version (MMmmpp) the bundled scripts were written for.}

Message Property RFF_MissingMessage Auto Const
{Optional message shown when the plugin DLL is not loaded.}

Event OnQuestInit()
	Check()
	RegisterForRemoteEvent(Game.GetPlayer(), "OnPlayerLoadGame")
EndEvent

Event Actor.OnPlayerLoadGame(Actor akSender)
	Check()
EndEvent

Function Check()
	int version = RFF:Runtime.GetVersion()
	if version <= 0
		Debug.Trace("[RFF] RuntimeFramework.dll is not loaded. Is F4SE installed and up to date?", 2)
		if RFF_MissingMessage
			RFF_MissingMessage.Show()
		endif
	elseif version < MinimumVersion
		Debug.Trace("[RFF] RuntimeFramework.dll " + version + " is older than the scripts expect (" + MinimumVersion + ")", 1)
	else
		Debug.Trace("[RFF] Runtime Framework " + version + " ready (API " + RFF:Runtime.GetApiVersion() + ")")
	endif
EndFunction
