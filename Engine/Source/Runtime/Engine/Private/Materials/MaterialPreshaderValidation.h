#pragma once

#include "Materials/MaterialCompiledLayout.h"

namespace Durin
{
	struct FRHICapabilities;

	auto GetEmptyMaterialRenderLayout() -> const FMaterialRenderLayout&;

	auto GetMaterialResourceLimits(const FRHICapabilities* Capabilities) -> FMaterialCompilerResourceLimits;

#if DURIN_WITH_EDITOR
	namespace MaterialBuildPrivate
	{
		// Counts semantic walks across compiler workers during one isolated observation.
		class FScopedPreshaderAdmissions
		{
		public:
			ENGINE_API FScopedPreshaderAdmissions();
			ENGINE_API ~FScopedPreshaderAdmissions();
			FScopedPreshaderAdmissions(const FScopedPreshaderAdmissions&) = delete;
			auto operator=(const FScopedPreshaderAdmissions&) -> FScopedPreshaderAdmissions& = delete;
			ENGINE_API auto Count() const -> int32;
		};
	}
#endif
}
