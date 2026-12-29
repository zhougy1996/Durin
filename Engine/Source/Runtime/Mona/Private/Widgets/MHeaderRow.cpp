#include "Widgets/MHeaderRow.h"

#include "Widgets/MTableView.h"

namespace Durin
{
	namespace
	{
		using FColumn = MHeaderRow::FColumn;
		using FColumns = MHeaderRow::FColumns;
		constexpr float GripWidth = 6.f;

		auto ColumnSize(const FColumn& Column) -> FMonaBoxSize
		{
			if (Column.Size == EMonaColumnSize::Fill)
			{
				auto Fill = FMonaBoxSize::Fill(Column.Width);
				Fill.Limits.Min = Column.MinWidth;
				return Fill;
			}
			FMonaBoxSize Size;
			Size.Limits = {Column.Width, Column.Width};
			return Size;
		}

		class MColumnGrip final : public MLeafWidget
		{
		public:
			MColumnGrip(std::weak_ptr<MHeaderRow> InHeader, FName InId, bool Leading)
				: Header(std::move(InHeader)), Id(InId), bLeading(Leading) {}

		private:
			auto ComputeDesiredSize() const -> FVector2f override { return {GripWidth, 0}; }
			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				const auto& Style = FMonaStyleSet::Resolve(GetStyleSet()).Splitter;
				const auto& Brush = HasCapture() ? Style.Active : IsHovered() ? Style.Hovered : Style.Normal;
				if (!HasCapture() && !IsHovered())
				{
					if (bLeading) Bounds.Max.x = Bounds.Min.x + 1;
					else Bounds.Min.x = Bounds.Max.x - 1;
				}
				Brush.Paint(Out, Bounds, Clip);
			}

			auto OnInput(const FMonaInput& Event) -> FMonaReply override
			{
				auto Owner = Header.lock();
				if (!Owner) return {};
				const auto& Columns = Owner->GetColumns();
				const auto It = std::ranges::find(Columns, Id, &FColumn::Id);
				if (It == Columns.end() || It->Size != EMonaColumnSize::Manual || !It->bVisible) return {};
				if (Event.Type == EMonaInput::Down)
				{
					Origin = Event.Geometry.Inverse.Point(Event.Position).x;
					Initial = Preview = It->Width;
					return {.bHandled = true, .bCapture = true};
				}
				if (!HasCapture() && Event.Type != EMonaInput::CaptureLost) return {};
				if (It->Width != Preview) return {.bHandled = true, .bRelease = true};
				if (Event.Type == EMonaInput::CaptureLost)
				{
					Owner->SetColumnWidth(Id, Initial);
					return {true};
				}
				if (Event.Type != EMonaInput::Move && Event.Type != EMonaInput::Up) return {};
				float Available = Owner->GetArrangedGeometry().GetLocalSize().x;
				for (const auto& Other : Columns)
					if (Other.bVisible && Other.Id != Id)
						Available -= Other.Size == EMonaColumnSize::Fill ? Other.MinWidth : Other.Width;
				const float X = Event.Geometry.Inverse.Point(Event.Position).x;
				const float Delta = bLeading ? Origin - X : X - Origin;
				Preview = std::clamp(Initial + Delta, std::max(GripWidth, It->MinWidth), std::max(Initial, Available));
				Owner->SetColumnWidth(Id, Preview);
				return {.bHandled = true, .bRelease = Event.Type == EMonaInput::Up};
			}

			std::weak_ptr<MHeaderRow> Header;
			FName Id;
			bool bLeading;
			float Origin = 0, Initial = 0, Preview = 0;
		};

		class MHeaderCell final : public MCompoundWidget
		{
		public:
			auto Configure(const std::shared_ptr<MHeaderRow>& Header, const FColumn& Column,
				std::string Text, std::function<void()> Sort, bool Leading) -> void
			{
				const bool Manual = Column.Size == EMonaColumnSize::Manual;
				const FMonaSlot Slot{.Padding = {Column.CellSlot.Padding.Left, 0, Column.CellSlot.Padding.Right, 0},
					.Horizontal = Column.CellSlot.Horizontal, .Vertical = EMonaAlign::Center};
				if (Label && Manual == bManual && Leading == bLeading && bool(Sort) == bool(Button) && Slot == LabelSlot)
				{
					Label->SetText(std::move(Text));
					return;
				}
				bManual = Manual;
				bLeading = Leading;
				LabelSlot = Slot;
				auto Overlay = std::make_shared<MOverlay>();
				Label = std::make_shared<MEllipsisLabel>(std::move(Text));
				Button.reset();
				if (Sort)
				{
					MAssignNew(Button, {.OnClick = std::move(Sort), .Content = Label, .Layout = Slot});
					Overlay->AddChild(Button);
				}
				else Overlay->AddChild(Label, 0, Slot);
				if (Manual)
					Overlay->AddChild(std::make_shared<MColumnGrip>(Header, Column.Id, Leading), 1,
						{.Horizontal = Leading ? EMonaAlign::Start : EMonaAlign::End});
				ReplaceContent(Overlay);
			}

		private:
			std::shared_ptr<MButton> Button;
			std::shared_ptr<MLabel> Label;
			FMonaSlot LabelSlot;
			bool bManual = false, bLeading = false;
		};
	}

	// Each slot reserves its column even if its cell is empty, collapsed or narrower than the header.
	class MColumnStrip final : public MHorizontalBox
	{
	public:
		auto Find(FName Id) const -> std::shared_ptr<MWidget>
		{
			const auto It = Cells.find(Id);
			return It == Cells.end() ? nullptr : It->second.Content;
		}

		auto Sync(std::shared_ptr<const FColumns> Columns, bool IsHeader, auto Generate) -> void
		{
			if (!IsHeader && Bound == Columns) return;
			// Width and slot changes do not rebuild the cell map or the child order.
			const bool Structural = !Bound || !std::ranges::equal(*Bound, *Columns, [](const FColumn& A, const FColumn& B) {
				return A.Id == B.Id && A.bVisible == B.bVisible;
			});
			Bound = Columns;
			std::vector<std::shared_ptr<MWidget>> Order;
			for (const auto& Column : *Columns)
			{
				if (!Column.bVisible) continue;
				auto [It, NewCell] = Cells.try_emplace(Column.Id);
				auto& Cell = It->second;
				if (NewCell)
				{
					Cell.Box = std::make_shared<MSizeBox>();
					AddChild(Cell.Box, ColumnSize(Column));
				}
				else SetSlot(Cell.Box, ColumnSize(Column));
				if (IsHeader || NewCell) Cell.Content = Generate(Column, Cell.Content);
				if (!Cell.Box->SetContent(Cell.Content, IsHeader ? FMonaSlot{} : Column.CellSlot))
					Cell.Content.reset();
				if (Structural) Order.push_back(Cell.Box);
			}
			if (!Structural) return;
			if (Cells.size() != Order.size())
				std::erase_if(Cells, [&](const auto& Pair) {
					auto It = std::ranges::find(*Columns, Pair.first, &FColumn::Id);
					if (It != Columns->end() && It->bVisible) return false;
					RemoveChild(Pair.second.Box);
					return true;
				});
			SetChildOrder(std::move(Order));
		}

	private:
		struct FCell
		{
			std::shared_ptr<MSizeBox> Box;
			std::shared_ptr<MWidget> Content;
		};
		std::unordered_map<FName, FCell> Cells;
		std::shared_ptr<const FColumns> Bound;
	};

	auto MHeaderRow::Create(FColumns Columns, FOnSort OnSort) -> std::shared_ptr<MHeaderRow>
	{
		auto Result = std::shared_ptr<MHeaderRow>(new MHeaderRow(std::move(OnSort)));
		if (!Result->SetColumns(std::move(Columns))) return {};
		Result->Strip = std::make_shared<MColumnStrip>();
		Result->ReplaceContent(Result->Strip);
		Result->UpdateChildrenAfterLayout();
		return Result;
	}

	auto MHeaderRow::SetColumns(FColumns Value) -> bool
	{
		if (!CanChange()) return false;
		if (Columns && *Columns == Value) return true;
		std::unordered_set<FName> Ids;
		bool KeepSort = false;
		for (const auto& Column : Value)
		{
			if (Column.Id.IsNone() || !Ids.insert(Column.Id).second || !ColumnSize(Column).IsValid()) return false;
			if (!std::isfinite(Column.MinWidth) || Column.MinWidth < 0) return false;
			if (Column.Size != EMonaColumnSize::Fill && Column.Width < Column.MinWidth) return false;
			if (Column.Size == EMonaColumnSize::Manual && Column.Width < GripWidth) return false;
			if (!Column.CellSlot.IsValid()) return false;
			if (Column.Id == SortedColumn && Column.InitialSort != EMonaColumnSort::None) KeepSort = true;
		}
		if (!KeepSort)
		{
			SortedColumn = FName{};
			SortMode = EMonaColumnSort::None;
		}
		Columns = std::make_shared<const FColumns>(std::move(Value));
		bDirty = true;
		Invalidate(EMonaInvalidateWidgetReason::Layout);
		return true;
	}

	auto MHeaderRow::SetColumnWidth(FName Id, float Width) -> bool
	{
		auto Next = *Columns;
		auto It = std::ranges::find(Next, Id, &FColumn::Id);
		if (It == Next.end()) return false;
		It->Width = Width;
		return SetColumns(std::move(Next));
	}

	auto MHeaderRow::SetColumnVisible(FName Id, bool Visible) -> bool
	{
		auto Next = *Columns;
		auto It = std::ranges::find(Next, Id, &FColumn::Id);
		if (It == Next.end()) return false;
		It->bVisible = Visible;
		return SetColumns(std::move(Next));
	}

	auto MHeaderRow::SetSort(FName Id, EMonaColumnSort Mode) -> bool
	{
		if (!CanChange()) return false;
		if (Mode == EMonaColumnSort::None) Id = FName{};
		else
		{
			auto It = std::ranges::find(*Columns, Id, &FColumn::Id);
			if (It == Columns->end() || It->InitialSort == EMonaColumnSort::None) return false;
		}
		if (Id == SortedColumn && Mode == SortMode) return true;
		SortedColumn = Id;
		SortMode = Mode;
		bDirty = true;
		Invalidate(EMonaInvalidateWidgetReason::Layout);
		return true;
	}

	auto MHeaderRow::RequestSort(FName Id) -> void
	{
		auto It = std::ranges::find(*Columns, Id, &FColumn::Id);
		if (!OnSort || It == Columns->end() || !It->bVisible || It->InitialSort == EMonaColumnSort::None) return;
		auto Mode = It->InitialSort;
		if (SortedColumn == Id)
			Mode = SortMode == EMonaColumnSort::Ascending ? EMonaColumnSort::Descending : EMonaColumnSort::Ascending;
		OnSort(Id, Mode);
	}

	auto MHeaderRow::UpdateChildrenAfterLayout() -> void
	{
		if (!std::exchange(bDirty, false)) return;
		auto Self = std::static_pointer_cast<MHeaderRow>(shared_from_this());
		// After the last fill column the right edges are anchored to the table.
		auto RemainingFill = std::ranges::count_if(*Columns, [](const auto& Column) {
			return Column.bVisible && Column.Size == EMonaColumnSize::Fill;
		});
		const bool HasFill = RemainingFill != 0;
		Strip->Sync(Columns, true, [&](const FColumn& Column, std::shared_ptr<MWidget> Existing) {
			auto Cell = std::static_pointer_cast<MHeaderCell>(Existing);
			if (!Cell) Cell = std::make_shared<MHeaderCell>();
			auto Text = Column.Label;
			if (SortedColumn == Column.Id) Text += SortMode == EMonaColumnSort::Ascending ? " ▲" : " ▼";
			std::function<void()> Sort;
			if (OnSort && Column.InitialSort != EMonaColumnSort::None)
				Sort = [Weak = std::weak_ptr(Self), Id = Column.Id] {
					if (auto Header = Weak.lock()) Header->RequestSort(Id);
				};
			if (Column.Size == EMonaColumnSize::Fill) --RemainingFill;
			const bool Leading = Column.Size == EMonaColumnSize::Manual && HasFill && !RemainingFill;
			Cell->Configure(Self, Column, std::move(Text), std::move(Sort), Leading);
			return Cell;
		});
	}

	auto MMultiColumnTableRow::InitializeRow() -> void
	{
		Strip = std::make_shared<MColumnStrip>();
		SetContent(Strip);
		UpdateChildrenAfterLayout();
	}

	auto MMultiColumnTableRow::ResetRow() -> void
	{
		SetContent({});
		Strip.reset();
	}

	auto MMultiColumnTableRow::UpdateChildrenAfterLayout() -> void
	{
		auto Item = GetItemId();
		if (!Strip || !Item) return;
		auto Owner = Header.lock();
		if (!Owner)
		{
			auto Table = std::dynamic_pointer_cast<MTableView>(GetOwnerList()->GetParent());
			if (!Table || !Table->GetHeaderRow()) return;
			Owner = Table->GetHeaderRow();
		}
		Strip->Sync(Owner->Columns, false, [&](const FColumn& Column, const auto&) {
			return GenerateWidgetForColumn(Column.Id, *Item);
		});
	}

	auto MMultiColumnTableRow::GetWidgetForColumn(FName Id) const -> std::shared_ptr<MWidget>
	{
		return Strip && GetItemId() ? Strip->Find(Id) : nullptr;
	}
}
