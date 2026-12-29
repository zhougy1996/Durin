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
		using FMenu = std::function<void(FMonaListItemId, FVector2f)>;
		MONA_API auto BuildRow(FMenu Menu, std::shared_ptr<MWidget> Leading = {}, float ColumnWidth = 0) -> void;
		MONA_API auto SetItem(FMonaBrush Icon, std::string Text, std::string Caption = {}) -> void;
		MONA_API auto SetHighlightText(std::string_view Match) -> void;
		MONA_API auto SetEditor(const std::shared_ptr<MTextEntry>& Editor) -> void;
		MONA_API auto SetLabelEnabled(TAttribute<bool> Enabled) -> void;

	private:
		MONA_API auto ResetRow() -> void override;
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		MONA_API auto OnCanAcceptDrop(const FMonaDragDropEvent& Event, EMonaItemDropZone, FMonaListItemId Id) const
			-> std::optional<EMonaItemDropZone> override;

		class MColumns;
		std::shared_ptr<MColumns> Columns;
		FMenu OnContextMenuOpening;
		bool Editing = false;
	};

	// The host supplies commands and their validity checks. Menus share styling, navigation and placement.
	class MTreeMenu : public TMonaStyled<MVerticalBox, &FMonaStyles::Tool>
	{
	public:
		MONA_API auto MakeEntry(std::string Label, std::function<void()> Run, bool Enabled = true) -> std::shared_ptr<MButton>;
		MONA_API auto Open(const std::shared_ptr<MModalLayer>& Layer, const std::shared_ptr<MWidget>& Background,
			const std::shared_ptr<MWidget>& Restore, FVector2f Point, float Width = 220.f) -> void;
		std::shared_ptr<MWidget> Initial;

	protected:
		std::vector<std::shared_ptr<MButton>> Entries;

	private:
		std::weak_ptr<MModalLayer> Host;
		bool bKeyboardNavigation = false;
		MONA_API auto ApplyStyle(const FMonaButtonStyle& Style) -> void override;
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;
	};
}
