#include "Editor/ContentConfirmationTestHost.h"
#include "Editor/ModalTestHost.h"
#include "Panels/AssetCreationDialog.h"
#include "ObjectTools.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MSplitter.h"
#include "Widgets/MTableView.h"
#include "Editor/ContentBrowserQualification.h"
#include "Panels/RetainedBrowserGrid.h"
#include "EditorToolbar.h"
#include "Assets/ContentBrowserThumbnailReferences.h"
#include "Rendering/ViewportDisplaySource.h"
#include "Widgets/MControls.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshFactoryTestSupport.h"
#include "Editor/ContentBrowserModelFixture.h"
#include "Editor/ContentBrowserItemTestSupport.h"
#include "ContentBrowserItemAttributeHelpers.h"
#include "Panels/ContentBrowserPanelView.h"
#include "Panels/ContentBrowserItemView.h"
#include "Editor/EditorEngine.h"
#include "Editor/EditorEngineTestSupport.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/Class.h"
#include "DObject/Package.h"
#include "NativePackageUnloadTestSupport.h"
#include "Editor/BrowserDefinitionTestSupport.h"
#include "Asset/PackageSerialization.h"
#include "Asset/Redirector.h"
#include "AssetRegistry/Catalog.h"
#include "NativeDObjectTestSupport.h"
#include "Modules/ModuleManager.h"
#include "DObject/DObjectGlobals.h"
#include "NativeAssetTestSupport.h"
#include "Materials/Material.h"
#include "Import/EditorReimportHandler.h"
#include "NativeTestSupport.h"
#include "Misc/MountPathTestSupport.h"
#include "imgui_internal.h"
#include "Asset/AssetDragDrop.h"
#include "Asset/Load.h"

#include <gtest/gtest.h>

static_assert(!std::is_copy_constructible_v<
		::Durin::ContentBrowser::FScopedExtensionRegistration>);
	static_assert(std::is_move_constructible_v<
		::Durin::ContentBrowser::FScopedExtensionRegistration>);

namespace Durin
{
	class FPanelProbeSource final : public DContentBrowserDataSource
	{
		static auto GetPrivateStaticClass() -> DClass*;
		DECLARE_CLASS(FPanelProbeSource, DContentBrowserDataSource, FPanelProbeSource::GetPrivateStaticClass)
		DEFINE_DEFAULT_OBJECT_INITIALIZER_CONSTRUCTOR_CALL(FPanelProbeSource)
	public:
		explicit FPanelProbeSource(const FObjectInitializer& I = FObjectInitializer::Get())
			: Super(I)
		{
		}
		std::string Root = "/PanelProviders/";
		FName SourceName = FName("PanelProbe");
		std::vector<std::string> Paths;
		int Saves = 0, Copies = 0, Moves = 0, Opens = 0, Renames = 0, Duplicates = 0, Deletes = 0;
		ContentBrowser::EContentBrowserItemSaveFlags LastFlags = ContentBrowser::EContentBrowserItemSaveFlags::None;
		std::function<void()> OnCanCopy;
		std::string SaveFailurePath, OpenedPath;
		bool AllowOpen = true;
		struct FPayload : ContentBrowser::IContentBrowserItemDataPayload
		{
			ContentBrowser::FContentBrowserOperationContext Host;
		};

		auto GetDataSourceName() const -> FName override { return SourceName; }
		auto MakeItem(std::string Path, const ContentBrowser::FContentBrowserOperationContext& Host, ContentBrowser::EContentBrowserItemFlags Flags = ContentBrowser::EContentBrowserItemFlags::Type_File) -> ContentBrowser::FContentBrowserItem
		{
			auto P = std::make_shared<FPayload>();
			P->Host = Host;
			ContentBrowser::FContentBrowserItem Item;
			Item.InternalItems.emplace_back(*this, Flags, Path, std::filesystem::path(Path).filename().string(), "", std::move(P));
			return Item;
		}
		auto BindItemData(const ContentBrowser::FContentBrowserItemData& Item, const ContentBrowser::FContentBrowserOperationContext& Host = {}) -> ContentBrowser::FContentBrowserItemData override
		{ return MakeItem(Item.GetVirtualPath(), Host, Item.GetItemType()).InternalItems.front(); }
		auto Allowed(const ContentBrowser::FContentBrowserItemData& Item) const -> bool
		{
			if (Item.GetOwnerDataSource() != this) return false;
			auto P = std::dynamic_pointer_cast<const FPayload>(Item.GetPayload());
			return P && (!P->Host.CanMutateContent || P->Host.CanMutateContent()) && Item.GetOwnerDataSource() == this;
		}
		int Enumerations = 0;
		auto EnumerateItemsMatchingFilter(const ContentBrowser::FContentBrowserDataCompiledFilter& Filter, const std::function<bool(ContentBrowser::FContentBrowserItemData&&)>& Callback) -> void override
		{
			++Enumerations;
			if (Filter.Path == "/" && (!Filter.Filter.Kind || *Filter.Filter.Kind == ContentBrowser::EContentBrowserItemKind::Folder))
				if (!Callback(std::move(MakeItem(Root, {}, ContentBrowser::EContentBrowserItemFlags::Type_Folder).InternalItems.front()))) return;
			const auto Current = Paths;
			for (const auto& Path : Current)
			{
				auto Parent = std::filesystem::path(Path).parent_path().generic_string() + "/";
				auto Query = Filter.Path;
				if (!Query.ends_with('/')) Query += '/';
				if ((Filter.Filter.bRecursive ? Path.starts_with(Query) : Parent == Query) && (!Filter.Filter.Kind || *Filter.Filter.Kind == ContentBrowser::EContentBrowserItemKind::File))
					if (!Callback(std::move(MakeItem(Path, {}).InternalItems.front()))) return;
			}
		}
		auto CanSaveItem(const ContentBrowser::FContentBrowserItemData& Item, ContentBrowser::EContentBrowserItemSaveFlags, std::string*) const -> bool override { return Allowed(Item); }
		auto BulkSaveItems(std::span<const ContentBrowser::FContentBrowserItemData> Items, ContentBrowser::EContentBrowserItemSaveFlags Flags) -> bool override
		{
			if (Items.empty() || !Allowed(Items.front())) return {};
			++Saves;
			LastFlags = Flags;
			return std::ranges::any_of(Items, [&](const auto& Item) { return Item.GetVirtualPath() != SaveFailurePath; });
		}
		auto CanEditItem(const ContentBrowser::FContentBrowserItemData& Item, std::string*) const -> bool override { return AllowOpen && Item.GetOwnerDataSource() == this; }
		auto EditItem(const ContentBrowser::FContentBrowserItemData& Item) -> bool override
		{
			if (Item.GetOwnerDataSource() != this) return false;
			OpenedPath = Item.GetVirtualPath();
			++Opens;
			return true;
		}
		auto CanRenameItem(const ContentBrowser::FContentBrowserItemData& Item, std::optional<std::string_view> Name, std::string*) const -> bool override { return Allowed(Item) && (!Name || (!Name->empty() && Name->find_first_of("/\\") == std::string_view::npos)); }
		auto RenameItem(const ContentBrowser::FContentBrowserItemData& Item, std::string_view Name, ContentBrowser::FContentBrowserItemData& Out) -> bool override
		{
			if (!CanRenameItem(Item, Name, nullptr)) return {};
			auto Old = Item.GetVirtualPath();
			auto New = std::filesystem::path(Old).parent_path().generic_string() + "/" + std::string(Name);
			auto It = std::ranges::find(Paths, Old);
			if (It == Paths.end()) return {};
			*It = New;
			auto P = std::dynamic_pointer_cast<const FPayload>(Item.GetPayload());
			Out = MakeItem(New, P->Host).InternalItems.front();
			++Renames;
			QueueItemDataUpdate(ContentBrowser::FContentBrowserItemDataUpdate::MakeItemMovedUpdate(Out, Old));
			return true;
		}

		auto CanDuplicateItem(const ContentBrowser::FContentBrowserItemData& Item, std::string*) const -> bool override { return Allowed(Item); }
		auto DuplicateItem(const ContentBrowser::FContentBrowserItemData& Item, ContentBrowser::FContentBrowserItemData& Out) -> bool override
		{
			if (!Allowed(Item)) return false;
			auto P = std::dynamic_pointer_cast<const FPayload>(Item.GetPayload());
			Paths.push_back(Item.GetVirtualPath() + "-copy");
			Out = MakeItem(Paths.back(), P->Host).InternalItems.front();
			++Duplicates;
			QueueItemDataUpdate(ContentBrowser::FContentBrowserItemDataUpdate::MakeItemAddedUpdate(Out));
			return true;
		}
		auto CanCopyItem(const ContentBrowser::FContentBrowserItemData& Item, std::string_view, std::string*) const -> bool override
		{
			if (OnCanCopy) OnCanCopy();
			return Allowed(Item);
		}
		auto BulkCopyItems(std::span<const ContentBrowser::FContentBrowserItemData> Items, std::string_view Destination) -> bool override
		{
			if (Items.empty() || !std::ranges::all_of(Items, [&](const auto& Item) { return Allowed(Item); })) return {};
			++Copies;
			for (const auto& Item : Items)
			{
				auto P = std::dynamic_pointer_cast<const FPayload>(Item.GetPayload());
				auto Path = std::string(Destination);
				if (!Path.ends_with('/')) Path += '/';
				Path += std::filesystem::path(Item.GetVirtualPath()).filename().string() + "-copy";
				Paths.push_back(Path);
				QueueItemDataUpdate(ContentBrowser::FContentBrowserItemDataUpdate::MakeItemAddedUpdate(MakeItem(Path, P->Host).InternalItems.front()));
			}
			return !Items.empty();
		}


		auto CanMoveItem(const ContentBrowser::FContentBrowserItemData& Item, std::string_view, std::string*) const -> bool override { return Allowed(Item); }
		auto BulkMoveItems(std::span<const ContentBrowser::FContentBrowserItemData> Items, std::string_view) -> bool override
		{
			if (Items.empty() || !Allowed(Items.front())) return {};
			++Moves;
			return !Items.empty();
		}


		auto CanDeleteItem(const ContentBrowser::FContentBrowserItemData& Item, std::string*) const -> bool override { return Allowed(Item); }


		auto DeleteItem(const ContentBrowser::FContentBrowserItemData& Item) -> bool override
		{
			if (!Allowed(Item)) return false;
			++Deletes;
			return true;
		}
	};
	auto FPanelProbeSource::GetPrivateStaticClass() -> DClass*
	{
		static DClass* Class = nullptr;
		if (!Class) GetPrivateStaticClassBody("", "FPanelProbeSource", Class, nullptr, sizeof(FPanelProbeSource), alignof(FPanelProbeSource), EClassFlags::None, InternalConstructor<FPanelProbeSource>, &DContentBrowserDataSource::StaticClass);
		return Class;
	}
} // namespace Durin

namespace Durin::ContentBrowser::Private
{
	// Exercises production UI entrypoints without creating an OS window or starting a renderer.
	struct FContentBrowserPanelTestAccess
	{
		static auto References(FContentBrowserPanel& Panel) -> FContentBrowserThumbnailReferences& { return *Panel.ThumbnailReferences; }
		static auto Remount(FContentBrowserPanel& Panel) -> void
		{
			Panel.TickWhenHidden();
			EXPECT_FALSE(Panel.Immediate);
			(void)Panel.ImmediateView();
		}
		static auto SaveView(FContentBrowserPanel& Panel) -> void { Panel.SaveViewSettings(); }
		static auto ApplyPreferences(FContentBrowserPanel& Panel, const FPresentationSettings& Settings) -> bool
		{ return Panel.ApplyPreferences(Settings); }
		static auto Preferences(const FContentBrowserPanel& Panel) -> FPresentationSettings
		{
			FPresentationSettings Result = Panel.PresentationSettings;
			Result.ViewMode = static_cast<uint8>(Panel.ViewMode);
			Result.IconSize = Panel.IconSize;
			Result.bIconSizeLocked = Panel.bIconSizeLocked;
			Result.bShowHiddenFiles = Panel.Model.IsShowingHiddenFiles();
			return Result;
		}
		static auto Copy(FContentBrowserPanel& Panel) -> void { Panel.CopyContentSelection(); }
		static auto Paste(FContentBrowserPanel& Panel, std::string_view Folder) -> void { Panel.PasteContent(Folder); }
		static auto CanPaste(const FContentBrowserPanel& Panel) -> bool { return Panel.HasContentClipboard(); }
		static auto CreateFolder(FContentBrowserPanel& Panel, const std::string& Root) -> void
		{
			Panel.CreateFolder(Root);
		}
		static auto CommitFolder(FContentBrowserPanel& Panel, std::string_view Name) -> bool
		{
			if (!Panel.PendingFolder) return false;
			const FContentBrowserItem Item{.InternalItems = {Panel.PendingFolder->Context.GetItemData()}};
			Panel.RenameBuffer.fill(0);
			std::memcpy(Panel.RenameBuffer.data(), Name.data(), std::min(Name.size(), Panel.RenameBuffer.size() - 1));
			return Panel.CommitRename(Item);
		}
		static auto CancelRename(FContentBrowserPanel& Panel) -> void { Panel.CancelRename(); }
		static auto FinishCapture(FContentBrowserPanel& Panel) -> void
		{
			FContentBrowserModelFixtureAccess::Wait(Panel.Model);
			Panel.RepairSelection();
			Panel.CompletePendingItemAction();
		}
		static auto RenameTarget(const FContentBrowserPanel& Panel) -> std::string { return Panel.RenameTarget.IsValid() || Panel.PendingFolder ? "renaming" : ""; }
		static auto IsSelected(const FContentBrowserPanel& Panel, const std::string& Path) -> bool
		{
			return std::ranges::any_of(Panel.SelectionState.Selected, [&](const auto& Key) {
				const FContentBrowserItemDataKey Mapped(Key.GetItemType(), Panel.Model.PhysicalToVirtualDirectory(Path));
				return Key.GetVirtualPath() == Path || Key.GetVirtualPath() == Mapped.GetVirtualPath();
			});
		}
		static auto HasVisibleItem(const FContentBrowserPanel& Panel, const std::string& Path) -> bool
		{
			return std::ranges::any_of(Panel.Model.GetItems(), [&](const auto& Item) { return ItemAttributes::PhysicalPath(Item) == Path; });
		}
		static auto Navigate(FContentBrowserPanel& Panel, const std::string& Directory) -> bool
		{
			return Panel.NavigateToPhysical(Directory);
		}
		static auto SetSelection(FContentBrowserPanel& Panel, std::initializer_list<std::string_view> Paths) -> void
		{
			Panel.SelectionState.Selected.clear();
			for (const auto& Item : Panel.Model.GetItems())
				if (std::ranges::find(Paths, Item.GetVirtualPath()) != Paths.end())
					Panel.SelectionState.Selected.insert(Item.GetItemKey());
			ASSERT_EQ(Panel.SelectionState.Selected.size(), Paths.size());
			Panel.bShowSelectionDetails = true;
			Panel.ViewMode = EContentBrowserViewMode::Details;
		}
		static auto DrawContent(FContentBrowserPanel& Panel) -> void { Panel.ImmediateView().DrawContentArea(); }
		static auto SetView(FContentBrowserPanel& Panel, EContentBrowserViewMode Mode) -> void { Panel.ViewMode = Mode; }
		static auto HasDragSnapshot(FContentBrowserPanel& Panel, size_t Count) -> bool { return Panel.ImmediateView().DragSnapshot && Panel.ImmediateView().DragSnapshot->Items.size() == Count; }

		static auto Directory(const FContentBrowserPanel& Panel) -> std::string { return Panel.Model.GetCurrentVirtualPath() + " | " + Panel.Model.GetCurrentPhysicalPath(); }
		static auto Items(const FContentBrowserPanel& Panel) -> std::vector<FContentBrowserItem> { return {Panel.Model.GetItems().begin(), Panel.Model.GetItems().end()}; }
		static auto Select(FContentBrowserPanel& Panel, std::string_view Path) -> FContentBrowserItem
		{
			Panel.SelectionState.Selected.clear();
			for (const auto& Item : Panel.Model.GetItems())
				if (Item.GetVirtualPath() == Path)
				{
					Panel.SelectionState.Selected.insert(Item.GetItemKey());
					return Item;
				}
			return {};
		}
		static auto SelectSource(FContentBrowserPanel& Panel, DContentBrowserDataSource& Source) -> FContentBrowserItem
		{
			Panel.SelectionState.Selected.clear();
			for (const auto& Item : Panel.Model.GetItems())
				if (Item.GetPrimaryInternalItem() && Item.GetPrimaryInternalItem()->GetOwnerDataSource() == &Source)
				{
					Panel.SelectionState.Selected.insert(Item.GetItemKey()); return Item;
				}
			return {};
		}

		static auto Rename(FContentBrowserPanel& Panel, const FContentBrowserItem& Item, std::string_view Name) -> bool
		{
			Panel.BeginRename(Item);
			Panel.RenameBuffer.fill(0);
			std::memcpy(Panel.RenameBuffer.data(), Name.data(), std::min(Name.size(), Panel.RenameBuffer.size() - 1));
			return Panel.CommitRename(Item);
		}
		static auto Pump(FContentBrowserPanel& Panel) -> void { Panel.Model.PumpPendingSnapshots(); }

		static auto Save(FContentBrowserPanel& Panel, const FContentBrowserItem& Item) -> void { Panel.SaveItem(Item); }
		static auto Resave(FContentBrowserPanel& Panel, std::vector<FContentBrowserItem> Items) -> void { Panel.ResaveItems(std::move(Items)); }
		static auto Error(const FContentBrowserPanel& Panel) -> const std::string& { return Panel.ErrorMessage; }
		static auto AddSelection(FContentBrowserPanel& Panel, FContentBrowserItemKey Key) -> void { Panel.SelectionState.Selected.insert(std::move(Key)); }
		static auto Open(FContentBrowserPanel& Panel, const FContentBrowserItem& Item) -> void { Panel.OpenItem(Item); }
		static auto Duplicate(FContentBrowserPanel& Panel, const FContentBrowserItem& Item) -> void { Panel.DuplicateItem(Item); }
		static auto Move(FContentBrowserPanel& Panel, std::vector<FContentBrowserItem> Items, std::string Destination) -> bool { return Panel.MoveItems(std::move(Items), std::move(Destination)); }
		static auto Delete(FContentBrowserPanel& Panel) -> void { Panel.Execute(EBrowserCommand::Delete); }
		static auto SetMutationAllowed(FContentBrowserPanel& Panel, bool Allowed) -> void { Panel.bAllowAssetMutation = Allowed; }
		static auto Count(const FContentBrowserPanel& Panel) -> size_t { return Panel.Model.GetItems().size(); }
		static auto Search(FContentBrowserPanel& Panel, const char* Text) -> void
		{
			Panel.SetSearch(Text);
		}
		static auto SelectRange(FContentBrowserPanel& Panel) -> size_t
		{
			Panel.SelectItem(1, false, false);
			Panel.SelectItem(16, true, false);
			return Panel.SelectionState.Selected.size();
		}
		static auto Refresh(FContentBrowserPanel& Panel) -> void { Panel.Refresh(); }

		static auto BeginDrag(FContentBrowserPanel& Panel) -> void
		{ Panel.ImmediateView().BeginAssetDragDrop(Panel.Model.GetItems().front()); }
		static auto DrawItemMenu(FContentBrowserPanel& Panel) -> void
		{
			Panel.ImmediateView().DrawActions(Panel.BuildMenu(&Panel.Model.GetItems().front()));
		}
	};

	class FContentBrowserPanelExtensionTests : public testing::Test
	{
	protected:
		struct FPanelUI
		{
			ImGuiContext* Previous = ImGui::GetCurrentContext();
			ImGuiContext* UI = ImGui::CreateContext();
			FPanelUI()
			{
				ImGui::SetCurrentContext(UI);
				auto& IO = ImGui::GetIO();
				IO.IniFilename = nullptr;
				IO.DisplaySize = ImVec2(1200, 900);
				unsigned char* Pixels;
				int Width, Height;
				IO.Fonts->GetTexDataAsRGBA32(&Pixels, &Width, &Height);
			}
			~FPanelUI() { ImGui::DestroyContext(UI); ImGui::SetCurrentContext(Previous); }
		};

		static auto TestClipboard(std::string& Text) -> FBrowserClipboard
		{
			return {.Read = [&] { return Text; }, .Write = [&](const std::string& Value) { Text = Value; return true; }};
		}
		TStrongObjectPtr<DEditorEngine> Editor;
		DContentBrowserDataSubsystem* BrowserData = nullptr;
		std::vector<TStrongObjectPtr<FPanelProbeSource>> Sources;
		auto SetUp() -> void override
		{
			ObjectTools::SetDeletePrompt([](auto*, auto, auto) { return true; });
			for (auto Name : {"ContentBrowserData", "ContentBrowserAssetDataSource", "ContentBrowserFileDataSource", "ContentBrowser"}) FModuleManager::Get().LoadModuleChecked(Name);
			Editor = TStrongObjectPtr<DEditorEngine>(NewObject<DEditorEngine>());
			FEditorEngineTestAccess::StartEditor(*Editor);
			BrowserData = Editor->GetEditorSubsystem<DContentBrowserDataSubsystem>();
			ASSERT_NE(nullptr, BrowserData);
		}
		auto AddProbe(std::string Root, FName SourceName = FName("PanelProbe")) -> FPanelProbeSource*
		{
			auto* Source = NewObject<FPanelProbeSource>(BrowserData, {});
			Source->Root = std::move(Root);
			Source->SourceName = SourceName;
			Source->Paths = {Source->Root + "item.note"};
			Sources.emplace_back(Source);
			Source->Initialize();
			if (!BrowserData->ActivateDataSource(Source->GetDataSourceName())) return nullptr;
			return Source;
		}

		auto TearDown() -> void override
		{
			ObjectTools::SetDeletePrompt({});
			for (auto& Source : Sources)
				Source->Shutdown();
			if (Editor.Get()) Editor->PreExit();
			Sources.clear();
			BrowserData = nullptr;
			Editor.Reset();
		}
	};

	TEST_F(FContentBrowserPanelExtensionTests, RemountPreservesNavigationSelectionAndPendingReveal)
	{
		const auto Root = Testing::CreateTestFixtureDirectory("BrowserRemount");
		std::filesystem::create_directory(Root / "Child");
		std::ofstream(Root / "A.note") << "a";
		std::ofstream(Root / "B.note") << "b";
		const std::array Mounts{FMountPoint{.VirtualRoot = "/Remount/", .Owner = EMountOwner::Test,
			.Root = Root, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/Remount/Asset", Path));
		DMaterial* Asset = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		using Access = FContentBrowserPanelTestAccess;
		FContentBrowserPanel Panel({.LastDirectory = Root.generic_string()}, [](const auto&) { return true; }, {.DataSubsystem = BrowserData});
		Panel.TickWhenHidden();
		Access::Remount(Panel);
		ASSERT_TRUE(Panel.NavigateToPhysical((Root / "Child").generic_string()));
		Panel.NavigateHistory(-1);
		Panel.SetSearch(".note");
		Access::FinishCapture(Panel);
		ASSERT_EQ(Panel.GetModel().GetItems().size(), 2u);
		Panel.SelectItem(0, false, false);
		const auto Anchor = Panel.GetSelection().Anchor;
		auto Settings = Panel.CurrentSettings();
		Settings.IconSize = 120;
		Settings.ViewMode = 1;
		ASSERT_TRUE(Panel.ApplyPreferences(Settings));
		Access::Remount(Panel);
		EXPECT_EQ(Panel.GetModel().GetHistoryIndex(), 0);
		EXPECT_EQ(Panel.GetModel().GetSearch(), ".note");
		EXPECT_EQ(Panel.CurrentSettings(), Settings);
		Panel.SelectItem(1, true, false);
		EXPECT_EQ(Panel.GetSelection().Anchor, Anchor);
		EXPECT_EQ(Panel.GetSelection().Selected.size(), 2u);
		Panel.NavigateHistory(1);
		ASSERT_TRUE(Panel.RevealAsset(Asset->GetObjectPath()));
		Access::Remount(Panel);
		Panel.TickWhenHidden();
		Access::FinishCapture(Panel);
		const auto Index = Panel.TakeRevealIndex();
		ASSERT_TRUE(Index);
		EXPECT_EQ(Panel.GetModel().GetItems()[*Index].GetVirtualPath(), Asset->GetObjectPath());
		EXPECT_FALSE(Panel.TakeRevealIndex());
		Panel.SelectItem(*Index, false, false);
		Testing::FScopedMountRegistryFixture Empty;
		Panel.TickWhenHidden();
		EXPECT_TRUE(Panel.GetModel().GetItems().empty());
		EXPECT_TRUE(Panel.GetModel().GetItemsSnapshot().empty());
		EXPECT_TRUE(Panel.GetSelection().Selected.empty());
		EXPECT_FALSE(Panel.GetSelection().Anchor.IsValid());
		EXPECT_FALSE(Panel.CanExecute(EBrowserCommand::Open));
	}

	TEST_F(FContentBrowserPanelExtensionTests, CommandsRecheckPolicyRegistrationAndLifetime)
	{
		auto* Probe = AddProbe("/BrowserCommands/");
		ASSERT_NE(Probe, nullptr);
		bool Allowed = true;
		FContentBrowserHostContext Host{.DataSubsystem = BrowserData};
		Host.CanMutateContent = [&] { return Allowed; };
		std::string Clipboard;
		FContentBrowserPanel Panel({}, {}, Host, TestClipboard(Clipboard));
		ASSERT_TRUE(Panel.NavigateToPhysical("/BrowserCommands/"));
		Panel.TickWhenHidden();
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		Panel.SelectItem(0, false, false);
		ASSERT_TRUE(Panel.CanExecute(EBrowserCommand::Open));
		Panel.Execute(EBrowserCommand::Open);
		EXPECT_EQ(Probe->Opens, 1);
		const auto StaleRow = Panel.GetModel().GetItems().front();
		Panel.SetSearch("missing");
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		Panel.Execute(EBrowserCommand::Open, &StaleRow);
		EXPECT_EQ(Probe->Opens, 1);
		Panel.SetSearch("");
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		Panel.SelectItem(0, false, false);
		ASSERT_TRUE(Panel.CanExecute(EBrowserCommand::Duplicate));
		int Calls = 0;
		std::string Error;
		auto Register = [&] {
			return RegisterExtension({.Id = "test.browser-dispatch", .Label = "Dispatch",
				.Mutation = EContentMutation::MutatesContent, .IsApplicable = [](const auto&) { return true; },
				.Invoke = [&](const auto&) { ++Calls; }}, Error);
		};
		auto Registration = Register();
		ASSERT_TRUE(Registration.IsValid()) << Error;
		auto Capture = [&]() -> std::function<void()> {
			auto Entries = Panel.BuildMenu(&Panel.GetModel().GetItems().front());
			auto It = std::ranges::find(Entries, "Dispatch", &FBrowserAction::Label);
			return It == Entries.end() ? std::function<void()>{} : std::move(It->Run);
		};
		auto Changed = Capture();
		ASSERT_TRUE(Changed);
		Panel.ClearSelection();
		Changed();
		EXPECT_EQ(Calls, 0);
		Panel.SelectItem(0, false, false);
		auto Stale = Capture();
		ASSERT_TRUE(Stale);
		Registration.Reset();
		auto Replacement = Register();
		ASSERT_TRUE(Replacement.IsValid()) << Error;
		Stale();
		EXPECT_EQ(Calls, 0);
		auto Action = Capture();
		ASSERT_TRUE(Action);
		Allowed = false;
		Action();
		Panel.Execute(EBrowserCommand::Duplicate);
		EXPECT_EQ(Calls, 0);
		EXPECT_EQ(Probe->Duplicates, 0);
		Allowed = true;
		Action();
		EXPECT_EQ(Calls, 1);
		Panel.StopRequestAdmission();
		Action();
		Panel.Execute(EBrowserCommand::Open);
		EXPECT_EQ(Calls, 1);
		EXPECT_EQ(Probe->Opens, 1);
	}

	static auto FindBrowserResults(FMonaWidgetRoot& Root) -> std::shared_ptr<MListView>
	{
		for (float Y = 4; Y < 320; Y += 8)
			for (auto Widget = Root.Pick({360, Y}); Widget; Widget = Widget->GetParent())
				if (auto List = std::dynamic_pointer_cast<MListView>(Widget)) return List;
		return {};
	}

	TEST_F(FContentBrowserPanelExtensionTests, HiddenBrowserServicesFeatureHostUntilShutdownAndRevokesQueuedWork)
	{
		auto* Probe = AddProbe("/BrowserShutdown/");
		ASSERT_TRUE(Probe);
		int Invocations = 0, Reveals = 0, Draws = 0, Stops = 0;
		std::string Error, Clipboard;
		FExtensionHost Owner;
		auto Registration = RegisterExtension({
			.Id = "test.hidden-host", .Label = "Feature dialog", .Mutation = EContentMutation::MutatesContent,
			.IsApplicable = [](const auto&) { return true; },
			.Invoke = [&](const auto& Invocation) { Owner = Invocation.Host; ++Invocations; },
			.PresentHost = [&](const FExtensionHost& Host, bool Allowed) {
				EXPECT_TRUE(Host.Matches(Owner.Lifetime));
				EXPECT_FALSE(Host.IsExpired());
				EXPECT_FALSE(Allowed);
				++Draws;
			},
			.StopHostPresentation = [&](const auto& Lifetime) {
				EXPECT_TRUE(Owner.Matches(Lifetime));
				EXPECT_TRUE(Owner.IsExpired());
				++Stops;
			}}, Error);
		ASSERT_TRUE(Registration.IsValid()) << Error;
		FMonaWidgetRoot Root;
		Root.SetSurface({640, 320}, 1.f);
		std::shared_ptr<IRetainedBrowser> View;
		std::function<void()> Dispatch;
		{
			FContentBrowserHostContext Host{.DataSubsystem = BrowserData};
			Host.RevealTools = [&] { ++Reveals; };
			FContentBrowserPanel Panel({}, {}, Host, TestClipboard(Clipboard));
			ASSERT_TRUE(Panel.NavigateToPhysical("/BrowserShutdown/"));
			View = Panel.CreateRetainedBrowser();
			ASSERT_TRUE(View && Root.SetContent(View->Content()));
			View->Update(false);
			FContentBrowserPanelTestAccess::FinishCapture(Panel);
			View->Update(false);
			Root.Update();
			auto Actions = Panel.BuildMenu();
			auto Feature = std::ranges::find(Actions, "Feature dialog", &FBrowserAction::Label);
			ASSERT_NE(Feature, Actions.end());
			Dispatch = Feature->Run;
			Dispatch();
			EXPECT_EQ(Reveals, 1);
			ASSERT_TRUE(Root.SetContent(nullptr));
			View->Update(false);
			Panel.TickWhenHidden();
			Panel.DispatchHostPresenters(ContentBrowser::EHostPhase::Draw, false);
			EXPECT_EQ(Draws, 1);
			ASSERT_TRUE(Root.SetContent(View->Content()));
			View->Update(false);
			Root.Update();
			Panel.StopRequestAdmission();
			EXPECT_EQ(Panel.GetAdmissionState(), EAdmissionState::Stopped);
			EXPECT_FALSE(Panel.RequestFocus());
			EXPECT_FALSE(Panel.CreateRetainedBrowser());
			Panel.DispatchHostPresenters(ContentBrowser::EHostPhase::Draw, true);
			EXPECT_EQ(Stops, 1);
		}
		Dispatch();
		View->Update(false);
		Root.Update();
		EXPECT_EQ(Draws, 1);
		EXPECT_EQ(Invocations, 1);
		EXPECT_EQ(Stops, 1);
	}

	TEST_F(FContentBrowserPanelExtensionTests, PresenterHandoffKeepsOneOwnerAndRestoresPersistedState)
	{
		const auto Directory = Testing::CreateTestFixtureDirectory("BrowserHandoff");
		const auto Child = Directory / "Child";
		std::filesystem::create_directory(Child);
		std::ofstream(Child / "Match.note") << "data";
		const std::array Mounts{FMountPoint{.VirtualRoot = "/Handoff/", .Owner = EMountOwner::Test,
			.Root = Directory, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		FPanelUI UI;
		using Access = FContentBrowserPanelTestAccess;
		FPresentationSettings Saved{.ViewMode = 1, .TreeWidth = .32f, .LastDirectory = Directory.generic_string()};
		bool Writable = true;
		auto Save = [&](const FPresentationSettings& Next) {
			if (!Writable) return false;
			Saved = Next;
			return true;
		};
		{
			FContentBrowserPanel Panel(Saved, Save, {.DataSubsystem = BrowserData});
			auto Immediate = [&] {
				ImGui::NewFrame();
				ImGui::SetNextWindowSize(ImVec2(900, 600));
				ImGui::Begin("Browser handoff");
				Panel.DrawContents(true);
				ImGui::End();
				ImGui::Render();
			};
			Immediate();
			ASSERT_TRUE(Panel.NavigateToPhysical(Child.generic_string()));
			Panel.SetSearch("Match");
			Access::FinishCapture(Panel);
			ASSERT_EQ(Access::Count(Panel), 1u);
			Panel.SelectItem(0, false, false);
			const auto Selection = Panel.GetSelection().Selected;
			auto View = Panel.CreateRetainedBrowser();
			ASSERT_TRUE(View);
			ASSERT_FALSE(Panel.CreateRetainedBrowser());
			FMonaWidgetRoot Root;
			Root.SetSurface({900, 600}, 1.f);
			ASSERT_TRUE(Root.SetContent(View->Content()));
			auto Frame = [&] { View->Update(false); Root.Update(); };
			Frame();
			Frame();
			EXPECT_EQ(Panel.GetSelection().Selected, Selection);
			auto List = FindBrowserResults(Root);
			ASSERT_TRUE(List);
			std::shared_ptr<MSplitter> Split;
			for (auto Node = List->GetParent(); Node && !Split; Node = Node->GetParent())
				Split = std::dynamic_pointer_cast<MSplitter>(Node);
			ASSERT_TRUE(Split);
			EXPECT_EQ(Split->GetShare(0), .32f);
			auto Resize = [&](float Delta) {
				const auto X = List->GetArrangedGeometry().Bounds.Min.x - 2;
				ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {X, 180}}));
				ASSERT_TRUE(Root.GetCapture());
				Root.Dispatch({EMonaInput::Up, {X + Delta, 180}});
				Frame();
			};
			ASSERT_NO_FATAL_FAILURE(Resize(40));
			ASSERT_GT(Saved.TreeWidth, .32f);
			const auto Accepted = Saved.TreeWidth;
			Root.SetSurface({1920, 600}, 1.f);
			Frame();
			Frame();
			EXPECT_EQ(Split->GetShare(0), Accepted);
			Root.SetSurface({900, 600}, 1.f);
			Frame();
			Writable = false;
			ASSERT_NO_FATAL_FAILURE(Resize(-50));
			EXPECT_EQ(Split->GetShare(0), Accepted);
			Writable = true;
			EXPECT_EQ(Panel.GetModel().GetSearch(), "Match");
			ASSERT_TRUE(Panel.CanChangePresenter());
			ASSERT_TRUE(Root.SetContent(nullptr));
			View.reset();
			Immediate();
			EXPECT_EQ(Panel.GetSelection().Selected, Selection);
			EXPECT_EQ(Panel.GetModel().GetSearch(), "Match");
			EXPECT_EQ(Saved.TreeWidth, Accepted);
			ASSERT_TRUE(Panel.CreateRetainedBrowser());
			EXPECT_EQ(Saved.LastDirectory, Panel.GetModel().GetCurrentPhysicalPath());
		}
		FContentBrowserPanel Restart(Saved, Save, {.DataSubsystem = BrowserData});
		Restart.TickWhenHidden();
		Access::FinishCapture(Restart);
		EXPECT_EQ(Restart.CurrentSettings(), Saved);
		EXPECT_EQ(Restart.GetModel().GetCurrentVirtualPath(), "/Handoff/Child/");
		EXPECT_TRUE(Restart.GetSelection().Selected.empty());
		EXPECT_TRUE(Restart.GetModel().GetSearch().empty());
	}

	TEST_F(FContentBrowserPanelExtensionTests, CreateMenuRechecksLivePermissionWithoutRevealingTools)
	{
		const auto Root = Testing::CreateTestFixtureDirectory("BrowserCreate");
		const std::array Mounts{FMountPoint{.VirtualRoot = "/BrowserCreate/", .Owner = EMountOwner::Test,
			.Root = Root, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		Testing::FModalTestHost Modal;
		bool Allowed = true;
		int Calls = 0, Pumps = 0;
		std::string Error, Clipboard;
		auto Registration = RegisterAssetCreationWithMount({
			.Id = "test.menu-create", .Label = "Menu Asset", .DefaultName = "DefaultAsset",
			.Create = [&](const auto&, auto&) { ++Calls; return true; }}, Error,
			[&](const auto& Window, const auto& Content) { return Modal.Mount(Window, Content); });
		ASSERT_TRUE(Registration.IsValid()) << Error;
		FContentBrowserHostContext Host{.DataSubsystem = BrowserData};
		Host.CanMutateContent = [&] { return Allowed; };
		Host.RevealTools = [] { ADD_FAILURE() << "Create should not reveal Editor Tools"; };
		FContentBrowserPanel Panel({.LastDirectory = Root.generic_string()}, {}, Host, TestClipboard(Clipboard));
		Panel.TickWhenHidden();
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		auto Actions = Panel.BuildMenu();
		auto Create = std::ranges::find(Actions, "Menu Asset", &FBrowserAction::Label);
		ASSERT_NE(Create, Actions.end());
		ASSERT_TRUE(Create->Enabled);
		Modal.Native->Pump = [&] {
			Allowed = false;
			Modal.Key(Modal.App.GetActiveModalWindow()->GetNativeWindow(), ++Pumps == 1 ? EKey::Enter : EKey::Escape);
		};
		Create->Run();
		EXPECT_EQ(Pumps, 2);
		EXPECT_EQ(Calls, 0);
		EXPECT_FALSE(Modal.App.GetActiveModalWindow());
	}

	TEST_F(FContentBrowserPanelExtensionTests, RetainedActionsCancelRecheckAndCommitTemporaryNames)
	{
		const auto Directory = Testing::CreateTestFixtureDirectory("BrowserActions");
		std::ofstream(Directory / "Taken") << "data";
		const std::array Mounts{FMountPoint{.VirtualRoot = "/Actions/", .Owner = EMountOwner::Test,
			.Root = Directory, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		bool Allowed = true;
		std::string Clipboard;
		FContentBrowserHostContext Host{.DataSubsystem = BrowserData};
		Host.CanMutateContent = [&] { return Allowed; };
		FContentBrowserPanel Panel({.ViewMode = 1, .LastDirectory = Directory.generic_string()}, {}, Host, TestClipboard(Clipboard));
		auto View = Panel.CreateRetainedBrowser();
		ASSERT_TRUE(View);
		FMonaWidgetRoot Root;
		Root.SetSurface({640, 320}, 1.f);
		ASSERT_TRUE(Root.SetContent(View->Content()));
		auto Pump = [&] { View->Update(false); Root.Update(); };
		Pump();
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		Pump();
		auto List = FindBrowserResults(Root);
		ASSERT_TRUE(List);
		ASSERT_TRUE(Root.SetFocus(List));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::ContextMenu, {360, 220}}));
		Pump();
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape}));
		Pump();
		auto NewFolder = [&] {
			EXPECT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::N, 0, EKeyModFlags::Control | EKeyModFlags::Shift}));
			Pump();
			EXPECT_FALSE(FContentBrowserPanelTestAccess::RenameTarget(Panel).empty());
		};
		NewFolder();
		EXPECT_FALSE(Panel.CanChangePresenter());
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape}));
		Pump();
		EXPECT_TRUE(Panel.CanChangePresenter());
		EXPECT_TRUE(FContentBrowserPanelTestAccess::RenameTarget(Panel).empty());
		EXPECT_FALSE(std::filesystem::exists(Directory / "New Folder"));
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		Pump();
		NewFolder();
		for (char C : std::string("Chosen"))
			ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(C)}));
		Allowed = false;
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
		Pump();
		EXPECT_FALSE(std::filesystem::exists(Directory / "Chosen"));
		Allowed = true;
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
		Pump();
		ASSERT_TRUE(std::filesystem::is_directory(Directory / "Chosen"));
		EXPECT_TRUE(FContentBrowserPanelTestAccess::RenameTarget(Panel).empty());
		// In the workspace the subsystem publishes provider updates before the next browser frame.
		BrowserData->Tick(0.0f);
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		Pump();
		ASSERT_TRUE(Panel.CanExecute(EBrowserCommand::Rename));
		ASSERT_TRUE(Root.SetFocus(List));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::F2}));
		Pump();
		ASSERT_FALSE(FContentBrowserPanelTestAccess::RenameTarget(Panel).empty());
		for (char C : std::string("Renamed"))
			ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(C)}));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
		Pump();
		EXPECT_TRUE(std::filesystem::is_directory(Directory / "Renamed"));
		EXPECT_FALSE(std::filesystem::exists(Directory / "Chosen"));
	}

	TEST_F(FContentBrowserPanelExtensionTests, TreeActionsRespectMountRootsAndWakeFeatureDialogHost)
	{
		const auto Directory = Testing::CreateTestFixtureDirectory("BrowserTreeActions");
		const auto Locked = Testing::CreateTestFixtureDirectory("BrowserLocked");
		const auto Child = Directory / "Child";
		std::filesystem::create_directory(Child);
		const std::array Mounts{
			FMountPoint{.VirtualRoot = "/Writable/", .Owner = EMountOwner::Test, .Root = Directory, .bAutoScan = true, .bContentWritable = true},
			FMountPoint{.VirtualRoot = "/Locked/", .Owner = EMountOwner::Test, .Root = Locked, .bAutoScan = true, .bContentWritable = false}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		std::string Clipboard, Error;
		int Reveals = 0, Calls = 0;
		bool Allowed = true;
		FContentBrowserHostContext Host{.DataSubsystem = BrowserData};
		Host.RevealTools = [&] { ++Reveals; };
		Host.CanMutateContent = [&] { return Allowed; };
		FContentBrowserPanel Panel({.LastDirectory = Directory.generic_string()}, {}, Host, TestClipboard(Clipboard));
		Panel.TickWhenHidden();
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		auto Registration = RegisterExtension({
			.Id = "test.dialog", .Label = "Test Import", .Category = EExtensionCategory::Import,
			.Mutation = EContentMutation::MutatesContent, .IsApplicable = [](const auto&) { return true; },
			.Invoke = [&](const auto&) { ++Calls; }, .PresentHost = [](const auto&, bool) {},
			.StopHostPresentation = [](const auto&) {}}, Error);
		ASSERT_TRUE(Registration.IsValid()) << Error;
		auto Entry = [&](const std::filesystem::path& Path, std::string_view Label) -> FBrowserAction {
			for (auto& Action : Panel.BuildMenu(nullptr, Path.generic_string()))
				if (Action.Label == Label) return std::move(Action);
			ADD_FAILURE() << Label;
			return {};
		};
		const auto Imports = Panel.BuildMenu(nullptr, {}, EBrowserMenu::Import);
		EXPECT_TRUE(std::ranges::any_of(Imports, [](const auto& Action) { return Action.Label == "Test Import" && Action.Enabled; }));
		EXPECT_TRUE(std::ranges::none_of(Imports, [](const auto& Action) { return Action.Label == "New Folder"; }));
		EXPECT_FALSE(Entry(Directory, "Delete").Enabled);
		EXPECT_TRUE(Entry(Child, "Rename").Enabled);
		EXPECT_FALSE(Entry(Locked, "New Folder").Enabled);
		EXPECT_FALSE(Entry(Locked, "Test Import").Enabled);
		auto Import = Entry(Child, "Test Import");
		ASSERT_TRUE(Import.Enabled);
		Allowed = false;
		Import.Run();
		EXPECT_EQ(Reveals, 0);
		Allowed = true;
		Import.Run();
		EXPECT_EQ(Reveals, 1);
		EXPECT_EQ(Calls, 1);
		int Ticks = 0, NativeOpens = 0;
		auto Native = RegisterExtension({
			.Id = "test.native", .Label = "Native Import", .Category = EExtensionCategory::Import,
			.Mutation = EContentMutation::MutatesContent, .IsApplicable = [](const auto&) { return true; },
			.Invoke = [&](const auto&) { ++NativeOpens; }, .HostPhase = EHostPhase::Tick,
			.PresentHost = [&](const FExtensionHost& Owner, bool) { EXPECT_FALSE(Owner.IsExpired()); ++Ticks; }}, Error);
		ASSERT_TRUE(Native.IsValid()) << Error;
		Entry(Child, "Native Import").Run();
		EXPECT_EQ(NativeOpens, 1);
		Panel.DispatchHostPresenters(EHostPhase::Draw, true);
		EXPECT_EQ(Ticks, 0);
		EXPECT_EQ(Reveals, 1);
		Panel.DispatchHostPresenters(EHostPhase::Tick, true);
		EXPECT_EQ(Ticks, 1);
		Native.Reset();
		Panel.DispatchHostPresenters(EHostPhase::Tick, true);
		EXPECT_EQ(Ticks, 1);
		std::filesystem::rename(Child, Directory / "Moved");
		Import.Run();
		EXPECT_EQ(Calls, 1);
	}

	TEST_F(FContentBrowserPanelExtensionTests, MonaDestinationsKeepSelectionAndVerifyTransfers)
	{
		using Access = FContentBrowserPanelTestAccess;
		const auto Directory = Testing::CreateTestFixtureDirectory("MonaDestinations");
		const auto Target = Directory / "Target";
		std::filesystem::create_directory(Target);
		std::ofstream(Directory / "A.txt") << "data";
		const std::array Mounts{FMountPoint{.VirtualRoot = "/Destinations/", .Owner = EMountOwner::Test,
			.Root = Directory, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		FPackagePath SourcePath, CopyPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/Destinations/Original", SourcePath));
		ASSERT_TRUE(FPackagePath::TryCreate("/Destinations/Target/Original", CopyPath));
		DMaterial* Asset = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(SourcePath, Asset));
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		bool Allowed = true;
		FContentBrowserHostContext Host{.DataSubsystem = BrowserData};
		Host.CanMutateContent = [&] { return Allowed; };
		Host.ChooseMoveDirectory = [](std::string_view) -> std::optional<std::string> {
			ADD_FAILURE() << "Unexpected platform chooser";
			return {};
		};
		FContentBrowserPanel Panel({.LastDirectory = Directory.generic_string()}, {}, Host);
		auto View = Panel.CreateRetainedBrowser();
		ASSERT_TRUE(View);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({800, 360}, 1.5f));
		ASSERT_TRUE(Root.SetContent(View->Content()));
		auto Frame = [&] { View->Update(false); Root.Update(); };
		auto Pump = [&] {
			Frame();
			Access::FinishCapture(Panel);
			Frame();
			Frame();
		};
		auto Key = [&](EKey Code) {
			Root.Dispatch({EMonaInput::KeyDown, {}, Code});
			Root.Dispatch({EMonaInput::KeyUp, {}, Code});
		};
		auto Choose = [&](std::string_view Label) {
			for (int Step = 0; Step < 10; ++Step)
			{
				auto Button = std::dynamic_pointer_cast<MButton>(Root.GetFocus());
				if (Button && Button->GetCaption() == Label)
				{
					Key(EKey::Enter);
					Pump();
					return;
				}
				Key(EKey::Tab);
			}
			FAIL() << "Missing button " << Label;
		};
		auto Open = [&](std::string_view Path, std::string_view Command) {
			auto Item = Access::Select(Panel, Path);
			ASSERT_FALSE(Item.InternalItems.empty());
			auto Menu = Panel.BuildMenu(&Item);
			auto Action = std::ranges::find(Menu, Command, &FBrowserAction::Label);
			ASSERT_NE(Action, Menu.end());
			ASSERT_TRUE(Action->Enabled);
			Action->Run();
			Pump();
			ASSERT_FALSE(View->CanYield());
			auto Focus = std::dynamic_pointer_cast<MButton>(Root.GetFocus());
			ASSERT_TRUE(Focus);
			EXPECT_EQ(Focus->GetCaption(), "Cancel");
		};
		Pump();
		const auto File = "/Destinations/A.txt";
		Open(File, "Move To...");
		Choose("Target");
		Key(EKey::Escape);
		Pump();
		EXPECT_TRUE(View->CanYield());
		EXPECT_TRUE(Access::IsSelected(Panel, File));
		Open(File, "Move To...");
		Allowed = false;
		Pump();
		EXPECT_TRUE(View->CanYield());
		Allowed = true;
		Open(File, "Move To...");
		Choose("Target");
		Access::Select(Panel, Asset->GetObjectPath());
		Choose("Move");
		EXPECT_TRUE(std::filesystem::exists(Directory / "A.txt"));
		std::ofstream(Target / "A.txt") << "existing";
		Open(File, "Move To...");
		Choose("Target");
		Choose("Move");
		EXPECT_TRUE(std::filesystem::exists(Directory / "A.txt"));
		EXPECT_EQ(std::filesystem::file_size(Target / "A.txt"), 8u);
		ASSERT_TRUE(std::filesystem::remove(Target / "A.txt"));
		Open(File, "Move To...");
		Choose("Up");
		Choose("/Destinations/");
		Choose("Target");
		Choose("Up");
		Choose("Target");
		Choose("Move");
		EXPECT_TRUE(std::filesystem::exists(Target / "A.txt"));
		EXPECT_FALSE(std::filesystem::exists(Directory / "A.txt"));
		BrowserData->Tick(0.f);
		Pump();
		Open(Asset->GetObjectPath(), "Duplicate To...");
		Choose("Target");
		Choose("Cancel");
		EXPECT_EQ(nullptr, FindResidentPackage(CopyPath));
		Open(Asset->GetObjectPath(), "Duplicate To...");
		Choose("Duplicate");
		FPackagePath LocalCopy;
		ASSERT_TRUE(FPackagePath::TryCreate("/Destinations/Original1", LocalCopy));
		ASSERT_NE(nullptr, FindResidentPackage(LocalCopy));
		EXPECT_TRUE(FindResidentPackage(LocalCopy)->IsDirty());
		BrowserData->Tick(0.f);
		Pump();
		Open(Asset->GetObjectPath(), "Duplicate To...");
		Choose("Target");
		Choose("Duplicate");
		ASSERT_NE(nullptr, FindResidentPackage(CopyPath));
		EXPECT_TRUE(FindResidentPackage(CopyPath)->IsDirty());
		EXPECT_FALSE(std::filesystem::exists(Target / "Original.dasset"));
		EXPECT_TRUE(std::filesystem::exists(Directory / "Original.dasset"));
	}

	TEST_F(FContentBrowserPanelExtensionTests, MovePickerRechecksDestinationAndSelectionAfterReturn)
	{
		const auto Directory = Testing::CreateTestFixtureDirectory("BrowserMove");
		const auto Target = Directory / "Target";
		std::filesystem::create_directory(Target);
		std::ofstream(Directory / "A.txt") << "data";
		const std::array Mounts{FMountPoint{.VirtualRoot = "/MoveTest/", .Owner = EMountOwner::Test,
			.Root = Directory, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		std::string Clipboard;
		bool Allowed = true, StartPlay = true;
		FContentBrowserHostContext Host{.DataSubsystem = BrowserData};
		Host.CanMutateContent = [&] { return Allowed; };
		Host.ChooseMoveDirectory = [&](std::string_view) {
			Allowed = !StartPlay;
			return Target.generic_string();
		};
		FContentBrowserPanel Panel({.LastDirectory = Directory.generic_string()}, {}, Host, TestClipboard(Clipboard));
		Panel.TickWhenHidden();
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		FContentBrowserPanelTestAccess::SetSelection(Panel, {"/MoveTest/A.txt"});
		const auto Before = Panel.GetSelection().Selected;
		ASSERT_EQ(Before.size(), 1u);
		auto Menu = Panel.BuildMenu(&Panel.GetModel().GetItems()[1]);
		auto Move = std::ranges::find(Menu, "Move To...", &FBrowserAction::Label);
		ASSERT_NE(Move, Menu.end());
		ASSERT_TRUE(Move->Enabled);
		Move->Run();
		EXPECT_FALSE(Allowed);
		EXPECT_EQ(Before, Panel.GetSelection().Selected);
		EXPECT_TRUE(std::filesystem::exists(Directory / "A.txt"));
		Allowed = true;
		StartPlay = false;
		Move->Run();
		EXPECT_TRUE(std::filesystem::exists(Target / "A.txt"));
		EXPECT_FALSE(std::filesystem::exists(Directory / "A.txt"));
	}

	TEST_F(FContentBrowserPanelExtensionTests, RetainedGridDefersGroupClickAndMovesOnlyAfterDelivery)
	{
		const auto Directory = Testing::CreateTestFixtureDirectory("GridMove");
		const auto Target = Directory / "Target";
		std::filesystem::create_directory(Target);
		for (auto File : {"A.txt", "B.txt"}) std::ofstream(Directory / File) << "data";
		const std::array Mounts{FMountPoint{.VirtualRoot = "/GridMove/", .Owner = EMountOwner::Test,
			.Root = Directory, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		bool Allowed = true;
		FContentBrowserHostContext Host{.DataSubsystem = BrowserData};
		Host.CanMutateContent = [&] { return Allowed; };
		FContentBrowserPanel Panel({.LastDirectory = Directory.generic_string()}, {}, Host);
		auto View = Panel.CreateRetainedBrowser();
		ASSERT_TRUE(View);
		FMonaWidgetRoot Root;
		Root.SetSurface({800, 360}, 1.f);
		ASSERT_TRUE(Root.SetContent(View->Content()));
		auto Pump = [&] { View->Update(false); Root.Update(); };
		Pump();
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		Pump();
		Pump();
		auto Grid = std::dynamic_pointer_cast<MBrowserGrid>(FindBrowserResults(Root));
		ASSERT_TRUE(Grid);
		ASSERT_GE(Grid->GetColumns(), 3u);
		ASSERT_TRUE(Panel.GetModel().GetItems()[0].IsFolder());
		// The folder fills a tile at every zoom without magnifying toolbar artwork.
		for (float Scale : {1.f, 1.25f, 1.5f, 2.f})
		{
			FMonaWidgetRoot Preview;
			const auto Tile = FBrowserTileLayout::Fit(160, 0, FMonaStyleSet::Resolve(nullptr));
			Preview.SetSurface({Tile.ColumnWidth(), Tile.RowHeight()}, Scale);
			auto Card = std::make_shared<MBrowserCard>(std::weak_ptr<MWidget>{}, Tile);
			Card->Bind(&Panel.GetModel().GetItems()[0]);
			ASSERT_TRUE(Preview.SetContent(Card));
			auto Paint = Preview.Update();
			ASSERT_TRUE(Paint);
			EXPECT_TRUE(std::ranges::none_of(*Paint, [](const auto& Element) { return bool(Element.Artwork); }));
			EXPECT_TRUE(std::ranges::any_of(*Paint, [](const auto& Element) {
				return Element.Shape.Radius > 0 && Element.Bounds.Max.x - Element.Bounds.Min.x > 100
					&& Element.Bounds.Max.y - Element.Bounds.Min.y < 100;
			}));
		}
		Panel.SelectItem(1, false, false);
		Panel.SelectItem(2, true, false);
		Pump();
		FMonaStyles Styles;
		constexpr uint32 Active = 0xff225577, Inactive = 0xff112233;
		Styles.TableRow.Active = FMonaBrush::Solid(Active);
		Styles.TableRow.Inactive = FMonaBrush::Solid(Inactive);
		Root.SetStyleSet(FMonaStyleSet::Create(Styles));
		ASSERT_TRUE(Root.SetFocus(Grid));
		Pump();
		// The folder tree uses the same selection brushes outside the grid.
		auto Cards = [&](uint32 Color) {
			const auto Clip = Grid->GetArrangedGeometry().Clip;
			return std::ranges::count_if(*Root.GetSnapshot(), [&](const FMonaDrawElement& Box) {
				return Box.Color == Color && Clip.Contains((Box.Bounds.Min + Box.Bounds.Max) * .5f);
			});
		};
		EXPECT_EQ(Cards(Active), 2);
		EXPECT_EQ(Cards(Inactive), 0);
		ASSERT_TRUE(Root.SetFocus(nullptr));
		Pump();
		EXPECT_EQ(Cards(Active), 0);
		EXPECT_EQ(Cards(Inactive), 2);
		EXPECT_EQ(Panel.GetSelection().Selected.size(), 2u);
		const auto Min = Grid->GetArrangedGeometry().Clip.Min;
		const auto Folder = Min + FVector2f(20, 20);
		const auto File = Folder + FVector2f(Grid->Tile.ColumnWidth(), 0);
		ASSERT_EQ(Grid->Hit(File).Value, 2u);
		auto Begin = [&] {
			ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, File}));
			ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, Folder}));
			ASSERT_TRUE(View->HasActiveDrag());
			ASSERT_EQ(Panel.GetSelection().Selected.size(), 2u);
		};
		ASSERT_NO_FATAL_FAILURE(Begin());
		Root.CancelDragDrop();
		Pump();
		EXPECT_FALSE(View->HasActiveDrag());
		EXPECT_TRUE(std::filesystem::is_empty(Target));
		ASSERT_NO_FATAL_FAILURE(Begin());
		Root.Dispatch({EMonaInput::Up, Folder});
		Allowed = false;
		Pump();
		EXPECT_TRUE(std::filesystem::is_empty(Target));
		Allowed = true;
		ASSERT_NO_FATAL_FAILURE(Begin());
		Root.Dispatch({EMonaInput::Up, Folder});
		EXPECT_TRUE(std::filesystem::is_empty(Target));
		Pump();
		for (auto Name : {"A.txt", "B.txt"})
		{
			EXPECT_TRUE(std::filesystem::exists(Target / Name));
			EXPECT_FALSE(std::filesystem::exists(Directory / Name));
		}
	}

	TEST_F(FContentBrowserPanelExtensionTests, RetainedGridReflowsScrollsAndReleasesDemand)
	{
		const auto Directory = Testing::CreateTestFixtureDirectory("BrowserGrid");
		// Leave a partial last row so Down from the preceding row must clamp.
		constexpr size_t Count = 127;
		for (size_t I = 0; I < Count; ++I) std::ofstream(Directory / std::format("Tile{:03}.png", I)) << "invalid";
		const std::array Mounts{FMountPoint{.VirtualRoot = "/Grid/", .Owner = EMountOwner::Test,
			.Root = Directory, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		FContentBrowserPanel Panel({.LastDirectory = Directory.generic_string()}, [](const auto&) { return true; }, {.DataSubsystem = BrowserData});
		auto View = Panel.CreateRetainedBrowser();
		ASSERT_TRUE(View);
		FMonaWidgetRoot Root;
		Root.SetSurface({640, 320}, 1.f);
		ASSERT_TRUE(Root.SetContent(View->Content()));
		auto Frame = [&] { View->Update(false); Root.Update(); };
		Frame();
		using Access = FContentBrowserPanelTestAccess;
		Access::FinishCapture(Panel);
		const auto Items = Panel.GetModel().GetItems();
		ASSERT_EQ(Items.size(), Count);
		auto Demand = [&] {
			return std::ranges::count_if(Items, [&](const auto& Item) {
				return Access::References(Panel).Find(Item.GetItemKey()).State != EAssetThumbnailState::None;
			});
		};
		Frame();
		Frame();
		auto Grid = std::dynamic_pointer_cast<MBrowserGrid>(FindBrowserResults(Root));
		ASSERT_TRUE(Grid);
		const auto Columns = Grid->GetColumns();
		ASSERT_GT(Columns, 1u);
		EXPECT_EQ(Demand(), (Grid->GetRealizedRows().size() + 2) * Columns);
		ASSERT_TRUE(Root.SetFocus(Grid));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Home}));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Right, 0, EKeyModFlags::Shift}));
		EXPECT_EQ(Panel.GetSelection().Selected.size(), 2u);
		EXPECT_FALSE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Space, 0, EKeyModFlags::Control}));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::End}));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Up}));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Right}));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Down}));
		Frame();
		Frame();
		ASSERT_TRUE(Panel.GetSelection().Selected.contains(Items[Count - 1].GetItemKey()));
		EXPECT_TRUE(Grid->GetVisibleRow(int32((Count - 1) / Columns)));
		EXPECT_EQ(Access::References(Panel).Find(Items[0].GetItemKey()).State, EAssetThumbnailState::None);
		Access::References(Panel).ApplyContentChanges({.bFullRefresh = true});
		EXPECT_EQ(Demand(), 0);
		Frame();
		EXPECT_GT(Demand(), 0);
		for (int I = 0; I < 20; ++I)
		{
			Grid->SetScrollOffset(float((I * 937) % 3100));
			Frame();
			Frame();
			EXPECT_LE(Grid->GetRealizedRows().size(), 4u);
			EXPECT_LE(Demand(), (Grid->GetRealizedRows().size() + 4) * Columns);
		}
		const auto Anchor = size_t(Grid->GetOffset() / Grid->GetLineHeight()) * Columns;
		Root.SetSurface({440, 320}, 1.5f);
		Frame();
		Frame();
		EXPECT_LT(Grid->GetColumns(), Columns);
		EXPECT_EQ(size_t(Grid->GetOffset() / Grid->GetLineHeight()), Anchor / Grid->GetColumns());
		EXPECT_TRUE(Panel.GetSelection().Selected.contains(Items[Count - 1].GetItemKey()));
		const auto BeforeZoom = Grid->FirstVisibleKey();
		auto Settings = Panel.CurrentSettings();
		Settings.IconSize = 151;
		ASSERT_TRUE(Panel.ApplyPreferences(Settings));
		Frame();
		Frame();
		ASSERT_FALSE(Grid->IsMounted());
		Grid = std::dynamic_pointer_cast<MBrowserGrid>(FindBrowserResults(Root));
		ASSERT_TRUE(Grid);
		EXPECT_EQ(Grid->FirstVisibleKey(), BeforeZoom);
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Left}));
		EXPECT_TRUE(Panel.GetSelection().Selected.contains(Items[Count - 2].GetItemKey()));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Right}));
		Settings.ViewMode = 1;
		ASSERT_TRUE(Panel.ApplyPreferences(Settings));
		Frame();
		EXPECT_EQ(Demand(), 0);
		EXPECT_TRUE(Panel.GetSelection().Selected.contains(Items[Count - 1].GetItemKey()));
		Settings.ViewMode = 0;
		ASSERT_TRUE(Panel.ApplyPreferences(Settings));
		Frame();
		Frame();
		EXPECT_GT(Demand(), 0);
		Panel.SetFilter(EContentBrowserTypeFilter::Levels);
		Frame();
		EXPECT_EQ(Demand(), 0);
		Panel.SetFilter(EContentBrowserTypeFilter::All);
		Frame();
		Frame();
		EXPECT_GT(Demand(), 0);
		ASSERT_TRUE(Root.SetContent(nullptr));
		View->Update(false);
		EXPECT_EQ(Demand(), 0);
		ASSERT_TRUE(Root.SetContent(View->Content()));
		Frame();
		Frame();
		Frame();
		EXPECT_GT(Demand(), 0);
		View.reset();
		EXPECT_EQ(Demand(), 0);
	}

	TEST_F(FContentBrowserPanelExtensionTests, ReboundCardRevokesEarlierPaintAndPreservesAspect)
	{
		auto* Probe = AddProbe("/BrowserPreview/");
		ASSERT_TRUE(Probe);
		FContentBrowserPanel Panel({}, {}, {.DataSubsystem = BrowserData});
		ASSERT_TRUE(Panel.NavigateToPhysical("/BrowserPreview/"));
		Panel.TickWhenHidden();
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		const auto Items = Panel.GetModel().GetItems();
		ASSERT_EQ(Items.size(), 1u);
		const auto Tile = FBrowserTileLayout::Fit(88, 0, FMonaStyleSet::Resolve(nullptr));
		auto Card = std::make_shared<MBrowserCard>(std::weak_ptr<MWidget>{}, Tile);
		Card->Bind(&Items[0]);
		ASSERT_TRUE(Card->GetToolTip());
		EXPECT_EQ(Card->GetToolTip()->Text, Items[0].GetItemName());
		FMonaWidgetRoot Root;
		Root.SetSurface({160, Tile.RowHeight()}, 1.f);
		ASSERT_TRUE(Root.SetContent(Card));
		class FTestTexture final : public FRHITexture { public: ~FTestTexture() override = default; };
		FTextureRHIRef A = new FTestTexture();
		FTextureRHIRef B = new FTestTexture();
		Card->Present({{EAssetThumbnailState::Ready, A, 128, 64}}, false, false);
		auto Paint = Root.Update();
		ASSERT_TRUE(Paint);
		auto Image = std::ranges::find_if(*Paint, [](const auto& Box) { return Box.Image.has_value(); });
		ASSERT_NE(Image, Paint->end());
		const auto Size = Image->Bounds.Max - Image->Bounds.Min;
		EXPECT_FLOAT_EQ(Size.x, Size.y * 2);
		ASSERT_FALSE(Image->Image->expired());
		EXPECT_EQ(Image->Image->lock()->GetDisplayTexture(), A);
		Card->Present({{EAssetThumbnailState::Ready, B, 64, 128}}, false, false);
		EXPECT_TRUE(Image->Image->expired());
		auto Updated = Root.Update();
		auto Replacement = std::ranges::find_if(*Updated, [](const auto& Box) { return Box.Image.has_value(); });
		ASSERT_NE(Replacement, Updated->end());
		EXPECT_EQ(Replacement->Image->lock()->GetDisplayTexture(), B);
		Card->Bind(nullptr);
		EXPECT_FALSE(Card->GetToolTip());
		EXPECT_TRUE(Replacement->Image->expired());
		EXPECT_TRUE(std::ranges::none_of(*Root.Update(), [](const auto& Box) { return Box.Image.has_value(); }));
	}

	TEST_F(FContentBrowserPanelExtensionTests, RetainedRangeSelectionSurvivesReorderAndFilteringKeepsFolders)
	{
		const auto Directory = Testing::CreateTestFixtureDirectory("BrowserRange");
		std::filesystem::create_directory(Directory / "Child");
		for (int I = 0; I < 48; ++I) std::ofstream(Directory / std::format("Item{}.note", I)) << "data";
		const std::array Mounts{FMountPoint{.VirtualRoot = "/Range/", .Owner = EMountOwner::Test,
			.Root = Directory, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		FContentBrowserPanel Panel({.ViewMode = 1, .LastDirectory = Directory.generic_string()}, {}, {.DataSubsystem = BrowserData});
		auto View = Panel.CreateRetainedBrowser();
		ASSERT_TRUE(View);
		FMonaWidgetRoot Root;
		Root.SetSurface({640, 320}, 1.f);
		ASSERT_TRUE(Root.SetContent(View->Content()));
		View->Update(false);
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		View->Update(false);
		Root.Update();
		auto List = FindBrowserResults(Root);
		ASSERT_TRUE(List);
		ASSERT_EQ(Panel.GetModel().GetItems().size(), 49u);
		ASSERT_TRUE(Root.SetFocus(List));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::End}));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Up, 0, EKeyModFlags::Shift}));
		const auto Selected = Panel.GetSelection().Selected;
		ASSERT_EQ(Selected.size(), 2u);
		Root.Update();
		ASSERT_TRUE(List->GetVisibleRow(47));
		EXPECT_LT(List->GetRealizedRows().size(), Panel.GetModel().GetItems().size());
		Panel.SetSort(EContentBrowserSortColumn::Name, false);
		View->Update(false);
		Root.Update();
		EXPECT_EQ(Panel.GetSelection().Selected, Selected);
		EXPECT_EQ(List->GetSelectedItems().size(), 2u);
		Panel.SetFilter(EContentBrowserTypeFilter::Textures);
		View->Update(false);
		Root.Update();
		ASSERT_EQ(Panel.GetModel().GetItems().size(), 1u);
		EXPECT_TRUE(Panel.GetModel().GetItems()[0].IsFolder());
		EXPECT_TRUE(Panel.GetSelection().Selected.empty());
	}

	TEST_F(FContentBrowserPanelExtensionTests, DoubleClickNavigatesFoldersWithoutAddingDuplicateHistory)
	{
		const auto Directory = Testing::CreateTestFixtureDirectory("BrowserFolderActivation");
		std::filesystem::create_directory(Directory / "Child");
		const std::array Mounts{FMountPoint{.VirtualRoot = "/FolderActivation/", .Owner = EMountOwner::Test,
			.Root = Directory, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		for (uint8 Mode : {0, 1})
		{
			SCOPED_TRACE(Mode);
			FContentBrowserPanel Panel({.ViewMode = Mode, .LastDirectory = Directory.generic_string()}, {}, {.DataSubsystem = BrowserData});
			auto View = Panel.CreateRetainedBrowser();
			FMonaWidgetRoot Root;
			Root.SetSurface({800, 460}, 1.f);
			ASSERT_TRUE(Root.SetContent(View->Content()));
			View->Update(false);
			FContentBrowserPanelTestAccess::FinishCapture(Panel);
			View->Update(false);
			Root.Update();
			auto List = FindBrowserResults(Root);
			ASSERT_TRUE(List && List->GetVisibleRow(0));
			const auto Point = List->GetVisibleRow(0)->GetArrangedGeometry().Clip.Min + FVector2f(20, 12);
			const auto Before = Panel.GetModel().GetHistoryIndex();
			for (double Time : {1., 1.1})
			{
				ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Point}, Time));
				ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, Point}, Time));
			}
			EXPECT_EQ(Panel.GetModel().GetCurrentVirtualPath(), "/FolderActivation/Child/");
			EXPECT_EQ(Panel.GetModel().GetHistoryIndex(), Before + 1);
		}
	}

	TEST_F(FContentBrowserPanelExtensionTests, GridAndListDoubleClickOpenOnlyTheSamePublishedItem)
	{
		auto* Probe = AddProbe("/Activation/");
		ASSERT_TRUE(Probe);
		Probe->Paths = {"/Activation/A.note", "/Activation/B.note"};
		for (uint8 Mode : {0, 1})
		{
			SCOPED_TRACE(Mode);
			Probe->Opens = 0;
			FContentBrowserPanel Panel({.ViewMode = Mode}, {}, {.DataSubsystem = BrowserData});
			ASSERT_TRUE(Panel.NavigateToPhysical("/Activation/"));
			auto View = Panel.CreateRetainedBrowser();
			FMonaWidgetRoot Root;
			Root.SetSurface({800, 460}, 1.f);
			ASSERT_TRUE(Root.SetContent(View->Content()));
			auto Update = [&] { View->Update(false); Root.Update(); };
			Update();
			FContentBrowserPanelTestAccess::FinishCapture(Panel);
			Update();
			Update();
			ASSERT_EQ(Panel.GetModel().GetItems().size(), 2u);
			auto List = FindBrowserResults(Root);
			ASSERT_TRUE(List && List->GetVisibleRow(0));
			// Exercise the type caption as part of the same clickable card.
			const auto Point = List->GetVisibleRow(0)->GetArrangedGeometry().Clip.Min
				+ FVector2f(20, Mode == 0 ? List->GetLineHeight() - 16 : 12);
			if (Mode == 0)
			{
				const auto Caption = std::dynamic_pointer_cast<MEllipsisLabel>(Root.Pick(Point));
				ASSERT_TRUE(Caption);
				EXPECT_EQ(Caption->GetText(), ContentBrowserQuery::TypeLabel(Panel.GetModel().GetItems()[0]));
			}
			auto Click = [&](double Time, EKeyModFlags Mods = EKeyModFlags::None) {
				EXPECT_TRUE(Root.Dispatch({.Type = EMonaInput::Down, .Position = Point, .Mods = Mods}, Time));
				Update();
				EXPECT_TRUE(Root.Dispatch({EMonaInput::Up, Point}, Time));
				Update();
			};
			Click(1);
			EXPECT_EQ(Probe->Opens, 0);
			Click(1.1);
			EXPECT_EQ(Probe->Opens, 1);
			EXPECT_EQ(Probe->OpenedPath, Probe->Paths[0]);
			Click(1.2);
			Panel.SetSort(EContentBrowserSortColumn::Name, false);
			Update();
			ASSERT_EQ(Panel.GetModel().GetItems()[0].GetVirtualPath(), Probe->Paths[1]);
			Click(1.3);
			EXPECT_EQ(Probe->Opens, 1);
			Click(2);
			Click(2.1, EKeyModFlags::Control);
			Click(3);
			Probe->AllowOpen = false;
			Click(3.1);
			Probe->AllowOpen = true;
			EXPECT_EQ(Probe->Opens, 1);
			Click(4);
			Root.Dispatch({EMonaInput::Down, Point}, 4.1);
			Root.Dispatch({EMonaInput::Move, Point + FVector2f(14, 0)});
			Root.Dispatch({EMonaInput::Up, Point});
			EXPECT_EQ(Probe->Opens, 1);
			Click(4.5);
			Panel.ClearSelection();
			Click(4.6);
			EXPECT_EQ(Probe->Opens, 1);
			Click(6);
			Click(6.1);
			EXPECT_EQ(Probe->Opens, 2);
			EXPECT_EQ(Probe->OpenedPath, Probe->Paths[1]);
		}
	}

	TEST_F(FContentBrowserPanelExtensionTests, ShallowGridKeepsNameVisibleAndRestoresPreferredZoom)
	{
		auto* Probe = AddProbe("/BrowserPilot/");
		ASSERT_TRUE(Probe);
		FContentBrowserPanel Panel({.IconSize = 120}, {}, {.DataSubsystem = BrowserData});
		ASSERT_TRUE(Panel.NavigateToPhysical("/BrowserPilot/"));
		auto View = Panel.CreateRetainedBrowser();
		FMonaWidgetRoot Root;
		Root.SetSurface({800, 160}, 1.f);
		ASSERT_TRUE(Root.SetContent(View->Content()));
		auto Frame = [&] { View->Update(false); Root.Update(); };
		Frame();
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		Frame();
		Frame();
		auto Grid = std::dynamic_pointer_cast<MBrowserGrid>(FindBrowserResults(Root));
		ASSERT_TRUE(Grid);
		auto FindTool = [&](std::string_view Label, float Y = 10) -> std::shared_ptr<MEditorTool> {
			for (float X = 4; X < 800; X += 6)
				for (auto Widget = Root.Pick({X, Y}); Widget; Widget = Widget->GetParent())
					if (auto Button = std::dynamic_pointer_cast<MEditorTool>(Widget); Button && Button->GetName() == FName(Label))
						return Button;
			return {};
		};
		auto HasIcon = [&](EEditorIcon Id) {
			auto Pixels = EditorIcon(Id).IconSource->Resolve(1);
			return std::ranges::any_of(*Root.GetSnapshot(), [&](const auto& Element) { return Element.Artwork == Pixels; });
		};
		for (auto Id : {EEditorIcon::Back, EEditorIcon::Forward, EEditorIcon::Grid, EEditorIcon::List,
			EEditorIcon::Import, EEditorIcon::Open, EEditorIcon::More, EEditorIcon::Info})
			EXPECT_TRUE(HasIcon(Id)) << int(Id);
		EXPECT_TRUE(FindTool("Import"));
		auto GridButton = FindTool("Grid");
		ASSERT_TRUE(GridButton);
		ASSERT_TRUE(GridButton->GetToolTip());
		EXPECT_EQ(GridButton->GetToolTip()->Text, "Grid");
		EXPECT_TRUE(FindTool("List"));
		EXPECT_FALSE(FindTool("Larger thumbnails", 150));
		ASSERT_TRUE(Grid->Tile.Compact);
		ASSERT_TRUE(Grid->GetVisibleRow(0));
		EXPECT_LE(Grid->GetLineHeight(), Grid->GetArrangedGeometry().GetLocalSize().y);
		const auto Point = Grid->GetVisibleRow(0)->GetArrangedGeometry().Clip.Min + FVector2f(72, 14);
		auto Name = std::dynamic_pointer_cast<MEllipsisLabel>(Root.Pick(Point));
		ASSERT_TRUE(Name);
		EXPECT_EQ(Name->GetText(), Panel.GetModel().GetItems()[0].GetItemName());
		ASSERT_TRUE(Root.SetFocus(Grid));
		Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Down});
		Root.SetSurface({800, 420}, 1.f);
		Frame();
		Frame();
		Grid = std::dynamic_pointer_cast<MBrowserGrid>(FindBrowserResults(Root));
		ASSERT_TRUE(Grid);
		EXPECT_FALSE(Grid->Tile.Compact);
		EXPECT_TRUE(FindTool("Larger thumbnails", 410));
		EXPECT_TRUE(HasIcon(EEditorIcon::ZoomIn));
		EXPECT_TRUE(HasIcon(EEditorIcon::ZoomOut));
		EXPECT_EQ(Grid->Tile.IconSize, 120.f);
		EXPECT_TRUE(Grid->HasFocus());
		EXPECT_EQ(Panel.GetSelection().Selected.size(), 1u);

		auto SwitchTo = [&](const char* Label) {
			auto Tool = FindTool(Label);
			ASSERT_TRUE(Tool);
			const auto Bounds = Tool->GetArrangedGeometry().Clip;
			const auto Center = (Bounds.Min + Bounds.Max) * .5f;
			ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Center}));
			ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, Center}));
			Frame();
			Frame();
		};
		SwitchTo("List");
		EXPECT_FALSE(Grid->IsMounted());
		EXPECT_TRUE(HasIcon(EEditorIcon::File));
		auto List = FindBrowserResults(Root);
		ASSERT_TRUE(List);
		auto Table = std::dynamic_pointer_cast<MTableView>(List->GetParent());
		ASSERT_TRUE(Table && Table->GetHeaderRow());
		auto Header = Table->GetHeaderRow();
		EXPECT_EQ(Header->GetSortedColumn(), FName("Name"));
		EXPECT_EQ(Header->GetSortMode(), EMonaColumnSort::Ascending);
		auto Row = std::dynamic_pointer_cast<MMultiColumnTableRow>(List->GetVisibleRow(0));
		ASSERT_TRUE(Row);
		auto Size = std::dynamic_pointer_cast<MEllipsisLabel>(Row->GetWidgetForColumn("Size"));
		ASSERT_TRUE(Size);
		EXPECT_EQ(Size->GetText(), "—");
		ASSERT_TRUE(Header->SetColumnWidth("Type", 180));
		Panel.SetSort(EContentBrowserSortColumn::Size, false);
		Root.SetSurface({360, 320}, 1.f);
		Frame();
		Frame();
		EXPECT_FALSE(Header->GetColumns()[1].bVisible);
		EXPECT_FALSE(Header->GetColumns()[2].bVisible);
		EXPECT_EQ(Header->GetSortedColumn(), FName("Size"));
		EXPECT_EQ(Header->GetSortMode(), EMonaColumnSort::Descending);
		Root.SetSurface({800, 420}, 1.f);
		Frame();
		Frame();
		EXPECT_TRUE(Header->GetColumns()[2].bVisible);
		SwitchTo("Grid");
		SwitchTo("List");
		EXPECT_EQ(Table->GetHeaderRow()->GetColumns()[1].Width, 180);
		SwitchTo("Grid");
		EXPECT_TRUE(std::dynamic_pointer_cast<MBrowserGrid>(FindBrowserResults(Root)));
		EXPECT_EQ(Panel.GetSelection().Selected.size(), 1u);
	}

	TEST_F(FContentBrowserPanelExtensionTests, RetainedSearchKeyboardOpenAndCompactRemount)
	{
		auto* Probe = AddProbe("/BrowserPilot/");
		ASSERT_NE(Probe, nullptr);
		FContentBrowserPanel Panel({.ViewMode = 1}, {}, {.DataSubsystem = BrowserData});
		ASSERT_TRUE(Panel.NavigateToPhysical("/BrowserPilot/"));
		auto View = Panel.CreateRetainedBrowser();
		ASSERT_TRUE(View);
		FMonaWidgetRoot Root;
		Root.SetSurface({640, 320}, 1.f);
		ASSERT_TRUE(Root.SetContent(View->Content()));
		View->Update(true);
		Root.Update();
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		View->Update(false);
		Root.Update();
		ASSERT_TRUE(std::dynamic_pointer_cast<MEditableText>(Root.GetFocus()));
		// An unchanged search yields Escape to the containing drawer.
		EXPECT_FALSE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Escape}));
		ASSERT_EQ(Panel.GetModel().GetItems().size(), 1u);
		auto List = FindBrowserResults(Root);
		ASSERT_TRUE(List);
		ASSERT_TRUE(List->GetVisibleRow(0));
		ASSERT_TRUE(Root.SetFocus(List));
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Down}));
		ASSERT_EQ(Panel.GetSelection().Selected.size(), 1u);
		EXPECT_FALSE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Space, 0, EKeyModFlags::Control}));
		EXPECT_EQ(Panel.GetSelection().Selected.size(), 1u);
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Enter}));
		Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Enter, .bRepeat = true});
		EXPECT_EQ(Probe->Opens, 1);
		ASSERT_TRUE(Root.SetContent(nullptr));
		Panel.SetSearch("absent");
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		ASSERT_TRUE(Root.SetContent(View->Content()));
		Root.SetSurface({360, 180}, 1.f);
		View->Update(true);
		Root.Update();
		EXPECT_TRUE(Panel.GetModel().GetItems().empty());
		EXPECT_TRUE(std::dynamic_pointer_cast<MEditableText>(Root.GetFocus()));
		EXPECT_GT(List->GetArrangedGeometry().GetLocalSize().y, 0.f);
		EXPECT_TRUE(List->GetRealizedRows().empty());

		Panel.SetFilter(EContentBrowserTypeFilter::Levels);
		View->Update(false);
		Root.Update();
		std::shared_ptr<MWidget> Clear;
		for (float X = 4; X < 360 && !Clear; X += 6)
			for (auto Node = Root.Pick({X, 54}); Node; Node = Node->GetParent())
				if (Node->GetName() == FName("Clear search and filters")) Clear = Node;
		ASSERT_TRUE(Clear);
		ASSERT_TRUE(Root.SetFocus(Clear));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		View->Update(false);
		Root.Update();
		EXPECT_TRUE(Panel.GetModel().GetSearch().empty());
		EXPECT_EQ(Panel.GetModel().GetTypeFilter(), EContentBrowserTypeFilter::All);
		EXPECT_EQ(Panel.GetModel().GetItems().size(), 1u);
		EXPECT_TRUE(std::dynamic_pointer_cast<MEditableText>(Root.GetFocus()));
	}

	TEST_F(FContentBrowserPanelExtensionTests, HeldEnterOpensOnceAfterHiddenTick)
	{
		auto* Probe = AddProbe("/BrowserShortcut/");
		ASSERT_NE(Probe, nullptr);
		FPanelUI Context;
		FContentBrowserPanel Panel({}, {}, {.DataSubsystem = BrowserData});
		ASSERT_TRUE(Panel.NavigateToPhysical("/BrowserShortcut/"));
		auto Draw = [&] {
			ImGui::NewFrame();
			ImGui::SetNextWindowFocus();
			ImGui::SetNextWindowSize(ImVec2(1100, 800));
			ImGui::Begin("Browser shortcut");
			Panel.DrawContents(false);
			ImGui::End();
			ImGui::EndFrame();
		};
		Draw();
		Panel.TickWhenHidden();
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		Panel.SelectItem(0, false, false);
		ASSERT_TRUE(Panel.CanExecute(EBrowserCommand::Open));
		EXPECT_FALSE(Panel.CanExecute(EBrowserCommand::Duplicate));
		Draw();
		ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, true);
		for (int Frame = 0; Frame < 30; ++Frame) Draw();
		ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, false);
		Draw();
		EXPECT_EQ(Probe->Opens, 1);
	}

	static auto WithMixedCatalog(auto Run) -> void
	{
		const auto Root = Testing::CreateTestFixtureDirectory("BrowserReplay");
		std::filesystem::create_directories(Root / "ReadOnly");
		std::filesystem::create_directories(Root / "Mixed/Nested/Leaf");
		const std::array Mounts{
			FMountPoint{.VirtualRoot = "/Replay/", .Owner = EMountOwner::Test, .Root = Root / "Mixed", .bAutoScan = true, .bContentWritable = true},
			FMountPoint{.VirtualRoot = "/Reference/", .Owner = EMountOwner::Test, .Root = Root / "ReadOnly", .bAutoScan = true, .bContentWritable = false}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/Replay/Pair", Path));
		auto* Package = CreatePackage(Path);
		auto* First = NewObject<DObject>(Package, "First");
		NewObject<DObject>(Package, "Second");
		NewObject<DAssetRedirector>(Package, "Alias")->SetDestinationObject(First);
		ASSERT_TRUE(SavePackage(Package));
		std::ofstream(Root / "ReadOnly/Reference.note") << "reference";
		// One uncompressed 24-bit TGA pixel.
		const unsigned char Pixel[] = {0,0,2,0,0,0,0,0,0,0,0,0,1,0,1,0,24,0,0,128,255};
		// The CPU-only host has no render queue for source-image uploads.
		std::ofstream(Root / "Mixed/Nested/Leaf/Preview.tga", std::ios::binary).write(reinterpret_cast<const char*>(Pixel), sizeof(Pixel));
		int Created = 0;
		for (int Files : {64, 2048})
		{
			while (Created < Files)
				std::ofstream(Root / "Mixed" / ("Sample" + std::to_string(Created++) + ".note")) << "test";
			ASSERT_NO_FATAL_FAILURE(Run(Root, Files));
		}
	}

	TEST_F(FContentBrowserPanelExtensionTests, ReplayMixedCatalog)
	{
		const char* Output = std::getenv("DURIN_BROWSER_REPLAY");
		if (!Output || !*Output) GTEST_SKIP() << "Set DURIN_BROWSER_REPLAY to a diagnostic CSV path";
		std::ofstream Report(Output);
		ASSERT_TRUE(Report);
		Report << "files,phase,items,wall_us,vertices,scroll,height,columns,row_height\n";
		FPanelUI Context;
		auto* UI = Context.UI;
		using Access = FContentBrowserPanelTestAccess;
		WithMixedCatalog([&](const std::filesystem::path& Root, int Files) {
			FContentBrowserPanel Panel({.LastDirectory = (Root / "Mixed").generic_string()}, {}, {.DataSubsystem = BrowserData});
			ImGuiWindow* Grid = nullptr;
			float RowHeight = 0;
			auto Frame = [&](const char* Phase, auto Action, bool Hidden = false) {
				ImGui::NewFrame();
				RowHeight = ContentBrowserItemView::FGridMetrics::FromPreviewExtent(FPresentationSettings::DefaultIconSize).RowHeight;
				ImGui::SetNextWindowSize(ImVec2(1100, 800));
				ImGui::Begin("Browser replay");
				const auto Start = std::chrono::steady_clock::now();
				Action();
				if (Hidden) Panel.TickWhenHidden();
				else Panel.DrawContents(true);
				const auto Elapsed = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - Start);
				ImGui::End();
				ImGui::Render();
				int Columns = 0;
				for (int i = 0; i < UI->Tables.GetMapSize(); ++i)
					if (auto* Table = UI->Tables.TryGetMapData(i); Table && Table->LastFrameActive == UI->FrameCount
						&& Table->ID == Table->OuterWindow->GetID("ContentBrowserGrid"))
					{
						Grid = Table->InnerWindow;
						Columns = Table->ColumnsCount;
					}
				Report << Files << ',' << Phase << ',' << Access::Count(Panel) << ',' << Elapsed.count() << ','
					<< ImGui::GetDrawData()->TotalVtxCount << ',' << (Grid ? Grid->Scroll.y : 0) << ','
					<< (Grid ? Grid->InnerRect.GetHeight() : 0) << ',' << Columns << ',' << RowHeight << '\n';
			};
			auto Idle = [] {};
			Frame("open", Idle);
			Access::FinishCapture(Panel);
			for (int i = 0; i < 10; ++i) Frame("idle", Idle);
			ASSERT_EQ(Access::Count(Panel), Files + 3);
			ASSERT_NE(Grid, nullptr);
			for (int i = 1; i <= 30; ++i)
			{
				ImGui::SetScrollY(Grid, std::min(Grid->ScrollMax.y / 30, RowHeight) * i);
				Frame("scroll", Idle);
			}
			EXPECT_GT(Grid->Scroll.y, 0);
			Frame("range", [&] { EXPECT_EQ(Access::SelectRange(Panel), 16); });
			Frame("search", [&] { Access::Search(Panel, "Sample1"); });
			Access::FinishCapture(Panel);
			Frame("results", Idle);
			EXPECT_EQ(Access::Count(Panel), Files == 64 ? 11 : 1111);
			Access::Search(Panel, "Preview.tga");
			Access::FinishCapture(Panel);
			EXPECT_TRUE(Access::HasVisibleItem(Panel, (Root / "Mixed/Nested/Leaf/Preview.tga").generic_string()));
			Frame("clear", [&] { Access::Search(Panel, ""); });
			Access::FinishCapture(Panel);
			Frame("restored", Idle);
			EXPECT_EQ(Access::Count(Panel), Files + 3);
			Frame("refresh", [&] { Access::Refresh(Panel); });
			Frame("navigate", [&] { EXPECT_TRUE(Access::Navigate(Panel, (Root / "ReadOnly").generic_string())); });
			Access::FinishCapture(Panel);
			EXPECT_EQ(Access::Count(Panel), 1);
			Frame("return", [&] { EXPECT_TRUE(Access::Navigate(Panel, (Root / "Mixed").generic_string())); });
			Access::FinishCapture(Panel);
			Frame("hidden", Idle, true);
			Frame("reopen", Idle);
			EXPECT_EQ(Access::Count(Panel), Files + 3);
		});
		ASSERT_TRUE(Report.flush());
	}

	TEST_F(FContentBrowserPanelExtensionTests, QualifyBrowserHosts)
	{
		const char* Output = std::getenv("DURIN_BROWSER_QUALIFICATION");
		if (!Output || !*Output) GTEST_SKIP() << "Set DURIN_BROWSER_QUALIFICATION to a diagnostic CSV path";
		if (const char* Baseline = std::getenv("DURIN_BROWSER_REPLAY")) ASSERT_STRNE(Output, Baseline);
		std::ofstream Report(Output);
		ASSERT_TRUE(Report);
		WithMixedCatalog([&](const std::filesystem::path& Root, int Files) {
			FPanelUI Context;
			CompareBrowserHosts(Report, BrowserData, Root, Files, FContentBrowserPanelTestAccess::FinishCapture);
		});
		ASSERT_TRUE(Report.flush());
	}

	TEST_F(FContentBrowserPanelExtensionTests, PreferenceSaveFailureLeavesActivePresentationUnchanged)
	{
		bool bAllowSave = false;
		FPresentationSettings Saved;
		FContentBrowserPanel Panel({}, [&](const FPresentationSettings& Settings) {
			if (!bAllowSave) return false;
			Saved = Settings;
			return true;
		},
								   {.DataSubsystem = BrowserData});
		const auto Previous = FContentBrowserPanelTestAccess::Preferences(Panel);
		auto Next = Previous;
		Next.ViewMode = 1;
		Next.IconSize = 120.0f;
		Next.bIconSizeLocked = true;
		Next.bShowHiddenFiles = true;
		EXPECT_TRUE(Previous.bSaveAssetsOnPaste);
		Next.bSaveAssetsOnPaste = false;
		EXPECT_FALSE(FContentBrowserPanelTestAccess::ApplyPreferences(Panel, Next));
		EXPECT_EQ(FContentBrowserPanelTestAccess::Preferences(Panel), Previous);
		FContentBrowserPanelTestAccess::SetView(Panel, EContentBrowserViewMode::Details);
		FContentBrowserPanelTestAccess::SaveView(Panel);
		EXPECT_EQ(FContentBrowserPanelTestAccess::Preferences(Panel), Previous);
		bAllowSave = true;
		EXPECT_TRUE(FContentBrowserPanelTestAccess::ApplyPreferences(Panel, Next));
		EXPECT_EQ(FContentBrowserPanelTestAccess::Preferences(Panel), Next);
		EXPECT_EQ(Saved, Next);
	}

	TEST_F(FContentBrowserPanelExtensionTests, RevealsImportedAssetBeforeTickAndListsImportsAfterReopening)
	{
		const auto Root = Testing::CreateTestFixtureDirectory("BrowserImportReveal");
		const std::array Mounts{FMountPoint{.VirtualRoot = "/BrowserImportReveal/", .Owner = EMountOwner::Test,
			.Root = Root, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		const auto Source = (std::filesystem::path(DURIN_TEST_DATA_DIR) / "MultiSection.gltf").generic_string();
		const FContentBrowserHostContext Host{.DataSubsystem = BrowserData};
		const auto Directory = Root / "Imported";
		const std::string Package = "/BrowserImportReveal/Imported/OpenPanel";
		const std::string Object = Package + ".OpenPanel";
		{
			FContentBrowserPanel Panel({}, {}, Host);
			const auto Import = AssetForge::Builtins::ImportStaticMeshForTest(Source, Package);
			ASSERT_TRUE(Import) << Import.Message;
			ASSERT_TRUE(Panel.RevealAsset(Package));
			EXPECT_TRUE(FContentBrowserPanelTestAccess::IsSelected(Panel, Object));
			ASSERT_TRUE(Panel.RevealDirectory("/BrowserImportReveal/Imported"));
			BrowserData->Tick(0.0f);
			FContentBrowserPanelTestAccess::FinishCapture(Panel);
			EXPECT_TRUE(FContentBrowserPanelTestAccess::IsSelected(Panel, Object));
			const auto Selected = Panel.GetSelectedAssets();
			ASSERT_EQ(Selected.size(), 1u);
			EXPECT_EQ(Selected.front().ToString(), Object);
		}
		const auto Import = AssetForge::Builtins::ImportStaticMeshForTest(Source, "/BrowserImportReveal/Imported/ClosedPanel");
		ASSERT_TRUE(Import) << Import.Message;
		BrowserData->Tick(0.0f);
		FContentBrowserPanel Reopened({.LastDirectory = Directory.generic_string()}, {}, Host);
		FContentBrowserPanelTestAccess::FinishCapture(Reopened);
		EXPECT_TRUE(FContentBrowserPanelTestAccess::HasVisibleItem(Reopened, (Directory / "OpenPanel.dasset").generic_string()));
		EXPECT_TRUE(FContentBrowserPanelTestAccess::HasVisibleItem(Reopened, (Directory / "ClosedPanel.dasset").generic_string()));
	}

	TEST_F(FContentBrowserPanelExtensionTests, CopiesOrdinarySelectionAcrossPanelsAndInvalidatesReplacedClipboard)
	{
		const auto Root = Testing::CreateTestFixtureDirectory("BrowserContentClipboard");
		std::filesystem::create_directories(Root / "Destination");
		std::ofstream(Root / "notes.txt") << "notes";
		std::ofstream(Root / "config.json") << "{}";
		const std::array Definitions{FMountPoint{.VirtualRoot = "/BrowserContentClipboard/", .Owner = EMountOwner::Test,
			.Root = Root, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Definitions);
		ASSERT_TRUE(Registry.IsValid());
		std::string Text;
		auto Memory = TestClipboard(Text);
		FContentBrowserHostContext Host{.DataSubsystem = BrowserData};
		FContentBrowserPanel Source({}, {}, Host, Memory);
		FContentBrowserPanel Target({}, {}, Host, Memory);
		ASSERT_TRUE(FContentBrowserPanelTestAccess::Navigate(Source, Root.generic_string()));
		FContentBrowserPanelTestAccess::FinishCapture(Source);
		FContentBrowserPanelTestAccess::SetSelection(Source, {"/BrowserContentClipboard/notes.txt", "/BrowserContentClipboard/config.json"});
		FContentBrowserPanelTestAccess::Copy(Source);
		ASSERT_TRUE(FContentBrowserPanelTestAccess::Navigate(Source, (Root / "Destination").generic_string()));
		Source.TickWhenHidden();
		FContentBrowserPanelTestAccess::FinishCapture(Source);
		EXPECT_FALSE(FContentBrowserPanelTestAccess::HasVisibleItem(Source, (Root / "Destination/notes.txt").generic_string()));
		ASSERT_TRUE(FContentBrowserPanelTestAccess::Navigate(Target, (Root / "Destination").generic_string()));
		FContentBrowserPanelTestAccess::FinishCapture(Target);
		ASSERT_TRUE(FContentBrowserPanelTestAccess::CanPaste(Target));
		FContentBrowserPanelTestAccess::Paste(Target, "/BrowserContentClipboard/Destination/");
		EXPECT_TRUE(std::filesystem::exists(Root / "Destination/notes.txt"));
		EXPECT_TRUE(std::filesystem::exists(Root / "Destination/config.json"));
		BrowserData->Tick(0.0f);
		Source.TickWhenHidden();
		FContentBrowserPanelTestAccess::FinishCapture(Source);
		EXPECT_TRUE(FContentBrowserPanelTestAccess::HasVisibleItem(Source, (Root / "Destination/notes.txt").generic_string()));
		FContentBrowserPanelTestAccess::Paste(Target, "/BrowserContentClipboard/Destination/");
		EXPECT_FALSE(std::filesystem::exists(Root / "Destination/notes_Copy.txt"));
		Text = "unrelated text";
		EXPECT_FALSE(FContentBrowserPanelTestAccess::CanPaste(Target));

		FPackagePath SourcePath;
		ASSERT_TRUE(FPackagePath::TryCreate("/BrowserContentClipboard/Waves", SourcePath));
		DMaterial* Asset = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(SourcePath, Asset));
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		Text = Asset->GetObjectPath();
		FContentBrowserPanelTestAccess::Paste(Target, "/BrowserContentClipboard/Destination/");
		EXPECT_TRUE(std::filesystem::exists(Root / "Destination/Waves.dasset"));

		std::filesystem::create_directory(Root / "Unsaved");
		FContentBrowserPanel ManualSave({.bSaveAssetsOnPaste = false}, {}, Host, Memory);
		FContentBrowserPanelTestAccess::Paste(ManualSave, "/BrowserContentClipboard/Unsaved/");
		FPackagePath CopyPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/BrowserContentClipboard/Unsaved/Waves", CopyPath));
		ASSERT_NE(nullptr, FindResidentPackage(CopyPath));
		EXPECT_TRUE(FindResidentPackage(CopyPath)->IsDirty());
		EXPECT_FALSE(std::filesystem::exists(Root / "Unsaved/Waves.dasset"));
	}

	TEST_F(FContentBrowserPanelExtensionTests, TemporaryFolderCreatesOnlyAfterConfirmationAndCancelsWithoutWriting)
	{
		const auto Root = Testing::CreateTestFixtureDirectory("BrowserDeferredRename");
		std::filesystem::create_directory(Root / "Other");
		const std::array Definitions{FMountPoint{
			.VirtualRoot = "/BrowserDeferredRename/", .Owner = EMountOwner::Test,
			.Root = Root, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Definitions);
		ASSERT_TRUE(Registry.IsValid());
		ImGuiContext* UI = ImGui::CreateContext();
		struct FContextCleanup { ImGuiContext* Context; ~FContextCleanup() { ImGui::DestroyContext(Context); } } Cleanup{UI};
		auto& IO = ImGui::GetIO();
		IO.IniFilename = nullptr;
		IO.DisplaySize = ImVec2(1200, 900);
		IO.DeltaTime = 1.0f / 60.0f;
		unsigned char* Pixels;
		int Width, Height;
		IO.Fonts->GetTexDataAsRGBA32(&Pixels, &Width, &Height);
		FContentBrowserPanel Panel({}, {}, {.DataSubsystem = BrowserData});
		FContentBrowserPanelTestAccess::CreateFolder(Panel, Root.generic_string());
		EXPECT_FALSE(FContentBrowserPanelTestAccess::RenameTarget(Panel).empty());
		EXPECT_FALSE(std::filesystem::exists(Root / "New Folder"));
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		EXPECT_FALSE(std::filesystem::exists(Root / "New Folder"));
		EXPECT_FALSE(FContentBrowserPanelTestAccess::CommitFolder(Panel, "../Escape"));
		EXPECT_FALSE(FContentBrowserPanelTestAccess::RenameTarget(Panel).empty());
		// A collision after preparation must not be treated as successful creation.
		std::ofstream(Root / "Occupied") << "existing";
		EXPECT_FALSE(FContentBrowserPanelTestAccess::CommitFolder(Panel, "Occupied"));
		ASSERT_TRUE(FContentBrowserPanelTestAccess::CommitFolder(Panel, "Chosen"));
		EXPECT_TRUE(std::filesystem::is_directory(Root / "Chosen"));
		EXPECT_FALSE(std::filesystem::exists(Root / "New Folder"));
		EXPECT_TRUE(FContentBrowserPanelTestAccess::IsSelected(Panel, (Root / "Chosen").generic_string()));
		FContentBrowserPanelTestAccess::CreateFolder(Panel, Root.generic_string());
		FContentBrowserPanelTestAccess::CancelRename(Panel);
		EXPECT_TRUE(FContentBrowserPanelTestAccess::RenameTarget(Panel).empty());
		EXPECT_FALSE(std::filesystem::exists(Root / "New Folder"));
		FContentBrowserPanelTestAccess::CreateFolder(Panel, Root.generic_string());
		ASSERT_TRUE(FContentBrowserPanelTestAccess::Navigate(Panel, (Root / "Other").generic_string()));
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		EXPECT_TRUE(FContentBrowserPanelTestAccess::RenameTarget(Panel).empty());
		EXPECT_FALSE(std::filesystem::exists(Root / "New Folder"));
		FContentBrowserPanelTestAccess::CreateFolder(Panel, Root.generic_string());
		ASSERT_TRUE(FContentBrowserPanelTestAccess::CommitFolder(Panel, "New Folder"));
		EXPECT_TRUE(std::filesystem::is_directory(Root / "New Folder"));
		for (const auto Mode : {EContentBrowserViewMode::Grid, EContentBrowserViewMode::Details})
		{
			FContentBrowserPanelTestAccess::SetView(Panel, Mode);
			FContentBrowserPanelTestAccess::CreateFolder(Panel, Root.generic_string());
			auto Draw = [&] {
				ImGui::NewFrame();
				ImGui::SetNextWindowSize(ImVec2(1100, 800));
				ImGui::Begin("Temporary folder test");
				FContentBrowserPanelTestAccess::DrawContent(Panel);
				ImGui::End();
				ImGui::EndFrame();
			};
			Draw();
			Draw();
			EXPECT_FALSE(FContentBrowserPanelTestAccess::RenameTarget(Panel).empty());
			IO.AddKeyEvent(ImGuiKey_Escape, true);
			Draw();
			EXPECT_TRUE(FContentBrowserPanelTestAccess::RenameTarget(Panel).empty());
			EXPECT_FALSE(std::filesystem::exists(Root / "New Folder (2)"));
			IO.AddKeyEvent(ImGuiKey_Escape, false);
			Draw();
		}
		// The target can disappear while the name editor is open.
		std::filesystem::create_directory(Root / "Transient");
		FContentBrowserPanelTestAccess::CreateFolder(Panel, (Root / "Transient").generic_string());
		std::filesystem::remove(Root / "Transient");
		EXPECT_FALSE(FContentBrowserPanelTestAccess::CommitFolder(Panel, "Child"));
		EXPECT_FALSE(std::filesystem::exists(Root / "Transient"));
		FContentBrowserPanelTestAccess::CancelRename(Panel);

	}

	TEST_F(FContentBrowserPanelExtensionTests, DrawsRegisteredDetailsAndContextMenuInRealPanel)
	{
		const std::string Root = Testing::CreateTestFixtureDirectory("BrowserPanelExtensions").generic_string();
		ImGuiContext* UI = ImGui::CreateContext();
		struct FContextCleanup
		{
			ImGuiContext* Context;
			~FContextCleanup() { ImGui::DestroyContext(Context); }
		} Cleanup{UI};
		auto& IO = ImGui::GetIO();
		IO.IniFilename = nullptr;
		IO.DisplaySize = ImVec2(1200, 900);
		IO.DeltaTime = 1.0f / 60.0f;
		unsigned char* Pixels;
		int Width, Height;
		IO.Fonts->GetTexDataAsRGBA32(&Pixels, &Width, &Height);

		const std::array Mounts{FMountPoint{.VirtualRoot = "/PanelTest/", .Owner = EMountOwner::Test,
			.Root = Root, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/PanelTest/Novel", Path));
		DMaterial* Asset = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		std::ofstream(Root + "/source.txt") << "source";
		FContentBrowserPanel Panel({}, {}, {.DataSubsystem = BrowserData});
		std::string Error;
		int TypeDetailCalls = 0;
		auto* Definition = NewObject<FBrowserTestDefinition>();
		Definition->ClassPath = "Durin::DMaterial"; Definition->DisplayName = "Novel asset"; Definition->Icon = "*";
		auto DefinitionRegistration = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
		ASSERT_TRUE(DefinitionRegistration);
		auto Type = RegisterAssetTypeExtras({
			.AssetClassName = Definition->ClassPath,
			.Details = [&](const auto&) {
				++TypeDetailCalls;
				return std::vector<FDetailRow>{{"Custom property", "Type detail rendered"}};
			}}, Error);
		ASSERT_TRUE(Type.IsValid()) << Error;
		auto Details = RegisterExtension({
			.Id = "panel-test.details", .Label = "Selection", .Category = EExtensionCategory::Details,
			.Mutation = EContentMutation::ReadOnly,
			.IsApplicable = [](const auto& Context) { return !Context.Selection.empty(); },
			.Details = [](const auto& Context) {
				return std::vector<FDetailRow>{{"Extension property", Context.Selection.size() == 1
					? "Single detail rendered" : "Multiple details rendered"}};
			}}, Error);
		ASSERT_TRUE(Details.IsValid()) << Error;
		auto Menu = RegisterExtension({
			.Id = "panel-test.context", .Label = "Custom context rendered", .Category = EExtensionCategory::ContextMenu,
			.Mutation = EContentMutation::ReadOnly,
			.IsApplicable = [](const auto& Context) { return Context.PrimaryItem.has_value(); },
			.Invoke = [](const auto&) {}}, Error);
		ASSERT_TRUE(Menu.IsValid()) << Error;

		ASSERT_TRUE(FContentBrowserPanelTestAccess::Navigate(Panel, Root));
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		FContentBrowserPanelTestAccess::SetSelection(Panel, {"/PanelTest/Novel.Novel"});
		auto Draw = [&](bool bMenu) {
			ImGui::NewFrame();
			ImGui::SetNextWindowPos(ImVec2(0, 0));
			ImGui::SetNextWindowSize(ImVec2(1100, 800));
			ImGui::Begin("Browser extension test");
			ImGui::LogToBuffer();
			if (bMenu) FContentBrowserPanelTestAccess::DrawItemMenu(Panel);
			else FContentBrowserPanelTestAccess::DrawContent(Panel);
			const std::string Text(UI->LogBuffer.c_str());
			ImGui::LogFinish();
			ImGui::End();
			ImGui::EndFrame();
			return Text;
		};
		const std::string Single = Draw(false);
		EXPECT_NE(Single.find("Type detail rendered"), std::string::npos) << Single;
		EXPECT_NE(Single.find("Single detail rendered"), std::string::npos) << Single;
		const std::string MenuText = Draw(true);
		EXPECT_NE(MenuText.find("Custom context rendered"), std::string::npos) << MenuText;
		FContentBrowserPanelTestAccess::SetSelection(Panel, {"/PanelTest/Novel.Novel", "/PanelTest/source.txt"});
		const int SingleCalls = TypeDetailCalls;
		const std::string Multiple = Draw(false);
		EXPECT_NE(Multiple.find("Multiple details rendered"), std::string::npos) << Multiple;
		EXPECT_EQ(TypeDetailCalls, SingleCalls);
		Menu.Reset();
		Details.Reset();
		Type.Reset();
		DefinitionRegistration.Reset();
		EXPECT_EQ(Draw(true).find("Custom context rendered"), std::string::npos);
		EXPECT_EQ(Draw(false).find("Multiple details rendered"), std::string::npos);
		Panel.StopRequestAdmission();
	}
}

namespace Durin::ContentBrowser::Private
{
	TEST_F(FContentBrowserPanelExtensionTests, SelectionMigratesOrderedRenamesAndRemovesDeletedSubtrees)
	{
		using F = EContentBrowserItemFlags;
		auto* Asset = BrowserData->GetActiveDataSource(FName("Asset"));
		auto* File = BrowserData->GetActiveDataSource(FName("File"));
		ASSERT_NE(Asset, nullptr); ASSERT_NE(File, nullptr);
		auto Data = [&](DContentBrowserDataSource& Source, F Type, std::string Path) {
			return FContentBrowserItemData(Source, Type, std::move(Path), "", "", {});
		};
		auto Key = [&](std::string_view Path, DContentBrowserDataSource* Source = nullptr, F Type = F::Type_File) {
			return FContentBrowserItemKey(Type, Path, FObjectKey(Source ? Source : Asset));
		};
		FContentBrowserSelection State;
		State.Selected = {Key("/Game/A/Asset.Asset"), Key("/Game/A/file.txt", File), Key("/Game/AB/Keep.Keep"),
			Key("/Game/a/Case.Case"), Key("/Game/A.Package"), Key("/Game/A/Asset.Asset", File)};
		State.Anchor = Key("/Game/A/Asset.Asset");
		State.Apply(FContentBrowserItemDataUpdate::MakeItemMovedUpdate(Data(*Asset, F::Type_Folder, "/Game/B"), "/Game/A/"));
		State.Apply(FContentBrowserItemDataUpdate::MakeItemMovedUpdate(Data(*Asset, F::Type_Folder, "/Game/C"), "/Game/B"));
		EXPECT_TRUE(State.Selected.contains(Key("/Game/C/Asset.Asset")));
		EXPECT_TRUE(State.Selected.contains(Key("/Game/A/file.txt", File)));
		EXPECT_TRUE(State.Selected.contains(Key("/Game/A/Asset.Asset", File)));
		EXPECT_TRUE(State.Selected.contains(Key("/Game/AB/Keep.Keep")));
		EXPECT_TRUE(State.Selected.contains(Key("/Game/a/Case.Case")));
		EXPECT_TRUE(State.Selected.contains(Key("/Game/A.Package")));
		EXPECT_EQ(State.Anchor, Key("/Game/C/Asset.Asset"));
		State.Apply(FContentBrowserItemDataUpdate::MakeItemRemovedUpdate(Data(*Asset, F::Type_Folder, "/Game/C")));
		EXPECT_EQ(State.Selected.size(), 5u);
		EXPECT_FALSE(State.Anchor.IsValid());

		FContentBrowserItem Merged;
		Merged.InternalItems = {Data(*Asset, F::Type_Folder, "/Game/Shared"), Data(*File, F::Type_Folder, "/Game/Shared")};
		State.Selected = {Merged.GetItemKey()}; State.Anchor = Merged.GetItemKey();
		const std::array Rows{Merged};
		State.Apply(FContentBrowserItemDataUpdate::MakeItemMovedUpdate(Data(*Asset, F::Type_Folder, "/Game/Relocated"), "/Game/Shared"), Rows);
		EXPECT_TRUE(State.Selected.contains(Key("/Game/Shared", nullptr, F::Type_Folder)));
		EXPECT_TRUE(State.Selected.contains(Key("/Game/Relocated", nullptr, F::Type_Folder)));
		EXPECT_EQ(State.Anchor, Merged.GetItemKey());
	}
}

namespace Durin::ContentBrowser::Private
{
	TEST_F(FContentBrowserPanelExtensionTests, RealMenuQueriesCapabilitiesWithoutLoadingSavedPackage)
	{
		const auto Root = Testing::CreateTestFixtureDirectory("BrowserMenuNoLoad");
		const std::array Definitions{FMountPoint{.VirtualRoot = "/BrowserMenuNoLoad/", .Owner = EMountOwner::Test,
			.Root = Root, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Definitions);
		ASSERT_TRUE(Registry.IsValid());
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/BrowserMenuNoLoad/Asset", Path));
		DMaterial* Asset = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		ASSERT_TRUE(UnloadPackage(Path));
		ASSERT_EQ(FindResidentPackage(Path), nullptr);
		const auto Data = FindPackageExact(Path);
		ASSERT_TRUE(Data);
		ImGuiContext* UI = ImGui::CreateContext();
		struct FCleanup { ImGuiContext* UI; ~FCleanup() { ImGui::DestroyContext(UI); } } Cleanup{UI};
		auto& IO = ImGui::GetIO();
		IO.IniFilename = nullptr;
		IO.DisplaySize = ImVec2(800, 600);
		IO.DeltaTime = 1.0f / 60.0f;
		unsigned char* Pixels;
		int Width, Height;
		IO.Fonts->GetTexDataAsRGBA32(&Pixels, &Width, &Height);
		int Queries = 0;
		FContentBrowserPanel Panel({}, {}, {.QueryReimport = [&](std::string_view ClassName) {
												++Queries;
												EXPECT_EQ(ClassName, Data->TopLevelAssets.front().AssetClassName);
												const auto Actions = FReimportManager::QueryReimportActions(ClassName);
												return FReimportAvailability{Actions.bSupportsReimport, Actions.bSupportsReimportFromFile};
											},
											.DataSubsystem = BrowserData});
		ASSERT_TRUE(FContentBrowserPanelTestAccess::Navigate(Panel, Root.generic_string()));
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		ASSERT_EQ(FContentBrowserPanelTestAccess::Items(Panel).size(), 1u);
		FContentBrowserPanelTestAccess::SetSelection(Panel, {Data->TopLevelAssets.front().AssetPath.ToString()});
		for (int Frame = 0; Frame < 3; ++Frame)
		{
			ImGui::NewFrame();
			ImGui::Begin("Menu no-load test");
			FContentBrowserPanelTestAccess::DrawItemMenu(Panel);
			ImGui::End();
			ImGui::EndFrame();
			EXPECT_EQ(FindResidentPackage(Path), nullptr);
		}
		EXPECT_EQ(Queries, 3);
		Panel.StopRequestAdmission();
	}
}

namespace Durin::ContentBrowser::Private
{
	TEST_F(FContentBrowserPanelExtensionTests, RetainedListTransfersExactSelectionBetweenRoots)
	{
		const auto Directory = Testing::CreateTestFixtureDirectory("BrowserTransfer");
		const std::array Mounts{FMountPoint{.VirtualRoot = "/Transfer/", .Owner = EMountOwner::Test,
			.Root = Directory, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		for (auto Name : {"/Transfer/Alpha", "/Transfer/Beta"})
		{
			FPackagePath Path;
			ASSERT_TRUE(FPackagePath::TryCreate(Name, Path));
			DMaterial* Asset = nullptr;
			ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
			ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		}
		class MReceiver final : public MVerticalBox
		{
		public:
			int Drops = 0;
			std::vector<FTopLevelAssetPath> Paths;
			auto OnDragOver(const FMonaDragDropEvent& Event) -> bool override
			{
				auto Assets = Event.GetOperationAs<FAssetCollectionDragDropOp>();
				return Assets && Assets->IsCurrent();
			}
			auto OnDrop(const FMonaDragDropEvent& Event) -> bool override
			{
				if (!OnDragOver(Event)) return false;
				Paths = Event.GetOperationAs<FAssetCollectionDragDropOp>()->Paths;
				++Drops;
				return true;
			}
		};
		FContentBrowserPanel Panel({.ViewMode = 1, .LastDirectory = Directory.generic_string()}, {}, {.DataSubsystem = BrowserData});
		auto View = Panel.CreateRetainedBrowser();
		ASSERT_TRUE(View);
		FMonaDragDropSession Session;
		FMonaWidgetRoot Source(Session), Destination(Session);
		Source.SetSurface({640, 320}, 1.f);
		Destination.SetSurface({480, 300}, 1.5f);
		auto Receiver = std::make_shared<MReceiver>();
		ASSERT_TRUE(Destination.SetContent(Receiver));
		Destination.Update();
		ASSERT_TRUE(Source.SetContent(View->Content()));
		View->Update(false);
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		ASSERT_EQ(Panel.GetModel().GetItems().size(), 2u);
		Panel.SelectItem(0, false, false);
		Panel.SelectItem(1, true, false);
		View->Update(false);
		Source.Update();
		auto List = FindBrowserResults(Source);
		ASSERT_TRUE(List && List->GetVisibleRow(0));
		const auto Start = List->GetVisibleRow(0)->GetArrangedGeometry().Clip.Min + FVector2f(20, 10);
		auto Transfer = [&] {
			ASSERT_TRUE(Source.Dispatch({EMonaInput::Down, Start}));
			ASSERT_TRUE(Source.Dispatch({EMonaInput::Move, Start + FVector2f(10, 0)}));
			ASSERT_TRUE(Source.TransferDragTo(Destination, {EMonaInput::Move, Start}));
			ASSERT_TRUE(View->HasActiveDrag());
			Destination.Dispatch({EMonaInput::Move, {90, 60}});
		};
		ASSERT_NO_FATAL_FAILURE(Transfer());
		Destination.CancelDragDrop();
		EXPECT_EQ(Receiver->Drops, 0);
		ASSERT_NO_FATAL_FAILURE(Transfer());
		Destination.Dispatch({EMonaInput::Up, {90, 60}});
		EXPECT_EQ(Receiver->Drops, 1);
		ASSERT_EQ(Receiver->Paths.size(), 2u);
		EXPECT_EQ(Receiver->Paths[0].ToString(), "/Transfer/Alpha.Alpha");
		EXPECT_EQ(Receiver->Paths[1].ToString(), "/Transfer/Beta.Beta");
		EXPECT_EQ(Panel.GetSelection().Selected.size(), 2u);
		ASSERT_NO_FATAL_FAILURE(Transfer());
		Source.SetContent(nullptr);
		View->Update(false);
		Destination.Dispatch({EMonaInput::Up, {90, 60}});
		EXPECT_EQ(Receiver->Drops, 1);
		EXPECT_FALSE(View->HasActiveDrag());
	}

	TEST_F(FContentBrowserPanelExtensionTests, DragPayloadSupportsMixedSelectionAndRetainsAssetCompatibility)
	{
		const std::string Root = Testing::CreateTestFixtureDirectory("BrowserDragPayload").generic_string();
		const std::array Mounts{FMountPoint{.VirtualRoot = "/BrowserDrag/", .Owner = EMountOwner::Test, .Root = Root, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Mounts); ASSERT_TRUE(Registry.IsValid());
		ImGuiContext* UI = ImGui::CreateContext();
		struct FCleanup { ImGuiContext* UI; ~FCleanup() { ImGui::DestroyContext(UI); } } Cleanup{UI};
		auto& IO = ImGui::GetIO();
		IO.IniFilename = nullptr;
		IO.DisplaySize = ImVec2(1200, 900);
		IO.DeltaTime = 1.0f / 60.0f;
		unsigned char* Pixels;
		int Width, Height;
		IO.Fonts->GetTexDataAsRGBA32(&Pixels, &Width, &Height);
		for (const auto* Name : {"/BrowserDrag/Asset", "/BrowserDrag/Second"})
		{
			FPackagePath Path;
			ASSERT_TRUE(FPackagePath::TryCreate(Name, Path));
			DMaterial* Asset = nullptr;
			ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
			ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		}
		std::ofstream(Root + "/notes.txt") << "notes";
		FContentBrowserPanel Panel({}, {}, {.DataSubsystem = BrowserData});
		ASSERT_TRUE(FContentBrowserPanelTestAccess::Navigate(Panel, Root));
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		ASSERT_EQ(FContentBrowserPanelTestAccess::Items(Panel).size(), 3u);
		auto Drag = [&](std::initializer_list<std::string_view> Paths, const char* ExpectedType, size_t AssetCount) {
			FContentBrowserPanelTestAccess::SetSelection(Panel, Paths);
			IO.MouseDown[0] = true;
			ImGui::NewFrame();
			ImGui::Begin("Drag test");
			ImGui::Button("Source");
			// Establish the same active-widget and threshold state as a pointer drag.
			ImGui::SetActiveID(UI->LastItemData.ID, ImGui::GetCurrentWindow());
			UI->ActiveIdMouseButton = 0;
			IO.MouseDragMaxDistanceSqr[0] = 10000;
			FContentBrowserPanelTestAccess::BeginDrag(Panel);
			const ImGuiPayload* Payload = ImGui::GetDragDropPayload();
			EXPECT_NE(Payload, nullptr);
			if (Payload)
			{
				EXPECT_TRUE(Payload->IsDataType(ExpectedType));
				if (Payload->IsDataType("DURIN_CONTENT_ITEMS"))
				{
					EXPECT_EQ(Payload->DataSize, sizeof(uint64));
					EXPECT_TRUE(FContentBrowserPanelTestAccess::HasDragSnapshot(Panel, 2));
					const auto Serial = *static_cast<const uint64*>(Payload->Data);
					const auto Assets = GetDraggedAssets(Serial);
					EXPECT_EQ(Assets.size(), AssetCount);
					for (const auto& Data : Assets) EXPECT_EQ(Data.AssetClassName, "Durin::DMaterial");
					EXPECT_TRUE(GetDraggedAssets(Serial + 1).empty());
				}
			}
			ImGui::End();
			ImGui::EndFrame();
			ImGui::ClearDragDrop();
			ImGui::ClearActiveID();
		};
		constexpr auto Asset = "/BrowserDrag/Asset.Asset";
		constexpr auto Second = "/BrowserDrag/Second.Second";
		constexpr auto File = "/BrowserDrag/notes.txt";
		Drag({Asset, Second}, ContentItemsDragPayloadType, 2);
		Drag({Asset, File}, ContentItemsDragPayloadType, 1);
		Drag({Asset}, ::Durin::AssetDragDropPayloadType, 1);
	}
	TEST_F(FContentBrowserPanelExtensionTests, VirtualProviderUsesOrdinaryCommandsAndRefreshesIndependentBrowsers)
	{
		const auto Root = Testing::CreateTestFixtureDirectory("PanelProviderCommands");
		const std::array Mounts{FMountPoint{.VirtualRoot = "/PanelProviders/", .Owner = EMountOwner::Test, .Root = Root, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		auto* Probe = AddProbe("/PanelProviders/");
		ASSERT_NE(nullptr, Probe);
		FContentBrowserHostContext Host{.DataSubsystem = BrowserData};
		FContentBrowserPanel First({}, {}, Host), Second({}, {}, Host);
		BrowserData->Tick(0.0f);
		ASSERT_TRUE(FContentBrowserPanelTestAccess::Navigate(First, Root.generic_string()));
		ASSERT_TRUE(FContentBrowserPanelTestAccess::Navigate(Second, Root.generic_string()));
		FContentBrowserPanelTestAccess::FinishCapture(First);
		FContentBrowserPanelTestAccess::FinishCapture(Second);
		auto Item = FContentBrowserPanelTestAccess::Select(First, "/PanelProviders/item.note");
		ASSERT_EQ(1u, Item.InternalItems.size());
		EXPECT_TRUE(ItemAttributes::PhysicalPath(Item).empty());
		EXPECT_FALSE(FContentBrowserPanelTestAccess::IsSelected(Second, Item.GetVirtualPath()));
		FContentBrowserPanelTestAccess::Select(Second, Item.GetVirtualPath());
		FContentBrowserPanelTestAccess::Save(First, Item);
		FContentBrowserPanelTestAccess::Open(First, Item);
		EXPECT_EQ(1, Probe->Saves);
		EXPECT_EQ(1, Probe->Opens);
		EXPECT_EQ(EContentBrowserItemSaveFlags::SaveOnlyIfDirty | EContentBrowserItemSaveFlags::SaveOnlyIfLoaded, Probe->LastFlags);
		ASSERT_TRUE(FContentBrowserPanelTestAccess::Rename(First, Item, "renamed.note"));
		Second.TickWhenHidden();
		FContentBrowserPanelTestAccess::FinishCapture(Second);
		EXPECT_TRUE(FContentBrowserPanelTestAccess::IsSelected(Second, "/PanelProviders/item.note"));
		BrowserData->Tick(0.0f);
		FContentBrowserPanelTestAccess::FinishCapture(First);
		Second.TickWhenHidden();
		FContentBrowserPanelTestAccess::FinishCapture(Second);
		const auto Rows = FContentBrowserPanelTestAccess::Items(Second);
		EXPECT_TRUE(FContentBrowserPanelTestAccess::IsSelected(Second, "/PanelProviders/renamed.note"));
		EXPECT_TRUE(std::ranges::any_of(Rows, [](const auto& Row) { return Row.GetVirtualPath() == "/PanelProviders/renamed.note"; }));
		EXPECT_FALSE(std::ranges::any_of(Rows, [](const auto& Row) { return Row.GetVirtualPath() == "/PanelProviders/item.note"; }));
		auto Renamed = FContentBrowserPanelTestAccess::Select(First, "/PanelProviders/renamed.note");
		ASSERT_FALSE(Renamed.InternalItems.empty()) << "First view lost the renamed provider item: " << FContentBrowserPanelTestAccess::Directory(First);
		ASSERT_EQ(Probe, Renamed.InternalItems.front().GetOwnerDataSource());
		ASSERT_TRUE(Renamed.CanDuplicate());
		FContentBrowserPanelTestAccess::Duplicate(First, Renamed);
		EXPECT_EQ(1, Probe->Duplicates);
		First.TickWhenHidden();
		FContentBrowserPanelTestAccess::FinishCapture(First);
		FContentBrowserPanelTestAccess::Select(First, "/PanelProviders/renamed.note-copy");
		FContentBrowserPanelTestAccess::Delete(First);
		EXPECT_EQ(1, Probe->Deletes);
		EXPECT_TRUE(std::filesystem::is_empty(Root));
	}
	TEST_F(FContentBrowserPanelExtensionTests, AnySuccessfulSaveRefreshesAndKeepsBothSelections)
	{
		const auto Root = Testing::CreateTestFixtureDirectory("PanelPartialSave");
		const std::array Mounts{FMountPoint{.VirtualRoot = "/PanelProviders/", .Owner = EMountOwner::Test, .Root = Root, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		auto* Probe = AddProbe("/PanelProviders/");
		ASSERT_NE(nullptr, Probe);
		Probe->Paths.push_back("/PanelProviders/failed.note");
		Probe->SaveFailurePath = Probe->Paths.back();
		FContentBrowserPanel Panel({}, {}, {.DataSubsystem = BrowserData});
		ASSERT_TRUE(FContentBrowserPanelTestAccess::Navigate(Panel, Root.generic_string()));
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		auto First = FContentBrowserPanelTestAccess::Select(Panel, "/PanelProviders/item.note");
		auto Second = FContentBrowserPanelTestAccess::Select(Panel, "/PanelProviders/failed.note");
		FContentBrowserPanelTestAccess::AddSelection(Panel, First.GetItemKey());
		const auto Before = Probe->Enumerations;
		FContentBrowserPanelTestAccess::Resave(Panel, {First, Second});
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		EXPECT_EQ(1, Probe->Saves);
		EXPECT_EQ(Probe->Enumerations, Before);
		EXPECT_TRUE(FContentBrowserPanelTestAccess::IsSelected(Panel, "/PanelProviders/failed.note"));
		EXPECT_TRUE(FContentBrowserPanelTestAccess::IsSelected(Panel, "/PanelProviders/item.note"));
		EXPECT_EQ(2u, FContentBrowserPanelTestAccess::Items(Panel).size());
	}
	TEST_F(FContentBrowserPanelExtensionTests, ClipboardAndDropUseTargetPolicyAndStopAfterWithdrawal)
	{
		const auto Root = Testing::CreateTestFixtureDirectory("PanelProviderTransfer");
		std::filesystem::create_directory(Root / "Target");
		const std::array Mounts{FMountPoint{.VirtualRoot = "/PanelProviders/", .Owner = EMountOwner::Test, .Root = Root, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		auto* Probe = AddProbe("/PanelProviders/");
		ASSERT_NE(nullptr, Probe);
		std::string Text;
		auto Memory = TestClipboard(Text);
		FContentBrowserHostContext Host{.DataSubsystem = BrowserData};
		FContentBrowserPanel Source({}, {}, Host, Memory), Target({}, {}, Host, Memory);
		ASSERT_TRUE(FContentBrowserPanelTestAccess::Navigate(Source, Root.generic_string()));
		FContentBrowserPanelTestAccess::FinishCapture(Source);
		auto Item = FContentBrowserPanelTestAccess::Select(Source, "/PanelProviders/item.note");
		ASSERT_FALSE(Item.InternalItems.empty());
		FContentBrowserPanelTestAccess::Copy(Source);
		FContentBrowserPanelTestAccess::SetMutationAllowed(Target, false);
		FContentBrowserPanelTestAccess::Paste(Target, "/PanelProviders/Target/");
		EXPECT_EQ(0, Probe->Copies);
		FContentBrowserPanelTestAccess::SetMutationAllowed(Target, true);
		FContentBrowserPanelTestAccess::SetMutationAllowed(Target, false);
		FContentBrowserPanelTestAccess::Paste(Target, "/PanelProviders/Target/");
		EXPECT_EQ(0, Probe->Copies);
		Probe->OnCanCopy = {};
		FContentBrowserPanelTestAccess::SetMutationAllowed(Target, true);
		FContentBrowserPanelTestAccess::Paste(Target, "/PanelProviders/Target/");
		EXPECT_EQ(1, Probe->Copies);
		EXPECT_TRUE(FContentBrowserPanelTestAccess::Move(Target, {Item}, "/PanelProviders/Target/"));
		EXPECT_EQ(1, Probe->Moves);
		ASSERT_TRUE(BrowserData->DeactivateDataSource(FName("PanelProbe")));
		FContentBrowserPanelTestAccess::Paste(Target, "/PanelProviders/Target/");
		EXPECT_EQ(1, Probe->Copies);
		EXPECT_FALSE(FContentBrowserPanelTestAccess::Move(Target, {Item}, "/PanelProviders/Target/"));
		EXPECT_EQ(1, Probe->Moves);
		Target.StopRequestAdmission();
		FContentBrowserPanelTestAccess::Open(Target, Item);
		EXPECT_EQ(0, Probe->Opens);
	}
	TEST_F(FContentBrowserPanelExtensionTests, ProviderWithdrawalClearsRowsAndPreventsCommandsFromReviving)
	{
		const auto Root = Testing::CreateTestFixtureDirectory("PanelProviderRetirement");
		const std::array Mounts{FMountPoint{.VirtualRoot = "/PanelProviders/", .Owner = EMountOwner::Test, .Root = Root, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		auto* Probe = AddProbe("/PanelProviders/");
		ASSERT_NE(nullptr, Probe);
		FContentBrowserPanel Panel({}, {}, {.DataSubsystem = BrowserData});
		ASSERT_TRUE(FContentBrowserPanelTestAccess::Navigate(Panel, Root.generic_string()));
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		auto Item = FContentBrowserPanelTestAccess::Select(Panel, "/PanelProviders/item.note");
		ASSERT_FALSE(Item.InternalItems.empty());
		Probe->Shutdown();
		Panel.TickWhenHidden();
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		EXPECT_TRUE(FContentBrowserPanelTestAccess::Items(Panel).empty());
		EXPECT_FALSE(FContentBrowserPanelTestAccess::Rename(Panel, Item, "late.note"));
		FContentBrowserPanelTestAccess::Save(Panel, Item);
		EXPECT_EQ(0, Probe->Saves);
		EXPECT_EQ(0, Probe->Renames);
		Editor->PreExit();
		Panel.TickWhenHidden();
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		EXPECT_TRUE(FContentBrowserPanelTestAccess::Items(Panel).empty());
	}
	TEST_F(FContentBrowserPanelExtensionTests, MonaDeletionChecksTheConfirmedFileBeforeRetry)
	{
		const auto Root = Testing::CreateTestFixtureDirectory("PanelConfirmedDeletion");
		std::ofstream(Root / "notes.txt") << "original";
		const std::array Mounts{FMountPoint{.VirtualRoot = "/PanelDeletion/", .Owner = EMountOwner::Test, .Root = Root, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		FContentBrowserPanel Panel({}, {}, {.DataSubsystem = BrowserData});
		ASSERT_TRUE(FContentBrowserPanelTestAccess::Navigate(Panel, Root.generic_string()));
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		auto Item = FContentBrowserPanelTestAccess::Select(Panel, "/PanelDeletion/notes.txt");
		ASSERT_FALSE(Item.InternalItems.empty());
		Testing::FContentConfirmationTestHost Host("Delete Content");
		using EChoice = Testing::FContentConfirmationTestHost::EChoice;
		ObjectTools::SetDeletePrompt([&](auto* Model, auto Files, auto) {
			Host.AfterDecision = [&, Model] {
				EXPECT_TRUE(std::filesystem::exists(Root / (Model ? "Target.dasset" : "notes.txt")));
			};
			return FContentConfirmation::Confirm(FContentConfirmation::EAction::Delete, {Model ? "Target" : Files.front()});
		});
		auto Delete = [&](EChoice Action, std::function<void()> Before = {}) {
			Host.Choice = Action;
			Host.BeforeDecision = std::move(Before);
			const int Previous = Host.Prompts;
			FContentBrowserPanelTestAccess::Delete(Panel);
			EXPECT_EQ(Host.Prompts, Previous + 1);
		};
		Delete(EChoice::Escape);
		EXPECT_TRUE(std::filesystem::exists(Root / "notes.txt"));
		Delete(EChoice::Cancel);
		EXPECT_TRUE(std::filesystem::exists(Root / "notes.txt"));
		Delete(EChoice::Close);
		EXPECT_TRUE(FContentBrowserPanelTestAccess::Error(Panel).empty());
		EXPECT_TRUE(std::filesystem::exists(Root / "notes.txt"));
		Delete(EChoice::Accept, [&] { FContentBrowserPanelTestAccess::SetMutationAllowed(Panel, false); });
		EXPECT_TRUE(std::filesystem::exists(Root / "notes.txt"));
		FContentBrowserPanelTestAccess::SetMutationAllowed(Panel, true);
		Delete(EChoice::Accept, [&] { std::ofstream(Root / "notes.txt", std::ios::app) << "changed"; });
		EXPECT_TRUE(std::filesystem::exists(Root / "notes.txt"));
		Delete(EChoice::Accept);
		EXPECT_FALSE(std::filesystem::exists(Root / "notes.txt"));

		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/PanelDeletion/Target", Path));
		DMaterial* Asset = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
		ASSERT_TRUE(SavePackage(Asset->GetPackage()));
		FContentBrowserPanelTestAccess::Refresh(Panel);
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		ASSERT_FALSE(FContentBrowserPanelTestAccess::Select(Panel, Asset->GetObjectPath()).InternalItems.empty());
		Delete(EChoice::Accept);
		EXPECT_FALSE(std::filesystem::exists(Root / "Target.dasset"));

		std::ofstream(Root / "notes.txt") << "withdrawn";
		FContentBrowserPanelTestAccess::Refresh(Panel);
		FContentBrowserPanelTestAccess::FinishCapture(Panel);
		ASSERT_FALSE(FContentBrowserPanelTestAccess::Select(Panel, "/PanelDeletion/notes.txt").InternalItems.empty());
		Delete(EChoice::Accept, [&] { EXPECT_TRUE(BrowserData->DeactivateDataSource(FName("File"))); });
		EXPECT_TRUE(std::filesystem::exists(Root / "notes.txt"));
	}

	TEST_F(FContentBrowserPanelExtensionTests, UnrelatedUpdatesPreserveOtherView)
	{
		const auto Root = Testing::CreateTestFixtureDirectory("PanelProviderUpdateScope");
		std::filesystem::create_directory(Root / "Else");
		const std::array Mounts{FMountPoint{.VirtualRoot = "/PanelProviders/", .Owner = EMountOwner::Test, .Root = Root, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid());
		auto* Probe = AddProbe("/PanelProviders/");
		ASSERT_NE(nullptr, Probe);
		FContentBrowserHostContext Host{.DataSubsystem = BrowserData};
		FContentBrowserPanel First({}, {}, Host), Second({}, {}, Host);
		BrowserData->Tick(0.0f);
		ASSERT_TRUE(FContentBrowserPanelTestAccess::Navigate(First, Root.generic_string()));
		ASSERT_TRUE(FContentBrowserPanelTestAccess::Navigate(Second, (Root / "Else").generic_string()));
		FContentBrowserPanelTestAccess::FinishCapture(First);
		FContentBrowserPanelTestAccess::FinishCapture(Second);
		// Drain initial membership/mount invalidation before measuring one item event.
		for (int I = 0; I < 2; ++I)
		{
			BrowserData->Tick(0.0f);
			FContentBrowserPanelTestAccess::FinishCapture(First);
			FContentBrowserPanelTestAccess::FinishCapture(Second);
		}
		const auto Before = Probe->Enumerations;
		Probe->Paths.push_back("/PanelProviders/Else/new.note");
		auto Added = Probe->MakeItem(Probe->Paths.back(), Host);
		Probe->QueueItemDataUpdate(FContentBrowserItemDataUpdate::MakeItemAddedUpdate(Added.InternalItems.front()));
		BrowserData->Tick(0.0f);
		FContentBrowserPanelTestAccess::Pump(First);
		FContentBrowserPanelTestAccess::Pump(Second);
		FContentBrowserPanelTestAccess::FinishCapture(First);
		FContentBrowserPanelTestAccess::FinishCapture(Second);
		EXPECT_EQ(Probe->Enumerations, Before);
		EXPECT_FALSE(FContentBrowserPanelTestAccess::Select(Second, "/PanelProviders/Else/new.note").InternalItems.empty());
	}
}

namespace Durin::ContentBrowser::Private
{
	TEST_F(FContentBrowserPanelExtensionTests, UnmountedSamePathSourcesKeepSelectionsAndTransferOwnersIndependent)
	{
		auto* Left = AddProbe("/Unmounted/", FName("UnmountedLeft"));
		auto* Right = AddProbe("/Unmounted/", FName("UnmountedRight"));
		ASSERT_NE(Left, nullptr); ASSERT_NE(Right, nullptr);
		std::string Text;
		auto Memory = TestClipboard(Text);
		FContentBrowserHostContext Host{.DataSubsystem = BrowserData};
		FContentBrowserPanel First({}, {}, Host, Memory), Second({}, {}, Host, Memory);
		BrowserData->Tick(0.0f);
		ASSERT_TRUE(FContentBrowserPanelTestAccess::Navigate(First, "/Unmounted"));
		ASSERT_TRUE(FContentBrowserPanelTestAccess::Navigate(Second, "/Unmounted"));
		FContentBrowserPanelTestAccess::FinishCapture(First); FContentBrowserPanelTestAccess::FinishCapture(Second);
		auto A = FContentBrowserPanelTestAccess::SelectSource(First, *Left);
		auto B = FContentBrowserPanelTestAccess::SelectSource(Second, *Right);
		ASSERT_EQ(A.GetVirtualPath(), B.GetVirtualPath()); EXPECT_NE(A.GetItemKey(), B.GetItemKey());
		std::string Physical; EXPECT_FALSE(B.GetItemPhysicalPath(Physical));
		FContentBrowserPanelTestAccess::Copy(Second);
		FContentBrowserPanelTestAccess::Paste(First, "/Unmounted/Target");
		EXPECT_EQ(Right->Copies, 1); EXPECT_EQ(Left->Copies, 0);
		ASSERT_TRUE(FContentBrowserPanelTestAccess::Rename(Second, B, "renamed.note"));
		FContentBrowserPanelTestAccess::FinishCapture(Second); First.TickWhenHidden(); FContentBrowserPanelTestAccess::FinishCapture(First);
		EXPECT_TRUE(FContentBrowserPanelTestAccess::IsSelected(First, "/Unmounted/item.note"));
		EXPECT_TRUE(FContentBrowserPanelTestAccess::IsSelected(Second, "/Unmounted/renamed.note"));
		FContentBrowserPanelTestAccess::Paste(First, "/Unmounted/Target");
		EXPECT_EQ(Right->Copies, 1); EXPECT_EQ(Left->Copies, 0);
	}
}

namespace Durin::ContentBrowser::Private
{
	TEST_F(FContentBrowserPanelExtensionTests, DeleteDispatchKeepsAcceptedPeersAndUsesBaseBulkFallback)
	{
		auto* Rejecting = AddProbe("/PanelProviders/", FName("RejectingDelete"));
		auto* Accepting = AddProbe("/PanelProviders/", FName("AcceptingDelete"));
		ASSERT_NE(Rejecting, nullptr); ASSERT_NE(Accepting, nullptr);
		auto Rejected = Rejecting->MakeItem("/PanelProviders/item.note", {.CanMutateContent = [] { return false; }});
		auto Accepted = Accepting->MakeItem("/PanelProviders/item.note", {});
		FContentBrowserItem Merged = Rejected;
		Merged.InternalItems.push_back(Accepted.InternalItems.front());
		EXPECT_TRUE(Merged.CanDelete());
		EXPECT_TRUE(Merged.Delete());
		EXPECT_EQ(Rejecting->Deletes, 0);
		EXPECT_EQ(Accepting->Deletes, 1);
		EXPECT_TRUE(BrowserData->BulkDeleteItems(Merged.InternalItems));
		EXPECT_EQ(Rejecting->Deletes, 0);
		EXPECT_EQ(Accepting->Deletes, 2);
	}
}
