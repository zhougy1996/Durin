#pragma once

#include "CoreMinimal.h"
#include "StaticMesh/StaticMeshImportSettings.h"

#include "AssetForge/Builtins/AssetImport.h"
#include "AssetForge/Builtins/ImportedSurfaceRecipe.h"
#include "AssetForge/Builtins/ImportedScene.h"
#include "ImportedSceneInternal.h"
#include "AssetForge/Builtins/Texture2DImport.h"
#include "Texture/Texture2DBuild.h"

namespace Durin::AssetForge::Builtins
{
	enum class ESceneOutputKind : uint8
	{
		StaticMesh, Material, MaterialInstance, Texture2D
	};
	inline auto IsSceneMaterial(ESceneOutputKind Kind) -> bool
	{
		return Kind == ESceneOutputKind::Material || Kind == ESceneOutputKind::MaterialInstance;
	}
	enum class ESceneTextureDerivation : uint8
	{
		None, Red, Green, Blue, Alpha, ScaledNormal, ScaledColor, ScaledOcclusion
	};
	struct FSceneMaterialTextureBinding
	{
		uint32 MaterialRole = 0;
		std::string TextureIdentity;
		FImportedTextureBinding Binding;
	};
	struct FSceneOutputData
	{
		std::string StableIdentity;
		ESceneOutputKind Kind = ESceneOutputKind::StaticMesh;
		uint32 SourceIndex = 0;
		bool bCombinedMesh = true;
		std::vector<std::string> Dependencies;
		ETextureUsage TextureUsage = ETextureUsage::Color;
		ETextureFilter Filter = ETextureFilter::Default;
		ETextureAddress AddressX = ETextureAddress::Wrap;
		ETextureAddress AddressY = ETextureAddress::Wrap;
		ESceneTextureDerivation TextureDerivation = ESceneTextureDerivation::None;
		float TextureDerivationScale = 1.0f;
		FVector3f TextureDerivationColorScale{1.0f};
		std::vector<FSceneMaterialTextureBinding> TextureBindings;
		TStrongObjectPtr<DMaterial> Parent;
		bool bExistingMaterialMapping = false;
		TStrongObjectPtr<DMaterialInterface> PreservedMaterial;
		std::string MappedName;
	};
	// Carries decoded scene data and stable output descriptors into product construction.
	struct FAssetImportPlan
	{
		std::shared_ptr<const FImportedDocument> Document;
		std::vector<uint32> SelectedMeshes;
		std::vector<FSceneOutputData> Outputs;

		// The decoder records the root before it visits any external references.
		auto RootSource() const -> const FImportedDependency& { return Document->Dependencies.front(); }
	};
	struct FPreparedSceneImport
	{
		std::string SourceFile;
		FStaticMeshImportSettings Settings;
		FAssetImportOptions ImportOptions;
		std::shared_ptr<const FImportedDocument> Document;
		std::shared_ptr<const FImportedGeometry> CombinedGeometry;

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
		const FPackagePath& Destination, const FSceneMaterialImportOptions& Options) -> bool;
	auto MakeSceneMaterialPreview(const FAssetImportPlan& Plan, std::span<const FImportOutputSummary> Outputs,
		std::span<const FImportDiagnostic> PlanningDiagnostics,
		const FSceneMaterialImportOptions& Options) -> std::vector<FSceneMaterialPreview>;
	auto MakeSceneSurfaceRoles(const FAssetImportPlan& Plan, const FSceneOutputData& Output)
		-> std::array<FImportedSurfaceRole, 8>;

	auto BuildSceneImportTextureProduct(
		const FAssetImportPlan& Data,
		const FSceneOutputData& Descriptor,
		const std::atomic<bool>& bCanceled)
		-> std::expected<FSceneTextureBuildProduct, FImportDiagnostic>;
}
