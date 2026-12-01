#pragma once

namespace rff::f4se
{
	// Passive stabilization, phase 2: OnMagicEffectApply and OnHit coalescing
	// ([Stabilization] sMagicEffectCoalescing / sHitCoalescing = DryRun | Enforce).
	// Call once game data is ready. Each event does nothing when its mode is Off.
	void StartCoalescing();
}
