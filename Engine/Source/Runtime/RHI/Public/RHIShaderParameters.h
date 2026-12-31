#pragma once

#include "CoreMinimal.h"

#include "RHIAPI.h"
#include "RHIFwd.h"
#include "RHIShaderBindingLayout.h"

namespace Durin
{
	// Carries one resolved RHI resource binding for command submission.
	struct FRHIShaderParameterResource
	{
		FRHIResource* Resource = nullptr;
		uint32 SetIndex = 0;
		uint32 BindingIndex = 0;
		uint32 ArrayElement = 0;
		ERHIBindingType Type = ERHIBindingType::UniformBuffer;
		uint32 Offset = 0;
		uint32 Size = 0;
		// Index of a resource member in Resource (a logical Uniform Buffer), or direct binding.
		uint32 ResourceIndex = INDEX_NONE_U32;
		auto operator==(const FRHIShaderParameterResource&) const -> bool = default;
	};

} // namespace Durin
