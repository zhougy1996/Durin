#pragma once

#include "CoreMinimal.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/StrongObjectPtr.h"
#include "Materials/Material.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpressionInputs.h"
#include "Materials/MaterialDiagnostic.h"
#include "Materials/MaterialProperties.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "Materials/MaterialExpressionVector.h"

namespace Durin::Testing
{
	inline auto CompileForRendering(DMaterialInterface& Material, EMaterialQualityLevel Quality = EMaterialQualityLevel::High,
		ERHIFeatureLevel Level = ERHIFeatureLevel::SM5) -> std::shared_ptr<const FMaterialShaderMap>
	{
		Material.CacheResourceShadersForRendering(Level, Quality, EMaterialShaderPrecompileMode::Synchronous);
		return Material.GetGameThreadShaderMap(Level, Quality);
	}

	struct FMaterialTestGraph
	{
		FMaterialConfiguration Config;
		FMaterialRootInputs Outputs;
		std::vector<TStrongObjectPtr<DMaterialExpression>> Nodes;

		template<class T>
		auto Add() -> T*
		{
			auto* Node = NewObject<T>();
			Node->Id = FGuid::NewGuid();
			Nodes.emplace_back(Node);
			return Node;
		}

		template<class T = DMaterialExpressionScalarParameter>
		auto Parameter(FName Name) -> T*
		{
			auto* Node = Add<T>();
			Node->Metadata.Id = FGuid::NewGuid();
			Node->Metadata.Name = Name;
			return Node;
		}

		template<class T>
		auto Binary(DMaterialExpression* A, DMaterialExpression* B) -> T*
		{
			auto* Node = Add<T>();
			Node->A = {A};
			Node->B = {B};
			return Node;
		}

		auto ApplyTo(DMaterial& Owner) const -> FMaterialProgramValidationResult
		{
			Owner.SetEditCompileMode(EMaterialEditCompileMode::Manual);
			if (auto Result = Owner.SetMaterialConfiguration(Config); !Result) return Result;
			std::vector<DMaterialExpression*> Expressions;
			for (const auto& Node : Nodes) Expressions.push_back(Node.Get());
			return Owner.SetMaterialExpressions(Expressions, Outputs);
		}

		auto Compile(EMaterialQualityLevel Quality = EMaterialQualityLevel::High,
			ERHIFeatureLevel Level = ERHIFeatureLevel::SM5) const
			-> std::shared_ptr<const FMaterialShaderMap>
		{
			TStrongObjectPtr<DMaterial> Owner(NewObject<DMaterial>());
			if (!ApplyTo(*Owner)) return {};
			return CompileForRendering(*Owner, Quality, Level);
		}
	};

	// Collect each authored node once, including cycles and inactive inputs.
	inline auto SurfaceGraph(FMaterialRootInputs Outputs) -> FMaterialTestGraph
	{
		FMaterialTestGraph Graph;
		Graph.Outputs = std::move(Outputs);
		std::unordered_set<DMaterialExpression*> Seen;
		const auto Collect = [&](const FMaterialExpressionInput& Input) {
			if (auto* Node = Input.Expression.Get(); Node && Seen.insert(Node).second)
				Graph.Nodes.emplace_back(Node);
		};
		Collect(Graph.Outputs.Attributes);
		for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
			Collect(Graph.Outputs.Get(Field.Property).Connection);
		for (size_t I = 0; I < Graph.Nodes.size(); ++I)
			VisitStoredMaterialInputs(*Graph.Nodes[I], Collect);
		return Graph;
	}

	inline auto AddTintedTexture(FMaterialTestGraph& Graph) -> DMaterialExpression*
	{
		auto* UV = Graph.Add<DMaterialExpressionComponentMask>();
		UV->G = true;
		UV->Input = {Graph.Parameter<DMaterialExpressionVector4Parameter>("uv")};
		auto* Sample = Graph.Parameter<DMaterialExpressionTextureSampleParameter2D>("texture");
		Sample->UV.Connection = {UV};
		return Graph.Binary<DMaterialExpressionMultiply>(
			Graph.Parameter<DMaterialExpressionVector4Parameter>("tint"), Sample);
	}
}
