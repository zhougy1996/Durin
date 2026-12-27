#pragma once

#include "CoreMinimal.h"
#include "Math/Transform.h"
#include "Import/AssetImportResults.h"

#include "AssetForgeBuiltinsAPI.h"
#include "StaticMesh/StaticMeshImportSettings.h"

namespace Durin
{
	class DMaterial;
	class DMaterialInstance;
	class DTexture2D;
	class DAssetImportTask;
}

namespace Durin::AssetForge::Builtins
{
	// glTF/GLB/FBX are one-time imports: occupied outputs conflict, and retained
	// receipts provide provenance without enabling source updates.
	inline constexpr std::string_view SceneImporterId = "Durin.Scene";

	enum class EAssetImportMeshMode : uint8 { Split, Combined };
	enum class ESceneMeshPivot : uint8 { Source, BoundsCenter, BoundsBottomCenter };

	struct FSceneGeometryOptions
	{
		ESceneMeshPivot Pivot = ESceneMeshPivot::Source;
		bool bBakeUniformScale = false;
		bool bConvertSceneUnit = true;
		double UniformScale = 1.0;
		auto operator==(const FSceneGeometryOptions&) const -> bool = default;
	};

	struct FAssetImportOptions
	{
		EAssetImportMeshMode MeshMode = EAssetImportMeshMode::Split;
		std::vector<uint32> SelectedMeshes;
		std::vector<uint32> SelectedScenes;
		bool bIncludeUnusedResources = false;
		bool bCreateMeshes = true;
		bool bCreateMaterials = true;
		bool bCreateTextures = true;
		FSceneGeometryOptions Geometry;
		bool bBistroSurface = false;
		auto operator==(const FAssetImportOptions&) const -> bool = default;
	};

	// One occurrence in the selected scenes, keyed to the split output, not its display name.
	struct FSceneMeshInstance
	{
		std::string MeshIdentity;
		FTransform WorldTransform;
		struct FMaterialOverride
		{
			uint32 Slot;
			std::string MaterialIdentity;
		};
		std::vector<FMaterialOverride> MaterialOverrides;
	};

	struct FAssetImportSourceMesh
	{
		uint32 Index = 0;
		std::string Name;
		uint32 PrimitiveCount = 0;
		bool bSelected = false;
	};
	struct FAssetImportSourceScene
	{
		uint32 Index = 0;
		std::string Name;
		bool bDefault = false;
	};

	enum class ESceneMaterialImportMode : uint8 { CreateMaterials, CreateInstances, CreateSharedInstances, UseExisting };
	struct FSceneMaterialSelection
	{
		ESceneMaterialImportMode Mode = ESceneMaterialImportMode::CreateMaterials;
		std::string ParentMaterialPath;
		std::string ExistingMaterialPath;
		auto operator==(const FSceneMaterialSelection&) const -> bool = default;
	};
	struct FSceneMaterialOverride
	{
		std::string StableIdentity;
		FSceneMaterialSelection Selection;
		auto operator==(const FSceneMaterialOverride&) const -> bool = default;
	};
	struct FSceneMaterialImportOptions
	{
		FSceneMaterialSelection Default;
		std::vector<FSceneMaterialOverride> Overrides;
		auto operator==(const FSceneMaterialImportOptions&) const -> bool = default;
	};
	struct FSceneMaterialPreview
	{
		std::string StableIdentity;
		std::string SourceName;
		FPackagePath AssetPath;
		FSceneMaterialSelection Selection;
		bool bPreserved = false;
		bool bCompatible = false;
		std::string Message;
	};
	struct FAssetImportPreview
	{
		bool bSucceeded = false;
		std::optional<double> SourceMetersPerUnit;
		std::vector<FImportOutputSummary> Outputs;
		std::vector<FSceneMaterialPreview> Materials;
		std::vector<FImportDiagnostic> Diagnostics;
		std::string Message;
	};


	struct FPreparedSceneImport;
	struct FScenePreviewState;
	class FSceneImportPreview final : public FAssetImportStatus
	{
	public:
		ASSETFORGEBUILTINS_API FSceneImportPreview(std::string SourceFile,
			FPackagePath DestinationDirectory, FStaticMeshImportSettings Settings,
			FAssetImportOptions Options = {});
		ASSETFORGEBUILTINS_API ~FSceneImportPreview();
		FSceneImportPreview(const FSceneImportPreview&) = delete;
		auto operator=(const FSceneImportPreview&) -> FSceneImportPreview& = delete;
		ASSETFORGEBUILTINS_API auto Tick() -> void;
		ASSETFORGEBUILTINS_API auto GetSourceMeshes() const -> std::vector<FAssetImportSourceMesh>;
		ASSETFORGEBUILTINS_API auto GetMeshInstances() const
			-> std::expected<std::vector<FSceneMeshInstance>, std::string>;
		ASSETFORGEBUILTINS_API auto GetSourceScenes() const -> std::vector<FAssetImportSourceScene>;
		ASSETFORGEBUILTINS_API auto SetOptions(FAssetImportOptions Options) -> bool;
		// Resolves every selected output and material mapping from the decoded document.
		ASSETFORGEBUILTINS_API auto PreviewOutputs(const FPackagePath& Destination,
			const FSceneMaterialImportOptions& Options = {}, std::string_view DestinationName = {}) -> FAssetImportPreview;
		// Shares decoded scene data with the task. External textures are read during the build.
		ASSETFORGEBUILTINS_API auto ConfigureTask(DAssetImportTask& Task, const FPackagePath& Destination,
			FSceneMaterialImportOptions Options = {}) -> bool;
	private:
		auto IsReady() const -> bool;
		std::unique_ptr<FScenePreviewState> Impl;
	};

}
