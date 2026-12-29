#include "Widgets/MonaInvalidationRoot.h"

namespace Durin
{
	auto FMonaInvalidationWidgetList::BeginArrangement(bool Preserve) -> void
	{
		Volatile.clear();
		if (Preserve) Previous.swap(Proxies);
		else Proxies.clear();
	}

	auto FMonaInvalidationWidgetList::Arrange(MWidget& Widget, FMonaInvalidationContext Context) -> void
	{
		auto& [Geometry, Parent] = Context;
		if (Widget.IsCollapsed()) return;
		const auto Policy = Widget.GetClipping();
		const auto Size = Geometry.GetLocalSize();
		const bool Overflow = Policy == EMonaClipping::OnDemand
			&& (Widget.Desired.x > Size.x || Widget.Desired.y > Size.y);
		if (Policy == EMonaClipping::ClipToBounds || Overflow)
			Geometry.PaintClip = Geometry.Clip;

		// An inheriting container outside its own hit area can still arrange a
		// visible descendant. Only an empty clipping zone prunes the subtree.
		if (Geometry.PaintClip.Min.x >= Geometry.PaintClip.Max.x || Geometry.PaintClip.Min.y >= Geometry.PaintClip.Max.y) return;
		if (Geometry.IsArranged())
		{
			const auto Old = Widget.ArrangementIndex.Value;
			Widget.ArrangementIndex = {Proxies.size()};
			if (Widget.bVolatilePaint) Volatile.push_back(Proxies.size());
			auto& Proxy = Proxies.emplace_back(FMonaWidgetProxy{Widget.weak_from_this(), Geometry, Parent});
			if (!Previous.empty())
			{
				Proxy.Work = EMonaWidgetUpdateFlags::Paint;
				if (Old < Previous.size() && Previous[Old].Widget.lock().get() == &Widget)
				{
					const auto& Was = Previous[Old];
					if (Was.Geometry.Bounds == Geometry.Bounds && Was.Geometry.Clip == Geometry.Clip
						&& Was.Geometry.PaintClip == Geometry.PaintClip)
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
			return RequestFullRebuild();
		case Clipping:
		case Arrange:
			bArrange = bFullPaint = true;
			return;
		case Scroll:
			bArrange = true;
			if (bFullPaint) return;
			break;
		case Paint:
		case Volatility:
			if (bFullPaint) return;
			break;
		case MeasureLeaf:
			if (bMeasure) return;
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
		if (Reason == MeasureLeaf && Proxy.Work != EMonaWidgetUpdateFlags::MeasureAndPaint)
		{
			DirtyLeaves.push_back(Index);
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
		// A full measure supersedes the rest of the ordered queue.
		std::sort(DirtyLeaves.begin(), DirtyLeaves.end(), [](auto A, auto B) { return A.Value < B.Value; });
		for (const auto Index : DirtyLeaves)
		{
			auto& Proxy = Widgets.Proxies[Index.Value];
			auto Leaf = Proxy.Widget.lock();
			if (!Leaf || Leaf->ArrangementIndex.Value != Index.Value)
			{
#if !DURIN_BUILD_SHIPPING
				Trace(EMonaTraceEvent::StaleMeasure, Leaf.get(), EMonaInvalidateWidgetReason::MeasureLeaf);
#endif
				Fallback();
				break;
			}
			Proxy.Work = EMonaWidgetUpdateFlags::Paint;
			const auto Previous = Leaf->Desired;
			Leaf->Measure();
			if (Leaf->Desired != Previous)
			{
#if !DURIN_BUILD_SHIPPING
				Trace(EMonaTraceEvent::DesiredSizeChanged, Leaf.get(), EMonaInvalidateWidgetReason::MeasureLeaf);
#endif
				Fallback();
				break;
			}
		}
		DirtyLeaves.clear();
		return {std::exchange(bMeasure, false), std::exchange(bArrange, false), !bFullPaint};
	}
}
