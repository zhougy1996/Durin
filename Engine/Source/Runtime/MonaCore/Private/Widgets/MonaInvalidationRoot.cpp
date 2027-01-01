#include "Widgets/MonaInvalidationRoot.h"

namespace Durin
{
	auto FMonaInvalidationWidgetList::Published() const -> TConstArrayView<FMonaWidgetProxy>
	{
		return Previous.empty() ? Proxies : Previous;
	}

	namespace
	{
		auto SamePaintGeometry(const FMonaGeometry& A, const FMonaGeometry& B) -> bool
		{
			return A.Bounds == B.Bounds && A.Clip == B.Clip && A.PaintClip == B.PaintClip
				&& A.RenderTransform == B.RenderTransform && A.ClipZone == B.ClipZone;
		}
	}

	auto FMonaInvalidationWidgetList::BeginArrangement(bool Preserve) -> void
	{
		Previous.swap(Proxies);
		bReusePaint = Preserve;
	}

	auto FMonaInvalidationWidgetList::Arrange(MWidget& Widget, FMonaInvalidationContext Context) -> void
	{
		auto& [Geometry, Parent] = Context;
		if (!Widget.IsVisible()) return;
		const auto Origin = Geometry.Bounds.Min;
		const auto Pivot = Origin + Geometry.GetLocalSize() * Widget.RenderPivot;
		Geometry.RenderTransform = Geometry.RenderTransform * Widget.RenderTransform.Around(Pivot);
		auto Inverse = Geometry.RenderTransform.Inverse();
		if (!Inverse) return;
		Geometry.Inverse = *Inverse;
		Geometry.Clip = Geometry.MakeChild(Geometry.Bounds).Clip;
		Geometry.ChildrenHitTestable &= Widget.GetVisibility() != EMonaVisibility::HitTestInvisible;
		const auto Policy = Widget.GetClipping();
		const auto Size = Geometry.GetLocalSize();
		const bool Overflow = Policy == EMonaClipping::OnDemand
			&& (Widget.Desired.x > Size.x || Widget.Desired.y > Size.y);
		if (Policy == EMonaClipping::ClipToBounds || Overflow)
		{
			Geometry.PaintClip = Geometry.Clip;
			if (Geometry.RenderTransform.X.y != 0 || Geometry.RenderTransform.Y.x != 0)
				Geometry.ClipZone = std::make_shared<FMonaClipZone>(Geometry.Bounds, Geometry.Inverse, Geometry.ClipZone);
		}

		// An inheriting container outside its own hit area can still arrange a
		// visible descendant. Only an empty clipping zone prunes the subtree.
		if (Geometry.PaintClip.Min.x >= Geometry.PaintClip.Max.x || Geometry.PaintClip.Min.y >= Geometry.PaintClip.Max.y) return;
		if (Geometry.IsArranged())
		{
			const auto Old = Widget.ArrangementIndex.Value;
			Widget.ArrangementIndex = {Proxies.size()};
			auto& Proxy = Proxies.emplace_back(FMonaWidgetProxy{Widget.weak_from_this(), Geometry, Parent, Widget.MountGeneration});
			if (bReusePaint)
			{
				Proxy.Work = EMonaWidgetUpdateFlags::Paint;
				if (Old < Previous.size() && Previous[Old].Widget.lock().get() == &Widget)
				{
					const auto& Was = Previous[Old];
					if (SamePaintGeometry(Was.Geometry, Geometry))
					{
						Proxy.Work = Was.Work;
						Proxy.Before = Was.Before;
						Proxy.After = Was.After;
					}
				}
			}
			Parent = Widget.ArrangementIndex;
		}
		Widget.OnArrangeChildren(Geometry.Bounds, {[&](MWidget& Child, FMonaRect ChildBounds) {
			if (Child.GetParent().get() == &Widget) Arrange(Child, {Geometry.MakeChild(ChildBounds), Parent});
		}});
		if (Geometry.IsArranged()) Proxies[Parent.Value].SubtreeEnd = Proxies.size();
	}

	auto FMonaInvalidationWidgetList::Repair(size_t Start, const FMonaGeometry& Surface,
		const std::function<void(size_t, FMonaRect, FMonaRect)>& MoveHit) -> bool
	{
		auto& First = Proxies[Start];
		auto Target = First.Widget.lock();
		if (!Target) return false;
		const auto Parent = First.Parent.Value;
		if (auto Owner = Target->GetParent(); Owner && (Parent == SIZE_MAX || Find(*Owner) != &Proxies[Parent]))
			return false;
		const auto& Base = Parent == SIZE_MAX ? Surface : Proxies[Parent].Geometry;
		// Stage at the tail of the live list. OnArrangeChildren may query the new geometry.
		const size_t Offset = Proxies.size(), Count = First.SubtreeEnd - Start;
		Arrange(*Target, {Base.MakeChild(First.Geometry.Bounds), First.Parent});
		bool Matches = Proxies.size() - Offset == Count;
		for (size_t I = 0; Matches && I < Count; ++I)
		{
			const auto& Old = Proxies[Start + I];
			const auto& New = Proxies[Offset + I];
			Matches = New.Widget.lock() == Old.Widget.lock() && New.SubtreeEnd - Offset == Old.SubtreeEnd - Start;
		}
		for (size_t I = 0; Matches && I < Count; ++I)
		{
			auto& Old = Proxies[Start + I];
			auto& New = Proxies[Offset + I];
			New.Widget.lock()->ArrangementIndex = {Start + I};
			const auto& A = Old.Geometry;
			const auto& B = New.Geometry;
			if (A.Clip != B.Clip) MoveHit(Start + I, A.Clip, B.Clip);
			if (Old.Work == EMonaWidgetUpdateFlags::None && !SamePaintGeometry(A, B))
				Old.Work = EMonaWidgetUpdateFlags::PaintSelf;
			Old.Geometry = std::move(New.Geometry);
		}
		Proxies.resize(Offset);
		return Matches;
	}

	auto FMonaInvalidationWidgetList::Find(const MWidget& Widget) const -> const FMonaWidgetProxy*
	{
		const auto I = Widget.ArrangementIndex.Value;
		if (I >= Proxies.size() || Proxies[I].Widget.lock().get() != &Widget) return nullptr;
		return &Proxies[I];
	}

	auto FMonaInvalidationRoot::Invalidate(EMonaInvalidateWidgetReason Reason, MWidget* Widget) -> void
	{
		using enum EMonaInvalidateWidgetReason;
		switch (Reason)
		{
		case None: return;
		case ChildOrder:
		case Visibility:
		case Scale:
			if (!bMeasure)
			{
				RequestFullRebuild();
			}
			return;
		case Layout:
		case MeasureLeaf:
			if (bMeasure) return;
			break;
		case Clipping:
		case Arrange:
		case Scroll:
			if (bMeasure) return;
			if (!Widget)
			{
				bArrange = bFullPaint = true;
				return;
			}
			break;
		case Paint:
		case PaintSelf:
			if (bFullPaint) return;
			break;
		}

		if (!Widget || !Widgets.Find(*Widget))
		{
			if (Reason == PaintSelf) return;
			// Expansion rebuilds a collapsed branch. A clipped leaf still affects layout.
			if (Widget && (Reason == Paint || Reason == MeasureLeaf) && Widget->IsEffectivelyCollapsed()) return;
			return RequestFullRebuild();
		}
		const auto Index = Widget->ArrangementIndex;
		auto& Proxy = Widgets.Proxies[Index.Value];
		if (Reason == Arrange || Reason == Clipping || Reason == Scroll)
			Repairs.push_back(Index.Value);
		if ((Reason == Layout || Reason == MeasureLeaf) && Proxy.Work != EMonaWidgetUpdateFlags::MeasureAndPaint)
		{
			DirtyMeasures.push_back(Index);
			Proxy.Work = EMonaWidgetUpdateFlags::MeasureAndPaint;
		}
		if (Reason == PaintSelf)
		{
			if (Proxy.Work == EMonaWidgetUpdateFlags::None) Proxy.Work = EMonaWidgetUpdateFlags::PaintSelf;
		}
		else if (Proxy.Work != EMonaWidgetUpdateFlags::MeasureAndPaint) Proxy.Work = EMonaWidgetUpdateFlags::Paint;
		bPartialPaint = true;
	}

	auto FMonaInvalidationRoot::ProcessLayout() -> FMonaInvalidationResult
	{
		// Children precede their parents. Reuse measured siblings and stop at a stable desired size.
		std::sort(DirtyMeasures.begin(), DirtyMeasures.end(), [](auto A, auto B) { return A.Value > B.Value; });
		for (auto Index : DirtyMeasures)
		{
			auto Node = Widgets.Proxies[Index.Value].Widget.lock();
			if (!Node || Node->ArrangementIndex.Value != Index.Value)
			{
				RequestFullRebuild();
				break;
			}
			Widgets.Proxies[Index.Value].Work = EMonaWidgetUpdateFlags::Paint;
			while (Node)
			{
				const auto Previous = Node->Desired;
				Node->Desired = Node->ComputeDesiredSize();
				if (Node->Desired == Previous) break;
				Node = Node->GetParent();
				if (!Node) break;
				if (!Widgets.Find(*Node))
				{
					RequestFullRebuild();
					break;
				}
				Index = Node->ArrangementIndex;
				auto& Work = Widgets.Proxies[Index.Value].Work;
				if (Work == EMonaWidgetUpdateFlags::None) Work = EMonaWidgetUpdateFlags::PaintSelf;
			}
			if (bMeasure) break;
			Repairs.push_back(Index.Value);
		}
		DirtyMeasures.clear();
		if (bArrange) Repairs.clear();
		std::ranges::sort(Repairs);
		return {std::exchange(bMeasure, false), std::exchange(bArrange, false), !bFullPaint, std::exchange(Repairs, {})};
	}
}
