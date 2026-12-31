#pragma once

#include "CoreMinimal.h"
#include "RenderCoreAPI.h"
#include "Shader/ShaderDiagnostics.h"

namespace Durin
{
	// A compiler allocation describes a named range. The descriptor carries the exact view type.
	enum class EShaderParameterClass : uint8 { UniformBuffer, Sampler, SRV, UAV };
	struct FParameterAllocation
	{
		uint32 SetIndex = 0;
		uint32 BaseIndex = 0;
		uint32 Size = 1;
		EShaderParameterClass Type = EShaderParameterClass::UniformBuffer;
	};

	// Name-to-allocation compiler output, independent of parameter structure storage.
	class FShaderParameterMap
	{
	public:
		RENDERCORE_API auto GetRetainedSize() const -> uint64;
		void ForEachParameter(auto&& Visit) const
		{
			for (const auto& [Name, Allocation] : ParameterMap) Visit(Name, Allocation);
		}
		RENDERCORE_API auto FindParameterAllocation(std::string_view Name) const -> const FParameterAllocation*;
	private:
#if DURIN_WITH_EDITOR
		friend class FShaderCompilerOutput;
#endif
		using FAllocationTable = std::map<std::string, FParameterAllocation, std::less<>>;
		auto AddParameterAllocation(std::string Name, FParameterAllocation Allocation) -> FShaderOperationResult;
		FAllocationTable ParameterMap;
	};
}
