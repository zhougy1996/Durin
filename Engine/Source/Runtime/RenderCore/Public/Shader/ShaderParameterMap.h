#pragma once

#include "CoreMinimal.h"
#include "RenderCoreAPI.h"
#include "RHIShaderBindingLayout.h"
#include "RHIShaderParameters.h"
#include "Shader/ShaderDiagnostics.h"

namespace Durin
{
	class FShaderType;
	// One compiler-assigned resource location. No C++ member offsets belong here.
	struct FParameterAllocation
	{
		uint32 SetIndex = 0;
		uint32 BaseIndex = 0;
		uint32 Size = 1;
		ERHIBindingType Type = ERHIBindingType::UniformBuffer;
        EShaderResourceShape ResourceShape = EShaderResourceShape::Unknown;
        uint32 ConstantBufferSize = 0;
        std::vector<FShaderConstantMember> ConstantMembers;
		auto operator==(const FParameterAllocation&) const -> bool = default;
	};

	// Name-to-allocation compiler output, independent of parameter structure storage.
	class FShaderParameterMap
	{
	public:
		using FAllocationTable = std::map<std::string, FParameterAllocation, std::less<>>;
		RENDERCORE_API auto AddParameterAllocation(std::string_view Name, const FParameterAllocation& Allocation)
			-> FShaderOperationResult;
		RENDERCORE_API auto FindParameterAllocation(std::string_view Name) const -> const FParameterAllocation*;
		auto ContainsParameterAllocation(std::string_view Name) const -> bool { return FindParameterAllocation(Name) != nullptr; }
		auto GetParameterAllocations() const -> const FAllocationTable& { return ParameterMap; }
		auto operator==(const FShaderParameterMap&) const -> bool = default;
		RENDERCORE_API static auto FromReflection(const FShaderReflectionData& Reflection)
			-> std::expected<FShaderParameterMap, std::string>;
	private:
		FAllocationTable ParameterMap;
	};

	// Registration owns emitted names. Shader instances retain only resolved addresses.
	struct FShaderParameterHostBinding
	{
		std::string Name;
		uint32 Offset;
		EShaderParameterType Type;
	};

	// Compiled bridge between a C++ parameter structure and compiler allocations.
	class FShaderParameterBindings
	{
	public:
		auto GetResources() const -> std::span<const FShaderParameterBinding> { return Resources; }
		auto GetUniformBuffers() const -> std::span<const FShaderParameterBinding> { return UniformBuffers; }
		auto GetGraphUniformBuffers() const -> std::span<const FShaderParameterBinding> { return GraphUniformBuffers; }
		auto GetDescriptorCount() const -> size_t { return DescriptorCount; }
	private:
		auto Add(FShaderParameterBinding Binding) -> void;
		friend class FShaderType;
		friend class FVertexFactoryType;
		auto BindRegistered(std::span<const FShaderParameterHostBinding> Fields, const FShaderParameterMap& Map) -> void;
		std::vector<FShaderParameterBinding> Resources;
		std::vector<FShaderParameterBinding> UniformBuffers;
		std::vector<FShaderParameterBinding> GraphUniformBuffers;
		size_t DescriptorCount = 0;
	};
}
