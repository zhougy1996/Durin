#pragma once

#include "CoreMinimal.h"

#include "DObject/ObjectPtr.h"
#include "Texture/Texture.h"
#include "Toolkits/MonaAssetEditorToolkit.h"
#include "Toolkits/AssetEditorSession.h"
#include "Source/SourceReferenceIndex.h"
#include "TextureEditorAPI.h"
#include "Preview/TexturePreview.h"
#include "VolumeTexturePreview.h"

namespace Durin { struct FReimportResult; class DTexture2D; class DVolumeTexture; struct FTexturePlatformData; struct FVolumeTexturePlatformData; }

namespace Durin::TextureEditor
{
	// Controls 2D and volume texture views with family-specific preview state.
	enum class ETextureEditorMode : uint8 { Texture2D, Volume };

	class FTextureEditorWorkspace;

	class FTextureEditorToolkit final : public FMonaAssetEditorToolkit
	{
	public:
		auto GetLastOperationError() const -> std::string override { return ErrorMessage; }
		explicit FTextureEditorToolkit(ETextureEditorMode InMode = ETextureEditorMode::Texture2D);
		TEXTUREEDITOR_API ~FTextureEditorToolkit() override;
		TEXTUREEDITOR_API auto OnClose() -> void override;
		TEXTUREEDITOR_API auto GetToolkitId() const -> const FAssetEditorToolkitId& override;
		TEXTUREEDITOR_API auto OnOpenAsset(DObject& Object) -> bool override;
		TEXTUREEDITOR_API auto OnCloseAsset(DObject& Object) -> void override;
		TEXTUREEDITOR_API auto OnSaveAsset(DObject& Object) -> bool override;
		TEXTUREEDITOR_API auto OnDiscardAsset(DObject& Object) -> bool override;
		TEXTUREEDITOR_API auto OnResourceIdRemapped(std::string_view Source, std::string_view Destination) -> void override;
		TEXTUREEDITOR_API auto OnIsAssetDirty(const DObject& Object) const -> bool override;
		TEXTUREEDITOR_API auto OnCanSaveAsset(const DObject& Object) const -> bool override;
		TEXTUREEDITOR_API auto OnCanUndo() const -> bool override;
		TEXTUREEDITOR_API auto OnCanRedo() const -> bool override;
		TEXTUREEDITOR_API auto GetUndoDescription() const -> std::string override;
		TEXTUREEDITOR_API auto GetRedoDescription() const -> std::string override;
		TEXTUREEDITOR_API auto OnUndo() -> bool override;
		TEXTUREEDITOR_API auto OnRedo() -> bool override;
		TEXTUREEDITOR_API auto ResetLayout() -> void override;

	protected:
		auto PostInitAssetEditor() -> void override;
	private:
		friend struct FTextureEditorToolkitTestAccess;
		friend class FTextureEditorWorkspace;
		auto OnAssetReloaded(DObject& Asset) -> void override;
		auto CustomizeDetails(IDetailLayoutBuilder& Builder) -> void override;
		auto CreatePanels() -> FAssetEditorPanels override;
		auto UpdatePanels(DObject& Asset) -> void override;
		auto GetActiveTexture() const -> DTexture*;
		auto CancelUnobservedCompilation(DTexture* Texture) -> void;
		auto ReimportCompletion(DTexture2D& Texture) -> std::function<void(FReimportResult)>;
		auto ReimportSource(DTexture2D* Texture) -> void;
		auto ReimportFromFile(DTexture2D* Texture) -> void;
		auto SetError(std::string Message) -> void override;

		const ETextureEditorMode Mode;
		struct FVolumePreviewState
		{
			std::unique_ptr<FTexturePreview> Preview = std::make_unique<FTexturePreview>(FTexturePreview::EPresentation::Retained);
			EVolumeTexturePreviewAxis Axis = EVolumeTexturePreviewAxis::XY;
			ETexturePreviewChannel Channel = ETexturePreviewChannel::RGBA;
			uint32 Mip = 0;
			uint32 Slice = 0;
			std::weak_ptr<const FVolumeTexturePlatformData> PlatformInput;
			FXxHash128 SourceIdentity{};
			uint64 SelectionKey = std::numeric_limits<uint64>::max();
			float Zoom = 0.0f;
		};
		std::unordered_map<std::string, FVolumePreviewState> VolumePreviewStates;

		FAssetEditorSession Session;
		TWeakObjectPtr<DTexture> ErrorTarget;
		std::string ErrorMessage;
		std::shared_ptr<FTextureEditorWorkspace> WorkspaceView;
		FSourceReferenceIndex SourceReferenceIndex;
		// Retains the preview selection independently for each open texture.
		struct FTexturePreviewState
		{
			std::unique_ptr<FTexturePreview> Preview = std::make_unique<FTexturePreview>(FTexturePreview::EPresentation::Retained);
			uint32 SelectedMipIndex = 0;
			uint32 LastUploadedMipIndex = UINT32_MAX;
			std::weak_ptr<const FTexturePlatformData> PlatformInput;
			FXxHash128 SourceIdentity{};
			float Zoom = 0.0f;
			bool bShowCheckerboard = true;
			bool bPreviewSource = false;
			ETexturePreviewInterpretation Interpretation = ETexturePreviewInterpretation::Auto;
			bool bLastUploadWasSource = false;
			ETexturePreviewChannel SelectedChannel = ETexturePreviewChannel::RGBA;
			FTexturePreviewOptions LastAppliedOptions;
		};
		std::unordered_map<std::string, FTexturePreviewState> PreviewStates;
	};
}
