#pragma once

#include "CoreMinimal.h"

#include "Math/Vector.h"
#include "AssetRegistry/Catalog.h"

namespace Durin::MaterialEditor
{
	struct FMaterialGraphViewportState
	{
		float Zoom = 1.0f;
		FVector2f Pan{40.0f, 40.0f};
	};

	// Persists user-scoped material-editor layout and per-asset graph viewports.
	class FMaterialEditorProfileSettings
	{
	public:
		explicit FMaterialEditorProfileSettings(std::string InFileName = "MaterialEditorPreferences.yaml")
			: FileName(std::move(InFileName)) {}
		auto Load() -> bool;
		auto Save(bool bReplacePreferences = false) const -> bool;
		// Select one editor profile; an absent file starts from defaults.
		auto SelectStorage(std::string InFileName) -> bool;
		static auto RemapStoredViewports(const FAssetData& Asset, const FSoftObjectPath& Old) -> void;

		auto FindViewport(std::string_view ResourceId) const
			-> const FMaterialGraphViewportState*;
		auto SetViewport(std::string_view ResourceId,
			const FMaterialGraphViewportState& State) -> void;
		auto MoveViewport(std::string_view OldResourceId,
			std::string_view NewResourceId) -> void;

		bool bAutoCompile = true;
		bool bPreviewVisible = true;
		bool bDetailsVisible = true;
		bool bParametersVisible = true;
		bool bDiagnosticsVisible = false;

		auto Preferences() const -> std::array<bool, 5> { return {bAutoCompile, bPreviewVisible, bDetailsVisible, bParametersVisible, bDiagnosticsVisible}; }

	private:
		std::string FileName;
		mutable std::array<bool, 5> SavedPreferences{true, true, true, true, false};
		mutable std::unordered_set<std::string> DirtyViewports;
		std::unordered_map<std::string, FMaterialGraphViewportState> Viewports;
	};
}
