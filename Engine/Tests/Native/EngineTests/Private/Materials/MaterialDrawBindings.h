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

	// Compare the resources seen by draw submission across Editor and Game, independent of record order.
	inline auto DescribeDrawBindings(const FMaterialShaderMap& Map) -> std::string
	{
		std::vector<std::string> Rows;
		for (const auto& Entry : Map.GetCompilationOutput().Entries)
		{
			const auto Selected = SelectDrawShader(Map, Entry);
			if (!Selected) return {};
			const auto& Layout = Selected.GetShader(Entry.Shader.Frequency)->GetMaterialBindingLayout();
			const auto Key = std::format("{}/{}/{}/{}", Entry.Shader.ShaderType, Entry.Shader.PermutationId,
				Entry.VertexFactoryType, Layout.UsesMaterialView());
			Rows.push_back(Key);
			for (const auto& R : Layout.GetEntries())
				Rows.push_back(std::format("{}/resource/{}/{}/{}/{}/{}/{}", Key, uint32(R.Storage), R.ResourceIndex,
					uint32(R.Type), R.SetIndex, R.BindingIndex, R.ConstantBufferSize));
			for (const auto& R : Layout.GetSceneEntries())
				Rows.push_back(std::format("{}/scene/{}/{}/{}/{}", Key, uint32(R.Provider.Role),
					uint32(R.Type), R.SetIndex, R.BindingIndex));
		}
		std::ranges::sort(Rows);
		std::string Result;
		for (const auto& Row : Rows) Result += Row + "|";
		return Result;
	}
}
