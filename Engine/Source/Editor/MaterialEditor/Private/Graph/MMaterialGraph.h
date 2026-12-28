#pragma once

#include "Graph/MaterialGraphCanvas.h"
#include "Widgets/MWidget.h"
#include "Thumbnail/AssetThumbnail.h"

namespace Durin { class MModalLayer; }

namespace Durin::MaterialEditor
{
	struct FMaterialGraphCommands;

	// The aliasing weak pointer expires with the draft, including after a package replacement.
	class MMaterialGraph final : public MWidget
	{
	public:
		using FCanvas = FMaterialGraphCanvas;
		explicit MMaterialGraph(std::weak_ptr<FCanvas> InCanvas, bool InReadOnly)
			: Canvas(std::move(InCanvas)), ReadOnly(InReadOnly) {}
		auto Frame(bool Selection = true) -> void;
		auto Refresh() -> void;
		auto ReleasePreviews() -> void { VisibleTextures.clear(); Previews.clear(); }
		auto WithMenu(std::shared_ptr<const FMaterialGraphCommands> InCommands,
			std::weak_ptr<const FMonaUICommandList> Parent) -> std::shared_ptr<MWidget>;
		auto GetCommandList() const -> std::shared_ptr<const FMonaUICommandList> override { return Actions; }
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::ClipToBounds; }
		auto OnDragOver(const FMonaDragDropEvent& Event) -> bool override;
		auto OnDrop(const FMonaDragDropEvent& Event) -> bool override;
		auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;

	private:
		auto OpenMenu(FVector2f Anchor, FVector2f Position, const FMaterialGraphPin* Pin, bool Create) -> void;
		std::shared_ptr<MModalLayer> Menu;
		friend struct FMaterialGraphCommands;
		std::shared_ptr<const FMaterialGraphCommands> Commands;
		std::shared_ptr<FMonaUICommandList> Actions;
		auto OpenPalette() -> void;
		auto Repaint() -> void { Invalidate(EMonaInvalidateWidgetReason::Paint); }
		struct FPreview
		{
			std::optional<FAssetThumbnail> Thumbnail;
			std::shared_ptr<IViewportDisplaySource> Image;
			uint64 CatalogRevision = 0;
		};
		auto PaintPreview(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip,
			const FTopLevelAssetPath& Path) const -> bool;
		auto RefreshPreviews() -> void;
		// Paint records demand only. Pool requests run on the next editor tick.
		mutable std::unordered_set<FTopLevelAssetPath> VisibleTextures;
		std::unordered_map<FTopLevelAssetPath, FPreview> Previews;
		std::weak_ptr<FCanvas> Canvas;
		bool ReadOnly;
		bool Panning = false;
		FVector2f Pointer{};
		uint64 Revision = 0;
	};
}
