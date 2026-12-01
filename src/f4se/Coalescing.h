#pragma once

namespace rff::f4se
{
	// Passive stabilization, phase 2: OnMagicEffectApply coalescing
	// ([Stabilization] sMagicEffectCoalescing = DryRun | Enforce). Call once game
	// data is ready. Does nothing when the mode is Off.
	void StartMagicEffectCoalescing();
}
