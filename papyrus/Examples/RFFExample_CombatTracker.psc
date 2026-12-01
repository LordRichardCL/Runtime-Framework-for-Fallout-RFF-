Scriptname RFFExample_CombatTracker extends Quest
{Example: track every hit on the player and every kill, with zero polling and no cloak spells.
 Attach to a start-game-enabled quest.}

Event OnQuestInit()
	Setup()
EndEvent

Function Setup()
	if !RFF:Runtime.IsInstalled(500)
		Debug.Trace("RFFExample: Runtime Framework not installed")
		return
	endif
	; Only hits where the player is the victim.
	RFF:Runtime.RegisterForEventFiltered(self, "Hit", akTarget = Game.GetPlayer())
	RFF:Runtime.RegisterForEvent(self, "Death")
	; Our own heartbeat, and the "game loaded" notice to re-arm it (timers aren't saved).
	RFF:Runtime.RegisterForNamedEvent(self, "RFF_GameLoaded")
	RFF:Runtime.StartRuntimePeriodicTimer(self, 30.0, 1)
EndFunction

Function OnRuntimeEvent(string asEventType, Form akSource, Form akTarget, Form akObject, float afValue, int aiCount, int aiAux)
	if asEventType == "Hit"
		RFF:Data.MapAddFloat("RFFExample", "Stats", "damageTaken", afValue)
		Form projectile = RFF:Runtime.GetAuxForm(aiAux, "projectile")
	elseif asEventType == "Death"
		if akSource == Game.GetPlayer()
			RFF:Data.MapAddInt("RFFExample", "Stats", "kills")
			RFF:Data.SetAddForm("RFFExample", "KilledBases", (akTarget as Actor).GetActorBase())
		endif
	elseif asEventType == "RFF_GameLoaded"
		RFF:Runtime.StartRuntimePeriodicTimer(self, 30.0, 1)
	endif
EndFunction

Function OnRuntimeTimer(int aiTimerID)
	; Who is fighting right now? One native call instead of a cloak spell.
	Actor[] fighters = RFF:Cache.GetActorsInCombat()
	Debug.Trace("RFFExample: " + fighters.Length + " actors in combat, " + \
		RFF:Data.MapGetInt("RFFExample", "Stats", "kills") + " kills so far, load " + RFF:Runtime.GetLoadLevel())
	; Heavy lifting off the VM: hostile actors within 4000 units, nearest first.
	RFF:Tasks.ScanActors(self, 4000.0, abOnlyHostile = true)
EndFunction

Function OnRuntimeTaskComplete(int aiTaskID, int aiResult)
	Form[] hostiles = RFF:Tasks.GetResultForms(aiResult)
	RFF:Tasks.ReleaseResult(aiResult)
	if hostiles.Length > 0
		Debug.Trace("RFFExample: nearest hostile is " + hostiles[0])
	endif
EndFunction
