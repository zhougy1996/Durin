#include "NativeTaskEnvironment.h"
#include "Tasks/TaskScheduler.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativePackageUnloadTestSupport.h"
#include "Asset/Asset.h"
#include "Feedback/SlowTaskDialog.h"
#include "Editor/ModalTestHost.h"
#include "Misc/ScopedSlowTask.h"
#include "Misc/SlowTask.h"
#include "Asset/PackageRemoval.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Actors/ActorChange.h"
#include "AssetRegistry/Publication.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Class.h"
#include "DObject/Package.h"
#include "DObject/PackageFormat.h"
#include "DObject/Property.h"
#include "Asset/AssetPicker.h"
#include "Asset/Load.h"
#include "Editor/EditorEngine.h"
#include "PropertyEditor/PropertyEditing.h"
#include "Transactions/Transaction.h"
#include "Transactions/Transactor.h"
#include "Toolkits/AssetEditorSession.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialFunction.h"
#include "StaticMesh/StaticMesh.h"
#include "Misc/Paths.h"
#include "Misc/MountPathTestSupport.h"
#include "MonaImGui.h"
#include "MonaImGuiCommands.h"
#include "Widgets/MWindow.h"
#include "Texture/Texture.h"
#include "Texture/Texture2D.h"
#include "Texture/TextureCube.h"
#include "Texture/VolumeTexture.h"
#include "NativeDObjectTestSupport.h"
#include "NativeTestSupport.h"

#include <gtest/gtest.h>

TEST(FWorkspaceCommandTests, OnlyAbsentChordsContinueAndRemovedBindingsCannotExecute)
{
	using namespace Durin;
	using enum EMonaCommandResult;
	FMonaInputBindingManager Registry;
	ASSERT_TRUE(Registry.RegisterContext({"Application"}));
	ASSERT_TRUE(Registry.RegisterContext({"Panel"}));
	const FMonaInputChord Chord{EKey::Delete};
	const auto Outer = Registry.RegisterCommand("Application", "Global", Chord);
	const auto Local = Registry.RegisterCommand("Panel", "Delete", Chord);
	auto Application = std::make_shared<FMonaUICommandList>();
	auto Workspace = std::make_shared<FMonaUICommandList>(Application);
	FMonaUICommandList Panel(Workspace);
	int Calls = 0;
	ASSERT_TRUE(Application->MapAction(Outer, {[&] { ++Calls; }}));
	EXPECT_EQ(Panel.DispatchChord({EKey::X}, false), Absent);
	ASSERT_TRUE(Panel.MapAction(Local, {[&] { ++Calls; }, [] { return false; }}));
	EXPECT_FALSE(Panel.CanExecuteAction(Local));
	EXPECT_EQ(Panel.DispatchChord(Chord, false), Blocked);
	EXPECT_EQ(Panel.Dispatch(Local), Blocked);
	Panel.UnmapAction(Local);
	ASSERT_TRUE(Panel.MapAction(Local, {[&] { ++Calls; }, [&] { return Panel.UnmapAction(Local); }}));
	EXPECT_EQ(Panel.DispatchChord(Chord, false), Blocked);
	EXPECT_EQ(Calls, 0);
	EXPECT_EQ(Panel.DispatchChord(Chord, false), Executed);
	EXPECT_EQ(Calls, 1);
	bool bCurrent = true;
	ASSERT_TRUE(Panel.MapAction(Local, {[&] { ++Calls; }, [&] { bCurrent = false; return true; }}));
	EXPECT_EQ(Panel.Dispatch(Local, [&] { return bCurrent; }), Blocked);
	EXPECT_EQ(Calls, 1);
}

TEST(FWorkspaceCommandTests, ImmediateShortcutAndButtonShareAvailabilityAndOneOwner)
{
	using namespace Durin;
	using enum EMonaCommandResult;
	const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> Context(ImGui::CreateContext(), ImGui::DestroyContext);
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {640, 480};
	IO.IniFilename = nullptr;
	IO.Fonts->Build();
	FMonaInputBindingManager Registry;
	Registry.RegisterContext({"MainFrame"});
	const auto Drawer = Registry.RegisterCommand("MainFrame", "ContentDrawer", {EKey::Space, EKeyModFlags::Control});
	auto App = std::make_shared<FMonaUICommandList>();
	FMonaUICommandList Workspace(App);
	int Calls = 0;
	bool bEnabled = true;
	ASSERT_TRUE(App->MapAction(Drawer, {[&] { ++Calls; }, [&] { return bEnabled; }}));
	EXPECT_EQ(Workspace.FindCommand("MainFrame", "ContentDrawer"), Drawer);
	auto Press = [&](bool bText, bool bModal) {
		IO.AddKeyEvent(IO.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl, true);
		IO.AddKeyEvent(ImGuiKey_Space, true);
		ImGui::NewFrame();
		IO.WantTextInput = bText;
		if (bModal) ImGui::OpenPopup("Modal");
		const auto Result = MonaImGui::RouteCommands(Workspace);
		EXPECT_NE(MonaImGui::RouteCommands(*App), Executed);
		ImGui::EndFrame();
		IO.AddKeyEvent(ImGuiKey_Space, false);
		IO.AddKeyEvent(IO.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl, false);
		ImGui::NewFrame();
		ImGui::EndFrame();
		return Result;
	};
	EXPECT_EQ(Press(false, false), Executed);
	EXPECT_EQ(Calls, 1);
	EXPECT_TRUE(Workspace.TryExecuteAction(Drawer));
	EXPECT_EQ(Calls, 2);
	EXPECT_EQ(Press(true, false), Blocked);
	bEnabled = false;
	EXPECT_FALSE(Workspace.CanExecuteAction(Drawer));
	EXPECT_EQ(Press(false, false), Blocked);
	EXPECT_FALSE(Workspace.TryExecuteAction(Drawer));
	bEnabled = true;
	const auto Save = Registry.RegisterCommand("MainFrame", "Save", {EKey::S, EKeyModFlags::Control});
	int Saves = 0;
	ASSERT_TRUE(Workspace.MapAction(Save, {[&] { ++Saves; }}));
	IO.AddKeyEvent(ImGuiKey_S, true);
	EXPECT_EQ(Press(false, false), Executed);
	IO.AddKeyEvent(ImGuiKey_S, false);
	EXPECT_EQ(Saves, 1);
	EXPECT_EQ(Calls, 3);
	EXPECT_EQ(Press(false, true), Blocked);
	EXPECT_EQ(Calls, 3);
}

namespace
{
	class FAppliedPackageEdit final : public Durin::FCommandChange
	{
	public:

		auto ToString() const -> std::string override { return "Edit Asset"; }
		auto Revert(Durin::DObject*) -> void override
		{}
		auto Apply(Durin::DObject*) -> void override
		{}
	};


}

TEST(FEditorTransactorOwnershipTests, OwnsTransientBufferAndClearsOpenHistoryOnShutdown)
{
	std::expected<void, Durin::FPropertySnapshotError> SnapshotResult;
	Durin::Testing::InitializeAssetSystemForTests();
	auto* Editor = Durin::NewObject<Durin::DEditorEngine>();
	ASSERT_NE(Editor, nullptr);
	auto* Buffer = Durin::Cast<Durin::DTransBuffer>(Editor->GetTransactor());
	ASSERT_NE(Buffer, nullptr);
	EXPECT_EQ(Buffer->GetOuter(), Editor);
	EXPECT_TRUE(Buffer->HasAnyObjectFlags(Durin::EObjectFlags::Transient));
	Durin::FProperty* TransProperty = Editor->GetClass()->FindPropertyByName("Trans");
	ASSERT_NE(TransProperty, nullptr);
	EXPECT_TRUE(TransProperty->HasAnyPropertyFlags(Durin::EPropertyFlags::Transient));
	{
		Durin::FScopedTransaction Missing("No active editor");
		EXPECT_FALSE(Missing.IsOutstanding());
		EXPECT_FALSE(Buffer->IsActive());
	}
	ASSERT_TRUE(Editor->ActivateEditor());
	{
		Durin::FScopedTransaction Scope("Editor transaction");
		ASSERT_TRUE(Scope.IsOutstanding());
		Scope.Cancel();
		EXPECT_FALSE(Scope.IsOutstanding());
	}

	const auto Scope = Buffer->Begin("test", "Open during shutdown");
	ASSERT_GE(Scope, 0);
	Buffer->SetPrimaryUndoObject(Editor);
	const Durin::FPropertyEditTarget Target =
		Durin::FPropertyEditTarget::ForMember(Editor, TransProperty);
	Durin::FPropertyValueSnapshotPayload Snapshot;
	std::string Error;
	ASSERT_TRUE((SnapshotResult = Durin::CapturePropertyValuePayload(TransProperty, Editor, 0, Snapshot))) << Durin::ToString(SnapshotResult.error());
	Editor->SetFlags(Durin::EObjectFlags::Transactional);
	ASSERT_TRUE(Editor->Modify(false));
	Editor->BeginDestroy();
	EXPECT_EQ(Editor->GetTransactor(), nullptr);
	EXPECT_FALSE(Buffer->CanTransact());
	EXPECT_FALSE(Buffer->IsActive());
	EXPECT_EQ(Buffer->GetQueueLength(), 0u);
	EXPECT_EQ(Buffer->GetUndoSize(), 0u);
}

TEST(FAssetEditorSessionTests, UndoToActivatedRevisionClearsDirtyState)
{
	Durin::Testing::InitializeAssetSystemForTests();
	auto* Editor = Durin::NewObject<Durin::DEditorEngine>();
	ASSERT_NE(Editor, nullptr);
	ASSERT_TRUE(Editor->ActivateEditor());
	Durin::Testing::FScopedMountRegistryFixture MountFixture;
	Durin::Testing::RegisterMountPointForTests(
		"/EditableAssetDocumentTests/",
		Durin::Testing::GetTestWorkDirectory().generic_string() + "/");
	Durin::FPackagePath PackagePath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/EditableAssetDocumentTests/UndoCheckpoint", PackagePath));
	Durin::DPackage* Package = Durin::CreatePackage(PackagePath);
	ASSERT_NE(Package, nullptr);
	Durin::DObject* Asset = Durin::NewObject<Durin::DObject>(Package, "Asset");
	ASSERT_NE(Asset, nullptr);
	Package->ClearDirty();

	Durin::FAssetEditorSession Documents;
	ASSERT_TRUE(Documents.Activate(Asset));
	auto& Transactions = *Editor->GetTransactor();
	{
		Durin::FScopedTransaction Recording("Edit Asset");
		Durin::GUndo->StoreUndo(Asset,
			std::make_unique<FAppliedPackageEdit>());
		Asset->MarkPackageDirty();
	}
	EXPECT_TRUE(Package->IsDirty());
	ASSERT_TRUE(Documents.Undo());
	EXPECT_FALSE(Package->IsDirty());
	ASSERT_TRUE(Documents.Redo());
	EXPECT_TRUE(Package->IsDirty());
	const auto UndoLabel = Documents.GetUndoDescription();
	EXPECT_EQ(UndoLabel, "Edit Asset");
	Transactions.Reset();
	EXPECT_TRUE(Documents.GetUndoDescription().empty());
	EXPECT_EQ(UndoLabel, "Edit Asset");

	Durin::MarkObjectHierarchyAsGarbage(Package);
	Durin::MarkAsGarbage(Editor);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FEditorWorkspaceManagerTests, WindowCloseRequestsCanBeDeferredAndRepeated)
{
	Durin::MWindow Window;
	int Requests = 0;
	Window.SetCloseRequestHandler([&Requests] { ++Requests; });
	Window.RequestCloseWindow();
	Window.RequestCloseWindow();
	EXPECT_EQ(Requests, 2);
	// No Mona application exists: reaching destruction instead of the handler would fail.
	Window.SetCloseRequestHandler({});
}

TEST(FAssetPickerTests, AppliesExactAndDerivedClassPolicies)
{
	EXPECT_TRUE(Durin::AssetPicker::MatchesClass(
		Durin::DMaterialInstance::StaticClass(),
		Durin::DMaterialInterface::StaticClass(),
		Durin::EAssetClassPolicy::Derived
	));
	EXPECT_FALSE(Durin::AssetPicker::MatchesClass(
		Durin::DMaterialInstance::StaticClass(),
		Durin::DMaterialInterface::StaticClass(),
		Durin::EAssetClassPolicy::Exact
	));
	EXPECT_TRUE(Durin::AssetPicker::MatchesClass(
		Durin::DMaterialInterface::StaticClass(),
		Durin::DMaterialInterface::StaticClass(),
		Durin::EAssetClassPolicy::Exact
	));
	EXPECT_TRUE(Durin::AssetPicker::MatchesClass(
		Durin::DTexture2D::StaticClass(),
		Durin::DTexture::StaticClass(),
		Durin::EAssetClassPolicy::Derived
	));
	EXPECT_TRUE(Durin::AssetPicker::MatchesClass(
		Durin::DTextureCube::StaticClass(),
		Durin::DTexture::StaticClass(),
		Durin::EAssetClassPolicy::Derived
	));
	EXPECT_FALSE(Durin::AssetPicker::MatchesClass(
		Durin::DTexture::StaticClass(),
		Durin::DTexture2D::StaticClass(),
		Durin::EAssetClassPolicy::Derived
	));
}

TEST(FAssetPickerTests, DisplaysAssetNamesIndependentlyOfPackageNames)
{
	using namespace Durin;
	EXPECT_EQ(AssetPicker::GetAssetPathDisplayName("/Game/Props/Furniture.Chair"), "Chair");
	EXPECT_EQ(AssetPicker::GetAssetPathDisplayName("/Game/Props/Furniture.Table"), "Table");
	EXPECT_EQ(AssetPicker::GetAssetPathDisplayName("/Game/Props/Furniture"), "Furniture");
	EXPECT_TRUE(AssetPicker::GetAssetPathDisplayName({}).empty());
}

TEST(FAssetPickerTests, KeepsLoadedAssetsInTheSamePackageDistinct)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	Testing::FScopedMountRegistryFixture MountFixture;
	Testing::RegisterMountPointForTests(
		"/AssetPickerTests/", Testing::GetTestWorkDirectory().generic_string() + "/");
	FPackagePath PackagePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/AssetPickerTests/Furniture", PackagePath));
	DPackage* Package = CreatePackage(PackagePath);
	ASSERT_NE(Package, nullptr);
	DObject* Chair = NewObject<DObject>(Package, "Chair");
	DObject* Table = NewObject<DObject>(Package, "Table");
	ASSERT_NE(Chair, nullptr);
	ASSERT_NE(Table, nullptr);
	EXPECT_EQ(AssetPicker::GetAssetPathOrNone(Chair), "/AssetPickerTests/Furniture.Chair");
	EXPECT_EQ(AssetPicker::GetAssetPathOrNone(Table), "/AssetPickerTests/Furniture.Table");
	EXPECT_EQ(AssetPicker::GetAssetPathOrNone(nullptr), "None");
	MarkObjectHierarchyAsGarbage(Package);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FAssetPickerTests, CommitRechecksCatalogPolicyAndExactExportBeforeCallingOwner)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	Testing::FScopedMountRegistryFixture MountFixture;
	Testing::RegisterMountPointForTests("/CommitPicker/", Testing::GetTestWorkDirectory().generic_string() + "/");
	FPackagePath Package;
	FTopLevelAssetPath First, Second;
	ASSERT_TRUE(FPackagePath::TryCreate("/CommitPicker/Shared", Package));
	ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Package, "First", First));
	ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Package, "Second", Second));
	auto Original = CaptureAssetRegistryPublication();
	auto Publication = Original;
	Publication.Assets.emplace(Package, FPackageData{
		.PackagePath = Package,
		.TopLevelAssets = {{.AssetPath = First, .AssetClassName = "Durin::DMaterial"},
			{.AssetPath = Second, .AssetClassName = "Durin::DMaterial"}},
		.FormatVersion = ObjectPackage::DastFormatVersion, .ObjectCount = 2});
	Publication.ReferenceFingerprints.emplace(Package, FAssetPackageFingerprint{.ReaderVersion = ObjectPackage::DastFormatVersion});
	ASSERT_TRUE(PublishAssetRegistryPublication(std::move(Publication)));
	std::vector<std::string> Writes;
	std::string Error;
	FAssetPickerConfig Binding{
		.RequiredClass = DObject::StaticClass(), .ClassPolicy = EAssetClassPolicy::Exact,
		.AssignmentMode = EAssetAssignmentMode::AssetPath, .bAllowNone = false,
		.AssignPathSelection = [&](std::string_view Path, std::string&) { Writes.emplace_back(Path); return true; }};
	EXPECT_FALSE(AssetPicker::Commit(Binding, &First, Error));
	Binding.ClassPolicy = EAssetClassPolicy::Derived;
	Binding.PathPrefixFilter = "/Other/";
	EXPECT_FALSE(AssetPicker::Commit(Binding, &First, Error));
	Binding.PathPrefixFilter = "/CommitPicker/";
	Binding.AcceptsAsset = [](const FAssetData& Data) { return Data.AssetPath.ToString().ends_with(".Second"); };
	EXPECT_FALSE(AssetPicker::Commit(Binding, &First, Error));
	EXPECT_FALSE(AssetPicker::Commit(Binding, nullptr, Error));
	EXPECT_TRUE(Writes.empty());
	EXPECT_TRUE(AssetPicker::Commit(Binding, &Second, Error)) << Error;
	EXPECT_EQ(Writes, std::vector<std::string>{Second.ToString()});
	EXPECT_FALSE(FindResidentPackage(Package));
	Binding.bAllowNone = true;
	EXPECT_TRUE(AssetPicker::Commit(Binding, nullptr, Error));
	Original.ExpectedRevision = GetAssetCatalogRevision();
	ASSERT_TRUE(PublishAssetRegistryPublication(std::move(Original)));
	EXPECT_FALSE(AssetPicker::Commit(Binding, &Second, Error));
	EXPECT_EQ(Writes, (std::vector<std::string>{Second.ToString(), ""}));
}

TEST(FAssetPickerTests, SearchTracksItemUpdatesAndReopeningQueriesCurrentAssets)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	Durin::Testing::FScopedTaskEnvironment Tasks({.bGameThreadExecutor = true});
	Testing::FScopedMountRegistryFixture MountFixture;
	Testing::RegisterMountPointForTests("/PickerSameFrame/", Testing::GetTestWorkDirectory().generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/PickerSameFrame/TransientCandidates", Path));
	const FAssetPickerConfig Config{
		.RequiredClass = DObject::StaticClass(), .PathPrefixFilter = "/PickerSameFrame/", .MaxSearchResults = 1};
	auto Search = AssetPicker::CreateSearch();
	auto CheckSearch = [&](std::string_view Name, bool Truncated = false) {
		Search->Update(Config, "Needle");
		EXPECT_EQ(Search->IsTruncated(), Truncated);
		if (Name.empty()) EXPECT_TRUE(Search->Matches().empty());
		else
		{
			ASSERT_EQ(Search->Matches().size(), 1u);
			EXPECT_EQ(Search->Matches().front().GetAssetName(), Name);
		}
	};
	CheckSearch({});
	auto* Package = CreatePackage(Path);
	auto* First = NewObject<DObject>(Package, "NeedleOne");
	ASSERT_NE(First, nullptr);
	EXPECT_NE(NewObject<DObject>(Package, "NeedleTwo"), nullptr);
	// The open list changes when the queued item events are published.
	CheckSearch({});
	ProcessThreadUntilIdle();
	CheckSearch("NeedleOne", true);
	ASSERT_FALSE(Search->Matches().empty());
	const auto OldPath = Search->Matches().front();
	ASSERT_TRUE(First->Rename("Other"));
	ProcessThreadUntilIdle();
	EXPECT_FALSE(Search->IsSelectable(OldPath));
	CheckSearch("NeedleTwo");
	EXPECT_TRUE(UnloadPackage(Package, EAssetPackageUnloadPolicy::DiscardUnsaved));
	ProcessThreadUntilIdle();
	CheckSearch({});

	// A resident package shadows all on-disk exports. Unloading reveals them again.
	auto Original = CaptureAssetRegistryPublication();
	auto Publication = Original;
	FPackageData DiskPackage{.PackagePath = Path, .FormatVersion = ObjectPackage::DastFormatVersion, .ObjectCount = 2};
	for (const char* Name : {"DiskNeedleOne", "DiskNeedleTwo"})
	{
		FTopLevelAssetPath AssetPath;
		ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Path, Name, AssetPath));
		DiskPackage.TopLevelAssets.push_back({.AssetPath = AssetPath, .AssetClassName = "Durin::DMaterial"});
	}
	Publication.Assets.emplace(Path, std::move(DiskPackage));
	Publication.ReferenceFingerprints.emplace(Path, FAssetPackageFingerprint{.ReaderVersion = ObjectPackage::DastFormatVersion});
	Search.reset();
	ASSERT_TRUE(PublishAssetRegistryPublication(std::move(Publication)));
	Search = AssetPicker::CreateSearch();
	CheckSearch("DiskNeedleOne", true);
	Package = CreatePackage(Path);
	ProcessThreadUntilIdle();
	CheckSearch({});
	EXPECT_TRUE(UnloadPackage(Package, EAssetPackageUnloadPolicy::DiscardUnsaved));
	ProcessThreadUntilIdle();
	CheckSearch("DiskNeedleOne", true);
	Search.reset();
	Original.ExpectedRevision = GetAssetCatalogRevision();
	EXPECT_TRUE(PublishAssetRegistryPublication(std::move(Original)));
}

TEST(FAssetPickerTests, FiltersCandidatesByPathPrefix)
{
	EXPECT_TRUE(Durin::AssetPicker::MatchesPathPrefix("/Engine/Materials/Default", {}));
	EXPECT_TRUE(Durin::AssetPicker::MatchesPathPrefix("/Game/Levels/Default", "/Game/"));
	EXPECT_TRUE(Durin::AssetPicker::MatchesPathPrefix("/Game/Levels/Default", "/Game/Levels/"));
	EXPECT_FALSE(Durin::AssetPicker::MatchesPathPrefix("/Engine/Levels/Default", "/Game/"));
	EXPECT_FALSE(Durin::AssetPicker::MatchesPathPrefix("/Gameplay/Levels/Default", "/Game/"));
}

namespace
{
	using namespace Durin;
	struct FSlowTaskModalTests : testing::Test, Testing::FModalTestHost
	{
		double Now = 0;
		FFeedbackContext Feedback{[this] { return Now; }};
		FSlowTaskDialogPresenter Presenter{[this](const auto& Window, const auto& Content) { return Mount(Window, Content); }};
	};

	TEST_F(FSlowTaskModalTests, DelayedTasksReturnFocusAndIgnoreLateCancelForTheNextTask)
	{
		EXPECT_FALSE(Presenter.Tick(Feedback));
		EXPECT_FALSE(App.GetActiveModalWindow());
		FSlowTask Task(100, "Preparing workspace", Feedback);
		Task.MakeDialogDelayed(.25, true);
		Now = .24;
		EXPECT_FALSE(Presenter.Tick(Feedback));
		EXPECT_FALSE(App.GetActiveModalWindow());
		Now = .25;
		Task.SetProgress(.5, "Loading settings");
		Task.SetDetails("Project settings and plugins");
		EXPECT_FALSE(Presenter.Tick(Feedback));
		auto First = App.GetActiveModalWindow();
		ASSERT_TRUE(First);
		EXPECT_EQ(First->GetParentWindow(), Owner);
		App.PrepareSurfaces();
		App.OnWindowCloseRequested(Native);
		EXPECT_EQ(App.GetWindows().size(), 2u);
		Key(First->GetNativeWindow(), EKey::Enter);
		Task.Complete();
		FSlowTask Next(0, "Opening level", Feedback);
		Next.MakeDialog(true);
		EXPECT_FALSE(Presenter.Tick(Feedback));
		EXPECT_FALSE(Next.ShouldCancel());
		ASSERT_TRUE(App.GetActiveModalWindow());
		EXPECT_NE(First, App.GetActiveModalWindow());
		EXPECT_FALSE(First->GetNativeWindow()->IsVisible());
		Next.Fail("Stopped");
		EXPECT_FALSE(Presenter.Tick(Feedback));
		EXPECT_FALSE(App.GetActiveModalWindow());
		EXPECT_EQ(App.GetFocusedWindow(), Native);
		EXPECT_EQ(App.GetWindows().size(), 1u);
	}

	TEST_F(FSlowTaskModalTests, BlockingCheckpointDeliversCancellationWithoutAnEngineFrame)
	{
		FScopedSlowTask Task(0, "Verifying Delete", Feedback);
		Task.MakeDialog(true);
		const auto Logic = GFrameCounter;
		const auto Render = GRenderFrameCounter;
		int Pumps = 0;
		Native->Pump = [&] {
			++Pumps;
			ASSERT_TRUE(App.GetActiveModalWindow());
			Key(App.GetActiveModalWindow()->GetNativeWindow(), EKey::Enter);
		};
		Presenter.TickBlocking(Feedback);
		EXPECT_EQ(Pumps, 1);
		EXPECT_TRUE(Task.ShouldCancel());
		EXPECT_EQ(Logic, GFrameCounter);
		EXPECT_EQ(Render, GRenderFrameCounter);
		EXPECT_FALSE(Presenter.Tick(Feedback));
		EXPECT_TRUE(App.GetActiveModalWindow());
		Task.Cancel();
		Presenter.TickBlocking(Feedback);
		EXPECT_FALSE(App.GetActiveModalWindow());
	}

	TEST_F(FSlowTaskModalTests, CancelCannotCrossFeedbackContextsWithMatchingLocalIds)
	{
		FSlowTask First(0, "First", Feedback);
		First.MakeDialog(true);
		Presenter.Tick(Feedback);
		ASSERT_TRUE(App.GetActiveModalWindow());
		App.OnWindowCloseRequested(App.GetActiveModalWindow()->GetNativeWindow());
		FFeedbackContext Other;
		FSlowTask Second(0, "Second", Other);
		Second.MakeDialog(true);
		ASSERT_EQ(First.GetSnapshot()->Id, Second.GetSnapshot()->Id);
		EXPECT_FALSE(Presenter.Tick(Other));
		EXPECT_FALSE(Second.ShouldCancel());
		Other.Retire();
		Presenter.Tick(Other);
		EXPECT_FALSE(App.GetActiveModalWindow());
	}

	TEST_F(FSlowTaskModalTests, ScopeExitAndOwnerRetirementReleaseModality)
	{
		FSlowTask Task(1, "Checking packages", Feedback);
		Task.MakeDialog();
		{
			FSlowTaskDialogPresenter Scoped([this](const auto& Window, const auto& Body) { return Mount(Window, Body); });
			Scoped.TickBlocking(Feedback);
			ASSERT_TRUE(App.GetActiveModalWindow());
		}
		EXPECT_FALSE(App.GetActiveModalWindow());
		EXPECT_EQ(App.GetFocusedWindow(), Native);
		Presenter.Tick(Feedback);
		ASSERT_TRUE(App.GetActiveModalWindow());
		Owner->RequestDestroyWindow();
		App.FlushPendingWindowDestroys();
		EXPECT_FALSE(App.GetActiveModalWindow());
		Presenter.Close();
		EXPECT_TRUE(App.GetWindows().empty());
		EXPECT_FALSE(Task.ShouldCancel());
	}

	TEST_F(FSlowTaskModalTests, NativeCloseRequestsCancelOnlyForTheEligibleTask)
	{
		FScopedSlowTask Parent(2, "Outer", Feedback);
		Parent.MakeDialog(false);
		Presenter.Tick(Feedback);
		ASSERT_TRUE(App.GetActiveModalWindow());
		auto NativeTask = App.GetActiveModalWindow()->GetNativeWindow();
		App.OnWindowCloseRequested(NativeTask);
		EXPECT_FALSE(Presenter.Tick(Feedback));
		EXPECT_FALSE(Parent.ShouldCancel());
		ASSERT_TRUE(App.GetActiveModalWindow());
		EXPECT_EQ(App.GetActiveModalWindow()->GetNativeWindow(), NativeTask);
		{
			FScopedSlowTask Child(1, "Inner", Feedback);
			Child.MakeDialog(true);
			Presenter.Tick(Feedback);
			ASSERT_TRUE(App.GetActiveModalWindow());
			App.OnWindowCloseRequested(App.GetActiveModalWindow()->GetNativeWindow());
			EXPECT_TRUE(Presenter.Tick(Feedback));
			EXPECT_TRUE(Child.ShouldCancel());
			EXPECT_FALSE(Presenter.Tick(Feedback));
		}
		EXPECT_TRUE(Parent.ShouldCancel());
		Presenter.Tick(Feedback);
		ASSERT_TRUE(App.GetActiveModalWindow());
		Parent.Cancel();
		Presenter.Tick(Feedback);
		EXPECT_FALSE(App.GetActiveModalWindow());
	}

	TEST_F(FSlowTaskModalTests, ProjectedProgressReturnsCancelWithoutMutatingTheSnapshot)
	{
		FSlowTaskSnapshot Task{.Title = "Importing", .Message = "Loading assets", .bCanCancel = true};
		EXPECT_FALSE(Presenter.Tick(Task));
		ASSERT_TRUE(App.GetActiveModalWindow());
		App.PrepareSurfaces();
		Key(App.GetActiveModalWindow()->GetNativeWindow(), EKey::Escape);
		EXPECT_TRUE(Presenter.Tick(Task));
		EXPECT_FALSE(Task.bCancelRequested);
		App.OnWindowCloseRequested(App.GetActiveModalWindow()->GetNativeWindow());
		EXPECT_FALSE(Presenter.Tick(Task));
		Task.Status = ESlowTaskStatus::Completed;
		EXPECT_FALSE(Presenter.Tick(Task));
		EXPECT_FALSE(App.GetActiveModalWindow());
	}
}
