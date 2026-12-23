#pragma once

#include "Asset/Asset.h"
#include "Asset/PackageSerialization.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionScene.h"
#include "Materials/MaterialExpressionVector.h"
#include "Misc/FileHelper.h"
#include "NativeCookTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include <gtest/gtest.h>

namespace Durin::Tests
{
	// A temporary project supplies its own catalog and ordinary material packages.
	struct FVisualizationProject
	{
		Testing::FScopedCookProject Project;
		std::filesystem::path Config;

		static auto PackageName(std::string_view Name) -> std::string
		{
			return std::string(Name == "M_Outside" ? "/MaterialTests/DebugExtra/" : "/MaterialTests/Debug/") + std::string(Name);
		}

		void Write(std::string_view Text) const
		{
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Text)), Config));
		}

		void Create(const std::filesystem::path& Root)
		{
			Config = Root / "Configs/Project.yaml";
			Project.Open(Root, R"(AssetManager:
  DirectoriesToAlwaysCook: [/Engine/BufferVisualization, /MaterialTests/Debug/]
r.ForceDebugViewModes: 1
Engine.BufferVisualizationMaterials:
  Outside: {Material: /MaterialTests/DebugExtra/M_Outside.M_Outside}
  Missing: {Material: /MaterialTests/NotInstalled.NotInstalled}
  SurfaceMix: {Material: /MaterialTests/Debug/M_Mix.M_Mix, Name: Surface Mix, Display: r.ShowMix}
  FinalImage: {Material: /Engine/BufferVisualization/M_PP_FinalImage.M_PP_FinalImage, UseFinalImage: true}
  AfterMix: {Material: /MaterialTests/Debug/M_After.M_After}
  Hidden: {Material: /MaterialTests/Debug/M_Hidden.M_Hidden, Display: r.Hidden}
r.ShowMix: true
r.Hidden: false
r.BufferVisualizationOverviewTargets: "SurfaceMix,,M_After,Missing,M_Mix"
)");
			for (const auto* Name : {"M_Mix", "M_After", "M_Hidden", "M_Outside"})
			{
				FPackagePath Path;
				ASSERT_TRUE(FPackagePath::TryCreate(PackageName(Name), Path));
				DMaterial* Material = nullptr;
				ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
				FMaterialConfiguration Settings{.Domain = EMaterialDomain::PostProcess};
				Settings.Properties.ShadingModel = EMaterialShadingModel::Unlit;
				Settings.Properties.BlendableLocation = std::string_view(Name) == "M_After"
					? EBlendableLocation::BL_SceneColorAfterTonemapping : EBlendableLocation::BL_SceneColorBeforeBloom;
				ASSERT_TRUE(Material->SetMaterialConfiguration(Settings));
				auto* Roughness = NewObject<DMaterialExpressionSceneTexture>();
				auto* Specular = NewObject<DMaterialExpressionSceneTexture>();
				auto* Sum = NewObject<DMaterialExpressionAdd>();
				auto* Scale = NewObject<DMaterialExpressionMultiply>();
				auto* R = NewObject<DMaterialExpressionComponentMask>();
				auto* S = NewObject<DMaterialExpressionComponentMask>();
				const std::array<DMaterialExpression*, 6> Expressions{Roughness, Specular, R, S, Sum, Scale};
				for (auto* Expression : Expressions) Expression->Id = FGuid::NewGuid();
				Roughness->bFiltered = Specular->bFiltered = false;
				Roughness->SceneTextureId = EMaterialSceneTextureId::Roughness;
				Specular->SceneTextureId = EMaterialSceneTextureId::Specular;
				R->Input = {Roughness};
				S->Input = {Specular};
				for (auto* Mask : {R, S}) Mask->SetChannels({true, true, true, false});
				Sum->A = {R};
				Sum->B = {S};
				Scale->A = {Sum};
				Scale->ConstB = .30123f;
				FMaterialRootInputs Outputs;
				Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {Scale};
				const auto Result = Material->SetMaterialExpressions(Expressions, Outputs);
				for (const auto& Error : Result.Diagnostics) ADD_FAILURE() << Error.Message;
				ASSERT_TRUE(Result);
				ASSERT_TRUE(SavePackage(Material->GetPackage()));
			}
		}
	};
}
