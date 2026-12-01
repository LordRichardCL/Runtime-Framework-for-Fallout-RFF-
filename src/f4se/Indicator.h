#pragma once

namespace rff::f4se
{
	// Starts the HUD corner status label ([Indicator] bEnabled). Call once game data is ready.
	void StartIndicator();
	// One-time HUD notification after a new game / load ([Indicator] bNotifyOnLoad).
	void NotifyLoaded();
}
