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

	struct FShaderBindingLayout
	{
		virtual ~FShaderBindingLayout() = default;
	};

	struct FShaderMapEntry
	{
		FShaderMapKey Key;
		uint32 ResourceIndex = INDEX_NONE_U32;
		FShaderBindingContent Bindings;
		std::shared_ptr<const FShaderBindingLayout> SpecializedBindings;

		RENDERCORE_API auto Resolve(const FShaderCode& Stage) const -> std::expected<FShaderParameterBindings, std::string>;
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
