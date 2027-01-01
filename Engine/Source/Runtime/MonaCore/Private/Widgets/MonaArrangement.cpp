#include "Widgets/MonaWidgetRoot.h"
#include "Containers/ArrayView.h"
#include "Templates/GuardValue.h"

namespace Durin
{
	auto FMonaWidgetRoot::FArrangement::Arrange(FMonaWidgetRoot& Root) -> void
	{
		auto ArrangeViewport = [&] {
			bPendingReflow = false;
			if (Root.Invalidation.NeedsLayout()) UpdateGeometry(Root);
			UpdateDynamicChildren(Root);
			if (!Root.Invalidation.NeedsLayout()) return;

			// Give newly realized rows their measured geometry before correcting the visible range.
			UpdateGeometry(Root);
			UpdateDynamicChildren(Root);
			if (!Root.Invalidation.NeedsLayout()) return;

			// Publish only geometry for the corrected tree. Further producer work belongs to the next tick.
			UpdateGeometry(Root);
			bPendingReflow = true;
		};
		ArrangeViewport();
		// Scroll owners consume one request each. A clipped viewport waits for the next layout.
		auto PendingReveals = std::exchange(Reveals, {});
		for (const auto& [Index, Requests] : PendingReveals)
		{
			FInputScope Scope(Root, {Index});
			bool Moved = false, Clipped = false;
			for (const auto& Request : Requests)
			{
				auto Owner = Request.Owner.Pin(), Target = Request.Target.Pin();
				if (!Owner || !Target || Root.User().FocusVersion != Request.Version) break;
				if (!Owner->GetArrangedGeometry().IsArranged()) Clipped = true;
				else Moved |= Owner->ScrollDescendantIntoView(Target) != 0;
			}
			if (Moved && Clipped && Root.GetFocus() && Root.User().FocusVersion == Requests.front().Version)
				Root.GetFocus()->RequestRevealFocus();
		}
		if (Root.Invalidation.NeedsLayout()) ArrangeViewport();
		// A reflow can temporarily clip the anchor while its scroll owner catches up.
		if (!Root.Invalidation.NeedsLayout())
			for (size_t I = 0; I < Root.GetMenuCount(); ++I)
				if (Root.Menus.Stack[I]->bHosted ? Root.Menus.Stack[I]->Host.expired() : !Root.Menus.Stack[I]->Content->GetArrangedGeometry().IsArranged())
				{
					Root.Menus.DismissFrom(Root, I);
					break;
				}
	}

	auto FMonaWidgetRoot::FArrangement::UpdateGeometry(FMonaWidgetRoot& Root) -> void
	{
		const auto Traversing = Root.Traverse();
		const auto Work = Root.Invalidation.ProcessLayout();
		if (Work.bMeasure)
		{
			if (Root.Content) Root.Content->Measure();
			for (auto& Menu : Root.MenuEntries()) if (!Menu->bHosted) Menu->Content->Measure();
		}
		if (!Work.bArrange && Work.Repairs.empty()) return;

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
			const auto NextPopupStart = Entries.size();
			for (auto& Entry : Root.MenuEntries())
			{
				auto& Menu = *Entry;
				Menu.Start = Entries.size();
				if (Menu.bHosted) continue;
				auto Owner = Menu.Anchor.lock();
				if (!Owner || !Owner->GetArrangedGeometry().IsArranged()) continue;
				auto Anchor = Owner->GetArrangedClip();
				const auto Bounds = Root.Menus.GetPopupBounds(Menu, Anchor, Menu.Content->Desired);
				Widgets.Arrange(*Menu.Content, {{Bounds, Bounds, Root.Surface.PixelScale}});
			}
			Widgets.EndArrangement();
			PopupStart = NextPopupStart;
			PublishedCount = Entries.size();
			PublishedSurface = Root.Surface;
			HitGrid.Rebuild(Root.Surface.GetLocalSize(), TArrayView(Entries).Slice(0, PopupStart));
		}
		Root.QueueSyntheticMoves();
	}

	auto FMonaWidgetRoot::FArrangement::UpdateDynamicChildren(FMonaWidgetRoot& Root) -> void
	{
		Root.ForEachPointer([&](FMonaInputId Id, const auto&) {
			FInputScope Scope(Root, Id);
			if (auto Captor = Root.GetCapture(); Captor && !Captor->IsCaptureGeometryValid()) Root.LoseCapture();
		});

		// Virtual rows mount after the frame's attribute pass. Sample them before
		// their first measurement without polling surviving controls twice.
		FUpdateDriver::FAttributeWidgets Mounted;
		{
			const TGuardValue Collect(Root.Driver.Mounts, &Mounted);
			{
				const TGuardValue Updating(Root.bFlushing, true);
				// Updating one parent can detach other dynamic parents.
				const auto Parents = DynamicParents;
				for (const auto& Entry : Parents)
					if (auto Parent = Entry.Pin()) Parent->UpdateChildrenAfterLayout();
			}
			Root.FlushEdits();
		}
		FUpdateDriver::EvaluateAttributes(Mounted);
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

	auto FMonaWidgetRoot::FArrangement::FHitTestGrid::Rebuild(FVector2f Extent, TConstArrayView<FMonaWidgetProxy> Layout) -> void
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
		const auto Entries = Root.Invalidation.Widgets.Published().Slice(0, PublishedCount);
		auto Test = [&](const FMonaWidgetProxy& Entry) -> std::shared_ptr<MWidget> {
			if (!Entry.Geometry.ChildrenHitTestable || !Entry.Geometry.Contains(Position)) return {};
			auto Widget = Entry.Widget.lock();
			if (!Widget || Widget->MountGeneration != Entry.MountGeneration || Widget->Root != &Root
				|| Widget->GetVisibility() != EMonaVisibility::Visible || !Widget->IsSelfHitTestVisible()) return {};
			for (auto Parent = Widget->GetParent(); Parent; Parent = Parent->GetParent())
				if (!Parent->IsVisible() || Parent->GetVisibility() == EMonaVisibility::HitTestInvisible) return {};
			return Widget;
		};
		for (size_t I = Entries.size(); I > PopupStart; --I)
			if (auto Widget = Test(Entries[I - 1])) return Widget;
		if (!PublishedSurface.Clip.Contains(Position)) return {};
		if (!HitGrid.Cells.empty())
		{
			const auto& Bucket = HitGrid.Cells[HitGrid.Cell(Position)];
			for (auto It = Bucket.rbegin(); It != Bucket.rend(); ++It)
				if (auto Widget = Test(Entries[*It])) return Widget;
		}
		else
		{
			for (size_t I = PopupStart; I > 0; --I)
				if (auto Widget = Test(Entries[I - 1])) return Widget;
		}
		return {};
	}
}
