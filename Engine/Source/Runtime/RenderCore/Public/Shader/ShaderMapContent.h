#pragma once

#include "CoreMinimal.h"
#include "RenderCoreAPI.h"
#include "ShaderCore.h"
#if DURIN_WITH_EDITOR
#include "Shader/ShaderCompilerCore.h"
#endif
#include "Shader/ShaderParameterMap.h"

namespace Durin
{
	class FShaderType;
	class FVertexFactoryType;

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
		std::vector<const FShaderDescriptor*> Pass;
	};

	struct FShaderMapEntry
	{
		FShaderMapKey Key;
		uint32 ResourceIndex = INDEX_NONE_U32;
		FShaderBindingContent Bindings;
		std::shared_ptr<const FShaderBindingContext> Context;

		RENDERCORE_API auto Resolve(const FShaderCode& Stage) const -> std::expected<FResolvedShaderBindings, std::string>;
	};

	struct FShaderMapBuildContent
	{
		std::vector<FShaderMapEntry> Entries;
		std::vector<FShaderCode> Resources;

#if DURIN_WITH_EDITOR
		RENDERCORE_API static auto Build(std::span<const FShaderType* const> Types, const FShaderCompilerResult& Output,
			const FShaderTargetIdentity& Target) -> std::expected<FShaderMapBuildContent, std::string>;
#endif
	};
}
