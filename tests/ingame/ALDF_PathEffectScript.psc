Scriptname ALDF_PathEffectScript extends ActiveMagicEffect
{AliasLockDeadlockFix in-game test. Counts starts and finishes of the player alias ability that the path trials cast (ID 38753) and dispel (ID 38754). Having a script is what makes the engine pack OnEffectFinish's arguments during the dispel.}

GlobalVariable Property StartCount Auto
GlobalVariable Property FinishCount Auto

Event OnEffectStart(Actor akTarget, Actor akCaster)
	Float n = StartCount.Mod(1.0)
	Debug.Trace("ALDF path effect: OnEffectStart count=" + n)
EndEvent

Event OnEffectFinish(Actor akTarget, Actor akCaster)
	Float n = FinishCount.Mod(1.0)
	Debug.Trace("ALDF path effect: OnEffectFinish count=" + n)
EndEvent
