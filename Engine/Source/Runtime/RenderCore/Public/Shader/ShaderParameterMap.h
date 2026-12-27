#pragma once

#include "CoreMinimal.h"
#include "RenderCoreAPI.h"
#include "RHIShaderBindingLayout.h"
#include "RHIShaderParameters.h"
#include "Shader/ShaderDiagnostics.h"
#include "Shader/ShaderParameterSchema.h"

namespace Durin
{
	// One compiler-assigned resource location. No C++ member offsets belong here.
	struct FParameterAllocation
	{
		uint32 SetIndex = 0;
		uint32 BaseIndex = 0;
		uint32 Size = 1;
		ERHIBindingType Type = ERHIBindingType::UniformBuffer;
	};

	// Name-to-allocation compiler output, independent of parameter structure storage.
	class FShaderParameterMap
	{
	public:
		RENDERCORE_API auto GetRetainedSize() const -> uint64;
		void ForEachParameter(auto&& Visit) const
		{
			for (const auto& [Name, Entry] : ParameterMap) Visit(Name, Entry.Allocation);
		}
		RENDERCORE_API auto FindParameterAllocation(std::string_view Name) const -> const FParameterAllocation*;
	private:
#if DURIN_WITH_EDITOR
		friend class FShaderCompilerOutput;
#endif
		struct FEntry
		{
			FParameterAllocation Allocation;
			uint32 FactIndex;
		};
		using FAllocationTable = std::map<std::string, FEntry, std::less<>>;
		auto AddParameterAllocation(const std::string& Name, const FShaderDescriptor& Resource) -> FShaderOperationResult;
		FAllocationTable ParameterMap;
	};

	class FBinaryReader;
	class FBinaryWriter;

	// Member indices are ranks of qualified paths within the matching canonical schema.
	struct FShaderBindingContent
	{
		struct FMember
		{
			uint32 MemberIndex;
			EShaderParameterType Type;
			uint32 SetIndex;
			uint32 BindingIndex;
			uint32 ArraySize;
			auto operator==(const FMember&) const -> bool = default;
		};
		static constexpr uint32 Version = 1;
		RENDERCORE_API auto Write(FBinaryWriter& Writer) const -> void;
		RENDERCORE_API static auto Read(FBinaryReader& Reader, FXxHash128 Identity)
			-> std::expected<FShaderBindingContent, std::string>;

		// Return descriptors in member order, with every physical address claimed exactly once.
		RENDERCORE_API auto MatchDescriptors(std::span<const FShaderDescriptor> Descriptors) const
			-> std::expected<std::vector<const FShaderDescriptor*>, std::string>;

		FXxHash128 SchemaIdentity{};
		std::vector<FMember> Members;
		auto operator==(const FShaderBindingContent&) const -> bool = default;
	};

	// Transient join. Indices refer to the supplied canonical declaration sequence.
	struct FShaderParameterMatch
	{
		uint32 MemberIndex;
		FParameterAllocation Allocation;
	};

	// Compiled bridge between a C++ parameter structure and compiler allocations.
	class FShaderParameterBindings
	{
	public:
		RENDERCORE_API static auto Resolve(const FRegisteredShaderParameters& Layout, const FShaderBindingContent& Content)
			-> std::expected<FShaderParameterBindings, std::string>;
		auto GetResources() const -> std::span<const FShaderParameterBinding> { return Resources; }
		auto GetUniformBuffers() const -> std::span<const FShaderParameterBinding> { return UniformBuffers; }
		auto GetGraphUniformBuffers() const -> std::span<const FShaderParameterBinding> { return GraphUniformBuffers; }
		auto GetDescriptorCount() const -> size_t { return DescriptorCount; }
	private:
		auto Add(FShaderParameterBinding Binding) -> void;
		std::vector<FShaderParameterBinding> Resources;
		std::vector<FShaderParameterBinding> UniformBuffers;
		std::vector<FShaderParameterBinding> GraphUniformBuffers;
		size_t DescriptorCount = 0;
	};
}
