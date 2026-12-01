#pragma once

#include "rff_api.h"

namespace rff
{
	class Runtime;

	// Binds the exported C API to a runtime instance (nullptr to unbind).
	void SetApiRuntime(Runtime* runtime) noexcept;
	[[nodiscard]] const RFF_API_V1* GetApi() noexcept;
}
