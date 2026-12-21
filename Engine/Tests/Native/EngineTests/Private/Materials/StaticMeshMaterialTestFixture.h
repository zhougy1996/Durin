#pragma once

#include "CoreMinimal.h"
#include "StaticMesh/StaticMeshCompilation.h"
#include "MaterialExpressionRecipeTestSupport.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "NativeAssetRenameTestSupport.h"
#include "Materials/MaterialIR.h"


#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "MaterialTestSupport.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Texture/TextureFactoryTestSupport.h"
#include "AssetForge/Builtins/StaticMeshImport.h"
#include "StaticMesh/StaticMeshFactoryTestSupport.h"
#include "AssetForge/Builtins/StaticMeshImportData.h"
#include "DObject/Package.h"
#include "NativeTestSupport.h"
#include "Texture/Texture2DCompilation.h"
#include "AssetForge/Builtins/Texture2DImport.h"
#include "Asset/AssetCompilingManager.h"

namespace
{
	auto SetExpandedProgram(Durin::DMaterial& Material) -> bool
	{
		return static_cast<bool>(Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions().Apply(Material));
	}

	// Slot binding and ownership migration need only color and opacity parameters.
	// Full PBR graph serialization remains covered by the expression-package case.
	auto SetBindingProgram(Durin::DMaterial& Material) -> bool
	{
		using namespace Durin;
		using Role = Durin::AssetForge::Builtins::MaterialParameters::EMaterialBuiltinParameterRole;
		Testing::FTestMaterialExpressionGraph Graph;
		auto& Color = Graph.Add(MIR::FInstruction{MIR::FParameter{MIR::EParameter::Parameter, {}}},
			EMaterialProgramValueType::Float3, {}, Durin::AssetForge::Builtins::MaterialParameters::GetBuiltinParameterIds(Role::BaseColor).Value, {});
		auto& Opacity = Graph.Add(MIR::FInstruction{MIR::FParameter{MIR::EParameter::Parameter, {}}},
			EMaterialProgramValueType::Float, {}, Durin::AssetForge::Builtins::MaterialParameters::GetBuiltinParameterIds(Role::Opacity).Value, {});
		Graph.Outputs.Get(EMaterialProperty::MP_BaseColor) = Testing::MakeLink(Color);
		Graph.Outputs.Get(EMaterialProperty::MP_Opacity) = Testing::MakeLink(Opacity);
		return static_cast<bool>(Graph.Apply(Material));
	}

	auto RenameAssetForTest(const Durin::FPackagePath& Source, const Durin::FPackagePath& Destination) -> bool
	{ return Durin::Testing::RenamePackageLeafAssetForTesting(Source, Destination); }

	// Exercise authored source rebuilds independently of one-time model import receipts.
	auto RebuildMaterialSlotFixture(Durin::DStaticMesh& Mesh,
		const std::filesystem::path& SourcePath) -> ::testing::AssertionResult
	{
		using namespace Durin;
		const auto Imported = AssetForge::Builtins::CreateTransientStaticMeshFromFile(
			SourcePath.generic_string(), nullptr, FGuid::NewGuid().ToString());
		if (!Imported) return ::testing::AssertionFailure()
			<< Imported.error();
		const auto Source = (*Imported)->GetSource();
		(*Imported)->BlockOnAnyAsyncBuild();
		MarkAsGarbage(*Imported);
		const auto Geometry = Source.AcquireGeometry();
		if (!Geometry) return ::testing::AssertionFailure() << FormatStaticMeshSourceError(Geometry.error());
		auto Slots = AssetForge::Builtins::ReconcileStaticMeshMaterialSlots(
			Mesh.GetMaterialSlots(), (*Geometry)->PolygonGroups);
		const auto Built = Mesh.BuildFromSource(EStaticMeshBuildMode::Synchronous,
			{.Source = Source, .PreparedMaterialSlots = std::move(Slots)});
		if (!Built)
		{
			auto Failure = ::testing::AssertionFailure();
			Failure << Built.error();
			return Failure;
		}
		return ::testing::AssertionSuccess();
	}
}
