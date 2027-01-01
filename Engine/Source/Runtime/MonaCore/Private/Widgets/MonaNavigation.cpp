#include "Widgets/MonaWidgetRoot.h"
#include "MonaEventRouter.h"

namespace Durin
{
	auto FMonaKeyEvent::GetNavigation() const -> EMonaNavigation
	{
		return Direction != EMonaNavigation::None ? Direction : FMonaNavigationConfig{}.Direction(Key, Mods);
	}

	auto FMonaNavigationConfig::Direction(EKey Key, EKeyModFlags Mods) const -> EMonaNavigation
	{
		auto Has = [Mods](EKeyModFlags Mask) { return (Mods & Mask) != EKeyModFlags::None; };
		if (Has(EKeyModFlags::Control | EKeyModFlags::Alt | EKeyModFlags::Super))
			return EMonaNavigation::None;
		if (Key == EKey::Tab) return Has(EKeyModFlags::Shift) ? EMonaNavigation::Previous : EMonaNavigation::Next;
		if (Has(EKeyModFlags::Shift)) return EMonaNavigation::None;
		switch (Key)
		{
		case EKey::Left: return EMonaNavigation::Left;
		case EKey::Right: return EMonaNavigation::Right;
		case EKey::Up: return EMonaNavigation::Up;
		case EKey::Down: return EMonaNavigation::Down;
		default: return EMonaNavigation::None;
		}
	}

	auto FMonaKeyEvent::GetAction() const -> EMonaAction
	{
		return Action != EMonaAction::None ? Action : FMonaNavigationConfig{}.Action(Key, Mods);
	}

	auto FMonaNavigationConfig::Action(EKey Key, EKeyModFlags Mods) const -> EMonaAction
	{
		if (Mods != EKeyModFlags::None) return EMonaAction::None;
		if (Key == EKey::Enter || Key == EKey::Space) return EMonaAction::Accept;
		if (Key == EKey::Escape) return EMonaAction::Back;
		return EMonaAction::None;
	}

	auto FMonaWidgetRoot::FindSequential(const FWidgetPath& Path, MWidget& Scope, bool Reverse, bool Wrap) const -> MWidget*
	{
		// Forward is preorder. Backward visits a subtree's last descendant first.
		auto Find = [Reverse](auto& Self, MWidget& Node) -> MWidget* {
			if (!Node.IsEnabled() || !Node.IsVisible() || !Node.RenderTransform.Inverse()) return nullptr;
			if (!Reverse && Node.SupportsKeyboardFocus()) return &Node;
			const auto& Children = Node.GetChildren();
			for (size_t I = 0; I < Children.Num(); ++I)
				if (auto* Hit = Self(Self, *Children.GetChildAt(Reverse ? Children.Num() - 1 - I : I))) return Hit;
			return Reverse && Node.SupportsKeyboardFocus() ? &Node : nullptr;
		};
		if (Path.empty()) return Find(Find, Scope);

		const auto& Start = *Path.front().Widget;
		if (!Reverse && Start.IsEnabled() && Start.IsVisible() && Start.RenderTransform.Inverse())
			for (size_t I = 0; I < Start.GetChildren().Num(); ++I)
				if (auto* Hit = Find(Find, *Start.GetChildren().GetChildAt(I))) return Hit;

		for (size_t I = 0; Path[I].Widget.get() != &Scope; ++I)
		{
			auto& Parent = *Path[I + 1].Widget;
			const auto& Siblings = Parent.GetChildren();
			const auto Position = Siblings.FindChildIndex(*Path[I].Widget);
			if (!Position) return nullptr;
			if (Reverse)
			{
				for (size_t J = *Position; J-- > 0;)
					if (auto* Hit = Find(Find, *Siblings.GetChildAt(J))) return Hit;
				if (Parent.SupportsKeyboardFocus()) return &Parent;
			}
			else
			{
				for (size_t J = *Position + 1; J < Siblings.Num(); ++J)
					if (auto* Hit = Find(Find, *Siblings.GetChildAt(J))) return Hit;
			}
		}
		return Wrap ? Find(Find, Scope) : nullptr;
	}

	auto FMonaWidgetRoot::FindDirectional(MWidget& Source, MWidget& Scope, EMonaNavigation Direction, bool Wrap) const
		-> MWidget*
	{
		const auto From = Source.GetArrangedGeometry();
		if (!From.IsArranged()) return nullptr;
		const bool Horizontal = Direction == EMonaNavigation::Left || Direction == EMonaNavigation::Right;
		const bool Reverse = Direction == EMonaNavigation::Left || Direction == EMonaNavigation::Up;
		auto Along = [Horizontal](FVector2f P) { return Horizontal ? P.x : P.y; };
		auto Across = [Horizontal](FVector2f P) { return Horizontal ? P.y : P.x; };
		const auto Rect = From.Clip;
		const float Edge = Reverse ? -Along(Rect.Min) : Along(Rect.Max);

		// Sweep the effective clip. Equal facing edges prefer greater overlap,
		// then the topmost entry in the same order used for pointer picking.
		MWidget* Best = nullptr;
		float BestEdge = 0, BestOverlap = 0;
		const auto& Entries = Invalidation.Widgets.Proxies;
		for (auto It = Entries.rbegin(); It != Entries.rend(); ++It)
		{
			auto Candidate = It->Widget.lock();
			if (!Candidate || Candidate.get() == &Source || !Candidate->SupportsKeyboardFocus()) continue;
			const auto Clip = It->Geometry.Clip;
			const float Facing = Reverse ? -Along(Clip.Max) : Along(Clip.Min);
			if (!Wrap && Facing < Edge) continue;
			const float Overlap = std::min(Across(Rect.Max), Across(Clip.Max)) - std::max(Across(Rect.Min), Across(Clip.Min));
			if (Overlap <= 0 || (Best && (Facing > BestEdge || (Facing == BestEdge && Overlap <= BestOverlap)))) continue;
			if (!Candidate->IsEffectivelyEnabled() || !Scope.ContainsWidget(Candidate)) continue;
			Best = Candidate.get();
			BestEdge = Facing;
			BestOverlap = Overlap;
		}
		return Best;
	}

	// A realized destination or a consumed virtual request ends the search.
	auto FMonaWidgetRoot::FindInScrollOwner(FWidgetPath& Path, MWidget& Scope, EMonaNavigation Direction,
		MWidget*& Found) -> bool
	{
		const bool Reverse = Direction == EMonaNavigation::Up || Direction == EMonaNavigation::Previous;
		const bool Sequential = Direction == EMonaNavigation::Next || Direction == EMonaNavigation::Previous;
		for (size_t I = 1; I < Path.size() && Path[I - 1].Widget.get() != &Scope;)
		{
			auto& Owner = *Path[I].Widget;
			if (!Owner.IsVerticalScrollOwner())
			{
				++I;
				continue;
			}
			Found = Sequential ? FindSequential(Path, Owner, Reverse, false)
				: FindDirectional(*Path.front().Widget, Owner, Direction, false);
			if (Found) return true;
			// Retained rows can be focused before layout. Do not substitute
			// a visible sideways candidate for a vertical miss.
			auto* Next = Sequential ? nullptr : FindSequential(Path, Owner, Reverse, false);
			if (Next && !Next->GetArrangedGeometry().IsArranged())
			{
				Found = Next;
				return true;
			}
			auto Request = Owner.RequestAdjacentChild(*Path[I - 1].Widget, Direction);
			if (!Request.Resolve || !RevealPath(Path, I, Request.Bounds))
			{
				++I;
				continue;
			}

			// A one-row viewport can recycle the source itself. The owner must
			// survive layout, and no other transfer may intervene.
			const FMonaWidgetAttachment Requester(*Path[I].Widget);
			const auto Host = HostVersion, Before = User().FocusVersion;
			RefreshLayout();
			const bool Live = Host == HostVersion && Requester.Pin();
			const bool LostSource = User().FocusVersion == Before + 1 && !GetFocus()
				&& User().FocusCause == EMonaFocusCause::Cancel;
			if (!Live || GetCapture() || (User().FocusVersion != Before && !LostSource)) return true;
			auto Row = Request.Resolve(LostSource);
			if (!Row) return true;
			Found = FindSequential({}, *Row, Reverse, false);
			if (Found || !Sequential) return true;

			// A tab stop can be several pages away. Once the source scrolls out,
			// continue from the revealed row without focusing intermediate controls.
			// Keep the outer path so traversal can also leave the list at its boundary.
			if (!GetFocus())
			{
				Path.erase(Path.begin(), Path.begin() + (I - 1));
				Path.front() = {Row, Row->GetArrangedGeometry()};
				I = 1;
			}
		}
		return false;
	}

	auto FMonaWidgetRoot::Navigate(EMonaNavigation Direction, EMonaInputSource Source) -> bool
	{
		if (Direction == EMonaNavigation::None || IsTreeLocked() || bFlushing || IsDragDropping() || GetCapture()) return false;
		const auto Version = User().FocusVersion;
		RefreshLayout();
		if (!Content || GetCapture() || (Version != User().FocusVersion && GetFocus())) return false;
		auto Path = FocusPath();
		const bool Sequential = Direction == EMonaNavigation::Next || Direction == EMonaNavigation::Previous;
		if (Path.empty() && (!Sequential || GetFocus())) return false;

		auto* Scope = Content.get();
		FMonaNavigationReply Reply;
		const auto Host = HostVersion;
		{
			const auto ScopeGuard = Notify();
			auto Boundary = FMonaEventRouter::Bubble(Path, [&](const FMonaArrangedWidget& Node) {
				Reply = Node.Widget->OnNavigation(Direction, Source);
				return Reply.Rule != EMonaNavigationRule::Escape;
			});
			if (Boundary) Scope = Boundary.get();
		}
		FlushEdits();
		if (Host != HostVersion || Version != User().FocusVersion || GetCapture() || IsDragDropping()) return true;
		if (Scope != Content.get() && Scope->Root != this) return false;
		const bool Linear = Reply.Rule == EMonaNavigationRule::WrapSequential;
		const bool Wrap = Linear || Reply.Rule == EMonaNavigationRule::Wrap;
		std::shared_ptr<MWidget> Destination;
		if (Reply.Rule == EMonaNavigationRule::Explicit)
		{
			Destination = Reply.Destination.lock();
			if (!Destination) return false;
		}
		else
		{
			MWidget* Found = nullptr;
			if (Sequential && !Path.empty() && FindInScrollOwner(Path, *Scope, Direction, Found))
			{
				if (!Found) return true;
			}
			else if (Sequential || Linear)
				Found = FindSequential(Path, *Scope, Direction == EMonaNavigation::Previous
					|| Direction == EMonaNavigation::Up || Direction == EMonaNavigation::Left,
					Wrap || Reply.Rule == EMonaNavigationRule::Escape);
			else
			{
				if ((Direction == EMonaNavigation::Up || Direction == EMonaNavigation::Down)
					&& FindInScrollOwner(Path, *Scope, Direction, Found) && !Found) return true;
				if (!Found) Found = FindDirectional(*Path.front().Widget, *Scope, Direction, false);
				if (!Found && Wrap) Found = FindDirectional(*Path.front().Widget, *Scope, Direction, true);
			}
			if (!Found) return Reply.Rule != EMonaNavigationRule::Escape;
			Destination = Found->shared_from_this();
		}
		Path.clear();
		const bool Accepted = User().ChangeFocus(*this, Destination, EMonaFocusCause::Navigation, Source);
		FlushEdits();
		return Accepted;
	}
}
