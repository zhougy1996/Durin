#pragma once

#include "CoreMinimal.h"
#include "Widgets/MListView.h"
#include "Widgets/MControls.h"

namespace Durin
{
	// A sorted hierarchy treats the entire row as a parent drop target.
	class MTreeRow : public MTableRow
	{
	public:
		static constexpr float RegularHeight = 28.f;
		static constexpr float CompactHeight = 23.f;
		using FMenu = std::function<void(MTreeRow&, FMonaListItemId, FVector2f)>;
		struct FArguments
		{
			std::shared_ptr<MWidget> Leading;
			float ColumnWidth = 0;
			FMenu OnContextMenuOpening;
		};
		MONA_API auto Construct(FArguments Args) -> void;
		MONA_API auto SetItem(FMonaBrush Icon, std::string Text, std::string Caption = {}) -> void;
		MONA_API auto SetHighlightText(std::string_view Match) -> void;
		MONA_API auto SetEditor(const std::shared_ptr<MTextEntry>& Editor) -> void;
		MONA_API auto SetLabelEnabled(TAttribute<bool> Enabled) -> void;

	private:
		MONA_API auto ResetRow() -> void override;
		MONA_API auto OnContextMenu(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONA_API auto OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONA_API auto OnCanAcceptDrop(const FMonaDragDropEvent& Event, EMonaItemDropZone, FMonaListItemId Id) const
			-> std::optional<EMonaItemDropZone> override;

		class MColumns;
		std::shared_ptr<MColumns> Columns;
		FMenu OnContextMenuOpening;
		bool Editing = false;
	};
}
