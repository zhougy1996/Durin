#include "Widgets/MonaWidgetRoot.h"

namespace Durin
{
	auto FMonaWidgetRoot::FPaintPublisher::Publish(FMonaWidgetRoot& Root) -> std::shared_ptr<const FMonaWindowElementList>
	{
		const auto& Snapshot = CachedElements.Snapshot;
		const auto PopupStart = Root.Arrangement.PopupStart;
		const auto Traversing = Root.Traverse();
		auto Output = std::make_shared<FMonaWindowElementList>();
		if (Snapshot) Output->reserve(Snapshot->size());

		// Revisions identify a publication across roots without retaining widgets or snapshots.
		static std::atomic<uint64> NextRevision{1};
		const auto Revision = NextRevision.fetch_add(1, std::memory_order_relaxed);
		const bool Retain = !Root.GetMenuCount();
		auto& Entries = Root.Invalidation.Widgets.Proxies;
		const bool Full = Root.Invalidation.ConsumeFullPaint() || !Retain || !CachedElements.bRetained;
		FMonaCachedElementData Next;
		Next.bRetained = Retain;
		if (Retain) Next.Lists.reserve(Full ? PopupStart : CachedElements.Lists.size());

		// Build each phase independently, then pack it into the new snapshot. Only
		// offsets survive publication, so clean lists never pin an older window.
		FMonaWindowElementList Scratch;
		size_t CopyFrom = 0, CopyCount = 0;
		auto FlushCopy = [&] {
			if (!CopyCount) return;
			const auto Begin = Snapshot->begin() + CopyFrom;
			Output->insert(Output->end(), Begin, Begin + CopyCount);
			CopyCount = 0;
		};
		auto MapElements = [&](const FMonaGeometry& Geometry, FMonaRect LocalClip) {
			if (Scratch.empty()) return;
			Scratch.front().bStartsLayerGroup = true;
			// A local clip precedes the widget transform. Preserve its exact edges
			// and append the inherited stack without changing an older publication.
			auto MapZones = [&](auto&& Self, const std::shared_ptr<const FMonaClipZone>& Zone,
				const std::shared_ptr<const FMonaClipZone>& Parent) -> std::shared_ptr<const FMonaClipZone> {
				if (!Zone) return Parent;
				return std::make_shared<FMonaClipZone>(Zone->Bounds, Zone->Inverse * Geometry.Inverse, Self(Self, Zone->Parent, Parent));
			};
			for (auto& Element : Scratch)
			{
				Element.Transform = Geometry.RenderTransform * Element.Transform;
				auto Parent = Geometry.ClipZone;
				// Mapping an inverted rectangle through BoundsOf would make it visible again.
				if (Element.Clip.Max.x <= Element.Clip.Min.x || Element.Clip.Max.y <= Element.Clip.Min.y)
					Element.Clip = {};
				else if (Element.Clip == LocalClip) Element.Clip = Geometry.PaintClip;
				else
				{
					if (Geometry.RenderTransform.X.y != 0 || Geometry.RenderTransform.Y.x != 0)
						Parent = std::make_shared<FMonaClipZone>(Element.Clip, Geometry.Inverse, Parent);
					Element.Clip = Geometry.MakeChild(Element.Clip).Clip;
				}
				Element.ClipZone = MapZones(MapZones, Element.ClipZone, Parent);
			}
		};
		auto PaintPhase = [&](FMonaWidgetProxy& Entry, FMonaWindowElementList& Out, bool Repaint, bool After) {
			auto& Index = After ? Entry.After : Entry.Before;
			if (!Repaint)
			{
				if (Index == SIZE_MAX) return;
				const auto& Previous = CachedElements.Lists[Index];
				if (CopyFrom + CopyCount != Previous.First) FlushCopy();
				if (!CopyCount) CopyFrom = Previous.First;
				Index = Next.Lists.size();
				Next.Lists.push_back({Previous.Handle, Out.size() + CopyCount, Previous.Count});
				CopyCount += Previous.Count;
				return;
			}
			Index = SIZE_MAX;
			auto Widget = Entry.Widget.lock();
			if (!Widget) return;
			const auto& Geometry = Entry.Geometry;
			const auto LocalClip = Geometry.Inverse.BoundsOf(Geometry.PaintClip);
			Scratch.Reset(LocalClip);
			if (After) Widget->OnPaintAfterChildren(Scratch, Geometry.Bounds, LocalClip);
			else Widget->OnPaint(Scratch, Geometry.Bounds, LocalClip);
			if (Scratch.empty()) return;
			MapElements(Geometry, LocalClip);
			FlushCopy();
			const auto First = Out.size();
			Out.insert(Out.end(), std::make_move_iterator(Scratch.begin()), std::make_move_iterator(Scratch.end()));
			if (Retain)
			{
				Index = Next.Lists.size();
				Next.Lists.push_back({{Index, Revision}, First, Scratch.size()});
			}
		};

		// A dirty ancestor affects inherited state. A dirty child leaves both
		// phases of a clean parent intact, even if its output changes length.
		auto PaintTree = [&](auto&& Self, size_t I, size_t End, FMonaWindowElementList& Out, bool Inherited) -> void {
			while (I < End)
			{
				auto& Entry = Entries[I];
				const auto Work = std::exchange(Entry.Work, EMonaWidgetUpdateFlags::None);
				const bool Repaint = Inherited || Work != EMonaWidgetUpdateFlags::None;
				PaintPhase(Entry, Out, Repaint, false);
				if (I + 1 < Entry.SubtreeEnd)
					Self(Self, I + 1, Entry.SubtreeEnd, Out, Inherited || Work == EMonaWidgetUpdateFlags::Paint);
				PaintPhase(Entry, Out, Repaint, true);
				I = Entry.SubtreeEnd;
			}
		};
		PaintTree(PaintTree, 0, PopupStart, *Output, Full);
		FlushCopy();
		for (size_t I = 0; I < Root.GetMenuCount(); ++I)
		{
			auto& Menu = *Root.Menus.Stack[I];
			if (Menu.bHosted) continue;
			const auto End = I + 1 < Root.GetMenuCount() ? Root.Menus.Stack[I + 1]->Start : Entries.size();
			Menu.Layer = {};
			if (Menu.GetPopupMethod() == EPopupMethod::UseCurrentWindow)
			{
				PaintTree(PaintTree, Menu.Start, End, *Output, true);
				continue;
			}
			auto Layer = std::make_shared<FMonaWindowElementList>();
			PaintTree(PaintTree, Menu.Start, End, *Layer, true);
			const auto Bounds = Menu.Content->GetArrangedClip();
			for (auto& Element : *Layer) Element.TranslateOutput(Bounds.Min * -1.f);
			Menu.Layer = {Bounds, std::move(Layer), Menu.Id};
		}
		const auto FeedbackStart = Output->size();
		if (auto Handler = Root.IsDragDropping() ? Root.Session.Drag->Handler.lock() : nullptr)
		{
			const auto Geometry = Handler->GetArrangedGeometry();
			const auto Clip = Geometry.Inverse.BoundsOf(Geometry.Clip);
			Scratch.Reset(Clip);
			Handler->OnPaintDragOver(Scratch, Geometry.Bounds, Clip);
			MapElements(Geometry, Geometry.Inverse.BoundsOf(Geometry.PaintClip));
			Output->insert(Output->end(), Scratch.begin(), Scratch.end());
		}
		auto* Sample = Root.IsDragDropping() ? Root.FindSample(Root.Session.Drag->Event.Pointer.Id) : nullptr;
		if (Sample && Sample->PointerPixels)
		{
			const auto Start = Output->size();
			Scratch.Reset(Root.Surface.Clip);
			Root.Session.Drag->Event.Operation->OnPaint(Scratch, Root.Session.Drag->Event.Pointer.Position, Root.Surface.Clip);
			Output->insert(Output->end(), Scratch.begin(), Scratch.end());
			if (Start < Output->size()) (*Output)[Start].bStartsLayerGroup = true;
		}
		if (Retain && Output->size() != FeedbackStart)
			Next.Lists.push_back({{Next.Lists.size(), Revision}, FeedbackStart, Output->size() - FeedbackStart});
		HasViewport = std::ranges::any_of(*Output, [](const auto& Item) { return Item.GetViewport() != nullptr; });
		Next.Snapshot = std::move(Output);
		CachedElements = std::move(Next);
		return Snapshot;
	}
}
