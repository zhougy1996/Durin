#include "Widgets/MHeaderRow.h"
#include "Widgets/MListViewBase.h"
#include "Styling/MonaSplitterStyle.h"
#include "Styling/MonaCoreStyle.h"

#include "Widgets/MTableView.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"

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
			struct FArguments
			{
				std::weak_ptr<MHeaderRow> Header;
				FName Id;
				bool bLeading;
			};
			auto Construct(FArguments Args) -> void
			{
				Header = std::move(Args.Header);
				Id = Args.Id;
				bLeading = Args.bLeading;
			}

		private:
			auto ComputeDesiredSize() const -> FVector2f override { return {GripWidth, 0}; }
			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				const auto& Style = MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaSplitterStyle>("Splitter");
				const auto& Brush = HasCapture() ? Style.Active : IsHovered() ? Style.Hovered : Style.Normal;
				if (!HasCapture() && !IsHovered())
				{
					if (bLeading) Bounds.Max.x = Bounds.Min.x + 1;
					else Bounds.Min.x = Bounds.Max.x - 1;
				}
				Brush.Paint(Out, Bounds, Clip);
			}

			auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
				auto Owner = Header.lock();
				if (!Owner) return FMonaReply::Unhandled();
				const auto& Columns = Owner->GetColumns();
				const auto It = std::ranges::find(Columns, Id, &FColumn::Id);
				if (It == Columns.end() || It->Size != EMonaColumnSize::Manual || !It->bVisible) return FMonaReply::Unhandled();
				Origin = Geometry.Inverse.Point(Event.Position).x;
				Initial = Preview = It->Width;
				return FMonaReply::Handled().CaptureMouse(shared_from_this());
			}

			auto OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				if (!HasCapture()) return FMonaReply::Unhandled();
				auto Owner = Header.lock();
				if (!Owner) return FMonaReply::Unhandled();
				const auto& Columns = Owner->GetColumns();
				const auto It = std::ranges::find(Columns, Id, &FColumn::Id);
				if (It == Columns.end() || It->Size != EMonaColumnSize::Manual || !It->bVisible) return FMonaReply::Unhandled();
				if (It->Width != Preview) return FMonaReply::Handled().ReleaseMouseCapture();
				float Available = Owner->GetArrangedGeometry().GetLocalSize().x;
				for (const auto& Other : Columns)
					if (Other.bVisible && Other.Id != Id)
						Available -= Other.Size == EMonaColumnSize::Fill ? Other.MinWidth : Other.Width;
				const float X = Geometry.Inverse.Point(Event.Position).x;
				const float Delta = bLeading ? Origin - X : X - Origin;
				Preview = std::clamp(Initial + Delta, std::max(GripWidth, It->MinWidth), std::max(Initial, Available));
				Owner->SetColumnWidth(Id, Preview);
				return FMonaReply::Handled();
			}

			auto OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
				if (!HasCapture()) return FMonaReply::Unhandled();
				OnMouseMove(Geometry, Event);
				Initial = Preview;
				return FMonaReply::Handled().ReleaseMouseCapture();
			}

			auto OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void override
			{
				auto Owner = Header.lock();
				if (!Owner) return;
				const auto& Columns = Owner->GetColumns();
				const auto It = std::ranges::find(Columns, Id, &FColumn::Id);
				if (It == Columns.end() || It->Size != EMonaColumnSize::Manual || !It->bVisible) return;
				if (It->Width == Preview && Initial != Preview) Owner->SetColumnWidth(Id, Initial);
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
				auto Overlay = MNew<MOverlay>({});
				Label = MNew<MEllipsisLabel>({.Text = std::move(Text)});
				Button.reset();
				if (Sort)
				{
					MAssignNew(Button, {.OnClick = std::move(Sort), .Content = Label, .Layout = Slot});
					Overlay->AddSlot({.Content = Button});
				}
				else Overlay->AddSlot({.Content = Label, .Placement = 0, .Layout = Slot});
				if (Manual)
					Overlay->AddSlot({.Content = MNew<MColumnGrip>({.Header = Header, .Id = Column.Id, .bLeading = Leading}), .Placement = 1,
						.Layout = {.Horizontal = Leading ? EMonaAlign::Start : EMonaAlign::End}});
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
					Cell.Box = MNew<MSizeBox>({});
					AddSlot({.Content = Cell.Box, .Placement = ColumnSize(Column)});
				}
				else SetSlot({.Content = Cell.Box, .Placement = ColumnSize(Column)});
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

	auto MHeaderRow::Construct(FArguments Args) -> void
	{
		OnSort = std::move(Args.OnSort);
		require(SetColumns(std::move(Args.Columns)));
		Strip = MNew<MColumnStrip>({});
		require(ReplaceContent(Strip));
		UpdateChildrenAfterLayout();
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
			if (!Cell) Cell = MNew<MHeaderCell>({});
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
		Strip = MNew<MColumnStrip>({});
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
		if (!Strip || !GetOwnerList()) return;
		auto Owner = Header.lock();
		if (!Owner)
		{
			auto Table = std::dynamic_pointer_cast<MTableView>(GetOwnerList()->GetParent());
			if (!Table || !Table->GetHeaderRow()) return;
			Owner = Table->GetHeaderRow();
		}
		Strip->Sync(Owner->Columns, false, [&](const FColumn& Column, const auto&) {
			return GenerateWidgetForColumn(Column.Id);
		});
	}

	auto MMultiColumnTableRow::GetWidgetForColumn(FName Id) const -> std::shared_ptr<MWidget>
	{
		return Strip && GetOwnerList() ? Strip->Find(Id) : nullptr;
	}
}
