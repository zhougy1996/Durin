#pragma once

#include "CoreMinimal.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "MaterialGraph.h"

#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionInputs.h"
#include "Graph/MaterialGraphNodeDisplay.h"
#include "TypedMaterialGraphTestFixture.h"
#include "Misc/MountPathTestSupport.h"
#include "MaterialGraphOperations.h"
#include "Graph/MaterialGraphCommands.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "MaterialAssetCreation.h"
#include "Graph/MaterialGraphCanvas.h"
#include "Workspace/MaterialEditorWorkspace.h"
#include "Widgets/MaterialPreviewFraming.h"

#include "MaterialTestSupport.h"

#include "Asset/AssetCompilingManager.h"
#include "Asset/Asset.h"
#include "AssetRegistry/Scan.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "Transactions/Transaction.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Texture/Texture2D.h"

#include <gtest/gtest.h>

#include "NativeDObjectTestSupport.h"


namespace
{
	using namespace Durin;
	using namespace Durin::MaterialEditor;

	template<class T, class TOwner> auto FindExpression(const TOwner& Material, FGuid Id) -> const T*
	{
		for (const auto& Expression : Material.GetExpressionCollection().Expressions)
			if (Expression->Id == Id) return Cast<T>(Expression.Get());
		return nullptr;
	}

	auto ReadVector4Parameter(const DMaterial& Material, FName Name, FVector4& Value) -> bool
	{
		const auto* Definition = Material.FindParameterDefinition(Name);
		FResolvedMaterialParameter Resolved;
		if (!Definition || !Material.ResolveParameterValueByInfo(Definition->GetParameterInfo(), Resolved)
			|| Resolved.Value.GetType() != EMaterialParameterType::Vector4) return false;
		Value = Resolved.Value.GetVector4();
		return true;
	}

	auto CompileGraphAndWait(DMaterial& Material) -> ::testing::AssertionResult
	{
		if (Material.CompileEdits() && FinishMaterialCompileForTest(Material) && Material.GetGameThreadShaderMap())
			return ::testing::AssertionSuccess();
		return ::testing::AssertionFailure() << FormatMaterialProgramDiagnostics(Material.GetMaterialResourceDiagnostics(),
			"Material compilation did not produce a shader map.");
	}

	auto MakeExpandedGraphMaterial(const char* Name) -> DMaterial*
	{
		DMaterial* Material = NewObject<DMaterial>(Durin::GetTransientPackage(), Name);
		if (!Material || !Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions().Apply(*Material)
			|| !DMaterialGraph::Create(*Material)->Layout({}, false)) return nullptr;
		return Material;
	}
}
