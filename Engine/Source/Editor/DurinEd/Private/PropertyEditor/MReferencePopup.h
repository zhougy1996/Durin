#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/ReferencePicker.h"
#include "Thumbnail/AssetThumbnail.h"
#include "Widgets/MButton.h"
#include "Widgets/MEditableText.h"
#include "Widgets/MLabel.h"
#include "Widgets/MScrollBox.h"

namespace Durin::PropertyEditor
{
	class MObjectReference;

	class MReferencePreview final : public MLeafWidget
	{
	public:
		struct FArguments
		{
			float Size = 40;
			const DClass* Required = nullptr;
		};
		auto Construct(FArguments Args) -> void;
		auto Bind(std::string_view Path) -> void;

	private:
		auto OnRootChanged() -> void override { ResetPreview(); }
		auto ResetPreview() -> void;
		auto RefreshTexture() -> void;
		FMonaActiveTimerHandle Timer;
		std::optional<uint64> CatalogRevision;
		auto ComputeDesiredSize() const -> FVector2f override { return {Size, Size}; }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;

		float Size;
		std::string Type;
		FTopLevelAssetPath Path;
		FMonaBrush Icon;
		std::optional<FAssetThumbnail> Thumbnail;
		std::shared_ptr<IViewportDisplaySource> Image;
	};

	class MReferencePopup final : public MSizeBox
	{
	public:
		auto Build(const std::shared_ptr<MObjectReference>& Owner) -> std::shared_ptr<MEditableText>;
	private:
		auto Refresh() -> void;
		auto Highlight(size_t Index) -> void;
		auto Choose(size_t Index) -> void;
		auto OnPreviewKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override;
		auto OnWidgetUpdate() -> void override { Refresh(); }

		std::weak_ptr<MObjectReference> Field;
		std::unique_ptr<FReferencePicker> Picker;
		std::shared_ptr<MEditableText> Input;
		std::shared_ptr<MSizeBox> Results;
		std::shared_ptr<MScrollBox> List;
		struct FRow
		{
			std::shared_ptr<MButton> Button;
			std::shared_ptr<MEllipsisLabel> Path;
			auto SetHighlighted(bool Highlighted) const -> void;
		};
		std::vector<FRow> Rows;
		std::shared_ptr<MEllipsisLabel> Status;
		size_t Active = 0;
		bool bClearRow = false;
	};
}
