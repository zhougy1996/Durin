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
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialExpressionBuild.h"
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

	auto MakeDefaultMaterialCompilerIR() -> Durin::MIR::FModule
	{
		return Durin::MIR::BuildSurface({}).IR;
	}

	auto MakeSyntheticMaterialCompilerInput() -> Durin::MIR::FCompilerInput
	{
		auto Recipe = Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions();
		auto Built = Durin::MIR::BuildSurface(Recipe.Outputs);
		check(Built);
		Durin::MIR::FCompilerInput Input{{.IR = std::move(Built.IR), .Parameters = std::move(Built.Parameters)}};
		Input.Environment.CompilerIdentity = "slang-test-build;target=spirv;profile=spirv_1_5";
		Input.Environment.Target = Durin::VulkanShaderTarget;
		Input.Environment.Dependencies = {
			{"/Engine/MaterialTemplate.slang", {11, 12}},
			{"/Engine/StaticMeshBasePass.slang", {21, 22}}};
		return Input;
	}

	auto MakeExpandedMaterial(const char* Name) -> Durin::DMaterial*
	{
		auto* Material = Durin::NewObject<Durin::DMaterial>(Durin::GetTransientPackage(), Name);
		if (!Material || !Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions().Apply(*Material)) return nullptr;
		if (!FinishMaterialCompileForTest(*Material)) return nullptr;
		return Material;
	}
}
