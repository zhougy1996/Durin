#pragma once

#include "SurfaceFunctionTestSupport.h"
#include "DObject/Package.h"

#include "CoreMinimal.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "AssetForge/Builtins/MaterialExpressionRecipe.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionInputs.h"

#include "TypedMaterialGraphTestFixture.h"
#include "MaterialTestSupport.h"
#include "AssetForge/Builtins/ImportedSurfaceRecipe.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "Materials/MaterialFunction.h"
#include "Asset/References.h"
#include "Asset/OfflinePreparation.h"
#include "Asset/Cook.h"
#include "AssetTools/IAssetTools.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "NativeTestSupport.h"
#include "MaterialFunctionPreview.h"
#include "Thumbnail/ThumbnailManager.h"
#include "Modules/ModuleTestSupport.h"
#include "Editor/EditorTransactionTestSupport.h"

namespace
{
	void ExpectImportedGraph(const Durin::AssetForge::Builtins::FMaterialExpressionRecipe& Recipe,
		const Durin::DMaterial& Material)
	{
		using namespace Durin;
		const auto& Nodes = Material.GetExpressionCollection().Expressions;
		ASSERT_EQ(Nodes.size(), Recipe.Expressions.size());
		for (const auto& Source : Recipe.Expressions)
		{
			auto* Node = FindMaterialExpression(Nodes, Source->Id);
			ASSERT_NE(Node, nullptr);
			EXPECT_TRUE(HaveSameMaterialExpressionFields(*Source, *Node));
		}
		EXPECT_FALSE(Material.UsesMaterialAttributes());
		EXPECT_FALSE(Material.GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes)->IsConnected());
		for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
		{
			const auto& Expected = Recipe.Outputs.Get(Field.Property);
			const auto Actual = Material.GetNumericInputForProperty(Field.Property);
			ASSERT_TRUE(Actual);
			EXPECT_EQ(Actual->Connection.GetExpressionId(), Expected.Connection.GetExpressionId());
			EXPECT_EQ(Actual->Connection.OutputIndex, Expected.Connection.OutputIndex);
			EXPECT_EQ(Actual->UseConstant, Expected.UseConstant);
			EXPECT_TRUE(std::ranges::equal(Actual->Constant, Expected.Constant));
		}
	}

	template<class TOwner> auto GetFunctionCalls(const TOwner& Owner) -> std::vector<const Durin::DMaterialExpressionFunctionCall*>
	{
		std::vector<const Durin::DMaterialExpressionFunctionCall*> Calls;
		for (const auto& Expression : Owner.GetExpressionCollection().Expressions)
			if (const auto* Call = Durin::Cast<Durin::DMaterialExpressionFunctionCall>(Expression.Get())) Calls.push_back(Call);
		return Calls;
	}

	auto SetMetallicOverride(Durin::DMaterialFunction& Function, Durin::FGuid ValueId, float Metallic)
		-> Durin::FMaterialProgramValidationResult
	{
		using namespace Durin;
		auto Input = Testing::MakeGraphExpression<DMaterialExpressionFunctionInput>();
		Input->Port = Function.GetFunctionSignature().Inputs.front();
		auto Value = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>(ValueId);
		Value->Value = Metallic;
		auto Set = Testing::MakeGraphExpression<DMaterialExpressionSetMaterialAttributes>();
		Set->Surface = {Input.Get()};
		Set->Attributes = {{EMaterialProperty::MP_Metallic, {Value.Get()}}};
		auto Output = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>();
		Output->Port = Function.GetFunctionSignature().Outputs.front();
		Output->Source = {Set.Get()};
		return Function.SetFunctionExpressions(std::array<DMaterialExpression*, 4>{
			Input.Get(), Value.Get(), Set.Get(), Output.Get()});
	}

	auto PublishRootFunction(Durin::DMaterial& Material, Durin::DMaterialFunction& Function,
		Durin::FGuid CallId) -> Durin::FMaterialProgramValidationResult
	{
		auto Call = Durin::Testing::MakeGraphExpression<Durin::DMaterialExpressionFunctionCall>(CallId);
		const auto& Output = Function.GetFunctionSignature().Outputs[0];
		if (!Call->SetMaterialFunction(&Function))
			return {.Diagnostics = {{.Message = "Cannot bind root function."}}};
		const std::array<Durin::DMaterialExpression*, 1> Expressions{Call.Get()};
		Durin::FMaterialRootInputs Outputs;
		Outputs.Attributes = {Call.Get(), 0, Output.Id}; Outputs.bUseMaterialAttributes = true;
		return Material.SetMaterialExpressions(Expressions, Outputs);
	}

	auto FunctionPort(uint32 Id, Durin::EMaterialProgramValueType Type, std::string Name)
		-> Durin::FMaterialFunctionPort
	{
		return {.Id = {0xa04759c1, 1, 2, Id}, .Type = Type, .Name = std::move(Name)};
	}
}
