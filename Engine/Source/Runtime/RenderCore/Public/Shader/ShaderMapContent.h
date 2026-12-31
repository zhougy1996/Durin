#pragma once

#include "CoreMinimal.h"
#include "RenderCoreAPI.h"
#include "ShaderCore.h"
#include "Shader/ShaderParameterMetadata.h"
#include "Shader/ShaderParameterSchema.h"
#include "Hash/XxHash.h"

namespace Durin
{
	class FShaderType;
	class FVertexFactoryType;

#if DURIN_WITH_EDITOR
	class FShaderCompilerOutput;

	// The caller chooses the field groups and their portable rank order.
	RENDERCORE_API auto BindShaderParameters(const FShaderCompilerOutput& Output,
		std::initializer_list<std::span<const FShaderParameterField>> Groups)
		-> std::expected<std::vector<uint32>, std::string>;
#endif

	struct FShaderBindingContent
	{
		static constexpr uint32 Version = 2;
		FXxHash128 SchemaIdentity{};
		// One member rank per descriptor, in canonical (set, binding) order.
		std::vector<uint32> MemberIndices;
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
		std::vector<FShaderParameterBinding> Entries;
		size_t DescriptorCount = 0;
	};

	struct FShaderMapKey
	{
		const FShaderType* Type = nullptr;
		uint32 PermutationId = 0;
		const FVertexFactoryType* Factory = nullptr;
		auto operator<=>(const FShaderMapKey&) const = default;
	};

	// Additional declarations supplied only during synchronous map construction.
	struct FShaderBindingContext
	{
		virtual ~FShaderBindingContext() = default;
		FXxHash128 Identity;
		std::span<const FShaderParameterField> Generated;
	};

	struct FResolvedShaderBindings
	{
		FShaderParameterBindings Common;
		FShaderParameterBindings Factory;
		// Owner-local field indices, with null slots for pruned optional declarations.
		std::vector<const FShaderDescriptor*> Generated;
	};

	struct FShaderMapEntry
	{
		FShaderMapKey Key;
		uint32 ResourceIndex = INDEX_NONE_U32;
		FShaderBindingContent Bindings;
		const FShaderBindingContext* Context = nullptr;

		RENDERCORE_API auto Resolve(const FShaderCode& Stage) const -> std::expected<FResolvedShaderBindings, std::string>;
	};
}
