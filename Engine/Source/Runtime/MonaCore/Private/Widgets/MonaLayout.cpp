#include "Widgets/MWidget.h"

namespace Durin
{
	namespace
	{
		auto Logical(double Value) -> float
		{
			return static_cast<float>(std::min(Value, double(std::numeric_limits<float>::max())));
		}

		struct FTrack
		{
			float Desired = 0, Padding = 0;
			FMonaBoxSize Size;

			auto Basis() const -> float { return Size.Limits.Clamp(Desired); }
		};

		struct FContent
		{
			double Basis, Size, Grow, Shrink;
			FMonaLimits Limits;
			bool Frozen = false;
		};

		// StretchContent distributes changes relative to the clamped desired size.
		// Like Slate, only saturated items drop out of the next distribution pass.
		auto Distribute(std::vector<FContent>& Items, double Delta) -> void
		{
			const bool Grow = Delta > 0;
			auto Weight = [Grow](const FContent& Item) { return Grow ? Item.Grow : Item.Shrink * Item.Basis; };
			for (size_t Pass = 0; Pass < Items.size() && Pass < 5; ++Pass)
			{
				double Total = 0;
				for (const auto& Item : Items)
					if (!Item.Frozen) Total += Weight(Item);
				if (Total == 0) break;

				double Consumed = 0;
				bool Clamped = false;
				for (auto& Item : Items)
				{
					if (Item.Frozen) continue;
					const double Proposed = Item.Size + Delta * Weight(Item) / Total;
					const double Next = std::clamp(Proposed, double(Item.Limits.Min.GetOr(0)),
						double(Item.Limits.Max.GetOr(std::numeric_limits<float>::max())));
					Item.Frozen = Next != Proposed;
					Clamped |= Item.Frozen;
					Consumed += Next - Item.Size;
					Item.Size = Next;
				}
				if (!Clamped) break;
				Delta -= Consumed;
			}
		}

		// Read cached inputs only. Pure Auto/Stretch panels need no scratch allocation.
		auto Allocate(size_t Count, double Space, auto Read, auto Emit) -> void
		{
			double Weight = 0;
			std::vector<FContent> Content;
			for (size_t I = 0; I < Count; ++I)
			{
				const FTrack Track = Read(I);
				Space -= Track.Padding;
				if (Track.Size.Rule == EMonaSizeRule::Auto) Space -= Track.Basis();
				else
				{
					Weight += Track.Size.Grow;
					if (Track.Size.Rule == EMonaSizeRule::StretchContent)
						Content.push_back({Track.Basis(), Track.Basis(), Track.Size.Grow, Track.Size.Shrink, Track.Size.Limits});
				}
			}
			const double Available = std::max(0., Space);
			auto Stretch = [&](const FTrack& Track) {
				return Track.Size.Limits.Clamp(Logical(Available * Track.Size.Grow / Weight));
			};
			if (!Content.empty())
			{
				double Delta = Available;
				for (size_t I = 0; I < Count; ++I)
				{
					const FTrack Track = Read(I);
					if (Track.Size.Rule == EMonaSizeRule::Stretch) Delta -= Stretch(Track);
				}
				for (const auto& Item : Content) Delta -= Item.Basis;
				Distribute(Content, Delta);
			}

			size_t Index = 0;
			for (size_t I = 0; I < Count; ++I)
			{
				const FTrack Track = Read(I);
				double Size = Track.Basis();
				if (Track.Size.Rule == EMonaSizeRule::Stretch) Size = Stretch(Track);
				if (Track.Size.Rule == EMonaSizeRule::StretchContent) Size = Content[Index++].Size;
				Emit(I, Size + Track.Padding);
			}
		}
	}

	auto AllocateSplitTracks(TArrayView<FMonaSplitTrack> Tracks, float Available) -> bool
	{
		double Required = 0;
		for (const auto& Track : Tracks)
			Required += Track.Share.IsSet() ? Track.Minimum : Track.Desired;

		Allocate(Tracks.size(), Available, [&](size_t I) -> FTrack {
			const auto& Track = Tracks[I];
			if (!Track.Share.IsSet()) return {Track.Desired};
			if (Track.Share.Get() == 0) return {};
			return {0, 0, FMonaBoxSize::Fill(Track.Share.Get())};
		}, [&](size_t I, double Size) { Tracks[I].Length = Tracks[I].Unconstrained = Logical(Size); });
		if (Available < Required) return false;

		// Slate takes a shortfall from earlier fractional panes first, then later ones.
		// Two sweeps carry the debt without rescanning all previous siblings per pane.
		double Debt = 0;
		auto Pay = [&](FMonaSplitTrack& Track)
		{
			if (!Track.Share.IsSet()) return;
			const double Take = std::min(Debt, double(Track.Length) - Track.Minimum);
			Track.Length = float(Track.Length - Take);
			Debt -= Take;
		};
		for (size_t I = Tracks.size(); I-- > 0;) Pay(Tracks[I]);
		for (auto& Track : Tracks)
		{
			if (Debt <= 0) break;
			Pay(Track);
		}
		return true;
	}

	auto MSizeBox::SetConstraints(FMonaDimension Width, FMonaDimension Height) -> bool
	{
		if (!CanChange() || !Width.IsValid() || !Height.IsValid()) return false;
		if (Width == X && Height == Y) return true;
		X = Width;
		Y = Height;
		Invalidate(EMonaInvalidateWidgetReason::Layout);
		return true;
	}

	auto MSizeBox::ComputeDesiredSize() const -> FVector2f
	{
		if (GetChildren().Num() == 0 || GetChildren().GetChildAt(0)->IsCollapsed()) return {};
		const auto Size = MContainerWidget::ComputeDesiredSize();
		return {X.Resolve(Size.x), Y.Resolve(Size.y)};
	}

	auto MBoxPanel::ComputeDesiredSize() const -> FVector2f
	{
		double Main = 0, Cross = 0;
		for (size_t I = 0; I < SlotCount(); ++I)
		{
			const auto& Slot = SlotAt(I);
			if (Slot.Content->IsCollapsed()) continue;
			const auto Size = Slot.Content->GetCachedDesiredSize();
			const auto Padding = Slot.Layout.Padding.Size();
			Main += double(Slot.Value.Limits.Clamp(bHorizontal ? Size.x : Size.y)) + (bHorizontal ? Padding.x : Padding.y);
			Cross = std::max(Cross, bHorizontal ? double(Size.y) + Padding.y : double(Size.x) + Padding.x);
		}
		return bHorizontal ? FVector2f{Logical(Main), Logical(Cross)} : FVector2f{Logical(Cross), Logical(Main)};
	}

	auto MBoxPanel::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		const auto& Children = GetChildren();
		auto Axis = [this](FVector2f Size) { return bHorizontal ? Size.x : Size.y; };
		auto Read = [&](size_t I) -> FTrack {
			const auto& Child = *Children.GetChildAt(I);
			if (Child.IsCollapsed()) return {};
			return {Axis(Child.GetCachedDesiredSize()), Axis(SlotAt(I).Layout.Padding.Size()), SlotAt(I).Value};
		};
		auto& Start = bHorizontal ? Bounds.Min.x : Bounds.Min.y;
		auto& End = bHorizontal ? Bounds.Max.x : Bounds.Max.y;
		double Edge = Start;
		Allocate(Children.Num(), double(End) - Start, Read, [&](size_t I, double Size) {
			if (Children.GetChildAt(I)->IsCollapsed()) return;
			Edge += Size;
			End = Logical(Edge);
			Arrange(*Children.GetChildAt(I), Align(*Children.GetChildAt(I), Bounds));
			Start = End;
		});
	}

	auto MOverlay::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		const auto& Children = GetChildren();
		if (auto* Child = Arrange.Query) return Arrange(*Child, Align(*Child, Bounds));
		if (Order.empty())
		{
			for (size_t I = 0; I < Children.Num(); ++I) Order.push_back(I);
			std::stable_sort(Order.begin(), Order.end(), [&](size_t A, size_t B) {
				return SlotAt(A).Value < SlotAt(B).Value;
			});
		}
		for (size_t I : Order)
		{
			auto& Child = *Children.GetChildAt(I);
			if (!Child.IsCollapsed()) Arrange(Child, Align(Child, Bounds));
		}
	}

	auto MGridPanel::SetFill(FTracks& Tracks, int32 Index, float Weight) -> bool
	{
		if (!CanChange() || Index < 0 || Index >= FMonaGridCell::MaxTracks || Weight < 0 || !std::isfinite(Weight)) return false;
		if (Tracks.Fill.size() <= size_t(Index))
		{
			if (!Weight) return true;
			Tracks.Fill.resize(Index + 1);
		}
		if (std::exchange(Tracks.Fill[Index], Weight) != Weight) Invalidate(EMonaInvalidateWidgetReason::Arrange);
		return true;
	}

	auto MGridPanel::SetColumnFill(int32 Index, float Weight) -> bool { return SetFill(Columns, Index, Weight); }
	auto MGridPanel::SetRowFill(int32 Index, float Weight) -> bool { return SetFill(Rows, Index, Weight); }

	auto MGridPanel::FTracks::Contribute(int32 Start, int32 Span, float Size) -> void
	{
		const auto End = Start + Span;
		if (Desired.size() < size_t(End)) Desired.resize(End);
		for (int32 I = Start; I < End; ++I) Desired[I] = std::max(Desired[I], Size / Span);
	}

	auto MGridPanel::FTracks::Total() const -> float
	{
		double Sum = 0;
		for (float Value : Desired) Sum += Value;
		return Logical(Sum);
	}

	auto MGridPanel::FTracks::Edges(float Start, float End) const -> std::vector<float>
	{
		std::vector<float> Result(Desired.size() + 1);
		Result[0] = Start;
		double Edge = Start;
		Allocate(Desired.size(), double(End) - Start, [&](size_t I) -> FTrack {
			return {Desired[I], 0, I < Fill.size() && Fill[I] > 0 ? FMonaBoxSize::Fill(Fill[I]) : FMonaBoxSize{}};
		}, [&](size_t I, double Size) {
			Edge += Size;
			Result[I + 1] = Logical(Edge);
		});
		return Result;
	}

	auto MGridPanel::ComputeDesiredSize() const -> FVector2f
	{
		Columns.Desired.clear();
		Rows.Desired.clear();
		for (size_t I = 0; I < SlotCount(); ++I)
		{
			const auto& Slot = SlotAt(I);
			if (Slot.Content->IsCollapsed()) continue;
			const auto& Cell = Slot.Value;
			const auto Size = Slot.Content->GetCachedDesiredSize();
			const auto Pad = Slot.Layout.Padding.Size();
			Columns.Contribute(Cell.Column, Cell.ColumnSpan, Logical(double(Size.x) + Pad.x));
			Rows.Contribute(Cell.Row, Cell.RowSpan, Logical(double(Size.y) + Pad.y));
		}
		return {Columns.Total(), Rows.Total()};
	}

	auto MGridPanel::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		const auto X = Columns.Edges(Bounds.Min.x, Bounds.Max.x);
		const auto Y = Rows.Edges(Bounds.Min.y, Bounds.Max.y);
		auto ArrangeCell = [&](MWidget& Child) {
			const auto& Cell = SlotOf(Child).Value;
			const FMonaRect Area{{X[Cell.Column], Y[Cell.Row]}, {X[Cell.Column + Cell.ColumnSpan], Y[Cell.Row + Cell.RowSpan]}};
			Arrange(Child, Align(Child, Area));
		};
		if (Arrange.Query) return ArrangeCell(*Arrange.Query);
		for (size_t I = 0; I < GetChildren().Num(); ++I)
		{
			const auto& Child = GetChildren().GetChildAt(I);
			if (!Child->IsCollapsed()) ArrangeCell(*Child);
		}
	}
}
