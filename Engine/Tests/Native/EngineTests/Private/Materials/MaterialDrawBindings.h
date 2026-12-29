#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/MaterialShader.h"

namespace Durin::Testing
{
	inline auto SelectDrawShader(const FMaterialShaderMap& Map, const FMaterialShaderVariant& Variant)
		-> FMaterialShaders
	{
		const auto Descriptor = ResolveMaterialShaderEntry(Variant);
		const auto& Types = FShaderType::GetTypeList();
		const auto Type = std::ranges::find(Types, Variant.ShaderType, &FShaderType::GetName);
		if (!Descriptor || Type == Types.end()) return {};
		FMaterialShaderTypes Request;
		Request.AddShaderType(*Type, Variant.PermutationId);
		FMaterialShaders Selected;
		if (!Map.TryGetShaders(Request, Descriptor->VertexFactory, Selected)) return {};
		return Selected;
	}
}
