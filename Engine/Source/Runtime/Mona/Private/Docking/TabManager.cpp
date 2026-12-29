#include "Docking/TabManager.h"

#include "Application/GenericApplication.h"
#include "Application/MonaApplication.h"
#include "Docking/MDockingArea.h"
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

	auto FTabManager::RestoreFrom(const FEnvironment& Env, FLayout Saved) -> bool
	{
		if (!Areas.empty() || !PrepareRestore(Profile, Env, Saved)) return false;
		RestoredAreas = std::move(Saved.Areas);
		Hidden = std::move(Saved.Hidden);
		ClearPendingLayoutSave();
		bLayoutDirty = false;
		ResetPending = false;
		return true;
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
			if (!Parent || !Display || !Mona::FMonaApplication::IsInitialized()) return {};
			if (NewPanel && (Bounds.Width < NewPanel->MinWidth || Bounds.Height < NewPanel->MinHeight)) return {};
			const FVector2f Point(float(Display->OriginX + Bounds.X * Display->Scale), float(Display->OriginY + Bounds.Y * Display->Scale));
			const FVector2f Size(float(Bounds.Width), float(Bounds.Height));
			Window = std::make_shared<MWindow>();
			Window->ReshapeWindow(Point, Size);
			if (!Mona::FMonaApplication::Get().AddWindowAsNativeChild(Window, Parent, false)) return {};
			Window->ReshapeWindow(Point, Size * float(Display->Scale));
		}

		auto Area = MDockingArea::Create(shared_from_this(), Args, Window, std::move(Bounds));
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
		if (weak_from_this().expired() || !Areas.empty() || !Args.Resolve || RestoredAreas.empty()) return false;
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
		for (auto& Area : Areas) Area->ShowWindow();
		return true;
	}

	auto FTabManager::Unmount() -> void
	{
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
		if (!Parent || !FindArea(Key)) return false;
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
		if (Areas.empty()) RestoredAreas = {{Profile.DefaultRoot}};
		else
		{
			if (!Areas.front()->Reset(Profile.DefaultRoot, std::span(Areas).subspan(1))) return false;
			for (size_t I = 1; I < Areas.size(); ++I) Areas[I]->Unbind();
			Areas.resize(1);
		}
		Hidden.clear();
		ResetPending = true;
		RequestSavePersistentLayout();
		if (!Areas.empty() && Host.OnTabForegrounded) Host.OnTabForegrounded(*Areas.front()->GetFirstForegroundTab());
		return true;
	}

	auto FTabManager::FindOpenablePanel(const FKey& Key, const MDockingArea* Source) const -> const FPanel*
	{
		if (Areas.empty() || Key.Scope != Profile.Scope || Key.Instance.size() > 128) return nullptr;
		const auto Panel = std::ranges::find(Profile.Panels, Key.Panel, &FPanel::Id);
		if (Panel == Profile.Panels.end() || !Panel->Accepts(Key)) return nullptr;
		if (!Source && !std::ranges::contains(Hidden, Key))
		{
			size_t Count = Hidden.size();
			for (const auto& Area : Areas) Count += Area->TabCount();
			if (Count >= MaxTabs) return nullptr;
		}
		return &*Panel;
	}

	auto FTabManager::CanDetach(const MDockingArea& Source) const -> bool
	{
		return &Source != Areas.front().get() || !Source.HasSingleStack() || Source.TabCount() > 1;
	}

	auto FTabManager::OnAreaChanged(MDockingArea* Source) -> void
	{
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
		auto* Area = FindArea(Key);
		if (!Area) return false;
		if (!Area->IsVisible(Key))
		{
			if (!Area->BringTabToFront(Key)) return false;
			RequestSavePersistentLayout();
		}
		if (Host.OnTabForegrounded) Host.OnTabForegrounded(Key);
		return true;
	}

	auto FTabManager::OpenTab(const FKey& Key, const FKey& Target) -> bool
	{
		if (FindArea(Key)) return ActivateTab(Key);
		const auto* Panel = FindOpenablePanel(Key, nullptr);
		if (!Panel) return false;
		if (Target == FKey{} && Panel->bStandalone) return FloatTab(Key);
		auto* Area = Target == FKey{} ? Areas.front().get() : FindArea(Target);
		if (!Area || !Area->InsertTab(Key, Target, false, nullptr)) return false;
		std::erase(Hidden, Key);
		RequestSavePersistentLayout();
		if (Host.OnTabForegrounded) Host.OnTabForegrounded(Key);
		return true;
	}

	auto FTabManager::CloseTab(FKey Key) -> bool
	{
		auto* Source = FindArea(Key);
		if (!Source || !CanDetach(*Source)) return false;
		const auto Panel = std::ranges::find(Profile.Panels, Key.Panel, &FPanel::Id);
		if (Panel == Profile.Panels.end() || Panel->bRequired || !Source->CloseTab(Key)) return false;
		if (!Panel->bRepeatable) Hidden.push_back(Key);
		OnAreaChanged(Source);
		if (Host.OnTabClosed) Host.OnTabClosed(Key);
		return true;
	}

	auto FTabManager::MoveTab(const FKey& Key, const FKey& Target, bool Before) -> bool
	{
		auto* Source = FindArea(Key);
		auto* Area = FindArea(Target);
		if (!Source || !Area || Key == Target || (Source != Area && !CanDetach(*Source))) return false;
		if (!Area->InsertTab(Key, Target, Before, Source)) return false;
		OnAreaChanged(Source);
		if (Host.OnTabForegrounded) Host.OnTabForegrounded(Key);
		return true;
	}

	auto FTabManager::PlaceNode(const FKey& Key, const FKey& Target, EDockDirection Direction, double Share) -> bool
	{
		auto* Area = FindArea(Target);
		auto* Source = FindArea(Key);
		if (!Area || Key == Target || !(Share > 0 && Share < 1) || !FindOpenablePanel(Key, Source)) return false;
		if (Source && Source != Area && !CanDetach(*Source)) return false;
		if (!Area->PlaceNode(Key, Target, Direction, Share, Source)) return false;
		std::erase(Hidden, Key);
		OnAreaChanged(Source);
		if (Host.OnTabForegrounded) Host.OnTabForegrounded(Key);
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
		auto* Source = FindArea(Key);
		const auto* Panel = FindOpenablePanel(Key, Source);
		if (!Panel || Areas.size() >= MaxAreas || (Source && !CanDetach(*Source))) return false;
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
		auto Floating = CreateArea(Host, std::move(Bounds), Env, Panel);
		if (!Floating) return false;
		if (!Floating->OpenFloatingTab(Key, Source))
		{
			Floating->Unbind();
			return false;
		}
		Areas.push_back(Floating);
		std::erase(Hidden, Key);
		OnAreaChanged(Source);
		Floating->ShowWindow();
		if (Host.OnTabForegrounded) Host.OnTabForegrounded(Key);
		return true;
	}

	auto FTabManager::CloseArea(MDockingArea& Source) -> bool
	{
		if (Areas.empty() || &Source == Areas.front().get()) return false;
		if (Source.GetTabManager().get() != this || !std::ranges::contains(Areas, &Source, &std::shared_ptr<MDockingArea>::get)) return false;
		const auto Foreground = Source.GetFirstForegroundTab();
		if (!Foreground) return false;
		const auto Selected = *Foreground;
		if (Source.TabCount() == 1)
		{
			const auto* Panel = FindOpenablePanel(Selected, &Source);
			if (Panel && Panel->bStandalone && !Panel->bRequired) return CloseTab(Selected);
		}
		if (!Areas.front()->AcceptArea(Source)) return false;
		OnAreaChanged(&Source);
		if (Host.OnTabForegrounded) Host.OnTabForegrounded(Selected);
		return true;
	}

	auto FTabManager::ClearPendingLayoutSave() -> void
	{
		if (PendingLayoutSave.IsValid() && Mona::FMonaApplication::IsInitialized())
			Mona::FMonaApplication::Get().CancelDeferred(PendingLayoutSave);
		PendingLayoutSave.Reset();
	}

	auto FTabManager::ScheduleLayoutSave(std::chrono::milliseconds Delay) -> void
	{
		ClearPendingLayoutSave();
		if (!Mona::FMonaApplication::IsInitialized()) return;
		PendingLayoutSave = Mona::FMonaApplication::Get().DeferAfter(Delay, [Weak = weak_from_this()] {
			if (auto Manager = Weak.lock())
			{
				Manager->PendingLayoutSave.Reset();
				Manager->SavePersistentLayout();
			}
		});
	}

	auto FTabManager::RequestSavePersistentLayout() -> void
	{
		if (!Persist) return;
		bLayoutDirty = true;
		ScheduleLayoutSave(std::chrono::milliseconds(500));
	}

	auto FTabManager::SavePersistentLayout() -> bool
	{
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
