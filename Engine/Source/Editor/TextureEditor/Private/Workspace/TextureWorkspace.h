#pragma once

#include "CoreMinimal.h"
#include "TextureEditorAPI.h"
#include "DObject/ObjectKey.h"
#include "Widgets/MBorder.h"
#include "Widgets/MLabel.h"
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
		auto ObservePreview(FTextureEditorToolkit& Editor, DTexture& Texture) -> void;
		auto ResetPan() -> void;

	private:
		auto Bind(DTexture& Texture) -> void;
		auto CapturePreviewTarget() const
		{
			return [Weak = Owner, Key = Target] { return ResolvePreviewTarget(Weak, Key, true); };
		}
		static auto ResolvePreviewTarget(const std::weak_ptr<FTextureEditorToolkit>& Owner, FObjectKey Key, bool Editing)
			-> std::shared_ptr<FTextureEditorToolkit>;
		auto UpdatePreview(FTextureEditorToolkit& Editor, DTexture2D* Texture) -> void;
		auto UpdatePreview(FTextureEditorToolkit& Editor, DVolumeTexture* Texture) -> void;
		auto UpdateRange(const std::shared_ptr<MBorder>& Slot, uint32& Limit, uint32 Count,
			std::function<void(uint32)> Apply) -> void;

		std::weak_ptr<FTextureEditorToolkit> Owner;
		std::shared_ptr<MBorder> Controls, Mip, Slice;
		std::shared_ptr<MTextureEditorViewport> Viewport;
		std::shared_ptr<MLabel> Caption;
		bool bUseSource = false, bCanSwitchSource = false;
		FObjectKey Target;
		std::weak_ptr<const void> Platform;
		uint64 BuildRevision = 0;
		bool bPreviewDirty = true;
		uint32 MipLimit = 0, SliceLimit = 0;
	};
}
