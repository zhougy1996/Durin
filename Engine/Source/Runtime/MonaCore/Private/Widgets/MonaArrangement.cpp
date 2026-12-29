#include "Widgets/MonaWidgetRoot.h"
#include "Templates/GuardValue.h"

namespace Durin
{
	auto FMonaWidgetRoot::FArrangement::Arrange(FMonaWidgetRoot& Root) -> void
	{
		while (Root.Invalidation.NeedsLayout())
		{
			Root.bTraversing = true;
			const auto Work = Root.Invalidation.ProcessLayout();
			if (Work.bMeasure)
			{
				if (Root.Content) Root.Content->Measure();
				for (auto& Menu : Root.MenuEntries()) if (!Menu->bHosted) Menu->Content->Measure();
			}
			if (!Work.bArrange && Work.Repairs.empty())
			{
				Root.bTraversing = false;
				Root.FlushEdits();
				continue;
			}

			auto& Widgets = Root.Invalidation.Widgets;
			auto& Entries = Widgets.Proxies;

			bool Complete = Work.bArrange || Root.GetMenuCount();
			size_t End = 0;
			for (auto Start : Work.Repairs)
			{
				if (Complete) break;
				if (Start < End) continue;
				End = Entries[Start].SubtreeEnd;
				Complete = !Widgets.Repair(Start, Root.Surface, [&](size_t Index, FMonaRect Old, FMonaRect New) {
					HitGrid.Move(Index, Old, New);
				});
			}
			if (Complete)
			{
				// A clip or scroll can change proxy membership. Restore old indices for paint reuse.
				if (!Work.Repairs.empty())
					for (size_t I = 0; I < Entries.size(); ++I)
						if (auto Widget = Entries[I].Widget.lock()) Widget->ArrangementIndex = {I};
				Widgets.BeginArrangement(Work.bPreservePaint);
				if (Root.Content) Widgets.Arrange(*Root.Content, {Root.Surface});
				PopupStart = Entries.size();
				for (auto& Entry : Root.MenuEntries())
				{
					auto& Menu = *Entry;
					Menu.Start = Entries.size();
					if (Menu.bHosted) continue;
					auto Owner = Menu.Anchor.lock();
					if (!Owner || !Owner->GetArrangedGeometry().IsArranged()) continue;
					auto Anchor = Owner->GetArrangedClip();
					if (Menu.Summon)
					{
						Anchor.Min = FVector2f(Menu.Summon->Location - Root.DesktopOrigin) / Root.DesktopScale;
						Anchor.Max = Anchor.Min + FVector2f(Menu.Summon->Size) / Root.DesktopScale;
					}
					Menu.Method = Root.GetPopupWorkArea() ? EPopupMethod::CreateNewWindow : EPopupMethod::UseCurrentWindow;
					if (!Root.GetPopupWorkArea()) Menu.OwnedWindow.reset();
					const auto Bounds = CalculatePopupWindowPosition(Anchor, Menu.Content->Desired,
						Root.GetPopupWorkArea().value_or(Root.Surface.Clip), Menu.Effect.SlideDirection);
					Widgets.Arrange(*Menu.Content, {{Bounds, Bounds, Root.Surface.PixelScale}});
				}
				Widgets.EndArrangement();
				HitGrid.Rebuild(Root.Surface.GetLocalSize(), std::span(Entries).first(PopupStart));
			}
			Root.bRefreshHover = true;
			Root.bTraversing = false;
			for (auto& [Id, State] : Root.Pointers)
			{
				FInputScope Scope(Root, Id);
				if (auto Captor = State.Capture.Leaf(); Captor && !Captor->IsCaptureGeometryValid()) Root.LoseCapture();
			}

			// Virtual rows mount after the frame's attribute pass. Sample them before
			// their first measurement without polling surviving controls twice.
			FUpdateDriver::FAttributeWidgets Mounted;
			{
				const TGuardValue Collect(Root.Driver.Mounts, &Mounted);
				Root.bFlushing = true;
				// Updating one parent can detach other dynamic parents.
				const auto Parents = DynamicParents;
				for (const auto& Entry : Parents)
					if (auto Parent = Entry.Pin()) Parent->UpdateChildrenAfterLayout();
				Root.bFlushing = false;
				Root.FlushEdits();
			}
			FUpdateDriver::EvaluateAttributes(Mounted);
			if (Root.User().RevealBudget) Root.RevealFocus(Root.FocusPath());
			// A reflow can temporarily clip the anchor while its scroll owner catches up.
			if (!Root.Invalidation.NeedsLayout())
				for (size_t I = 0; I < Root.GetMenuCount(); ++I)
					if (Root.Menus.Stack[I]->bHosted ? Root.Menus.Stack[I]->Host.expired() : !Root.Menus.Stack[I]->Content->GetArrangedGeometry().IsArranged())
					{
						Root.Menus.DismissFrom(Root, I);
						break;
					}
		}
	}

	namespace
	{
		// Keep very large surfaces and deeply overlapping layouts bounded.
		auto GridCoordinate(float Position) -> size_t
		{
			return static_cast<size_t>(std::clamp(Position / 128.f, 0.f, 31.f));
		}
	}

	auto FMonaWidgetRoot::FArrangement::FHitTestGrid::Cell(FVector2f Position) const -> size_t
	{
		return GridCoordinate(Position.y) * Columns + GridCoordinate(Position.x);
	}

	auto FMonaWidgetRoot::FArrangement::FHitTestGrid::Rebuild(FVector2f Extent, std::span<const FMonaWidgetProxy> Layout) -> void
	{
		if (Layout.size() < 32)
		{
			Cells.clear();
			return;
		}
		Columns = GridCoordinate(Extent.x) + 1;
		Cells.resize(Columns * (GridCoordinate(Extent.y) + 1));
		for (auto& Bucket : Cells) Bucket.clear();
		size_t Budget = Cells.size() * 4 + Layout.size() * 8;
		for (size_t I = 0; I < Layout.size(); ++I)
		{
			const auto& Clip = Layout[I].Geometry.Clip;
			const auto MinX = GridCoordinate(Clip.Min.x), MaxX = GridCoordinate(Clip.Max.x);
			const auto MinY = GridCoordinate(Clip.Min.y), MaxY = GridCoordinate(Clip.Max.y);
			const auto Cost = (MaxX - MinX + 1) * (MaxY - MinY + 1);
			if (Cost > Budget)
			{
				Cells.clear();
				return;
			}
			Budget -= Cost;
			for (size_t Y = MinY; Y <= MaxY; ++Y)
				for (size_t X = MinX; X <= MaxX; ++X)
					Cells[Y * Columns + X].push_back(I);
		}
	}

	auto FMonaWidgetRoot::FArrangement::FHitTestGrid::Move(size_t Index, FMonaRect Old, FMonaRect New) -> void
	{
		if (Cells.empty()) return;
		auto Visit = [&](FMonaRect Clip, bool Insert) {
			for (auto Y = GridCoordinate(Clip.Min.y); Y <= GridCoordinate(Clip.Max.y); ++Y)
				for (auto X = GridCoordinate(Clip.Min.x); X <= GridCoordinate(Clip.Max.x); ++X)
				{
					auto& Bucket = Cells[Y * Columns + X];
					auto It = std::lower_bound(Bucket.begin(), Bucket.end(), Index);
					if (Insert) Bucket.insert(It, Index);
					else if (It != Bucket.end() && *It == Index) Bucket.erase(It);
				}
		};
		Visit(Old, false);
		Visit(New, true);
	}

	auto FMonaWidgetRoot::FArrangement::Hit(const FMonaWidgetRoot& Root, FVector2f Position) const -> std::shared_ptr<MWidget>
	{
		const auto& Entries = Root.Invalidation.Widgets.Proxies;
		// Popup entries may have negative coordinates and never index the owner grid.
		for (size_t I = Entries.size(); I > PopupStart; --I)
			if (Entries[I - 1].Geometry.ChildrenHitTestable && Entries[I - 1].Geometry.Contains(Position))
				if (auto Widget = Entries[I - 1].Widget.lock(); Widget && Widget->GetVisibility() == EMonaVisibility::Visible && Widget->IsSelfHitTestVisible()) return Widget;
		if (!Root.Surface.Clip.Contains(Position)) return {};
		if (!HitGrid.Cells.empty())
		{
			const auto& Bucket = HitGrid.Cells[HitGrid.Cell(Position)];
			for (auto It = Bucket.rbegin(); It != Bucket.rend(); ++It)
				if (Entries[*It].Geometry.ChildrenHitTestable && Entries[*It].Geometry.Contains(Position))
					if (auto Widget = Entries[*It].Widget.lock(); Widget && Widget->GetVisibility() == EMonaVisibility::Visible && Widget->IsSelfHitTestVisible()) return Widget;
		}
		else
		{
			for (auto It = std::make_reverse_iterator(Entries.begin() + PopupStart); It != Entries.rend(); ++It)
				if (It->Geometry.ChildrenHitTestable && It->Geometry.Contains(Position))
					if (auto Widget = It->Widget.lock(); Widget && Widget->GetVisibility() == EMonaVisibility::Visible && Widget->IsSelfHitTestVisible()) return Widget;
		}
		return {};
	}
}
