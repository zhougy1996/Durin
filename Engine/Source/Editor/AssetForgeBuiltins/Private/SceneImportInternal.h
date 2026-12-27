#pragma once

#include "CoreMinimal.h"
#include "StaticMesh/StaticMeshImportSettings.h"

#include "AssetForge/Builtins/AssetImport.h"
#include "AssetForge/Builtins/ImportedSurfaceRecipe.h"
#include "AssetForge/Builtins/ImportedScene.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "ImportedSceneInternal.h"
#include "AssetForge/Builtins/Texture2DImport.h"
#include "Texture/Texture2DBuild.h"

namespace Durin::AssetForge::Builtins
{
	enum class ESceneOutputKind : uint8
	{
		StaticMesh, Material, MaterialInstance, MaterialParent, Texture2D
	};
	inline auto IsSceneMaterial(ESceneOutputKind Kind) -> bool
	{
		return Kind == ESceneOutputKind::Material || Kind == ESceneOutputKind::MaterialInstance || Kind == ESceneOutputKind::MaterialParent;
	}
	enum class ESceneTextureDerivation : uint8
	{
		None, ScaledNormal, ScaledOcclusion
	};
	struct FSceneMaterialTextureBinding
	{
		EMaterialProperty Property = EMaterialProperty::MP_BaseColor;
		std::string TextureIdentity;
		size_t TextureOutput = 0;
		FImportedSurfaceSample Sample;
	};
	struct FSceneMeshBuildProduct;
	struct FSceneTextureBuildProduct;
	// One change of local coordinates per output, shared by all its placements.
	struct FSceneMeshTransform
	{
		FVector3 Pivot{0.0};
		double SceneScale = 1.0;
		double BakedScale = 1.0;

		auto ApplyToGeometry(FMeshDescription& Geometry) const -> std::expected<void, std::string>;
		auto PlacementMatrix(const FMatrix4f& Global) const -> FMatrix;
	};

	struct FSceneOutputData
	{
		FImportOutputSummary Summary;
		ESceneOutputKind Kind = ESceneOutputKind::StaticMesh;
		uint32 SourceIndex = 0;
		uint64 BuildBytes = 0;
		FSceneMeshTransform MeshTransform;
		ETextureUsage TextureUsage = ETextureUsage::Color;
		ETextureFilter Filter = ETextureFilter::Default;
		ETextureAddress AddressX = ETextureAddress::Wrap;
		ETextureAddress AddressY = ETextureAddress::Wrap;
		ESceneTextureDerivation TextureDerivation = ESceneTextureDerivation::None;
		float TextureDerivationScale = 1.0f;
		std::vector<uint32> MaterialIndices;
		std::vector<FSceneMaterialTextureBinding> TextureBindings;
		TStrongObjectPtr<DMaterial> Parent;
		std::optional<size_t> ParentOutput;
		std::optional<EPBRMapLayout> ParentLayout;
		TStrongObjectPtr<DObject> Asset;
		// Preview copies only the plan. The worker allocates the relevant product during execution.
		std::shared_ptr<FSceneMeshBuildProduct> Mesh;
		std::shared_ptr<FSceneTextureBuildProduct> Texture;
	};
	// Carries decoded scene data and stable output descriptors into product construction.
	struct FAssetImportPlan
	{
		std::shared_ptr<const FImportedDocument> Document;
		std::vector<uint32> SelectedMeshes;
		std::vector<FSceneOutputData> Outputs;

		auto TakeSummaries() -> std::vector<FImportOutputSummary>
		{
			std::vector<FImportOutputSummary> Summaries;
			Summaries.reserve(Outputs.size());
			for (auto& Output : Outputs) Summaries.push_back(std::move(Output.Summary));
			return Summaries;
		}

		// The decoder records the root before it visits any external references.
		auto RootSource() const -> const FImportedDependency& { return Document->Dependencies.front(); }
	};
	auto PlanSceneGeometry(FAssetImportPlan& Plan, const FAssetImportOptions& Options)
		-> std::expected<void, std::string>;

	struct FPreparedSceneImport
	{
		std::string SourceFile;
		FStaticMeshImportSettings Settings;
		FAssetImportOptions ImportOptions;
		std::shared_ptr<const FImportedDocument> Document;

		auto Prepare(const FPackagePath& Destination, FAssetImportPlan& Data,
			FAssetImportReport& Result, const std::atomic<bool>& bCanceled) -> bool;
	};

	struct FSceneTextureBuildProduct
	{
		FPreparedTexture2DImport Input;
		FTexture2DBuildSettings Settings;
		FTexturePlatformData PlatformData;
	};
	inline auto RecordOutputConflict(FAssetImportReport& Report, FImportOutputSummary& Output,
		EImportDiagnosticCategory Category, std::string Message, std::string SourceIdentity = {}) -> void
	{
		Output.Disposition = EImportOutputDisposition::Conflict;
		if (Report.Message.empty()) Report.Message = Message;
		Report.Diagnostics.push_back({.Category = Category, .Phase = "asset-preflight",
			.SourceIdentity = std::move(SourceIdentity), .OutputIdentity = Output.StableIdentity, .Message = std::move(Message)});
	}

	auto ConfigureSceneMaterials(FAssetImportPlan& Plan, FAssetImportReport& Report,
		const FPackagePath& Destination, const FSceneMaterialImportOptions& Options, bool bIncludeUnusedResources) -> bool;
	auto MakeSceneMaterialPreview(const FAssetImportPlan& Plan,
		std::span<const FImportDiagnostic> PlanningDiagnostics,
		const FSceneMaterialImportOptions& Options) -> std::vector<FSceneMaterialPreview>;
	auto BuildSceneMaterial(const FAssetImportPlan& Plan, const FSceneOutputData& Output)
		-> std::expected<void, FImportDiagnostic>;

	auto BuildSceneImportTextureProduct(
		const FAssetImportPlan& Data,
		const FSceneOutputData& Descriptor,
		const std::atomic<bool>& bCanceled)
		-> std::expected<FSceneTextureBuildProduct, FImportDiagnostic>;
}
