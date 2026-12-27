#include "Widgets/MonaInvalidationRoot.h"

namespace Durin
{
	auto FMonaInvalidationWidgetList::Arrange(MWidget& Widget, FMonaInvalidationContext Context) -> void
	{
		auto& [Geometry, Parent] = Context;
		if (Widget.bCollapsed) return;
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
			Widget.ArrangementIndex = {Proxies.size()};
			Proxies.push_back({Widget.weak_from_this(), Geometry, Parent});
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

	auto FMonaInvalidationRoot::Fallback() -> void
	{
		++FallbackCount;
		RequestFullRebuild();
	}

	auto FMonaInvalidationRoot::Invalidate(EMonaInvalidateWidgetReason Reason, MWidget* Widget) -> void
	{
		using enum EMonaInvalidateWidgetReason;
		switch (Reason)
		{
		case ChildOrder:
		case Visibility:
		case Scale:
			if (!bMeasure) Fallback();
			return;
		case Layout:
			return RequestFullRebuild();
		case Clipping:
		case Arrange:
			bArrange = bFullPaint = true;
			return;
		case Paint:
		case Volatility:
			if (bFullPaint) return;
			break;
		case MeasureLeaf:
			if (bMeasure) return;
			break;
		}

		// A clipped leaf can still change its parent's desired size.
		if (!Widget || !Widgets.Find(*Widget)) return Fallback();
		const auto Index = Widget->ArrangementIndex;
		auto& Proxy = Widgets.Proxies[Index.Value];
		if (Reason == MeasureLeaf && Proxy.Work != EMonaWidgetUpdateFlags::MeasureAndPaint)
		{
			DirtyLeaves.push_back(Index);
			Proxy.Work = EMonaWidgetUpdateFlags::MeasureAndPaint;
		}
		if (Proxy.Work == EMonaWidgetUpdateFlags::None) Proxy.Work = EMonaWidgetUpdateFlags::Paint;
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
				Fallback();
				break;
			}
			Proxy.Work = EMonaWidgetUpdateFlags::Paint;
			const auto Previous = Leaf->Desired;
			Leaf->Measure();
			if (Leaf->Desired != Previous)
			{
				Fallback();
				break;
			}
		}
		DirtyLeaves.clear();
		return {std::exchange(bMeasure, false), std::exchange(bArrange, false)};
	}
}
