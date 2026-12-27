#pragma once

#include "CoreMinimal.h"
#include "AssetForge/Builtins/AssetImport.h"
#include "AssetForgeBuiltinsAPI.h"

namespace Durin
{
	struct FImportDialogCallbacks;
}

namespace Durin::AssetForge::Builtins
{
	struct FSceneImportDialogState
	{
		ASSETFORGEBUILTINS_API ~FSceneImportDialogState();
		ASSETFORGEBUILTINS_API auto TryOpen() -> bool;
		ASSETFORGEBUILTINS_API auto ResetSession() -> void;
		ASSETFORGEBUILTINS_API auto Tick() -> FAssetImportStatus*;
		ASSETFORGEBUILTINS_API auto Submit(const FPackagePath& Directory, const FImportDialogCallbacks& Callbacks) -> void;

		FSceneMaterialImportOptions MaterialOptions;
		FAssetImportPreview OutputPreview;
		bool bPreviewDirty = true;
		std::unique_ptr<FSceneImportPreview> Session;
		std::shared_ptr<FImportResult> Execution;
		bool bCompletionPending = false;
	};

	enum class ESceneSource { Fbx, Gltf };

	class ISceneImportWindow
	{
	public:
		// Capture the current placement destination at submission. Only the host knows the level.
		using FPlace = std::function<void(std::span<const FSceneMeshInstance>, const FAssetImportReport&)>;
		using FCapturePlacement = std::function<FPlace()>;
		virtual ~ISceneImportWindow() = default;
		ASSETFORGEBUILTINS_API static auto Open(ESceneSource Source, std::string_view Directory,
			FImportDialogCallbacks Callbacks, FCapturePlacement CapturePlacement) -> std::shared_ptr<ISceneImportWindow>;
		virtual auto Tick(const std::function<bool()>& CanMutate) -> bool = 0;
	};
}
