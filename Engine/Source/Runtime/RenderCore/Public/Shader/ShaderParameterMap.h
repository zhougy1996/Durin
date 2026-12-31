#pragma once

#include "CoreMinimal.h"
#include "RenderCoreAPI.h"
#include "RHIShaderBindingLayout.h"
#include "Shader/ShaderParameterMetadata.h"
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

	class FMemoryReader;
	class FMemoryWriter;

	// The single portable ordering used by compiler emission and target restoration.
	template<class T>
	struct TShaderBindingOwners
	{
		T Generated;
		T Shader;
		T Factory;
		auto InOrder() { return std::array{&Generated, &Shader, &Factory}; }
	};
	using FShaderBindingOwners = TShaderBindingOwners<std::span<const FShaderParameterField>>;
	using FShaderBindingSlots = TShaderBindingOwners<std::vector<const FShaderDescriptor*>>;

	// Portable ranks concatenate generated resources, shader fields and factory fields in that order.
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
		RENDERCORE_API auto Write(FMemoryWriter& Writer) const -> void;
		RENDERCORE_API static auto Read(FMemoryReader& Reader)
			-> std::expected<FShaderBindingContent, std::string>;

		// Return descriptors in member order, with every physical address claimed exactly once.
		RENDERCORE_API auto MatchDescriptors(std::span<const FShaderDescriptor> Descriptors) const
			-> std::expected<std::vector<const FShaderDescriptor*>, std::string>;

		// One slot per owner-local declaration, null for an optimized-out optional member.
		auto ResolveOwners(FShaderBindingOwners Owners, std::span<const FShaderDescriptor> Descriptors) const
			-> std::expected<FShaderBindingSlots, std::string>;

		FXxHash128 SchemaIdentity{};
		std::vector<FMember> Members;
		auto operator==(const FShaderBindingContent&) const -> bool = default;
	};

	// Compiled bridge between a C++ parameter structure and compiler allocations.
	class FShaderParameterBindings
	{
	public:
		bool IsBound(uint32 Offset) const
		{
			return std::ranges::binary_search(Entries, Offset, {}, &FShaderParameterBinding::Offset);
		}
		auto GetEntries() const -> std::span<const FShaderParameterBinding> { return Entries; }
		auto GetDescriptorCount() const -> size_t { return DescriptorCount; }
	private:
		friend struct FShaderMapEntry;
		auto Relocate(const FRegisteredShaderParameters& Layout, std::span<const FShaderDescriptor* const> Fields)
			-> FShaderOperationResult;
		std::vector<FShaderParameterBinding> Entries;
		size_t DescriptorCount = 0;
	};
}
