#include "Docking/GlobalTabManager.h"

#include "Docking/MDockingArea.h"
#include "Widgets/MWindow.h"
#include "Window/GenericWindow.h"

namespace Durin::Dock
{
	auto FGlobalTabManager::Create(const std::shared_ptr<FTabManager>& Root, const std::shared_ptr<MWindow>& Window)
		-> std::shared_ptr<FGlobalTabManager>
	{
		if (!Root || !Window || !Root->Global.expired() || Root->GetPrimaryArea()) return {};
		auto Session = std::shared_ptr<FGlobalTabManager>(new FGlobalTabManager);
		Session->Root = Root;
		Session->RootWindow = Window;
		Root->Global = Session;
		return Session;
	}

	FGlobalTabManager::~FGlobalTabManager()
	{
		ShutdownChildren();
		Root->Unmount();
	}

	auto FGlobalTabManager::BindChild(const FKey& Major, const std::shared_ptr<FTabManager>& Child) -> bool
	{
		const auto& Profile = Root->GetProfile();
		const auto* Panel = Profile.FindPanel(Major);
		if (!Panel || Panel->Role != ETabRole::Major
			|| !Child || Child->GetPrimaryArea() || !Child->Global.expired() || FindChild(Major)) return false;
		const auto& Local = Child->GetProfile();
		if (Local.IsGlobal() || Local.Scope == Profile.Scope
			|| (!Local.GlobalScope.empty() && Local.GlobalScope != Profile.GlobalScope)) return false;
		if (Root->GetPrimaryArea())
		{
			if (!Root->FindArea(Major)) return false;
		}
		else if (!std::ranges::any_of(Root->RestoredAreas, [&](const FArea& Area) { return Contains(Area.Root, Major); }))
			return false;
		Children.push_back({Major, Child});
		Child->Global = shared_from_this();
		return true;
	}

	auto FGlobalTabManager::FindChild(const FKey& Major) const -> std::shared_ptr<FTabManager>
	{
		const auto It = std::ranges::find(Children, Major, &FChild::Major);
		return It == Children.end() ? nullptr : It->Manager;
	}

	auto FGlobalTabManager::OwnerOf(const FTabManager& Manager) const -> const FKey*
	{
		for (const auto& Child : Children)
			if (Child.Manager.get() == &Manager) return &Child.Major;
		return nullptr;
	}

	auto FGlobalTabManager::GetActiveChild() const -> std::shared_ptr<FTabManager>
	{
		const auto Focused = [](const std::shared_ptr<MWindow>& Window) {
			auto Native = Window ? Window->GetNativeWindow() : nullptr;
			return Native && Native->IsFocused();
		};
		const auto Last = Active.lock();
		std::shared_ptr<FTabManager> Visible;
		for (const auto& Child : Children)
		{
			auto* Area = Root->FindArea(Child.Major);
			if (!Area || !Child.Manager->GetPrimaryArea()) continue;
			for (const auto& Local : Child.Manager->Areas)
				if (Focused(Local->GetManagedWindow())) return Child.Manager;
			if (!Area->IsVisible(Child.Major)) continue;
			if (Focused(Area->GetManagedWindow())) return Child.Manager;
			if (!Visible || Child.Manager == Last) Visible = Child.Manager;
		}
		return Visible;
	}

	auto FGlobalTabManager::ParentFor(const FTabManager& Manager) const -> std::shared_ptr<MWindow>
	{
		if (const auto* Major = OwnerOf(Manager); Major && Root->GetPrimaryArea()) return Root->WindowFor(*Major);
		return RootWindow.lock();
	}

	namespace
	{
		auto Disjoint(const FLayout& Host, const FLayout& Main) -> bool
		{
			auto Unclaimed = [&](const FKey& Key) {
				return !std::ranges::contains(Main.Hidden, Key) && !std::ranges::any_of(Main.Areas,
					[&](const FArea& Area) { return Contains(Area.Root, Key); });
			};
			// Global areas contain only wells after structural validation.
			return std::ranges::all_of(Host.Hidden, Unclaimed) && std::ranges::all_of(Host.Areas,
				[&](const FArea& Area) { return std::ranges::all_of(Area.Root.Tabs, Unclaimed); });
		}
	}

	auto FGlobalTabManager::RestoreWorkspace(const FEnvironment& Env, FLayout Host, FLayout Main) -> bool
	{
		auto Child = FindChild(Root->Profile.MainTab);
		if (!Child || !Root->Profile.IsGlobal() || Root->GetPrimaryArea() || Child->GetPrimaryArea()
			|| !PrepareRestore(Root->Profile, Env, Host) || !PrepareRestore(Child->Profile, Env, Main)
			|| !Disjoint(Host, Main)) return false;
		Root->AdoptLayout(std::move(Host));
		Child->AdoptLayout(std::move(Main));
		return true;
	}

	auto FGlobalTabManager::SetOnPersistWorkspace(FSaveWorkspace Save) -> bool
	{
		auto Child = FindChild(Root->Profile.MainTab);
		if (!Child || !Root->Profile.IsGlobal() || !Save) return false;
		// Reuse the root's timer and keep both reset requests until replacement succeeds.
		Child->SaveOwner = Root;
		Root->SetOnPersistLayout([Save = std::move(Save), Weak = Child->weak_from_this()](
			const FProfile& Profile, const FLayout& Layout, bool Reset) {
			auto Main = Weak.lock();
			if (!Main || Main->Incoming || Main->bApplyingTransfer) return false;
			const auto Local = Main->PersistLayout();
			if (!Disjoint(Layout, Local)) return false;
			const bool ResetMain = std::exchange(Main->ResetPending, false);
			if (Save({Profile, Layout, Reset}, {Main->Profile, Local, ResetMain})) return true;
			Main->ResetPending |= ResetMain;
			return false;
		});
		return true;
	}

	auto FGlobalTabManager::FindLiveTool(const FKey& Key) const -> std::shared_ptr<FTabManager>
	{
		const auto* Panel = Root->GetProfile().FindPanel(Key);
		if (!Panel || Panel->Role != ETabRole::Nomad) return {};
		if (Root->FindArea(Key)) return Root;
		for (const auto& Child : Children)
			if (Child.Manager->FindArea(Key)) return Child.Manager;
		return {};
	}

	auto FGlobalTabManager::SyncChildren() -> void
	{
		// Run before retiring the previous owner window. Mona child windows use
		// the MWindow tree for ownership and keep their existing native surfaces.
		for (auto It = Children.begin(); It != Children.end();)
		{
			auto& Manager = *It->Manager;
			if (!Root->FindArea(It->Major))
			{
				Manager.Unmount();
				Manager.Global.reset();
				It = Children.erase(It);
				continue;
			}
			auto Parent = Root->WindowFor(It->Major);
			if (Manager.Host.ParentWindow.lock() != Parent)
			{
				Manager.Host.ParentWindow = Parent;
				for (const auto& Area : Manager.Areas)
					if (auto Window = Area->GetManagedWindow()) Window->SetParentWindow(Parent);
			}
			++It;
		}
	}

	auto FGlobalTabManager::ShutdownChildren() -> void
	{
		for (auto& Child : Children)
		{
			Child.Manager->Unmount();
			Child.Manager->Global.reset();
		}
		Children.clear();
		Active.reset();
	}
}
