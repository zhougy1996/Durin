#pragma once

#include "Widgets/MControls.h"

namespace Durin
{
	enum class EMonaColumnSize { Fill, Fixed, Manual };
	enum class EMonaColumnSort { None, Ascending, Descending };

	class MColumnStrip;

	// Mount above the list in the same surface, with the same available width.
	class MHeaderRow final : public MCompoundWidget
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::ClipToBounds; }

	public:
		struct FColumn
		{
			FName Id;
			std::string Label;
			EMonaColumnSize Size = EMonaColumnSize::Fill;
			float Width = 1; // Fill weight or logical units.
			bool bVisible = true;
			EMonaColumnSort InitialSort = EMonaColumnSort::None;
			FMonaSlot CellSlot;
			float MinWidth = 0; // Reserved space for fill columns and lower bound for manual grips.
			auto operator==(const FColumn&) const -> bool = default;
		};
		using FColumns = std::vector<FColumn>;
		using FOnSort = std::function<void(FName, EMonaColumnSort)>;
		MONA_API static auto Create(FColumns Columns, FOnSort OnSort = {}) -> std::shared_ptr<MHeaderRow>;
		auto GetColumns() const -> const FColumns& { return *Columns; }
		MONA_API auto SetColumns(FColumns Value) -> bool;
		MONA_API auto SetColumnWidth(FName Id, float Width) -> bool;
		MONA_API auto SetColumnVisible(FName Id, bool Visible) -> bool;
		// Requests go to the data owner. Publish the accepted sort independently of item order.
		MONA_API auto SetSort(FName Id, EMonaColumnSort Mode) -> bool;
		auto GetSortedColumn() const -> FName { return SortedColumn; }
		auto GetSortMode() const -> EMonaColumnSort { return SortMode; }

	private:
		friend class MMultiColumnTableRow;
		explicit MHeaderRow(FOnSort Callback) : OnSort(std::move(Callback)) {}
		auto HasDynamicChildren() const -> bool override { return true; }
		MONA_API auto UpdateChildrenAfterLayout() -> void override;
		auto RequestSort(FName Id) -> void;
		std::shared_ptr<const FColumns> Columns;
		std::shared_ptr<MColumnStrip> Strip;
		FOnSort OnSort;
		FName SortedColumn;
		EMonaColumnSort SortMode = EMonaColumnSort::None;
		bool bDirty = true;
	};

	class MMultiColumnTableRow : public MTableRow
	{
	public:
		// The default form resolves the owning table's pinned header at binding time.
		MMultiColumnTableRow() = default;
		explicit MMultiColumnTableRow(const std::shared_ptr<MHeaderRow>& InHeader) : Header(InHeader) {}
		MONA_API auto GetWidgetForColumn(FName Id) const -> std::shared_ptr<MWidget>;

	protected:
		// Called once per visible column and item binding. Null reserves an empty cell.
		virtual auto GenerateWidgetForColumn(FName Id, FMonaListItemId Item) -> std::shared_ptr<MWidget> = 0;

	private:
		using MTableRow::SetContent;
		auto HasDynamicChildren() const -> bool override { return true; }
		MONA_API auto InitializeRow() -> void final;
		MONA_API auto ResetRow() -> void final;
		MONA_API auto UpdateChildrenAfterLayout() -> void final;
		std::weak_ptr<MHeaderRow> Header;
		std::shared_ptr<MColumnStrip> Strip;
	};
}
