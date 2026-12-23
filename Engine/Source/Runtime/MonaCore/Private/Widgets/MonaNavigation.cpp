#include "Widgets/MonaWidgetRoot.h"

namespace Durin
{
	auto FMonaInput::GetNavigation() const -> EMonaNavigation
	{
		if (Type != EMonaInput::KeyDown || Has(EKeyModFlags::Control | EKeyModFlags::Alt | EKeyModFlags::Super))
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

	auto FMonaInput::GetAction() const -> EMonaAction
	{
		if (Type != EMonaInput::KeyDown || Mods != EKeyModFlags::None) return EMonaAction::None;
		if (Key == EKey::Enter || Key == EKey::Space) return EMonaAction::Accept;
		if (Key == EKey::Escape) return EMonaAction::Back;
		return EMonaAction::None;
	}

	auto FMonaWidgetRoot::FindSequential(const FFocusPath& Path, MWidget& Scope, bool Reverse, bool Wrap) const -> MWidget*
	{
		// Forward is preorder. Backward visits a subtree's last descendant first.
		auto Find = [Reverse](auto& Self, MWidget& Node) -> MWidget* {
			if (!Node.IsEnabled() || Node.IsCollapsed()) return nullptr;
			if (!Reverse && Node.SupportsKeyboardFocus()) return &Node;
			const auto& Children = Node.Children;
			for (size_t I = 0; I < Children.size(); ++I)
				if (auto* Hit = Self(Self, *Children[Reverse ? Children.size() - 1 - I : I])) return Hit;
			return Reverse && Node.SupportsKeyboardFocus() ? &Node : nullptr;
		};
		if (Path.empty()) return Find(Find, Scope);

		if (!Reverse)
			for (const auto& Child : Path.front()->Children)
				if (auto* Hit = Find(Find, *Child)) return Hit;

		for (size_t I = 0; Path[I].get() != &Scope; ++I)
		{
			auto& Parent = *Path[I + 1];
			const auto& Siblings = Parent.Children;
			auto It = std::ranges::find(Siblings, Path[I]);
			if (It == Siblings.end()) return nullptr;
			if (Reverse)
			{
				while (It != Siblings.begin())
					if (auto* Hit = Find(Find, **--It)) return Hit;
				if (Parent.SupportsKeyboardFocus()) return &Parent;
			}
			else
			{
				while (++It != Siblings.end())
					if (auto* Hit = Find(Find, **It)) return Hit;
			}
		}
		return Wrap ? Find(Find, Scope) : nullptr;
	}

	auto FMonaWidgetRoot::FindDirectional(MWidget& Source, MWidget& Scope, EMonaNavigation Direction, bool Wrap) const
		-> MWidget*
	{
		const auto From = std::ranges::find(Entries, &Source, &FEntry::Widget);
		if (From == Entries.end()) return nullptr;
		const bool Horizontal = Direction == EMonaNavigation::Left || Direction == EMonaNavigation::Right;
		const bool Reverse = Direction == EMonaNavigation::Left || Direction == EMonaNavigation::Up;
		auto Along = [Horizontal](FVector2f P) { return Horizontal ? P.x : P.y; };
		auto Across = [Horizontal](FVector2f P) { return Horizontal ? P.y : P.x; };
		const auto Rect = From->Clip;
		const float Edge = Reverse ? -Along(Rect.Min) : Along(Rect.Max);

		// Sweep the effective clip. Equal facing edges prefer greater overlap,
		// then the topmost entry in the same order used for pointer picking.
		MWidget* Best = nullptr;
		float BestEdge = 0, BestOverlap = 0;
		for (auto It = Entries.rbegin(); It != Entries.rend(); ++It)
		{
			auto* Candidate = It->Widget;
			if (Candidate == &Source || !Candidate->SupportsKeyboardFocus()) continue;
			const auto Clip = It->Clip;
			const float Facing = Reverse ? -Along(Clip.Max) : Along(Clip.Min);
			if (!Wrap && Facing < Edge) continue;
			const float Overlap = std::min(Across(Rect.Max), Across(Clip.Max)) - std::max(Across(Rect.Min), Across(Clip.Min));
			if (Overlap <= 0 || (Best && (Facing > BestEdge || (Facing == BestEdge && Overlap <= BestOverlap)))) continue;
			if (!Candidate->IsEffectivelyEnabled() || !Scope.ContainsWidget(Candidate->shared_from_this())) continue;
			Best = Candidate;
			BestEdge = Facing;
			BestOverlap = Overlap;
		}
		return Best;
	}

	auto FMonaWidgetRoot::Navigate(EMonaNavigation Direction) -> bool
	{
		if (Direction == EMonaNavigation::None || bDispatch || bTraversing || bFlushing || GetCapture()) return false;
		const auto Version = FocusVersion;
		RefreshLayout();
		if (!Content || GetCapture() || (Version != FocusVersion && GetFocus())) return false;
		auto Path = ResolveFocusPath(GetFocus());
		const bool Sequential = Direction == EMonaNavigation::Next || Direction == EMonaNavigation::Previous;
		if (Path.empty() && (!Sequential || GetFocus())) return false;

		auto* Scope = Content.get();
		FMonaNavigationReply Reply;
		bTraversing = true;
		for (const auto& Node : Path)
		{
			Reply = Node->OnNavigation(Direction);
			if (Reply.Rule == EMonaNavigationRule::Escape) continue;
			Scope = Node.get();
			break;
		}
		bTraversing = false;
		const bool Wrap = Reply.Rule == EMonaNavigationRule::Wrap;
		std::shared_ptr<MWidget> Destination;
		if (Reply.Rule == EMonaNavigationRule::Explicit)
		{
			Destination = Reply.Destination.lock();
			if (!Destination) return false;
		}
		else
		{
			MWidget* Found = nullptr;
			if (Sequential)
				Found = FindSequential(Path, *Scope, Direction == EMonaNavigation::Previous,
					Wrap || Reply.Rule == EMonaNavigationRule::Escape);
			else
			{
				Found = FindDirectional(*Path.front(), *Scope, Direction, false);
				if (!Found && Wrap) Found = FindDirectional(*Path.front(), *Scope, Direction, true);
			}
			if (!Found) return Reply.Rule != EMonaNavigationRule::Escape;
			Destination = Found->shared_from_this();
		}
		Path.clear();
		bDispatch = true;
		const bool Accepted = ChangeFocus(Destination, EMonaFocusCause::Navigation);
		bDispatch = false;
		FlushEdits();
		return Accepted;
	}
}
