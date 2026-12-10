Scriptname ALDF_ProbeAliasScript extends ReferenceAlias
{AliasLockDeadlockFix in-game test probe. Counts OnMagicEffectApply events for the test effect that the engine relays to this player alias.}

MagicEffect Property TestEffect Auto
GlobalVariable Property EventCount Auto

Event OnMagicEffectApply(ObjectReference akCaster, MagicEffect akEffect)
	If akEffect == TestEffect
		Float n = EventCount.Mod(1.0)
		Debug.Trace("ALDF probe: OnMagicEffectApply count=" + n)
	EndIf
EndEvent
