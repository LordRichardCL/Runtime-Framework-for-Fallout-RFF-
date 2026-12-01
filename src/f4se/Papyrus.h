#pragma once

namespace rff::f4se::papyrus
{
	// Registers every RFF:* native. Passed to F4SE::PapyrusInterface::Register.
	bool Bind(RE::BSScript::IVirtualMachine* vm);
	// Runs the in-game self-test (main thread). Results: log + HUD summary.
	void LaunchSelfTest();
}
