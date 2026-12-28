#include "Docking/TabManager.h"

#include "Misc/AssertionMacros.h"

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

		auto FindPanel(const FProfile& Profile, const FKey& Key) -> const FPanel*
		{
			const auto It = std::ranges::find(Profile.Panels, Key.Panel, &FPanel::Id);
			return It == Profile.Panels.end() ? nullptr : &*It;
		}

		auto FindStack(FNode& Node, const FKey& Key) -> FNode*
		{
			if (std::ranges::contains(Node.Tabs, Key)) return &Node;
			for (auto& Child : Node.Children)
				if (auto* Found = FindStack(Child, Key)) return Found;
			return nullptr;
		}

		auto FindStack(FLayout& Layout, const FKey& Key) -> FNode*
		{
			for (auto& Area : Layout.Areas)
				if (auto* Found = FindStack(Area.Root, Key)) return Found;
			return nullptr;
		}

		// The two surviving anchors identify the boundary without a persistent node ID.
		auto Resize(FNode& Node, const FEdit& Edit) -> bool
		{
			if (Node.Kind == EKind::Stack) return false;
			if (FindStack(Node.Children[0], Edit.Key) && FindStack(Node.Children[1], Edit.Target))
			{
				if (Node.Kind != Edit.Axis) return false;
				Node.First = Edit.Share;
				return true;
			}
			return Resize(Node.Children[0], Edit) || Resize(Node.Children[1], Edit);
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
			bool bRestore;
			std::vector<FKey> Seen;

			auto CheckKeys(std::vector<FKey>& Keys) -> bool
			{
				if (Keys.size() > MaxTabs - Seen.size()) return false;
				for (const auto& Key : Keys)
				{
					if (Key.Scope != Profile.Scope || Key.Panel.empty() || Key.Panel.size() > 128
						|| Key.Instance.size() > 128 || std::ranges::contains(Seen, Key)) return false;
					Seen.push_back(Key);
					const auto* Panel = FindPanel(Profile, Key);
					if (!Panel && !bRestore) return false;
					if (Panel && !Panel->Accepts(Key)) return false;
				}
				if (bRestore)
					std::erase_if(Keys, [&](const FKey& Key) { return !FindPanel(Profile, Key); });
				return true;
			}

			auto CheckNode(FNode& Node, size_t Depth) -> bool
			{
				if (Depth > MaxDepth) return false;
				if (Node.Kind == EKind::Stack)
					return Node.Children.empty() && !Node.Tabs.empty() && CheckKeys(Node.Tabs)
						&& (bRestore || std::ranges::contains(Node.Tabs, Node.Selected));

				return (Node.Kind == EKind::Horizontal || Node.Kind == EKind::Vertical)
					&& Node.Children.size() == 2 && Node.Tabs.empty() && Node.Selected == FKey{}
					&& Positive(Node.First) && Node.First < 1
					&& CheckNode(Node.Children[0], Depth + 1) && CheckNode(Node.Children[1], Depth + 1);
			}
		};

		auto Fits(const FProfile& Profile, const FNode& Node, double Width, double Height) -> bool
		{
			if (Node.Kind == EKind::Stack)
			{
				for (const auto& Key : Node.Tabs)
				{
					const auto& Panel = *FindPanel(Profile, Key);
					if (Width < Panel.MinWidth || Height < Panel.MinHeight) return false;
				}
				return true;
			}
			const bool bHorizontal = Node.Kind == EKind::Horizontal;
			const double X = bHorizontal ? Width * Node.First : Width;
			const double Y = bHorizontal ? Height : Height * Node.First;
			return Fits(Profile, Node.Children[0], X, Y)
				&& Fits(Profile, Node.Children[1], bHorizontal ? Width - X : Width, bHorizontal ? Height : Height - Y);
		}

		auto Collect(const FNode& Node, FNode& StackNode) -> void
		{
			if (StackNode.Tabs.empty()) StackNode.Selected = Node.Selected;
			StackNode.Tabs.insert(StackNode.Tabs.end(), Node.Tabs.begin(), Node.Tabs.end());
			for (const auto& Child : Node.Children) Collect(Child, StackNode);
		}

		auto Clamp(FBounds& Bounds, const FEnvironment& Env) -> bool
		{
			if (Env.Displays.empty() || Bounds.Display.empty() || Bounds.Display.size() > 256
				|| !Positive(Bounds.Width) || !Positive(Bounds.Height)
				|| !std::isfinite(Bounds.X) || !std::isfinite(Bounds.Y)) return false;
			auto It = std::ranges::find(Env.Displays, Bounds.Display, &FDisplay::Id);
			if (It == Env.Displays.end()) It = Env.Displays.begin();
			if (!Positive(It->Width) || !Positive(It->Height)) return false;
			Bounds.Display = It->Id;
			Bounds.Width = std::min(Bounds.Width, It->Width);
			Bounds.Height = std::min(Bounds.Height, It->Height);
			Bounds.X = std::clamp(Bounds.X, 0., It->Width - Bounds.Width);
			Bounds.Y = std::clamp(Bounds.Y, 0., It->Height - Bounds.Height);
			return true;
		}

		auto Validate(const FProfile& Profile, const FEnvironment& Env, FLayout& Layout, bool bRestore) -> bool
		{
			if (!Positive(Env.Width) || !Positive(Env.Height) || Layout.Areas.empty()
				|| Layout.Areas.size() > MaxAreas || Layout.Areas.front().Bounds != FBounds{}) return false;
			FValidation Check{Profile, bRestore};
			if (!Check.CheckKeys(Layout.Hidden)) return false;
			for (auto& Area : Layout.Areas)
			{
				if (!Check.CheckNode(Area.Root, 1)) return false;
				if (&Area != &Layout.Areas.front() && !Clamp(Area.Bounds, Env)) return false;
			}
			if (bRestore) Compact(Layout);
			if (Empty(Layout.Areas.front().Root)) return false;
			for (const auto& Panel : Profile.Panels)
				if (Panel.bRequired && !FindStack(Layout, {Profile.Scope, Panel.Id})) return false;

			// Only floating areas own their size. Fitting the primary area is temporary.
			for (auto& Area : Layout.Areas | std::views::drop(1))
			{
				const double Width = Area.Bounds.Width, Height = Area.Bounds.Height;
				if (Fits(Profile, Area.Root, Width, Height)) continue;
				if (!bRestore) return false;
				FNode Flat;
				Collect(Area.Root, Flat);
				Area.Root = std::move(Flat);
				if (!Fits(Profile, Area.Root, Width, Height)) return false;
			}
			return true;
		}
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
		if (!Clamp(Bounds, Env)) return {};
		return Bounds;
	}

	auto FitRoot(const FProfile& Profile, const FNode& Root, double Width, double Height, const FKey& Preferred) -> FNode
	{
		if (Root.Kind == EKind::Stack || Fits(Profile, Root, Width, Height)) return Root;
		FNode Flat;
		Collect(Root, Flat);
		if (std::ranges::contains(Flat.Tabs, Preferred)) Flat.Selected = Preferred;
		return Flat;
	}

	FTabManager::FTabManager(FProfile InProfile, const FEnvironment& Env)
		: Profile(std::move(InProfile))
	{
		verify(RestoreFrom(Env, {.Areas = {{Profile.DefaultRoot}}}));
	}

	auto FTabManager::RestoreFrom(const FEnvironment& Env, FLayout Saved) -> bool
	{
		if (!Validate(Profile, Env, Saved, true)) return false;
		for (size_t I = 0; I < Saved.Areas.size(); ++I) Saved.Areas[I].Id = I;
		Layout = std::move(Saved);
		SaveAfter.reset();
		ResetPending = false;
		return true;
	}

	auto FTabManager::SelectForStartup(const FKey& Key) -> bool
	{
		auto* StackNode = FindStack(Layout, Key);
		if (!StackNode) return false;
		StackNode->Selected = Key;
		return true;
	}

	auto FTabManager::Apply(const FEnvironment& Env, const FEdit& Edit, const FPresent& Present) -> bool
	{
		// In a fitted area several logical foreground tabs share one well.
		// Present the requested tab even when the logical selection is unchanged.
		if (Edit.Action == EAction::Focus || Edit.Action == EAction::Open)
			if (auto* Existing = FindStack(Layout, Edit.Key); Existing && Existing->Selected == Edit.Key)
				return !Present || Present(Layout);

		const bool Reset = Edit.Action == EAction::Reset;
		FLayout Next = Reset ? FLayout{.Areas = {{Profile.DefaultRoot}}} : Layout;
		if (!Reset && !EditLayout(Next, Edit)) return false;
		if (!Validate(Profile, Env, Next, false)) return false;
		const auto& Primary = Next.Areas.front().Root;
		if ((Edit.Action == EAction::Resize || Edit.Action == EAction::Split)
			&& Contains(Primary, Edit.Key) && !Fits(Profile, Primary, Env.Width, Env.Height)) return false;
		if (Present && !Present(Next)) return false;

		const bool Changed = Reset || Next != Layout;
		Layout = std::move(Next);
		if (Changed) RequestSavePersistentLayout(Reset);
		return true;
	}

	auto FTabManager::UpdateAreaPlacement(const FEnvironment& Env, uint64 AreaId, FBounds Bounds) -> bool
	{
		auto Area = std::ranges::find(Layout.Areas, AreaId, &FArea::Id);
		if (Area == Layout.Areas.end() || Area == Layout.Areas.begin() || !Clamp(Bounds, Env)) return false;
		if (Area->Bounds == Bounds) return true;
		if (!Fits(Profile, Area->Root, Bounds.Width, Bounds.Height)) return false;
		Area->Bounds = std::move(Bounds);
		RequestSavePersistentLayout();
		return true;
	}

	auto FTabManager::RequestSavePersistentLayout(bool Reset) -> void
	{
		if (!Persist) return;
		ResetPending |= Reset;
		SaveAfter = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
	}

	auto FTabManager::SavePersistentLayout() -> bool
	{
		if (!SaveAfter) return true;
		if (Persist && !Persist(Profile, Layout, ResetPending))
		{
			SaveAfter = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			return false;
		}
		SaveAfter.reset();
		ResetPending = false;
		return true;
	}

	auto FTabManager::EditLayout(FLayout& Next, const FEdit& Edit) const -> bool
	{
		if (Next.Areas.empty()) return false;
		if (Edit.Action == EAction::Redock)
		{
			auto Area = std::ranges::find_if(Next.Areas, [&](const FArea& Item) { return Contains(Item.Root, Edit.Key); });
			if (Area == Next.Areas.end() || Area == Next.Areas.begin()) return false;
			auto* Target = &Next.Areas.front().Root;
			while (!Target->Children.empty()) Target = &Target->Children.front();
			Collect(Area->Root, *Target);
			Target->Selected = Edit.Key;
			Next.Areas.erase(Area);
			return true;
		}
		if (Edit.Action == EAction::Resize)
			return std::ranges::any_of(Next.Areas, [&](auto& Area) { return Resize(Area.Root, Edit); });

		auto* Source = FindStack(Next, Edit.Key);
		if (Edit.Action == EAction::Open || Edit.Action == EAction::Focus)
		{
			if (!Source)
			{
				if (Edit.Action == EAction::Focus) return false;
				std::erase(Next.Hidden, Edit.Key);
				Source = Edit.Target == FKey{} ? &Next.Areas.front().Root : FindStack(Next, Edit.Target);
				if (!Source) return false;
				while (!Source->Children.empty()) Source = &Source->Children.front();
				Source->Tabs.push_back(Edit.Key);
			}
			Source->Selected = Edit.Key;
			return true;
		}

		// Split and float may open a registered panel directly at its destination.
		if (Source)
		{
			std::erase(Source->Tabs, Edit.Key);
			Compact(Next);
		}
		else
		{
			if (Edit.Action == EAction::Close) return std::erase(Next.Hidden, Edit.Key) != 0;
			if (Edit.Action != EAction::Float && Edit.Action != EAction::Split) return false;
			std::erase(Next.Hidden, Edit.Key);
		}
		switch (Edit.Action)
		{
		case EAction::Hide:
			Next.Hidden.push_back(Edit.Key);
			return true;
		case EAction::Close:
			return true;
		case EAction::Float:
			Next.Areas.push_back({Stack(Edit.Key), Edit.Bounds,
				std::ranges::max_element(Layout.Areas, {}, &FArea::Id)->Id + 1});
			return true;
		case EAction::Move:
		case EAction::Split:
		{
			auto* Target = FindStack(Next, Edit.Target);
			if (!Target) return false;
			if (Edit.Action == EAction::Move)
			{
				const auto At = std::ranges::find(Target->Tabs, Edit.Target);
				Target->Tabs.insert(Edit.bBefore ? At : At + 1, Edit.Key);
				Target->Selected = Edit.Key;
			}
			else
			{
				FNode Original = std::move(*Target);
				*Target = Edit.bBefore
					? Split(Edit.Axis, Edit.Share, Stack(Edit.Key), std::move(Original))
					: Split(Edit.Axis, 1 - Edit.Share, std::move(Original), Stack(Edit.Key));
			}
			return true;
		}
		default:
			return false;
		}
	}
}
