#pragma once

namespace rff::f4se
{
	// Passive stabilization, phase 1: subscribe the Papyrus Health Monitor to the
	// VM's own StatsEvent and LogEvent ([Stabilization] bEnablePapyrusMonitor).
	// Read-only; no hooks. Call once game data is ready.
	void StartStabilization();
}
