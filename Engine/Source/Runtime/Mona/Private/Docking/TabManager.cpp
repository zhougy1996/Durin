#include "Docking/TabManager.h"

#include "Application/GenericApplication.h"
#include "Framework/Application/SlateApplication.h"
#include "Docking/MDockingArea.h"
#include "Docking/GlobalTabManager.h"
#include "Window/GenericWindow.h"
#include "Templates/GuardValue.h"
#include "Widgets/MWindow.h"
#include "Logging/LogMacros.h"
#include "Misc/AssertionMacros.h"

namespace Durin::Dock
{
	auto GetEnvironment(const MWindow& Primary) -> FEnvironment
	{
		const auto Size = Primary.GetWindowGeometryInScreen().GetLogicalSize();
		FEnvironment Env{std::max(1.f, Size.x), std::max(1.f, Size.y)};
		for (const auto& Monitor : EnumerateMonitors())
		{
			double Scale = 1;
#if defined(_WIN32)
			Scale = Monitor.DpiScale;
#endif
			Env.Displays.push_back({Monitor.DisplayId, Monitor.WorkSize.x / Scale, Monitor.WorkSize.y / Scale,
				static_cast<double>(Monitor.WorkPosition.x), static_cast<double>(Monitor.WorkPosition.y), Scale});
		}
		return Env;
	}

	FTabManager::FTabManager(FProfile InProfile, const FEnvironment& Env)
		: Profile(std::move(InProfile))
	{
		verify(RestoreFrom(Env, {.Areas = {{Profile.DefaultRoot}}}));
	}

	FTabManager::~FTabManager()
	{
		ClearPendingLayoutSave();
		for (auto& Area : Areas) Area->Unbind();
	}

	auto FTabManager::RegisterSpawner(const FPanel& Panel, FResolve Factory) -> std::shared_ptr<FDockSpawners::FRegistration>
	{
		if (Panel.Role == ETabRole::Nomad && !Profile.IsGlobal()) return {};
		const auto It = std::ranges::find_if(Profile.Panels, [&](const FPanel& Entry) {
			return Entry.Id == Panel.Id && Entry.Role == Panel.Role;
		});
		return It == Profile.Panels.end() ? nullptr : Spawners.Register(Profile.RegistrationScope(*It), *It, std::move(Factory));
	}

	auto FTabManager::Registry(const FKey& Key) -> FDockSpawners*
	{
		auto Session = Global.lock();
		if (!Session) return &Spawners;
		const auto* Panel = Profile.FindPanel(Key);
		if (!Panel) return nullptr;
		if (Panel->Role != ETabRole::Nomad) return &Spawners;
		const auto* Shared = Session->Root->Profile.FindPanel(Key);
		return Shared && Shared->Role == ETabRole::Nomad ? &Session->Root->Spawners : nullptr;
	}

	auto FTabManager::CaptureProvider(const FKey& Key) -> FGuard
	{
		auto* Providers = Registry(Key);
		if (!Providers) return {};
		auto Token = Providers->Find(Key);
		if (Token.expired()) return {};
		return [Token] { return !Token.expired(); };
	}

	auto FTabManager::CaptureRow(const FKey& Key) -> FGuard
	{
		auto Current = CaptureProvider(Key);
		if (!Current || Global.expired() || Profile.FindPanel(Key)->Role != ETabRole::Nomad) return Current;
		// Invocation may redirect to a sibling. Creating a row must never do so.
		return [Current = std::move(Current), Weak = weak_from_this(), Key] {
			auto Manager = Weak.lock();
			auto Session = Manager ? Manager->Global.lock() : nullptr;
			if (!Session || !Current()) return false;
			auto Live = Session->FindLiveTool(Key);
			return !Live || Live == Manager || (Manager->Incoming && Manager->Incoming->Key == Key);
		};
	}

	auto FTabManager::WindowFor(const FKey& Key) const -> std::shared_ptr<MWindow>
	{
		auto* Area = FindArea(Key);
		if (!Area) return {};
		if (auto Window = Area->GetManagedWindow()) return Window;
		return Host.ParentWindow.lock();
	}

	auto FTabManager::InvokeTab(const FKey& Key) -> bool
	{
		const auto* Panel = Profile.FindPanel(Key);
		if (!Panel) return false;
		auto Session = Global.lock();
		auto Owner = weak_from_this().lock();
		if (!Owner || Areas.empty()) return false;
		if (Session && Panel->Role == ETabRole::Nomad)
		{
			if (auto Live = Session->FindLiveTool(Key)) Owner = Live;
			else if (this == Session->Root.get())
			{
				auto Active = Session->GetActiveChild();
				if (Active && Active->Profile.FindPanel(Key)) Owner = Active;
			}
		}
		if (Session)
		{
			auto Current = Owner->CaptureProvider(Key);
			if (!Current || !Current()) return false;
			if (const auto* Major = Session->OwnerOf(*Owner))
			{
				auto* Area = Session->Root->FindArea(*Major);
				if (!Area || (!Area->IsVisible(*Major) && !Session->Root->ActivateTab(*Major))) return false;
			}
			if (!Current()) return false;
		}
		if (!Owner->OpenTab(Key)) return false;
		if (auto Window = Owner->WindowFor(Key)) Window->BringToFront();
		return true;
	}

	auto FTabManager::Foreground(const FKey& Key) -> void
	{
		if (auto Session = Global.lock())
		{
			if (Session->Root.get() != this) Session->Active = weak_from_this();
			else if (auto Child = Session->FindChild(Key)) Session->Active = Child;
		}
		if (Host.OnTabForegrounded) Host.OnTabForegrounded(Key);
	}

	auto FTabManager::RestoreFrom(const FEnvironment& Env, FLayout Saved) -> bool
	{
		if (!Areas.empty() || !PrepareRestore(Profile, Env, Saved)) return false;
		AdoptLayout(std::move(Saved));
		return true;
	}

	auto FTabManager::AdoptLayout(FLayout Saved) -> void
	{
		RestoredAreas = std::move(Saved.Areas);
		Hidden = std::move(Saved.Hidden);
		ClearPendingLayoutSave();
		bLayoutDirty = false;
		ResetPending = false;
	}

	auto FTabManager::PersistLayout() const -> FLayout
	{
		if (Areas.empty()) return {RestoredAreas, Hidden};
		FLayout Layout;
		Layout.Hidden = Hidden;
		std::optional<FEnvironment> Env;
		if (auto Parent = Host.ParentWindow.lock(); Areas.size() > 1 && Parent) Env = GetEnvironment(*Parent);
		for (const auto& Area : Areas)
			Layout.Areas.push_back({Area->GatherPersistentLayout(), Area->GatherPlacement(Env ? &*Env : nullptr)});
		return Layout;
	}

	auto FTabManager::CreateArea(const FMountArgs& Args, FBounds Bounds, const FEnvironment& Env,
		const FPanel* NewPanel) -> std::shared_ptr<MDockingArea>
	{
		std::shared_ptr<MWindow> Window;
		if (!Bounds.Display.empty())
		{
			auto Parent = Args.ParentWindow.lock();
			const auto* Display = ClampPlacement(Bounds, Env);
			if (!Parent || !Display || !Mona::FSlateApplication::IsInitialized()) return {};
			if (NewPanel && (Bounds.Width < NewPanel->MinWidth || Bounds.Height < NewPanel->MinHeight)) return {};
			const FVector2f Point(float(Display->OriginX + Bounds.X * Display->Scale), float(Display->OriginY + Bounds.Y * Display->Scale));
			const FVector2f Size(float(Bounds.Width), float(Bounds.Height));
			Window = MNew<MWindow>({});
			Window->ReshapeWindow(Point, Size);
			if (!Mona::FSlateApplication::Get().AddWindowAsNativeChild(Window, Parent, false)) return {};
			Window->ReshapeWindow(Point, Size * float(Display->Scale));
		}

		// Mounting is manager-only, so the area's construction arguments stay private.
		auto Area = std::make_shared<MDockingArea>(MDockingArea::FMountKey{});
		Area->Construct({.Manager = weak_from_this(), .Mount = Args,
			.Window = Window, .Placement = std::move(Bounds)});
		if (Window)
		{
			auto Content = Args.DecorateWindow ? Args.DecorateWindow(Area) : Area;
			if (!Content || !Window->SetContent(Content))
			{
				Area->Unbind();
				return {};
			}
		}
		return Area;
	}

	auto FTabManager::Mount(FMountArgs Args, const FKey& InitialTab) -> bool
	{
		if (weak_from_this().expired() || !Areas.empty() || RestoredAreas.empty()) return false;
		auto Session = Global.lock();
		if (Session)
		{
			if (Args.Resolve || !Args.ParentWindow.expired()) return false;
			Args.ParentWindow = Session->ParentFor(*this);
			if (Args.ParentWindow.expired()) return false;
		}
		if (!Args.Resolve)
		{
			Args.Resolve = [Weak = weak_from_this()](const FKey& Key) -> std::shared_ptr<MWidget> {
				auto Owner = Weak.lock();
				auto* Registry = Owner ? Owner->Registry(Key) : nullptr;
				return Registry ? Registry->GetOrSpawn(Key) : nullptr;
			};
		}
		if (InitialTab != FKey{})
		{
			auto Select = [&](auto&& Self, FNode& Node) -> bool {
				if (std::ranges::contains(Node.Tabs, InitialTab))
				{
					Node.Selected = InitialTab;
					return true;
				}
				for (auto& Child : Node.Children)
					if (Self(Self, Child)) return true;
				return false;
			};
			if (!std::ranges::any_of(RestoredAreas, [&](auto& Area) { return Select(Select, Area.Root); })) return false;
		}
		FEnvironment Env{};
		if (RestoredAreas.size() > 1)
		{
			auto Parent = Args.ParentWindow.lock();
			if (!Parent) return false;
			Env = GetEnvironment(*Parent);
		}
		std::vector<std::shared_ptr<MDockingArea>> Mounted;
		for (const auto& Saved : RestoredAreas)
		{
			auto Area = CreateArea(Args, Saved.Bounds, Env);
			if (!Area || !Area->Restore(Saved.Root))
			{
				if (Area) Area->Unbind();
				for (auto& Previous : Mounted) Previous->Unbind();
				return false;
			}
			Mounted.push_back(std::move(Area));
		}
		Areas = std::move(Mounted);
		Host = std::move(Args);
		RestoredAreas.clear();
		if (Session && Session->Root.get() == this) Session->SyncChildren();
		for (auto& Area : Areas) Area->ShowWindow();
		return true;
	}

	auto FTabManager::Unmount() -> void
	{
		if (auto Session = Global.lock(); Session && Session->Root.get() == this) Session->ShutdownChildren();
		if (Areas.empty()) return;
		RestoredAreas = PersistLayout().Areas;
		for (auto& Area : Areas) Area->Unbind();
		Areas.clear();
		Host = {};
		SavePersistentLayout();
	}

	auto FTabManager::FloatTabAt(const FKey& Key, FVector2d Point) -> bool
	{
		auto Parent = Host.ParentWindow.lock();
		if (!Parent || !SourceFor(Key)) return false;
		const auto Env = GetEnvironment(*Parent);
		auto Bounds = Placement(Env, Point, {1, 1});
		if (!Bounds) return false;
		Bounds->X -= 48;
		Bounds->Y = std::max(32., Bounds->Y - 16);
		return OpenFloatingTab(Key, *Bounds, Env);
	}

	auto FTabManager::FindArea(const FKey& Key) const -> MDockingArea*
	{
		for (const auto& Area : Areas)
			if (Area->ContainsTab(Key)) return Area.get();
		return nullptr;
	}

	auto FTabManager::ResetLayout() -> bool
	{
		if (Incoming || bApplyingTransfer) return false;
		if (Areas.empty()) RestoredAreas = {{Profile.DefaultRoot}};
		else
		{
			if (!Areas.front()->Reset(Profile.DefaultRoot, std::span(Areas).subspan(1))) return false;
			auto Retiring = std::move(Areas);
			Areas = {Retiring.front()};
			if (auto Session = Global.lock(); Session && Session->Root.get() == this) Session->SyncChildren();
			for (size_t I = 1; I < Retiring.size(); ++I) Retiring[I]->Unbind();
		}
		Hidden.clear();
		ResetPending = true;
		RequestSavePersistentLayout();
		if (!Areas.empty()) Foreground(*Areas.front()->GetFirstForegroundTab());
		return true;
	}

	auto FTabManager::Admit(const FKey& Key, EPlacement Kind, const MDockingArea* Source,
		const MDockingArea* Destination, const FKey& Target) const -> const FPanel*
	{
		if (Areas.empty() || Incoming || bApplyingTransfer) return nullptr;
		const bool EmptiesPrimary = Source == Areas.front().get() && Source != Destination && Source->TabCount() == 1;
		const auto* Panel = Profile.Admit(Key, {Kind, EmptiesPrimary, Key == Target});
		if (!Panel) return nullptr;
		auto From = Source ? Source->GetTabManager() : nullptr;
		if (From && From.get() != this)
		{
			if (Panel->Role != ETabRole::Nomad || !From->Admit(Key, EPlacement::Close, Source, nullptr)
				|| !Source->HasCurrentProvider(Key) || (Destination && !Destination->HasCurrentProvider(Target))) return nullptr;
		}
		if (From.get() != this && !std::ranges::contains(Hidden, Key))
		{
			size_t Count = Hidden.size();
			for (const auto& Area : Areas) Count += Area->TabCount();
			if (Count >= MaxTabs) return nullptr;
		}
		return Panel;
	}

	auto FTabManager::CanDock(const FKey& Key, const FKey& Target, EPlacement Kind,
		const FTabManager* DragSource) const -> bool
	{
		auto* Source = SourceFor(Key);
		auto* Destination = FindArea(Target);
		if (!Source || !Destination || Kind == EPlacement::Float || Kind == EPlacement::Close) return false;
		// An equal key in another hierarchy (or a sibling local profile) is a different tab.
		if (DragSource && (!Profile.bAllowTabDrag || !DragSource->CanDragTab(Key)
			|| Source->GetTabManager().get() != DragSource)) return false;
		return Admit(Key, Kind, Source, Destination, Target)
			&& (Kind != EPlacement::Split || Destination->CanSplitAt(Target));
	}

	auto FTabManager::CanDockArea(const FKey& Selected, const FKey& Target, EPlacement Kind) const -> bool
	{
		auto* Source = FindArea(Selected);
		auto* Destination = FindArea(Target);
		return Source && Destination && Source != Destination && Source->GetManagedWindow()
			&& Source->IsVisible(Selected) && Destination->HasCurrentProvider(Target)
			&& Destination->CanAcceptArea(*Source, Target, Kind);
	}

	auto FTabManager::DockArea(FKey Selected, const FKey& Target, EPlacement Kind, bool Before, EDockDirection Side) -> bool
	{
		if (!CanDockArea(Selected, Target, Kind)) return false;
		auto* Source = FindArea(Selected);
		if (!FindArea(Target)->AcceptArea(*Source, Selected, Target, Before,
			Kind == EPlacement::Split ? std::optional(Side) : std::nullopt)) return false;
		OnAreaChanged(Source);
		Foreground(Selected);
		return true;
	}

	auto FTabManager::SourceFor(const FKey& Key) const -> MDockingArea*
	{
		const auto* Panel = Profile.FindPanel(Key);
		if (Panel && Panel->Role == ETabRole::Nomad)
			if (auto Session = Global.lock())
				if (auto Owner = Session->FindLiveTool(Key)) return Owner->FindArea(Key);
		return FindArea(Key);
	}

	auto FTabManager::Receive(const FKey& Key, MDockingArea* Source, MDockingArea& Destination, const FKey& Target,
		const std::function<bool()>& Publish) -> bool
	{
		auto From = Source ? Source->GetTabManager() : nullptr;
		if (!From || From.get() == this) return Publish();

		// Pin the slots across factory and edit callbacks. Unmount invalidates
		// their manager links even when a callback retains the widget tree.
		auto Session = Global.lock();
		auto Origin = Source->shared_from_this();
		auto Receiver = Destination.shared_from_this();
		const auto OldParent = From->Host.ParentWindow.lock();
		const auto NewParent = Host.ParentWindow.lock();
		auto Valid = [&] {
			return Session && OldParent && NewParent && Source->GetTabManager() == From
				&& Destination.GetTabManager().get() == this && From->Host.ParentWindow.lock() == OldParent
				&& Host.ParentWindow.lock() == NewParent && Source->HasCurrentProvider(Key)
				&& (Target == FKey{} || Destination.HasCurrentProvider(Target))
				&& (!Mona::FSlateApplication::IsInitialized()
					|| (!Mona::FSlateApplication::Get().IsBlockedByModal(OldParent->GetNativeWindow())
						&& !Mona::FSlateApplication::Get().IsBlockedByModal(NewParent->GetNativeWindow())));
		};
		const TGuardValue LockSource(From->bApplyingTransfer, true);
		FIncoming Transfer{Key, Valid};
		const TGuardValue LockDestination(Incoming, static_cast<const FIncoming*>(&Transfer));
		if (!Valid()) return false;
		if (auto Begin = From->Host.BeginEdit)
		{
			auto Edit = Begin(true);
			if (!Edit) return false;
			Transfer.Current = [&, Edit] { return Edit() && Valid(); };
		}
		return Transfer.Current() && Publish();
	}

	auto FTabManager::ConsumeHidden(const FKey& Key) -> void
	{
		std::erase(Hidden, Key);
		const auto* Panel = Profile.FindPanel(Key);
		if (auto Session = Global.lock(); Session && Panel && Panel->Role == ETabRole::Nomad)
		{
			auto Clear = [&](const std::shared_ptr<FTabManager>& Manager) {
				if (std::erase(Manager->Hidden, Key)) Manager->RequestSavePersistentLayout();
			};
			Clear(Session->Root);
			for (const auto& Child : Session->Children) Clear(Child.Manager);
		}
	}

	auto FTabManager::OnAreaChanged(MDockingArea* Source) -> void
	{
		if (auto From = Source ? Source->GetTabManager() : nullptr; From && From.get() != this)
		{
			From->OnAreaChanged(Source);
			Source = nullptr;
		}
		if (auto Session = Global.lock(); Session && Session->Root.get() == this) Session->SyncChildren();
		if (Source && !Source->GetFirstForegroundTab())
		{
			auto It = std::ranges::find_if(Areas, [Source](const auto& Area) { return Area.get() == Source; });
			if (It != Areas.end())
			{
				auto Retiring = std::move(*It);
				Areas.erase(It);
				Retiring->Unbind();
			}
		}
		RequestSavePersistentLayout();
	}

	auto FTabManager::ActivateTab(const FKey& Key) -> bool
	{
		if (Incoming || bApplyingTransfer) return false;
		auto* Area = FindArea(Key);
		if (!Area || !Area->HasCurrentProvider(Key)) return false;
		if (!Area->IsVisible(Key))
		{
			if (!Area->BringTabToFront(Key)) return false;
			RequestSavePersistentLayout();
		}
		Foreground(Key);
		return true;
	}

	auto FTabManager::OpenTab(const FKey& Key, const FKey& Target) -> bool
	{
		if (FindArea(Key)) return ActivateTab(Key);
		if (Areas.empty()) return false;
		auto* Area = Target == FKey{} ? Areas.front().get() : FindArea(Target);
		const auto* Panel = Admit(Key, EPlacement::TabWell, nullptr, Area, Target);
		if (!Area || !Panel) return false;
		if (Target == FKey{} && Panel->bStandalone) return FloatTab(Key);
		if (!Area->InsertTab(Key, Target, false, nullptr)) return false;
		ConsumeHidden(Key);
		RequestSavePersistentLayout();
		Foreground(Key);
		return true;
	}

	auto FTabManager::DockTool(const FKey& Key, EDockDirection Side, double Share) -> bool
	{
		if (!(Share > 0 && Share < 1) || Profile.IsGlobal() || SourceFor(Key) || Areas.empty()) return false;
		auto& Area = *Areas.front();
		const auto* Panel = Admit(Key, EPlacement::Split, nullptr, &Area);
		if (!Panel || Panel->Role != ETabRole::Nomad || !Admit(Key, EPlacement::TabWell, nullptr, &Area)
			|| !Area.PlaceNode(Key, {}, Side, Share, nullptr)) return false;
		ConsumeHidden(Key);
		RequestSavePersistentLayout();
		Foreground(Key);
		return true;
	}

	auto FTabManager::CloseTab(FKey Key) -> bool
	{
		auto* Source = FindArea(Key);
		const auto* Panel = Source ? Admit(Key, EPlacement::Close, Source, nullptr) : nullptr;
		if (!Panel) return false;
		const bool Remember = Panel->Role == ETabRole::Nomad && !Profile.IsGlobal() && Source == Areas.front().get();
		if (!Source->CloseTab(Key, Remember)) return false;
		if (!Panel->bRepeatable) Hidden.push_back(Key);
		OnAreaChanged(Source);
		if (Host.OnTabClosed) Host.OnTabClosed(Key);
		return true;
	}

	auto FTabManager::MoveTab(const FKey& Key, const FKey& Target, bool Before) -> bool
	{
		auto* Source = SourceFor(Key);
		auto* Area = FindArea(Target);
		if (!Source || !Area || !Admit(Key, EPlacement::TabWell, Source, Area, Target)) return false;
		if (!Receive(Key, Source, *Area, Target, [&] { return Area->InsertTab(Key, Target, Before, Source); })) return false;
		OnAreaChanged(Source);
		Foreground(Key);
		return true;
	}

	auto FTabManager::PlaceNode(const FKey& Key, const FKey& Target, EDockDirection Direction, double Share) -> bool
	{
		auto* Area = FindArea(Target);
		auto* Source = SourceFor(Key);
		if (!Area || !Admit(Key, EPlacement::Split, Source, Area, Target)) return false;
		if (!Receive(Key, Source, *Area, Target, [&] { return Area->PlaceNode(Key, Target, Direction, Share, Source); })) return false;
		ConsumeHidden(Key);
		OnAreaChanged(Source);
		Foreground(Key);
		return true;
	}

	auto FTabManager::FloatTab(const FKey& Key, std::string_view Display) -> bool
	{
		auto Parent = Host.ParentWindow.lock();
		if (!Parent) return false;
		const auto Env = GetEnvironment(*Parent);
		if (!Display.empty() && std::ranges::find(Env.Displays, Display, &FDisplay::Id) == Env.Displays.end()) return false;
		return OpenFloatingTab(Key, {std::string(Display), 64, 64}, Env);
	}

	auto FTabManager::OpenFloatingTab(const FKey& Key, FBounds Bounds, const FEnvironment& Env) -> bool
	{
		auto* Source = SourceFor(Key);
		const auto* Panel = Admit(Key, EPlacement::Float, Source, nullptr);
		if (!Panel || Areas.size() >= MaxAreas) return false;
		if (Bounds.Display.empty())
		{
			auto Parent = Host.ParentWindow.lock();
			if (!Parent) return false;
			const auto Screen = Parent->GetWindowGeometryInScreen();
			auto At = Placement(Env, Screen.Origin, Screen.ClientSize);
			if (!At) return false;
			Bounds = {At->Display, At->X + std::max(0., At->Width - Panel->FloatingSize.x - 32.), At->Y + 48};
		}
		Bounds.Width = Panel->FloatingSize.x;
		Bounds.Height = Panel->FloatingSize.y;
		// Window decoration can run application code before Receive pins the slots.
		auto Origin = Source ? Source->shared_from_this() : nullptr;
		auto OwnerWindow = Host.ParentWindow.lock();
		auto Floating = CreateArea(Host, std::move(Bounds), Env, Panel);
		if (!Floating) return false;
		if (SourceFor(Key) != Source || Host.ParentWindow.lock() != OwnerWindow || Areas.size() >= MaxAreas
			|| !Admit(Key, EPlacement::Float, Source, nullptr)
			|| !Receive(Key, Source, *Floating, {}, [&] { return Floating->OpenFloatingTab(Key, Source); }))
		{
			Floating->Unbind();
			return false;
		}
		Areas.push_back(Floating);
		ConsumeHidden(Key);
		OnAreaChanged(Source);
		Floating->ShowWindow();
		Foreground(Key);
		return true;
	}

	auto FTabManager::CloseArea(MDockingArea& Source) -> bool
	{
		if (Incoming || bApplyingTransfer || Areas.empty() || &Source == Areas.front().get()) return false;
		if (Source.GetTabManager().get() != this || !std::ranges::contains(Areas, &Source, &std::shared_ptr<MDockingArea>::get)) return false;
		const auto First = Source.GetFirstForegroundTab();
		if (!First) return false;
		const auto Selected = *First;
		if (Source.TabCount() == 1)
		{
			const auto* Panel = Profile.FindPanel(Selected);
			if (Panel && Panel->bStandalone && !Panel->bRequired) return CloseTab(Selected);
		}
		if (!Areas.front()->AcceptArea(Source, Selected)) return false;
		OnAreaChanged(&Source);
		Foreground(Selected);
		return true;
	}

	auto FTabManager::ClearPendingLayoutSave() -> void
	{
		if (PendingLayoutSave.IsValid() && Mona::FSlateApplication::IsInitialized())
			Mona::FSlateApplication::Get().CancelDeferred(PendingLayoutSave);
		PendingLayoutSave.Reset();
	}

	auto FTabManager::ScheduleLayoutSave(std::chrono::milliseconds Delay) -> void
	{
		ClearPendingLayoutSave();
		if (!Mona::FSlateApplication::IsInitialized()) return;
		PendingLayoutSave = Mona::FSlateApplication::Get().DeferAfter(Delay, [Weak = weak_from_this()] {
			if (auto Manager = Weak.lock())
			{
				Manager->PendingLayoutSave.Reset();
				Manager->SavePersistentLayout();
			}
		});
	}

	auto FTabManager::RequestSavePersistentLayout() -> void
	{
		if (auto Owner = SaveOwner.lock()) return Owner->RequestSavePersistentLayout();
		if (!Persist) return;
		bLayoutDirty = true;
		ScheduleLayoutSave(std::chrono::milliseconds(500));
	}

	auto FTabManager::SavePersistentLayout() -> bool
	{
		if (auto Owner = SaveOwner.lock()) return Owner->SavePersistentLayout();
		if (Incoming || bApplyingTransfer) return false;
		ClearPendingLayoutSave();
		if (!bLayoutDirty || !Persist) return true;
		// A change requested by the persistence callback belongs to the next save.
		bLayoutDirty = false;
		const bool Reset = std::exchange(ResetPending, false);
		if (Persist(Profile, PersistLayout(), Reset)) return true;

		DURIN_WARN("Could not save {} dock layout.", Profile.Scope);
		ResetPending |= Reset;
		bLayoutDirty = true;
		ScheduleLayoutSave(std::chrono::seconds(5));
		return false;
	}
}
