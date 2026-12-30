#include "Docking/DockLayout.h"

namespace Durin::Dock
{
	auto Stack(FKey Key) -> FNode
	{
		return {.Tabs = {Key}, .Selected = std::move(Key)};
	}

	auto Split(EKind Axis, double First, FNode A, FNode B) -> FNode
	{
		FNode Node{.Kind = Axis, .First = First};
		Node.Children.push_back(std::move(A));
		Node.Children.push_back(std::move(B));
		return Node;
	}

	namespace
	{
		auto Positive(double Value) -> bool
		{
			return std::isfinite(Value) && Value > 0;
		}

		// A missing local provider is recoverable on load. A malformed or foreign
		// identity must never be silently reinterpreted as a missing panel.
		auto Resolve(const FProfile& Profile, const FKey& Key, const FPanel*& Out) -> bool
		{
			Out = nullptr;
			if (Key.Scope.empty() || Key.Panel.empty() || Key.Panel.size() > 128 || Key.Instance.size() > 128) return false;
			bool KnownName = false;
			for (const auto& Panel : Profile.Panels)
			{
				if (Panel.Id != Key.Panel) continue;
				KnownName = true;
				if (Profile.RegistrationScope(Panel) != Key.Scope) continue;
				if (!Panel.Accepts(Key) || (Panel.Role == ETabRole::Major && !Profile.IsGlobal())) return false;
				Out = &Panel;
				return true;
			}
			return !KnownName && Key.Scope == Profile.Scope;
		}

		auto Empty(const FNode& Node) -> bool
		{
			return Node.Children.empty() && Node.Tabs.empty();
		}

		auto Collapse(FNode& Node) -> void
		{
			if (Node.Kind == EKind::Stack)
			{
				if (!Node.Tabs.empty() && !std::ranges::contains(Node.Tabs, Node.Selected))
					Node.Selected = Node.Tabs.front();
				return;
			}
			for (auto& Child : Node.Children) Collapse(Child);
			std::erase_if(Node.Children, Empty);
			if (Node.Children.size() == 1)
			{
				FNode Survivor = std::move(Node.Children.front());
				Node = std::move(Survivor);
			}
		}

		auto Compact(FLayout& Layout) -> void
		{
			for (auto& Area : Layout.Areas) Collapse(Area.Root);
			auto Floating = std::ranges::subrange(Layout.Areas.begin() + 1, Layout.Areas.end());
			const auto Removed = std::ranges::remove_if(Floating, Empty, &FArea::Root);
			Layout.Areas.erase(Removed.begin(), Removed.end());
		}

		// Check the original structure and identities before pruning missing providers.
		struct FValidation
		{
			const FProfile& Profile;
			std::vector<FKey> Seen;

			auto CheckKeys(std::vector<FKey>& Keys) -> bool
			{
				if (Keys.size() > MaxTabs - Seen.size()) return false;
				size_t Kept = 0;
				for (size_t I = 0; I < Keys.size(); ++I)
				{
					const FPanel* Panel;
					if (!Resolve(Profile, Keys[I], Panel) || std::ranges::contains(Seen, Keys[I])) return false;
					Seen.push_back(Keys[I]);
					if (!Panel) continue;
					if (Kept != I) Keys[Kept] = std::move(Keys[I]);
					++Kept;
				}
				Keys.resize(Kept);
				return true;
			}

			auto CheckNode(FNode& Node, size_t Depth) -> bool
			{
				if (Depth > MaxDepth) return false;
				if (Node.Kind == EKind::Stack)
					return Node.Children.empty() && !Node.Tabs.empty() && CheckKeys(Node.Tabs);

				return Profile.AllowsSplit() && (Node.Kind == EKind::Horizontal || Node.Kind == EKind::Vertical)
					&& Node.Children.size() == 2 && Node.Tabs.empty() && Node.Selected == FKey{}
					&& Positive(Node.First) && Node.First < 1
					&& CheckNode(Node.Children[0], Depth + 1) && CheckNode(Node.Children[1], Depth + 1);
			}
		};
	}

	auto FProfile::FindPanel(const FKey& Key) const -> const FPanel*
	{
		const FPanel* Panel;
		return Resolve(*this, Key, Panel) ? Panel : nullptr;
	}

	auto FProfile::Admit(const FKey& Key, FPlacement Placement) const -> const FPanel*
	{
		const auto* Panel = FindPanel(Key);
		if (!Panel || Key == MainTab || Placement.bInsideSource || Placement.bEmptiesPrimary) return nullptr;
		switch (Placement.Kind)
		{
		case EPlacement::Close: return Panel->bRequired ? nullptr : Panel;
		case EPlacement::Split: return AllowsSplit() ? Panel : nullptr;
		case EPlacement::Body:
			return Panel->Role == ETabRole::Major || (Panel->Role == ETabRole::Nomad && IsGlobal()) ? nullptr : Panel;
		case EPlacement::TabWell:
		case EPlacement::Float: return Panel;
		}
		return nullptr;
	}

	auto ClampPlacement(FBounds& Bounds, const FEnvironment& Env) -> const FDisplay*
	{
		if (Env.Displays.empty() || Bounds.Display.empty() || Bounds.Display.size() > 256
			|| !Positive(Bounds.Width) || !Positive(Bounds.Height)
			|| !std::isfinite(Bounds.X) || !std::isfinite(Bounds.Y)) return nullptr;
		auto It = std::ranges::find(Env.Displays, Bounds.Display, &FDisplay::Id);
		if (It == Env.Displays.end()) It = Env.Displays.begin();
		if (!Positive(It->Width) || !Positive(It->Height) || !Positive(It->Scale)) return nullptr;
		Bounds.Display = It->Id;
		Bounds.Width = std::min(Bounds.Width, It->Width);
		Bounds.Height = std::min(Bounds.Height, It->Height);
		Bounds.X = std::clamp(Bounds.X, 0., It->Width - Bounds.Width);
		Bounds.Y = std::clamp(Bounds.Y, 0., It->Height - Bounds.Height);
		return &*It;
	}

	auto PrepareRestore(const FProfile& Profile, const FEnvironment& Env, FLayout& Layout) -> bool
	{
		if (!Positive(Env.Width) || !Positive(Env.Height) || Layout.Areas.empty()
			|| Layout.Areas.size() > MaxAreas || Layout.Areas.front().Bounds != FBounds{}) return false;
		FValidation Check{Profile};
		if (!Check.CheckKeys(Layout.Hidden)) return false;
		for (auto& Area : Layout.Areas)
		{
			if (!Check.CheckNode(Area.Root, 1)) return false;
			if (&Area != &Layout.Areas.front() && !ClampPlacement(Area.Bounds, Env)) return false;
		}
		Compact(Layout);
		if (Empty(Layout.Areas.front().Root)) return false;
		if (Profile.MainTab != FKey{} && !Contains(Layout.Areas.front().Root, Profile.MainTab)) return false;
		for (const auto& Panel : Profile.Panels)
			if (Panel.bRequired && !std::ranges::any_of(Layout.Areas, [&](const FArea& Area) {
				return Contains(Area.Root, {Profile.RegistrationScope(Panel), Panel.Id});
			})) return false;

		return true;
	}

	auto Contains(const FNode& Node, const FKey& Key) -> bool
	{
		return std::ranges::contains(Node.Tabs, Key)
			|| std::ranges::any_of(Node.Children, [&](const FNode& Child) { return Contains(Child, Key); });
	}

	auto Placement(const FEnvironment& Env, FVector2d Origin, FVector2f ClientSize) -> std::optional<FBounds>
	{
		const FDisplay* Best = nullptr;
		double Largest = 0;
		for (const auto& Display : Env.Displays)
		{
			if (!Positive(Display.Scale)) continue;
			const double X = Origin.x - Display.OriginX, Y = Origin.y - Display.OriginY;
			const double W = std::min(X + ClientSize.x, Display.Width * Display.Scale) - std::max(X, 0.);
			const double H = std::min(Y + ClientSize.y, Display.Height * Display.Scale) - std::max(Y, 0.);
			if (W > 0 && H > 0 && W * H > Largest)
			{
				Best = &Display;
				Largest = W * H;
			}
		}
		if (!Best) return {};
		const double Scale = Best->Scale;
		FBounds Bounds{Best->Id, (Origin.x - Best->OriginX) / Scale, (Origin.y - Best->OriginY) / Scale,
			ClientSize.x / Scale, ClientSize.y / Scale};
		if (!ClampPlacement(Bounds, Env)) return {};
		return Bounds;
	}
}
