#pragma once

#include "CoreMinimal.h"

#include "RHIResources.h"
#include "RHIShaderParameters.h"

namespace Durin
{
	struct FRHIShaderBufferBinding
	{
		FRHIBuffer* Buffer;
		FRHIBufferViewDesc Range;
	};

	inline auto ShaderBufferAccess(ERHIBindingType Type, bool Compute) -> ERHIAccess
	{
		if (Type == ERHIBindingType::BufferSRV || Type == ERHIBindingType::TexelBufferSRV)
			return Compute ? ERHIAccess::ComputeShaderRead : ERHIAccess::GraphicsShaderRead;
		if (IsBufferUAVBinding(Type))
			return Compute ? ERHIAccess::ComputeShaderReadWrite : ERHIAccess::GraphicsShaderReadWrite;
		return Compute ? ERHIAccess::ComputeUniformRead : ERHIAccess::GraphicsUniformRead;
	}

	// Dynamic offsets are supplied at bind time and are excluded from descriptor identity.
	inline auto ResolveShaderBufferBinding(const FRHIShaderParameterResource& Parameter) -> FRHIShaderBufferBinding
	{
		if (IsBufferBinding(Parameter.Type))
		{
			require(MatchesShaderView(Parameter.Resource, Parameter.Type));
			const auto* View = static_cast<const FRHIView*>(Parameter.Resource);
			return {View->GetBuffer(), View->GetDesc().Buffer};
		}
		if (Parameter.Resource->GetResourceType() == ERHIResourceType::UniformBufferView)
		{
			const auto* View = static_cast<const FRHIUniformBufferView*>(Parameter.Resource);
			return {View->GetBuffer(), View->GetDesc()};
		}
		check(IsBufferResource(Parameter.Resource));
		auto* Buffer = static_cast<FRHIBuffer*>(Parameter.Resource);
		const uint64 Size = Parameter.Size ? Parameter.Size : Buffer->GetSize() - Parameter.Offset;
		return {Buffer, {Parameter.Type == ERHIBindingType::UniformBufferDynamic ? 0u : Parameter.Offset,
			Size, ERHIBufferViewType::Uniform}};
	}
}
