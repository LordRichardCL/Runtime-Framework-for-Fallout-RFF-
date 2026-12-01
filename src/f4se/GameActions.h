#pragma once

#include "rff/Rules.h"

namespace rff::f4se
{
	// Registers engine-backed rule actions (AddItem, RemoveItem, ModActorValue,
	// SetActorValue, SetGlobal, Notify) on top of the core's built-ins.
	void RegisterGameActions(ActionRegistry& actions);
}
