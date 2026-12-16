#pragma once

#include "CoreMinimal.h"
#include "RHIAPI.h"
#include "RHIShaderParameters.h"

namespace Durin
{
	RHI_API auto BuildPipelineLayoutFromReflection(std::span<const FShaderReflectionData> Stages,
		FPipelineLayoutDesc& Out) -> std::expected<void, std::string>;

	// Published once per shader. Effective binding types can differ from compiler reflection.
	class FRHIShaderBindingLayout
	{
	public:
		RHI_API FRHIShaderBindingLayout(std::shared_ptr<const FShaderReflectionData> Reflection,
			std::span<const FShaderParameterBinding> Bindings, std::span<const FShaderParameterBinding> ElementBindings = {});
		auto GetReflection() const -> const FShaderReflectionData& { return *Effective; }

		// The fragment owns CPU descriptors only. A cached pair never retains a vertex shader.
		RHI_API auto GetGraphicsPipelineLayout(const FRHIShaderBindingLayout& Vertex) const
			-> std::expected<std::shared_ptr<const FPipelineLayoutDesc>, std::string>;

	private:
		std::shared_ptr<const FShaderReflectionData> Effective;
		struct FEntry
		{
			std::weak_ptr<const FShaderReflectionData> Vertex;
			std::shared_ptr<const FPipelineLayoutDesc> Layout;
		};
		mutable std::mutex Mutex;
		mutable std::vector<FEntry> Entries;
	};
}
