#pragma once

#include "CoreMinimal.h"
#include "TextureEditorAPI.h"
#include "DObject/ObjectKey.h"
#include "Widgets/MControls.h"
#include "Toolkits/MonaAssetEditorToolkit.h"

namespace Durin { class DTexture; class DTexture2D; class DVolumeTexture; }

namespace Durin::TextureEditor
{
	class FTextureEditorToolkit;
	class MTextureEditorViewport;

	// Texture-specific controls and preview state projection.
	class FTextureEditorWorkspace
	{
	public:
		explicit FTextureEditorWorkspace(std::weak_ptr<FTextureEditorToolkit> InOwner) : Owner(std::move(InOwner)) {}
		auto BuildContent(FTextureEditorToolkit& Editor) -> FAssetEditorPanels;
		auto ObserveBuild(FTextureEditorToolkit& Editor, DTexture& Texture) -> void;
		auto ResetPan() -> void;

	private:
		friend struct FTextureEditorToolkitTestAccess;
		auto Bind(DTexture& Texture) -> void;
		auto CapturePreviewTarget() const
		{
			return [Weak = Owner, Key = Target] { return ResolvePreviewTarget(Weak, Key); };
		}
		static auto ResolvePreviewTarget(const std::weak_ptr<FTextureEditorToolkit>& Owner, FObjectKey Key)
			-> std::shared_ptr<FTextureEditorToolkit>;
		auto UpdatePreview(FTextureEditorToolkit& Editor, DTexture2D* Texture) -> void;
		auto UpdatePreview(FTextureEditorToolkit& Editor, DVolumeTexture* Texture) -> void;
		auto UpdateRange(const std::shared_ptr<MBorder>& Slot, std::shared_ptr<MNumericDrag>& Number, uint32& Limit, uint32 Count, uint32 Value,
			std::function<void(uint32)> Apply) -> void;

		std::weak_ptr<FTextureEditorToolkit> Owner;
		std::shared_ptr<MBorder> Controls, Mip, Slice;
		std::shared_ptr<MNumericDrag> MipValue, SliceValue;
		std::shared_ptr<MTextureEditorViewport> Viewport;
		std::shared_ptr<MMenuAnchor> SourceMenu;
		std::shared_ptr<MButton> Save, Reload, Cancel;
		std::shared_ptr<MLabel> Status, Error, Caption;
		std::shared_ptr<MComboBox> Channel, Source, Interpretation, Axis;
		std::shared_ptr<MCheckBox> Checker;
		FObjectKey Target;
		std::weak_ptr<const void> Platform;
		uint64 BuildRevision = 0;
		bool bPreviewDirty = true;
		struct FBuildState
		{
			bool Pending, Editable, Built, CanRetry;
			auto operator==(const FBuildState&) const -> bool = default;
		};
		std::optional<FBuildState> Build;
		uint32 MipLimit = 0, SliceLimit = 0;
	};
}
