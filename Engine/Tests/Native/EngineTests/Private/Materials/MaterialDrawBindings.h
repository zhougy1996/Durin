#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/MaterialShader.h"

namespace Durin::Testing
{
	inline auto SelectDrawShader(const FMaterialShaderMap& Map, const FMaterialShaderEntryRequest& Entry)
		-> FMaterialShaders
	{
		const auto Descriptor = ResolveMaterialShaderEntry(Entry.GetVariant());
		const auto& Types = FShaderType::GetTypeList();
		const auto Type = std::ranges::find(Types, Entry.Shader.ShaderType, &FShaderType::GetName);
		if (!Descriptor || Type == Types.end()) return {};
		FMaterialShaderTypes Request;
		Request.AddShaderType(*Type, Entry.Shader.PermutationId);
		FMaterialShaders Selected;
		if (!Map.TryGetShaders(Request, Descriptor->VertexFactory, Selected)) return {};
		return Selected;
	}
}
