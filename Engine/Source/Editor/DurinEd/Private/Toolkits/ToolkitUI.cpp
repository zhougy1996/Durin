#include "Toolkits/AssetEditorToolkit.h"
#include "Threading/RunnableThread.h"
#include "CoreGlobals.h"
#include "Toolkits/AssetEditor.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Framework/TabLayout.h"
#include "Misc/Paths.h"
#include "Yaml/Yaml.h"
#include "Misc/FileHelper.h"
#include "ThirdParty/ImGui/imgui_internal.h"
#include "DObject/ObjectLifecycle.h"
#include "Editor/EditorEngine.h"

namespace Durin
{
	struct FToolkitUIState
	{
		struct FEntry
		{
			uint64 Generation;
			FToolkitUIExtension Extension;
			std::vector<FMonaUICommand> Handles;
		};
		FMonaInputBindingManager Bindings;
		FMonaUICommandList Actions;

		auto FindCommand(std::string_view Id) const -> FMonaUICommand
		{
			for (const auto& Entry : Entries)
				for (const auto& Command : Entry.Handles)
					if (Command->Name == Id) return Command;
			return {};
		}

		auto Release(const FEntry& Entry) -> void
		{
			for (const auto& Handle : Entry.Handles) Actions.UnmapAction(Handle);
			if (!Entry.Handles.empty()) Bindings.UnregisterContext(Entry.Handles.front()->Context);
		}
		std::vector<FEntry> Entries;
		std::unordered_map<std::string, bool> Visibility;
		std::string FilePath;
		std::unordered_map<std::string, bool> PendingPanelPreferences;
		std::unordered_map<std::string, std::string> DockSignatures;
		std::unordered_set<ImGuiID> RuntimeDockSpaces;
		uint64 NextGeneration = 1;
		bool bClosed = false;
		bool bRestored = false;
		auto FindRegisteredPanel(std::string_view Id) const -> const FToolkitPanelSpawner*
		{
			if (bClosed) return nullptr;
			for (const auto& Entry : Entries)
				for (const auto& Panel : Entry.Extension.Panels)
					if (Panel.Id == Id) return &Panel;
			return nullptr;
		}
		auto ReadPanelLayout(FYamlDocument& Document) const -> bool
		{
			std::error_code Error;
			const bool Exists = std::filesystem::exists(FilePath, Error);
			return !Error && (!Exists || Document.LoadFromFile(FilePath));
		}
		auto SavePanelPreferences() -> void
		{
			if (FilePath.empty() || PendingPanelPreferences.empty()) return;
			FYamlDocument Document;
			if (!ReadPanelLayout(Document))
			{
				DURIN_WARN("Could not read panel preferences from '{}'.", FilePath);
				return;
			}
			auto Panels = Document.GetMutableRoot().GetRef("Panels");
			if (!Panels.IsMap()) Panels = Document.GetMutableRoot().AddMap("Panels");
			for (const auto& [Id, Open] : PendingPanelPreferences) Panels.SetChildValue(Id, Open);
			std::error_code Error;
			std::filesystem::create_directories(std::filesystem::path(FilePath).parent_path(), Error);
			const auto Text = Document.ToString();
			if (Error || !FFileHelper::SaveArrayToFileAtomically(std::as_bytes(std::span(Text.data(), Text.size())), std::filesystem::path(FilePath)))
			{
				DURIN_WARN("Could not save panel preferences to '{}'.", FilePath);
				return;
			}
			PendingPanelPreferences.clear();
		}
		auto SetPanelPreference(std::string_view Id, bool Open) -> void
		{
			const auto* Panel = FindRegisteredPanel(Id);
			if (!Panel) return;
			Visibility.at(Panel->Id) = Open;
			PendingPanelPreferences.insert_or_assign(Panel->Id, Open);
			SavePanelPreferences();
		}
	};

	FToolkitUIRegistration::~FToolkitUIRegistration() { Reset(); }
	FToolkitUIRegistration::FToolkitUIRegistration(FToolkitUIRegistration&& Other) noexcept : Release(std::move(Other.Release)) { Other.Release = {}; }
	auto FToolkitUIRegistration::operator=(FToolkitUIRegistration&& Other) noexcept -> FToolkitUIRegistration&
	{ if (this != &Other) { Reset(); Release = std::move(Other.Release); Other.Release = {}; } return *this; }
	auto FToolkitUIRegistration::Reset() -> void { if (auto Callback = std::exchange(Release, {})) Callback(); }
	FBaseAssetToolkit::FBaseAssetToolkit()
		: UI(std::make_shared<FToolkitUIState>()) {}
	FBaseAssetToolkit::~FBaseAssetToolkit() = default;
	auto FBaseAssetToolkit::PostInitAssetEditor() -> void
	{
		if (DefaultPanels) { RestorePanelLayout(); return; }
		FToolkitUIExtension Defaults;
		if (auto Panel = CreateDefaultViewportPanel()) Defaults.Panels.push_back(std::move(*Panel));
		if (auto Panel = CreateDefaultDetailsPanel()) Defaults.Panels.push_back(std::move(*Panel));
		if (!Defaults.Panels.empty())
		{
			DefaultPanels = RegisterUIExtension(std::move(Defaults));
			requiref(static_cast<bool>(DefaultPanels), "Default panel identities must be unique within their toolkit");
		}
		RestorePanelLayout();
	}

	auto FBaseAssetToolkit::RegisterUIExtension(FToolkitUIExtension Extension) -> FToolkitUIRegistration
	{
		FToolkitUIRegistration Result;
		if (UI->bClosed || IsClosed()) return Result;
		std::unordered_set<std::string> Panels, Commands;
		for (const auto& Entry : UI->Entries)
		{
			for (const auto& Panel : Entry.Extension.Panels) Panels.insert(Panel.Id);
			for (const auto& Command : Entry.Extension.Commands) Commands.insert(Command.Id);
		}
		for (const auto& Panel : Extension.Panels)
			if (Panel.Id.empty() || Panel.Label.empty() || !Panel.Draw || !Panels.insert(Panel.Id).second) return Result;
		for (const auto& Command : Extension.Commands)
			if (Command.Id.empty() || Command.Label.empty() || !Command.Execute || !Commands.insert(Command.Id).second) return Result;
		if (Extension.Panels.empty() && Extension.Commands.empty()) return Result;
		const auto Generation = UI->NextGeneration++;
		if (!Extension.Panels.empty())
		{
			FYamlDocument Layout;
			const auto SavedPanels = UI->bRestored && UI->ReadPanelLayout(Layout)
				? Layout.GetRootView().GetView("Panels") : FYamlNodeView{};
			for (const auto& Panel : Extension.Panels)
				UI->Visibility.try_emplace(Panel.Id, SavedPanels.GetView(Panel.Id).GetBool(Panel.bInitiallyOpen));
		}
		auto& Entry = UI->Entries.emplace_back(Generation, std::move(Extension));
		if (!Entry.Extension.Commands.empty())
		{
			const auto Scope = std::format("ToolkitExtension.{}", Generation);
			UI->Bindings.RegisterContext({Scope});
			for (auto& Command : Entry.Extension.Commands)
			{
				auto Handle = UI->Bindings.RegisterCommand(Scope, Command.Id);
				UI->Actions.MapAction(Handle, {std::move(Command.Execute),
					[this, Mutating = Command.bMutating, Predicate = std::move(Command.CanExecute)] {
						return (!Mutating || !IsReadOnly()) && (!Predicate || Predicate());
					}});
				Entry.Handles.push_back(std::move(Handle));
			}
		}
		Result.Release = [Weak = std::weak_ptr(UI), Generation] {
			if (const auto State = Weak.lock())
				std::erase_if(State->Entries, [&](const auto& Entry) {
					if (Entry.Generation != Generation) return false;
					State->Release(Entry);
					return true;
				});
		};
		return Result;
	}
	auto FBaseAssetToolkit::CanInvokeCommand(std::string_view Id) const -> bool
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (UI->bClosed || !IsEditorOpen()) return false;
		return UI->Actions.CanExecuteAction(UI->FindCommand(Id), CaptureCommandTarget());
	}
	auto FBaseAssetToolkit::InvokeCommand(std::string_view Id) -> bool
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		const auto Lease = weak_from_this().lock();
		if (!GetEditorInstance() || !Lease) return false;
		const TStrongObjectPtr<DObject> KeepAlive(GetOwningAssetEditor());
		bool Executed = false;
		if (auto* AssetEditorSubsystem = GetAssetEditorSubsystem())
			AssetEditorSubsystem->DispatchEditorCallback([&] {
				Executed = UI->Actions.Dispatch(UI->FindCommand(Id), CaptureCommandTarget())
					== EMonaCommandResult::Executed;
			});
		return Executed;
	}
	auto FBaseAssetToolkit::SetPanelOpen(std::string_view Id, bool Open) -> void
	{
		if (const auto* Panel = UI->FindRegisteredPanel(Id)) UI->Visibility.at(Panel->Id) = Open;
	}
	auto FBaseAssetToolkit::IsPanelOpen(std::string_view Id) const -> bool
	{
		const auto* Panel = UI->FindRegisteredPanel(Id);
		return Panel && UI->Visibility.at(Panel->Id);
	}
	auto FBaseAssetToolkit::ResetPanels() -> void
	{
		for (const auto& Entry : UI->Entries)
			for (const auto& Panel : Entry.Extension.Panels)
			{
				UI->Visibility.at(Panel.Id) = Panel.bInitiallyOpen;
				UI->PendingPanelPreferences.insert_or_assign(Panel.Id, Panel.bInitiallyOpen);
			}
		UI->SavePanelPreferences();
		if (ImGui::GetCurrentContext())
			if (GetEditorInstance())
				ImGui::DockBuilderRemoveNode(TabLayout::MakeDockSpaceId(FAssetEditorToolkitId(GetPresentationRootKey(GetToolkitId().GetValue())), 1));
	}
	auto FBaseAssetToolkit::RestorePanelLayout(std::string FilePath) -> bool
	{
		if (FilePath.empty())
		{
			if (!GetEditorInstance()) return false;
			FilePath = FPaths::LaunchConfigsDir() + "AssetEditorPanels/" + FXxHash128::HashBuffer(GetLayoutProfileKey()).ToString() + ".yaml";
		}
		UI->FilePath = std::move(FilePath);
		UI->bRestored = true;
		FYamlDocument Document;
		if (!UI->ReadPanelLayout(Document)) return false;
		const auto Panels = Document.GetRootView().GetView("Panels");
		for (auto& [Id, Open] : UI->Visibility)
			if (!UI->PendingPanelPreferences.contains(Id)) Open = Panels.GetView(Id).GetBool(Open);
		return true;
	}
	auto FBaseAssetToolkit::DrawWindowMenu() -> void
	{
		const auto Snapshot = UI->Entries;
		for (const auto& Entry : Snapshot)
			for (const auto& Panel : Entry.Extension.Panels)
			{
				const bool Open = IsPanelOpen(Panel.Id);
				if (ImGui::MenuItem(Panel.Label.c_str(), nullptr, Open)) UI->SetPanelPreference(Panel.Id, !Open);
			}
	}
	auto FBaseAssetToolkit::DrawRegisteredUI() -> void
	{
		if (UI->bClosed || !IsEditorOpen() || UI->Entries.empty()) return;
		if (!UI->bRestored) RestorePanelLayout();
		const auto Snapshot = UI->Entries;
		auto StillAttached = [&](uint64 Generation) { return !UI->bClosed && std::ranges::any_of(UI->Entries, [&](const auto& Entry) { return Entry.Generation == Generation; }); };
		for (const auto& Entry : Snapshot)
			for (const auto& Command : Entry.Extension.Commands)
				if (StillAttached(Entry.Generation) && Command.bToolbar)
				{
					ImGui::BeginDisabled(!CanInvokeCommand(Command.Id));
					if (ImGui::Button(Command.Label.c_str()) && StillAttached(Entry.Generation)) InvokeCommand(Command.Id);
					ImGui::EndDisabled(); ImGui::SameLine();
				}
		ImGui::NewLine();
		if (!GetEditorInstance() || UI->bClosed) return;
		const FAssetEditorToolkitId LayoutId(GetPresentationRootKey(GetToolkitId().GetValue()));
		std::vector<std::string_view> PanelIds;
		for (const auto& Entry : Snapshot) for (const auto& Panel : Entry.Extension.Panels) PanelIds.push_back(Panel.Id);
		RestoreDockLayout("Extensions", LayoutId, 1, PanelIds);
		const auto DockId = TabLayout::SubmitDockSpace(LayoutId, 1, ImVec2(0, 0));
		for (const auto& Entry : Snapshot)
			for (const auto& Panel : Entry.Extension.Panels)
				if (StillAttached(Entry.Generation) && IsPanelOpen(Panel.Id))
				{
					ImGui::SetNextWindowDockID(DockId, ImGuiCond_FirstUseEver);
					bool Open = true;
					if (TabLayout::BeginDockablePanel(LayoutId, Panel.Label, Panel.Id, &Open, ImGuiWindowFlags_NoSavedSettings)) Panel.Draw();
					ImGui::End();
					if (!Open && StillAttached(Entry.Generation)) UI->SetPanelPreference(Panel.Id, false);
				}
		SaveDockLayout("Extensions", LayoutId, 1, PanelIds);
	}
	namespace
	{
		auto CopyDockTemplate(const FAssetEditorToolkitId& Source, const FAssetEditorToolkitId& Destination,
			uint32 Version, std::span<const std::string_view> Panels) -> void
		{
			std::vector<std::string> Names;
			Names.reserve(Panels.size() * 2);
			for (const auto Panel : Panels)
			{
				Names.push_back(TabLayout::MakePanelWindowName("", Source, Panel));
				Names.push_back(TabLayout::MakePanelWindowName("", Destination, Panel));
			}
			ImVector<const char*> Remap;
			for (const auto& Name : Names) Remap.push_back(Name.c_str());
			ImGui::DockBuilderCopyDockSpace(TabLayout::MakeDockSpaceId(Source, Version), TabLayout::MakeDockSpaceId(Destination, Version), &Remap);
			const auto SetClass = [&](auto&& Self, ImGuiDockNode* Node) -> void {
				if (!Node) return;
				Node->WindowClass = TabLayout::MakeWindowClass(Destination);
				Self(Self, Node->ChildNodes[0]); Self(Self, Node->ChildNodes[1]);
			};
			SetClass(SetClass, ImGui::DockBuilderGetNode(TabLayout::MakeDockSpaceId(Destination, Version)));
		}
	}
	auto FBaseAssetToolkit::RestoreDockLayout(std::string_view Slot, const FAssetEditorToolkitId& DockType,
		uint32 Version, std::span<const std::string_view> Panels) -> void
	{
		if (!ImGui::GetCurrentContext() || !IsEditorOpen()) return;
		UI->RuntimeDockSpaces.insert(TabLayout::MakeDockSpaceId(DockType, Version));
		const FAssetEditorToolkitId Profile(GetLayoutProfileKey() + "." + std::string(Slot));
		if (!ImGui::DockBuilderGetNode(TabLayout::MakeDockSpaceId(Profile, Version))) return;
		// BeginDockablePanel consumes the copied settings before marking them for deletion.
		if (!ImGui::DockBuilderGetNode(TabLayout::MakeDockSpaceId(DockType, Version))) CopyDockTemplate(Profile, DockType, Version, Panels);
		TabLayout::SubmitDockSpace(Profile, Version, ImVec2(0, 0), ImGuiDockNodeFlags_KeepAliveOnly);
	}
	auto FBaseAssetToolkit::SaveDockLayout(std::string_view Slot, const FAssetEditorToolkitId& DockType,
		uint32 Version, std::span<const std::string_view> Panels) -> void
	{
		const auto* AssetEditorSubsystem = GetAssetEditorSubsystem();
		if (!ImGui::GetCurrentContext() || !IsEditorOpen() || !AssetEditorSubsystem
			|| AssetEditorSubsystem->GetActiveAssetToolkit().get() != this) return;
		const auto* Root = ImGui::DockBuilderGetNode(TabLayout::MakeDockSpaceId(DockType, Version));
		if (!Root) return;
		// Cache only live changes. The named template is serialized by ImGui's existing handler.
		std::string Signature;
		const auto Visit = [&](auto&& Self, const ImGuiDockNode* Node) -> void {
			if (!Node) return;
			Signature += std::format("{}:{}:{}:{};", Node->ID, Node->SizeRef.x, Node->SizeRef.y, Node->LocalFlags);
			Self(Self, Node->ChildNodes[0]); Self(Self, Node->ChildNodes[1]);
		};
		Visit(Visit, Root);
		for (auto Panel : Panels)
			if (const auto* Window = ImGui::FindWindowByName(TabLayout::MakePanelWindowName("", DockType, Panel).c_str()))
				Signature += std::format("{}:{}:{}:{}:{}:{};", Panel, Window->DockId, Window->Pos.x, Window->Pos.y, Window->Size.x, Window->Size.y);
		const FAssetEditorToolkitId Profile(GetLayoutProfileKey() + "." + std::string(Slot));
		auto& Last = UI->DockSignatures[std::string(Slot)];
		if (Last != Signature)
		{
			CopyDockTemplate(DockType, Profile, Version, Panels);
			Last = std::move(Signature);
			ImGui::MarkIniSettingsDirty();
		}
		TabLayout::SubmitDockSpace(Profile, Version, ImVec2(0, 0), ImGuiDockNodeFlags_KeepAliveOnly);
	}
	auto FBaseAssetToolkit::OnClose() -> void
	{
		UI->bClosed = true;
		for (const auto& Entry : UI->Entries) UI->Release(Entry);
		UI->Entries.clear();
		if (ImGui::GetCurrentContext()) for (auto Id : UI->RuntimeDockSpaces) ImGui::DockBuilderRemoveNode(Id);
		UI->RuntimeDockSpaces.clear();
	}
}
