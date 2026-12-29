#include "Widgets/MonaInvalidationRoot.h"

namespace Durin
{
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
		Volatile.clear();
		if (Preserve) Previous.swap(Proxies);
		else Proxies.clear();
	}

	auto FMonaInvalidationWidgetList::Arrange(MWidget& Widget, FMonaInvalidationContext Context) -> void
	{
		auto& [Geometry, Parent] = Context;
		if (!Widget.IsVisible()) return;
		const auto Scale = Widget.LayoutScale;
		const auto Origin = Geometry.Bounds.Min;
		const auto Allotment = Geometry.Bounds;
		if (Scale != 1) Geometry.Bounds.Max = Origin + Geometry.GetLocalSize() / Scale;
		const auto Layout = FMonaTransform{{Scale, 0}, {0, Scale}}.Around(Origin);
		Geometry.LayoutTransform = Geometry.LayoutTransform * Layout;
		const auto Pivot = Origin + Geometry.GetLocalSize() * Widget.RenderPivot;
		Geometry.RenderTransform = Geometry.RenderTransform * Layout * Widget.RenderTransform.Around(Pivot);
		auto Inverse = Geometry.RenderTransform.Inverse();
		if (!Inverse) return;
		Geometry.Inverse = *Inverse;
		Geometry.Clip = Geometry.MakeChild(Geometry.Bounds).Clip;
		Geometry.ChildrenHitTestable &= Widget.GetVisibility() != EMonaVisibility::HitTestInvisible;
		const auto Policy = Widget.GetClipping();
		const auto Size = Geometry.GetLocalSize();
		const bool Overflow = Policy == EMonaClipping::OnDemand
			&& (Widget.Desired.x > Size.x * Scale || Widget.Desired.y > Size.y * Scale);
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
			if (Widget.bVolatilePaint) Volatile.push_back(Proxies.size());
			auto& Proxy = Proxies.emplace_back(FMonaWidgetProxy{Widget.weak_from_this(), Geometry, Parent, Allotment});
			if (!Previous.empty())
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
		const size_t Active = Volatile.size();
		Arrange(*Target, {Base.MakeChild(First.Allotment), First.Parent});
		Volatile.resize(Active);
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
			Old.Allotment = New.Allotment;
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

	auto FMonaInvalidationRoot::SetVolatile(MWidget& Widget) -> void
	{
		if (!Widgets.Find(Widget)) return;
		const auto Index = Widget.ArrangementIndex.Value;
		auto& Active = Widgets.Volatile;
		const auto It = std::lower_bound(Active.begin(), Active.end(), Index);
		if (Widget.bVolatilePaint) Active.insert(It, Index);
		else if (It != Active.end() && *It == Index) Active.erase(It);
		Invalidate(EMonaInvalidateWidgetReason::Volatility, &Widget);
	}

	auto FMonaInvalidationRoot::UpdateVolatilePaint(double TimeSeconds) -> void
	{
		for (const auto Index : Widgets.Volatile)
		{
			auto Widget = Widgets.Proxies[Index].Widget.lock();
			if (Widget && Widget->UpdateVolatilePaint(TimeSeconds))
				Invalidate(EMonaInvalidateWidgetReason::Volatility, Widget.get());
		}
	}

	auto FMonaInvalidationRoot::Fallback() -> void
	{
		++FallbackCount;
		RequestFullRebuild();
	}

	auto FMonaInvalidationRoot::Invalidate(EMonaInvalidateWidgetReason Reason, MWidget* Widget) -> void
	{
#if !DURIN_BUILD_SHIPPING
		Trace(EMonaTraceEvent::Invalidate, Widget, Reason);
#endif
		using enum EMonaInvalidateWidgetReason;
		switch (Reason)
		{
		case None: return;
		case ChildOrder:
		case Visibility:
		case Scale:
			if (!bMeasure)
			{
#if !DURIN_BUILD_SHIPPING
				Trace(EMonaTraceEvent::StructuralChange, Widget, Reason);
#endif
				Fallback();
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
		case Volatility:
			if (bFullPaint) return;
			break;
		}

		if (!Widget || !Widgets.Find(*Widget))
		{
			if (Reason == Volatility) return;
			// Expansion rebuilds a collapsed branch. A clipped leaf still affects layout.
			if (Widget && (Reason == Paint || Reason == MeasureLeaf) && Widget->IsEffectivelyCollapsed()) return;
#if !DURIN_BUILD_SHIPPING
			Trace(EMonaTraceEvent::MissingProxy, Widget, Reason);
#endif
			return Fallback();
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
		if (Reason == Volatility)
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
#if !DURIN_BUILD_SHIPPING
				Trace(EMonaTraceEvent::StaleMeasure, Node.get(), EMonaInvalidateWidgetReason::MeasureLeaf);
#endif
				Fallback();
				break;
			}
			Widgets.Proxies[Index.Value].Work = EMonaWidgetUpdateFlags::Paint;
			while (Node)
			{
				const auto Previous = Node->Desired;
				Node->Desired = Node->ComputeDesiredSize() * Node->LayoutScale;
				if (Node->Desired == Previous) break;
#if !DURIN_BUILD_SHIPPING
				Trace(EMonaTraceEvent::DesiredSizeChanged, Node.get(), EMonaInvalidateWidgetReason::Layout);
#endif
				Node = Node->GetParent();
				if (!Node) break;
				if (!Widgets.Find(*Node))
				{
					Fallback();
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
