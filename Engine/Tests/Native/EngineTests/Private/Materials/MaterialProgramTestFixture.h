#pragma once

#include "CoreMinimal.h"
#include "MaterialExpressionRecipeTestSupport.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "DObject/Package.h"
#include "Materials/MaterialExpressionInputs.h"
#include "Materials/MaterialAttributeDefinitionMap.h"

#include "MaterialTestSupport.h"
#include "Materials/MaterialFunction.h"
#include "Editor/EditorTransactionTestSupport.h"

#include "DObject/DefaultObjectGraph.h"
#include "DObject/MathStructs.h"
#include "StaticMesh/StaticMeshDerivedData.h"


namespace
{
	auto CaptureMaterialExpressions(const Durin::DMaterial& Material) -> Durin::Testing::FTestMaterialExpressionGraph
	{
		Durin::Testing::FTestMaterialExpressionGraph Graph;
		Graph.Outputs = Material.CaptureRootInputs();
		for (const auto& Expression : Material.GetExpressionCollection().Expressions)
			Graph.Expressions.emplace_back(Durin::DuplicateObject(Expression.Get(), Durin::GetTransientPackage(), Durin::NAME_None).value());
		const auto Rebind = [&](Durin::FMaterialExpressionInput& Input) {
			if (!Input.Expression) return;
			const auto Source = std::ranges::find_if(Graph.Expressions, [&](const auto& E) { return E->Id == Input.GetExpressionId(); });
			if (Source != Graph.Expressions.end()) Input.Expression = Source->Get();
		};
		for (const auto& Node : Graph.Expressions) Durin::VisitStoredMaterialInputs(*Node, Rebind);
		Rebind(Graph.Outputs.Attributes);
		for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions()) Rebind(Graph.Outputs.Get(Field.Property).Connection);
		return Graph;
	}

	auto MakeExpandedMaterial(const char* Name) -> Durin::DMaterial*
	{
		auto* Material = Durin::NewObject<Durin::DMaterial>(Durin::GetTransientPackage(), Name);
		if (!Material || !Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions().Apply(*Material)) return nullptr;
		if (!FinishMaterialCompileForTest(*Material)) return nullptr;
		return Material;
	}
}
