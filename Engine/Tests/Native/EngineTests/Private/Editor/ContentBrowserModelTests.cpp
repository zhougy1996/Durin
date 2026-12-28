#include "Editor/AssetPackageTestSupport.h"
#include "ThumbnailManagerTestSupport.h"
#include "Editor/ContentBrowserModelFixture.h"
#include "Editor/EditorEngine.h"
#include "Thumbnail/ThumbnailRenderer.h"
#include "Thumbnail/ThumbnailManager.h"
#include "Editor/EditorEngineTestSupport.h"
#include "Editor/ContentBrowserQueryTestSupport.h"
#include "Editor/ContentBrowserItemTestSupport.h"
#include "ContentBrowserItemAttributeHelpers.h"
#include "NativeAssetBuildTestSupport.h"
#include "Modules/ModuleManager.h"
#include "NativePackageUnloadTestSupport.h"
#include "Asset/RegistryOperations.h"
#include "Asset/Load.h"
#include "NativeAssetTestSupport.h"
#include "Panels/ContentBrowserModel.h"
#include "Assets/ContentBrowserThumbnailReferences.h"

#include "Asset/AssetCompilingManager.h"
#include "AssetRegistry/Publication.h"
#include "AssetTools/IAssetTools.h"
#include "DObject/Class.h"
#include "DObject/Package.h"
#include "Engine/World.h"
#include "Asset/PackageSerialization.h"
#include "Asset/Redirector.h"
#include "AssetRegistry/Catalog.h"
#include "AssetRegistry/Scan.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"
#include "Misc/ContentMountPaths.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeTestSupport.h"
#include "StaticMesh/StaticMesh.h"
#include "AssetForge/Builtins/StaticMeshImport.h"
#include "StaticMesh/StaticMeshFactoryTestSupport.h"
#include "AssetForge/Builtins/StaticMeshImportData.h"
#include "Thumbnail/AssetThumbnailPool.h"

#include <gtest/gtest.h>

#include "NativeDObjectTestSupport.h"

namespace
{
	using namespace Durin;
	using Durin::ContentBrowser::EContentBrowserItemKind;
	using namespace Durin::ContentBrowser::Private;

	auto AssetItem(const FPackagePath& Path) -> FStorageItemFixture
	{
		return {.Kind = EContentBrowserItemKind::Asset,
			.VirtualPath = Testing::MakePackageLeafTopLevelAssetPathForTests(Path).ToString(),
			.PackagePath = Path};
	}

	class FContentBrowserModelTests : public testing::Test
	{
	protected:
		void SetUp() override
		{
			Root = Durin::Testing::GetTestWorkDirectory()
				/ "ContentBrowserModel"
				/ testing::UnitTest::GetInstance()->current_test_info()->name();
			std::error_code Ec;
			Durin::Testing::RemoveTestWorkDirectory(Root, Ec);
			std::filesystem::create_directories(Root / "Content/A");
			std::filesystem::create_directories(Root / "Content/B");
			const std::array Definitions{
				FMountPoint{
					.VirtualRoot = "/ContentBrowserTests/",
					.Owner = EMountOwner::Test,
					.Root = Root / "Content",
					.bAutoScan = true,
					.bContentWritable = true}};
			Registry =
				std::make_unique<Testing::FScopedMountRegistryFixture>(
					Definitions);
			ASSERT_TRUE(Registry->IsValid()) << Registry->GetError();
			Testing::ResetMountedAssetRuntime("/ContentBrowserTests/");
		}

		static void TearDownTestSuite()
		{
			Testing::ResetMountedAssetRuntime("/ContentBrowserTests/");
		}

		std::filesystem::path Root;
		std::unique_ptr<Testing::FScopedMountRegistryFixture> Registry;
	};

	// A deterministic filesystem pause proves UI requests return before enumeration
	// finishes. The guard releases it even when a fatal test assertion exits early.
	struct FBrowserScanGate
	{
		std::mutex Mutex;
		std::condition_variable Changed;
		bool bStarted = false;
		bool bReleased = false;
		bool bCanceled = false;
		auto Pause(const Tasks::FCancellationToken& Token) -> void
		{
			std::unique_lock Lock(Mutex);
			if (bReleased) return;
			bStarted = true;
			Changed.notify_all();
			EXPECT_TRUE(Changed.wait_for(Lock, std::chrono::seconds(10), [&] { return bReleased; }));
			bCanceled = Token.IsCanceled();
		}
		auto WaitUntilStarted(std::function<void()> Pump = {}) -> bool
		{
			std::unique_lock Lock(Mutex);
			if (!Pump) return Changed.wait_for(Lock, std::chrono::seconds(5), [&] { return bStarted; });
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			while (!bStarted && std::chrono::steady_clock::now() < Deadline)
			{
				Lock.unlock();
				Pump();
				Lock.lock();
				Changed.wait_until(Lock, std::min(Deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(1)), [&] { return bStarted; });
			}
			return bStarted;
		}
		auto Release() -> void
		{
			std::lock_guard Lock(Mutex);
			bReleased = true;
			Changed.notify_all();
		}
	};

	auto AddCaptureObserver(FProviderQueryFixture& Query) -> FVirtualBrowserQuerySource&
	{
		auto* Source = NewObject<FVirtualBrowserQuerySource>(Query.GetServiceForTesting(), {});
		Source->UseCompiledCapture = true;
		Query.AddSource(*Source);
		return *Source;
	}

	struct FScopedCapturePause
	{
		std::shared_ptr<FBrowserScanGate> Gate = std::make_shared<FBrowserScanGate>();

		explicit FScopedCapturePause(FVirtualBrowserQuerySource& Source)
		{
			Source.BeforeCapture = [State = Gate](const auto& Token) { State->Pause(Token); };
		}
		~FScopedCapturePause() { Gate->Release(); }
	};

	class FRouteOnlyThumbnailRenderer final : public DThumbnailRenderer
	{
		DURIN_TEST_THUMBNAIL_RENDERER(FRouteOnlyThumbnailRenderer)
	public:
		auto CanVisualizeAsset(DObject*) const -> bool override { return true; }
		auto Draw(DObject*, FThumbnailDrawContext&) -> void override { ADD_FAILURE() << "Unexpected drawing."; }

	};
} // namespace

TEST_F(FContentBrowserModelTests, MaintainsHistoryAndTruncatesForwardBranch)
{
	FProviderQueryFixture ModelSource;
	FContentBrowserModel Model(ModelSource);
	ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content/A").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content/B").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_EQ(Model.GetHistory().size(), 2);
	ASSERT_TRUE(Model.NavigateHistory(-1));
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_EQ(Model.GetHistoryIndex(), 0);
	EXPECT_EQ(
		Model.GetCurrentPhysicalPath(),
		std::filesystem::absolute(Root / "Content/A")
			.lexically_normal()
			.generic_string());

	ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_EQ(Model.GetHistory().size(), 2);
	EXPECT_EQ(Model.GetHistoryIndex(), 1);
	EXPECT_FALSE(Model.NavigateHistory(1));
	FContentBrowserModelFixtureAccess::Wait(Model);
}

TEST_F(FContentBrowserModelTests, IndexedProjectionRetainsSourceItemsAcrossRequeryAndDestruction)
{
	FContentBrowserItemRange Original;
	const Durin::ContentBrowser::FContentBrowserItem* First = nullptr;
	{
		FProviderQueryFixture ModelSource;
		const auto Directory = (Root / "Content").generic_string();
		const auto Snapshot = ModelSource.MakeSnapshot(ItemDescriptions({
			{.Name = "B", .VirtualPath = "/ContentBrowserTests/B", .PhysicalPath = Directory + "/B", .FileSize = 10},
			{.Name = "A", .VirtualPath = "/ContentBrowserTests/A", .PhysicalPath = Directory + "/A", .FileSize = 20}}));
		Original = ContentBrowserQuery::Project(Snapshot, Directory, {});
		ASSERT_EQ(Original.size(), 2);
		First = &Original.front();
		const auto Sorted = ContentBrowserQuery::Project(Snapshot, Directory, {.SortColumn = EContentBrowserSortColumn::Size});
		ASSERT_EQ(Sorted.size(), 2);
		EXPECT_EQ(Sorted.front().GetItemName(), "B");
		EXPECT_EQ(&Sorted[1], First);
		const auto Filtered = ContentBrowserQuery::Project(Snapshot, Directory, {.Search = "/ContentBrowserTests/B"});
		ASSERT_EQ(Filtered.size(), 1);
		EXPECT_EQ(&Filtered.front(), &Original[1]);
	}
	ASSERT_EQ(Original.size(), 2);
	EXPECT_EQ(&Original.front(), First);
	EXPECT_EQ(Original.front().GetItemName(), "A");
	EXPECT_EQ(std::distance(Original.begin(), Original.end()), 2);
	EXPECT_EQ((Original.end() - 1)->GetItemName(), "B");
}

TEST_F(FContentBrowserModelTests, QueryKeepsStableTiesAndCopiesOnlySelectedCommandInputs)
{
	FProviderQueryFixture Provider;
	const auto Snapshot = Provider.MakeSnapshot(ItemDescriptions({
		{.Name = "Same", .PhysicalPath = "/content/first", .Extension = ".txt"},
		{.Name = "Same", .PhysicalPath = "/content/second", .Extension = ".txt"},
		{.Kind = EContentBrowserItemKind::Folder, .Name = "Folder", .PhysicalPath = "/content/folder"},
		{.Name = "Hidden", .PhysicalPath = "/content/.hidden/entry"},
		{.Name = "Outside", .PhysicalPath = "/outside/entry"}}));
	FContentBrowserQuerySettings Query;
	Query.SortColumn = EContentBrowserSortColumn::Type;
	Query.bSortAscending = false;
	const auto Projection = ContentBrowserQuery::Project(Snapshot, "/content", Query);
	ASSERT_EQ(Projection.size(), 3);
	EXPECT_EQ(Projection[0].GetItemName(), "Folder");
	EXPECT_EQ(ItemAttributes::PhysicalPath(Projection[1]), "/content/first");
	EXPECT_EQ(ItemAttributes::PhysicalPath(Projection[2]), "/content/second");
	const auto Selected = ContentBrowserQuery::CopySelection(Projection,
		{Projection[2].GetItemKey(), Snapshot->Items[3].GetItemKey()});
	ASSERT_EQ(Selected.size(), 1);
	EXPECT_EQ(ItemAttributes::PhysicalPath(Selected.front()), "/content/second");
	Query.Search = "Hidden";
	EXPECT_TRUE(ContentBrowserQuery::Project(Snapshot, "/content", Query).empty());
	Query.bShowHiddenFiles = true;
	EXPECT_EQ(ContentBrowserQuery::Project(Snapshot, "/content", Query).size(), 1);
	EXPECT_TRUE(ContentBrowserQuery::Project({}, "/content", Query).empty());
}

TEST_F(FContentBrowserModelTests, BulkPayloadVisibilityDoesNotDependOnOwnershipOrHiddenFileSettings)
{
	FProviderQueryFixture Provider;
	const auto Snapshot = Provider.MakeSnapshot(ItemDescriptions({
		{.Kind = EContentBrowserItemKind::Asset, .Name = "Mesh", .PhysicalPath = "/content/Mesh.dasset"},
		{.Name = "Mesh.dbulk", .PhysicalPath = "/content/Mesh.dbulk"},
		{.Name = "Orphan.DBULK", .PhysicalPath = "/content/Orphan.DBULK"},
		{.Name = "Mesh.fbx", .PhysicalPath = "/content/Mesh.fbx"},
		{.Name = "settings.json", .PhysicalPath = "/content/settings.json"},
		{.Name = "README.md", .PhysicalPath = "/content/README.md"},
		{.Name = "Nested.dbulk", .PhysicalPath = "/content/sub/Nested.dbulk"},
		{.Name = ".hidden.txt", .PhysicalPath = "/content/.hidden.txt"},
		{.Kind = EContentBrowserItemKind::Folder, .Name = "folder.dbulk", .PhysicalPath = "/content/folder.dbulk"}}));
	FContentBrowserQuerySettings Query;
	EXPECT_EQ(ContentBrowserQuery::Project(Snapshot, "/content", Query).size(), 5);
	Query.TypeFilter = EContentBrowserTypeFilter::Files;
	EXPECT_EQ(ContentBrowserQuery::Project(Snapshot, "/content", Query).size(), 4);
	Query.bShowHiddenFiles = true;
	EXPECT_EQ(ContentBrowserQuery::Project(Snapshot, "/content", Query).size(), 5);
	Query.Search = "Nested.dbulk";
	EXPECT_TRUE(ContentBrowserQuery::Project(Snapshot, "/content", Query).empty());
	Query.Search = "Orphan";
	EXPECT_TRUE(ContentBrowserQuery::Project(Snapshot, "/content", Query).empty());
	Query.Search = "Mesh";
	const auto Files = ContentBrowserQuery::Project(Snapshot, "/content", Query);
	ASSERT_EQ(Files.size(), 1);
	EXPECT_EQ(Files.front().GetItemName(), "Mesh.fbx");
	EXPECT_EQ(Snapshot->Items.size(), 9);
}

TEST_F(FContentBrowserModelTests, RepeatedNavigationToCurrentDirectoryKeepsPublishedSnapshot)
{
	FProviderQueryFixture ModelSource;
	FContentBrowserModel Model(ModelSource);
	const std::string Directory =
		std::filesystem::absolute(Root / "Content/A")
			.lexically_normal()
			.generic_string();
	std::ofstream(Directory + "/Stable.txt") << "stable";
	ASSERT_TRUE(Model.NavigateToPhysical(Directory));
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_TRUE(std::filesystem::remove(Directory + "/Stable.txt"));

	ASSERT_TRUE(Model.NavigateToPhysical(Directory));
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_EQ(Model.GetItems().size(), 1);
	EXPECT_EQ(Model.GetItems().front().GetItemName(), "Stable.txt");
	EXPECT_EQ(Model.GetHistory().size(), 1);
}

TEST_F(FContentBrowserModelTests, DirectoryNavigationPreservesTreeChildrenSnapshots)
{
	FProviderQueryFixture ModelSource;
	FContentBrowserModel Model(ModelSource);
	const std::string TreeRoot =
		std::filesystem::absolute(Root / "Content")
			.lexically_normal()
			.generic_string();
	Model.RefreshMountSnapshot();
	Model.RequestDirectoryChildrenSnapshot(TreeRoot);
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_TRUE(Model.HasDirectoryChildrenSnapshot(TreeRoot));
	ASSERT_EQ(Model.GetDirectorySnapshot(TreeRoot)->Children.size(), 2);

	ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content/A").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_TRUE(Model.HasDirectoryChildrenSnapshot(TreeRoot));
	EXPECT_EQ(Model.GetDirectorySnapshot(TreeRoot)->Children.size(), 2);
}

TEST_F(FContentBrowserModelTests, RoutesStaticMeshAssetsToThumbnails)
{
	FPackagePath AssetPath;
	ASSERT_TRUE(FPackagePath::TryCreate(
		"/ContentBrowserTests/ThumbnailMesh", AssetPath));
	const Durin::Testing::TFactoryImportResult<Durin::DStaticMesh> Imported = AssetForge::Builtins::ImportStaticMeshForTest(
		(std::filesystem::path(DURIN_TEST_DATA_DIR)
			/ "MultiSection.gltf").generic_string(), AssetPath.ToString());
	ASSERT_TRUE(Imported) << Imported.Message;
	DStaticMesh* StaticMesh = Imported.Asset;
	const FPackageCatalogEntry AssetData =
		FindPackageExact(AssetPath);
	ASSERT_NE(AssetData, nullptr);
	auto ThumbnailRegistration = Durin::FThumbnailManagerTestAccess::RegisterScoped(GetDefaultThumbnailManager(),
			Durin::MakeThumbnailRenderer<FRouteOnlyThumbnailRenderer>().Get(), AssetData->TopLevelAssets.front().AssetClassName);
	ASSERT_TRUE(ThumbnailRegistration);

	FProviderQueryFixture ModelSource;

	FContentBrowserModel Model(ModelSource);
	ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	const auto It = std::ranges::find_if(
		Model.GetItems(),
		[&](const auto& Item) {
			return ItemAttributes::PackagePath(Item) == AssetPath;
		});
	ASSERT_NE(It, Model.GetItems().end());
	const std::string ExactAssetPath =
		Testing::MakePackageLeafTopLevelAssetPathForTests(AssetPath).ToString();
	EXPECT_EQ(It->GetVirtualPath(), ExactAssetPath);
	auto& Pool = GetDefaultThumbnailManager().GetSharedPool();
	const auto Before = Pool.GetStats().Referencers;
	FContentBrowserThumbnailReferences References;
	References.BeginFrame();
	References.Request(*It, EAssetThumbnailPriority::Prefetch);
	References.Request(*It, EAssetThumbnailPriority::Visible);
	References.EndFrame();
	EXPECT_EQ(Pool.GetStats().Referencers, Before + 1);
	EXPECT_EQ(References.Find(It->GetItemKey()).State, EAssetThumbnailState::Pending);
	// A visible item can still display its saved image after its renderer is removed.
	ThumbnailRegistration = {};
	References.Request(*It, EAssetThumbnailPriority::Visible);
	EXPECT_EQ(References.Find(It->GetItemKey()).State, EAssetThumbnailState::Pending);
	References.BeginFrame();
	References.EndFrame();
	EXPECT_EQ(References.Find(It->GetItemKey()).State, EAssetThumbnailState::None);
	EXPECT_EQ(Pool.GetStats().Referencers, Before);

	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(AssetPath));
}

TEST_F(FContentBrowserModelTests, DirectoryProjectionUsesMountedPathsWithoutSyntheticChildren)
{
	const auto Content = (Root / "Content").generic_string();
	const auto Child = (Root / "Content/A").generic_string();
	EXPECT_EQ(ContentStorage::FContentMountPaths::VirtualToPhysical("/ContentBrowserTests/"), Content);
	EXPECT_EQ(ContentStorage::FContentMountPaths::VirtualToPhysical("/contentbrowsertests"), Content);
	EXPECT_EQ(ContentStorage::FContentMountPaths::VirtualToPhysical("/ContentBrowserTests/A/"), Child);
	EXPECT_EQ(ContentStorage::FContentMountPaths::PhysicalToVirtualDirectory(Child), "/ContentBrowserTests/A/");
	EXPECT_TRUE(ContentStorage::FContentMountPaths::VirtualToPhysical("/ContentBrowserTests/../Escape").empty());
	EXPECT_TRUE(ContentStorage::FContentMountPaths::VirtualToPhysical("/ContentBrowserTests//A").empty());
	EXPECT_TRUE(ContentStorage::FContentMountPaths::VirtualToPhysical("/Unknown/A").empty());
	EXPECT_EQ(ContentStorage::FContentMountPaths::VirtualToPhysical("/ContentBrowserTests/Missing/"),
		(Root / "Content/Missing").generic_string());
}

TEST_F(FContentBrowserModelTests, RejectsExcludedMountsAndClearsStaleCurrentDirectory)
{
	Registry.reset();
	std::filesystem::create_directories(Root / "Excluded");
	const std::array Definitions{
		FMountPoint{
			.VirtualRoot = "/ContentBrowserTests/",
			.Owner = EMountOwner::Test,
			.Root = Root / "Content",
			.bAutoScan = true,
			.bContentWritable = true},
		FMountPoint{
			.VirtualRoot = "/ContentBrowserExcluded/",
			.Owner = EMountOwner::Test,
			.Root = Root / "Excluded",
			.bAutoScan = false,
			.bContentWritable = true}};
	Registry = std::make_unique<Testing::FScopedMountRegistryFixture>(
		Definitions);
	ASSERT_TRUE(Registry->IsValid()) << Registry->GetError();

	FProviderQueryFixture ModelSource;

	FContentBrowserModel Model(ModelSource);
	Model.RefreshMountSnapshot();
	ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_FALSE(Model.NavigateToPhysical((Root / "Excluded").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_TRUE(Model.PhysicalToVirtualDirectory(
		(Root / "Excluded").generic_string()).empty());
	EXPECT_EQ(
		Model.GetCurrentPhysicalPath(),
		std::filesystem::absolute(Root / "Content")
			.lexically_normal()
			.generic_string());

	Registry.reset();
	std::filesystem::create_directories(Root / "Replacement");
	const std::array ReplacementDefinitions{
		FMountPoint{
			.VirtualRoot = "/ContentBrowserReplacement/",
			.Owner = EMountOwner::Test,
			.Root = Root / "Replacement",
			.bAutoScan = true,
			.bContentWritable = true}};
	Registry = std::make_unique<Testing::FScopedMountRegistryFixture>(
		ReplacementDefinitions);
	ASSERT_TRUE(Registry->IsValid()) << Registry->GetError();
	Model.RefreshMountSnapshot();
	EXPECT_TRUE(Model.GetCurrentPhysicalPath().empty());
	EXPECT_FALSE(Model.NavigateToPhysical((Root / "Content").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_TRUE(Model.NavigateToPhysical((Root / "Replacement").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
}

TEST_F(FContentBrowserModelTests, ListsGameMountBeforeEngineMount)
{
	Registry.reset();
	std::filesystem::create_directories(Root / "EngineContent");
	std::filesystem::create_directories(Root / "GameContent");
	const std::array Definitions{
		FMountPoint{
			.VirtualRoot = "/Engine/",
			.Owner = EMountOwner::Engine,
			.Root = Root / "EngineContent",
			.bAutoScan = true},
		FMountPoint{
			.VirtualRoot = "/Game/",
			.Owner = EMountOwner::ActiveProject,
			.Root = Root / "GameContent",
			.bAutoScan = true}};
	Registry = std::make_unique<Testing::FScopedMountRegistryFixture>(
		Definitions);
	ASSERT_TRUE(Registry->IsValid()) << Registry->GetError();

	FProviderQueryFixture ModelSource;

	FContentBrowserModel Model(ModelSource);
	Model.RefreshMountSnapshot();
	ASSERT_EQ(Model.GetMounts().size(), 2u);
	EXPECT_EQ(Model.GetMounts()[0].VirtualRoot, "/Game/");
	EXPECT_EQ(Model.GetMounts()[1].VirtualRoot, "/Engine/");
}

TEST_F(FContentBrowserModelTests, RefreshesMountSnapshotAfterRegistryReplacementAndRestoration)
{
	FProviderQueryFixture ModelSource;
	FContentBrowserModel Model(ModelSource);
	Model.RefreshMountSnapshot();
	ASSERT_EQ(Model.GetMounts().size(), 1u);
	const std::string OriginalRoot = Model.GetMounts()[0].PhysicalRoot;
	const auto* OriginalSnapshot = Model.GetMounts().data();
	Model.RefreshMountSnapshot();
	EXPECT_EQ(Model.GetMounts().data(), OriginalSnapshot);

	// Same virtual mount, different physical root and write policy must invalidate the cache.
	const std::array Definitions{FMountPoint{
		.VirtualRoot = "/ContentBrowserTests/", .Owner = EMountOwner::Test,
		.Root = Root / "Content/A", .bAutoScan = true, .bContentWritable = false}};
	{
		Testing::FScopedMountRegistryFixture Replacement(Definitions);
		ASSERT_TRUE(Replacement.IsValid()) << Replacement.GetError();
		Model.RefreshMountSnapshot();
		ASSERT_EQ(Model.GetMounts().size(), 1u);
		EXPECT_NE(Model.GetMounts()[0].PhysicalRoot, OriginalRoot);
		EXPECT_FALSE(Model.GetMounts()[0].bContentWritable);
	}
	Model.RefreshMountSnapshot();
	ASSERT_EQ(Model.GetMounts().size(), 1u);
	EXPECT_EQ(Model.GetMounts()[0].PhysicalRoot, OriginalRoot);
	EXPECT_TRUE(Model.GetMounts()[0].bContentWritable);
}

TEST_F(FContentBrowserModelTests, AssetLifecycleNotificationsRefreshCreationSaveRenameAndDiscard)
{
	FProviderQueryFixture ModelSource;
	FContentBrowserModel Model(ModelSource);
	ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content/A").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	FPackagePath Path, DiscardPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/ContentBrowserTests/A/Live", Path));
	ASSERT_TRUE(FPackagePath::TryCreate("/ContentBrowserTests/A/Discard", DiscardPath));
	(void)CaptureAssetQuerySnapshot();
	FContentChangeBatch PendingChanges;
	const auto Changed = OnAssetQueryChanged().AddLambda([&](const FContentChangeBatch& Batch) { PendingChanges.bFullRefresh |= Batch.bFullRefresh; PendingChanges.Changes.insert(PendingChanges.Changes.end(), Batch.Changes.begin(), Batch.Changes.end()); });
	struct FUnsubscribe { FDelegateHandle Handle; ~FUnsubscribe() { OnAssetQueryChanged().Remove(Handle); } } Unsubscribe{Changed};
	auto FlushEvents = [&] { (void)CaptureAssetQuerySnapshot(); EXPECT_TRUE(Model.ApplyContentChanges(std::exchange(PendingChanges, {})));
	FContentBrowserModelFixtureAccess::Wait(Model); };

	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	FlushEvents();
	ASSERT_EQ(Model.GetItems().size(), 1u);
	EXPECT_TRUE(Model.GetItems().front().CanDuplicate());
	EXPECT_EQ(ItemAttributes::Unsigned(Model.GetItems().front(), ContentBrowser::ContentBrowserItemAttributes::ItemDiskSize), 0u);

	Material->Rename("Renamed");
	FlushEvents();
	ASSERT_EQ(Model.GetItems().size(), 1u);
	EXPECT_TRUE(Model.GetItems().front().GetVirtualPath().ends_with(".Renamed"));

	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	FlushEvents();
	ASSERT_EQ(Model.GetItems().size(), 1u);
	EXPECT_GT(ItemAttributes::Unsigned(Model.GetItems().front(), ContentBrowser::ContentBrowserItemAttributes::ItemDiskSize), 0u);

	ASSERT_TRUE(UnloadPackage(Path));
	FlushEvents();
	EXPECT_EQ(Model.GetItems().size(), 1u);

	DMaterial* Unsaved = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(DiscardPath, Unsaved));
	FlushEvents();
	ASSERT_EQ(Model.GetItems().size(), 2u);

	ASSERT_TRUE(UnloadPackage(DiscardPath, EAssetPackageUnloadPolicy::DiscardUnsaved));
	FlushEvents();
	EXPECT_EQ(Model.GetItems().size(), 1u);
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST_F(FContentBrowserModelTests, UnsavedPackageUsesOneFilenameForAllExports)
{
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/ContentBrowserTests/Mixed/Shared", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_TRUE(Package);
	ASSERT_TRUE(NewObject<DWorld>(Package, "First", EObjectFlags::Public | EObjectFlags::Standalone));
	ASSERT_TRUE(NewObject<DMaterial>(Package, "Sibling", EObjectFlags::Public | EObjectFlags::Standalone));
	auto CheckPaths = [&](size_t Count, const char* Filename) {
		FProviderQueryFixture ModelSource;
		FContentBrowserModel Model(ModelSource);
		ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content").generic_string()));
		FContentBrowserModelFixtureAccess::Wait(Model);
		ASSERT_TRUE(Model.RevealAsset("/ContentBrowserTests/Mixed/Shared.First").IsValid());
		FContentBrowserModelFixtureAccess::Wait(Model);
		ASSERT_EQ(Model.GetItems().size(), Count);
		for (const auto& Item : Model.GetItems())
			EXPECT_EQ(std::filesystem::path(ItemAttributes::PhysicalPath(Item)).filename(), Filename);
	};
	ASSERT_NO_FATAL_FAILURE(CheckPaths(2, "Shared.dmap"));
	ASSERT_FALSE(NewObject<DWorld>(Package, "Second", EObjectFlags::Public | EObjectFlags::Standalone));
	ASSERT_NO_FATAL_FAILURE(CheckPaths(2, "Shared.dmap"));
}

TEST_F(FContentBrowserModelTests, ShowsAndRevealsUnsavedAssetsWithoutCreatingDirectories)
{
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/ContentBrowserTests/Unsaved/Nested/Material", Path));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	const auto Directory = Root / "Content/Unsaved/Nested";
	EXPECT_FALSE(std::filesystem::exists(Directory));
	EXPECT_FALSE(FindPackageExact(Path));
	{
		FProviderQueryFixture ModelSource;
		FContentBrowserModel Model(ModelSource);
		ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content").generic_string()));
		FContentBrowserModelFixtureAccess::Wait(Model);
		EXPECT_TRUE(std::ranges::any_of(Model.GetItems(), [](const auto& Item) {
			return Item.IsFolder() && Item.GetItemName() == "Unsaved";
		}));
		EXPECT_FALSE(!Model.RevealAsset(Testing::MakePackageLeafTopLevelAssetPathForTests(Path).ToString()).IsValid());
		FContentBrowserModelFixtureAccess::Wait(Model);
		ASSERT_EQ(Model.GetItems().size(), 1u);
		EXPECT_EQ(ItemAttributes::PackagePath(Model.GetItems()[0]), Path);
		EXPECT_EQ(ItemAttributes::String(Model.GetItems()[0], ContentBrowser::ContentBrowserItemAttributes::Class), DMaterial::StaticClass()->GetQualifiedName().ToString());
		Model.RequestDirectoryChildrenSnapshot((Root / "Content/Unsaved").generic_string());
		FContentBrowserModelFixtureAccess::Wait(Model);
		const auto Children = Model.GetDirectorySnapshot((Root / "Content/Unsaved").generic_string());
		ASSERT_TRUE(Children);
		EXPECT_EQ(Children->Children, std::vector<std::filesystem::path>{Directory});
		EXPECT_TRUE(Model.GetEnumerationDiagnostics().empty());
		EXPECT_FALSE(std::filesystem::exists(Directory));
	}
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	FProviderQueryFixture ModelSource;
	FContentBrowserModel Model(ModelSource);
	ASSERT_TRUE(Model.NavigateToPhysical(Directory.generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_EQ(Model.GetItems().size(), 1u);
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(Path));
}

TEST_F(FContentBrowserModelTests, RevealAssetClearsFiltersAndPublishesTarget)
{
	FPackagePath AssetPath;
	ASSERT_TRUE(FPackagePath::TryCreate(
		"/ContentBrowserTests/A/RevealTarget", AssetPath));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(AssetPath, Material));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));

	FProviderQueryFixture ModelSource;

	FContentBrowserModel Model(ModelSource);
	ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content/A").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	Model.SetTypeFilter(EContentBrowserTypeFilter::Files);
	FContentBrowserModelFixtureAccess::Wait(Model);
	Model.SetSearch("does-not-match");
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_TRUE(Model.GetItems().empty());

	const auto Revealed = Model.RevealAsset(
		Testing::MakePackageLeafTopLevelAssetPathForTests(AssetPath).ToString());
	FContentBrowserModelFixtureAccess::Wait(Model);

	EXPECT_FALSE(!Revealed.IsValid());
	EXPECT_TRUE(Model.GetSearch().empty());
	EXPECT_EQ(Model.GetTypeFilter(), EContentBrowserTypeFilter::All);
	EXPECT_TRUE(std::ranges::any_of(
		Model.GetItems(),
		[&](const auto& Item) {
			return Item.GetItemKey() == Revealed;
		}));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(AssetPath));
}

TEST_F(FContentBrowserModelTests, SingleAssetPackageUsesPackageNameAfterRelocation)
{
	FPackagePath SourcePath;
	FPackagePath DestinationPath;
	ASSERT_TRUE(FPackagePath::TryCreate(
		"/ContentBrowserTests/DisplayNameSource", SourcePath));
	ASSERT_TRUE(FPackagePath::TryCreate(
		"/ContentBrowserTests/DisplayNameDestination", DestinationPath));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(SourcePath, Material));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	const FAssetRenameData Rename{TWeakObjectPtr<DObject>(Material), "/ContentBrowserTests", DestinationPath.GetPackageName()};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Rename, 1}));

	FProviderQueryFixture ModelSource;

	FContentBrowserModel Model(ModelSource);
	ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	FTopLevelAssetPath RelocatedAssetPath;
	ASSERT_TRUE(FTopLevelAssetPath::TryCreate(
		DestinationPath, DestinationPath.GetPackageName(), RelocatedAssetPath));
	const auto Revealed = Model.RevealAsset(RelocatedAssetPath.ToString());
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_TRUE(Revealed.IsValid());
	const auto It = std::ranges::find_if(
		Model.GetItems(), [&](const auto& Item) {
			return Item.GetItemKey() == Revealed;
		});
	ASSERT_NE(It, Model.GetItems().end());
	EXPECT_EQ(It->GetItemName(), "DisplayNameDestination");
	EXPECT_EQ(It->GetVirtualPath(), RelocatedAssetPath.ToString());
	EXPECT_TRUE(Testing::RemoveAssetPackageForTests(SourcePath));
	EXPECT_TRUE(Testing::RemoveAssetPackageForTests(DestinationPath));
}

TEST_F(FContentBrowserModelTests, RevealPhysicalItemPublishesNewFolderHiddenByFilters)
{
	FProviderQueryFixture ModelSource;
	FContentBrowserModel Model(ModelSource);
	ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	Model.SetTypeFilter(EContentBrowserTypeFilter::Files);
	FContentBrowserModelFixtureAccess::Wait(Model);
	Model.SetSearch("does-not-match");
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_TRUE(Model.GetItems().empty());

	const auto Created = Root / "Content/New Folder";
	ASSERT_TRUE(std::filesystem::create_directory(Created));

	const auto Revealed = Model.RevealPhysicalItem(Created.generic_string());
	FContentBrowserModelFixtureAccess::Wait(Model);

	EXPECT_EQ(Revealed, Durin::ContentBrowser::FContentBrowserItemKey(Durin::ContentBrowser::EContentBrowserItemFlags::Type_Folder, Model.PhysicalToVirtualDirectory(Created.generic_string()), {}));
	EXPECT_TRUE(Model.GetSearch().empty());
	EXPECT_EQ(Model.GetTypeFilter(), EContentBrowserTypeFilter::All);
	EXPECT_TRUE(std::ranges::any_of(
		Model.GetItems(),
		[&](const auto& Item) {
			return Item.IsFolder()
				&& Item.GetItemKey() == Revealed;
		}));
}

TEST_F(FContentBrowserModelTests, DefersRecursiveEnumerationUntilSearchStarts)
{
	const std::filesystem::path ScanRoot = Root / "Content/DeferredSearch";
	std::filesystem::create_directories(ScanRoot / "Nested");
	{
		std::ofstream DirectFile(ScanRoot / "Direct.txt");
		DirectFile << "direct";
		std::ofstream NestedFile(ScanRoot / "Nested/Needle.txt");
		NestedFile << "needle";
	}

	FProviderQueryFixture ModelSource;

	FContentBrowserModel Model(ModelSource);
	auto& Observer = AddCaptureObserver(ModelSource);
	bool Recursive = true;
	Observer.BeforeCompile = [&](const auto& Filter) { Recursive = Filter.bRecursive; };
	ASSERT_TRUE(Model.NavigateToPhysical(ScanRoot.generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_FALSE(Recursive);

	Observer.BeforeCompile = [&](const auto& Filter) { Recursive = Filter.bRecursive; };
	Model.SetSearch("needle");
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_TRUE(Recursive);
	ASSERT_EQ(Model.GetItems().size(), 1);
	EXPECT_EQ(Model.GetItems().front().GetItemName(), "Needle.txt");

	Model.SetSearch(std::string_view{});
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_FALSE(std::ranges::any_of(Model.GetItems(),
		[](const auto& Item) { return Item.GetItemName() == "Needle.txt"; }));
}

TEST_F(FContentBrowserModelTests, ShowsOrdinaryFilesByDefaultAndHidesAssetPackages)
{
	{
		std::ofstream RawSource(Root / "Content/Raw.png");
		RawSource << "raw";
		std::ofstream AssetPackage(Root / "Content/Raw.dasset");
		AssetPackage << "package";
		std::ofstream(Root / "Content/Raw.dbulk") << "bulk";
		std::ofstream(Root / "Content/Orphan.DBULK") << "orphan";
	}
	FProviderQueryFixture ModelSource;
	FContentBrowserModel Model(ModelSource);
	ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	const auto File = std::ranges::find(Model.GetItems(), "Raw.png", [](const auto& Item) { return Item.GetItemName(); });
	ASSERT_NE(File, Model.GetItems().end());
	EXPECT_FALSE(File->IsFolder());
	EXPECT_FALSE(File->IsAsset());
	EXPECT_EQ(ItemAttributes::String(*File, ContentBrowser::ContentBrowserItemAttributes::Extension), ".png");
	EXPECT_EQ(ItemAttributes::Unsigned(*File, ContentBrowser::ContentBrowserItemAttributes::ItemDiskSize), 3);
	EXPECT_TRUE(std::ranges::none_of(
		Model.GetItems(),
		[](const auto& Item) {
			return Item.GetItemName() == "Raw.dasset" || Item.GetItemName() == "Raw.dbulk" || Item.GetItemName() == "Orphan.DBULK";
		}));
}

TEST_F(FContentBrowserModelTests, KeepsPublishedChildrenStableWhileDistinctSnapshotsGrowCache)
{
	const std::filesystem::path TreeRoot = Root / "Content/StableTreeCache";
	constexpr size_t BranchCount = 256;
	std::vector<std::filesystem::path> Branches;
	Branches.reserve(BranchCount);
	for (size_t Index = 0; Index < BranchCount; ++Index)
	{
		std::filesystem::path Branch = TreeRoot / std::format("Branch{:03}", Index);
		std::filesystem::create_directories(Branch);
		Branches.push_back(std::move(Branch));
	}

	FProviderQueryFixture ModelSource;

	FContentBrowserModel Model(ModelSource);
	ASSERT_TRUE(Model.NavigateToPhysical(TreeRoot.generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	Model.RequestDirectoryChildrenSnapshot(TreeRoot.generic_string());
	FContentBrowserModelFixtureAccess::Wait(Model);
	const auto PublishedChildrenSnapshot = Model.GetDirectorySnapshot(TreeRoot.generic_string());
	ASSERT_TRUE(PublishedChildrenSnapshot);
	const auto& PublishedChildren = PublishedChildrenSnapshot->Children;
	ASSERT_EQ(PublishedChildren.size(), BranchCount);
	const std::filesystem::path* PublishedStorage = PublishedChildren.data();
	const std::vector<std::filesystem::path> ExpectedChildren(
		PublishedChildren.begin(), PublishedChildren.end());

	for (const std::filesystem::path& Branch : Branches)
		Model.RequestDirectoryChildrenSnapshot(Branch.generic_string());
	FContentBrowserModelFixtureAccess::Wait(Model);

	EXPECT_EQ(PublishedChildren.data(), PublishedStorage);
	EXPECT_TRUE(std::ranges::equal(PublishedChildren, ExpectedChildren));
}

TEST_F(FContentBrowserModelTests, AsyncPublishedSnapshotsSurviveTaskResetRefreshAndModelDestruction)
{
	const auto Directory = (Root / "Content/Owned").generic_string();
	std::filesystem::create_directories(std::filesystem::path(Directory) / "Original");
	FContentBrowserItemRange RetainedItems;
	std::shared_ptr<const FContentBrowserDirectorySnapshot> RetainedTree;
	{
		FProviderQueryFixture ModelSource;
		FContentBrowserModel Model(ModelSource);
		ASSERT_TRUE(Model.NavigateToPhysical(Directory));
		Model.RequestDirectoryChildrenSnapshot(Directory);
		FContentBrowserModelFixtureAccess::Wait(Model);
		RetainedItems = Model.GetItems();
		RetainedTree = Model.GetDirectorySnapshot(Directory);
		ASSERT_EQ(RetainedItems.size(), 1);
		ASSERT_TRUE(RetainedTree);
		ASSERT_EQ(RetainedTree->Children.size(), 1);
		EXPECT_FALSE(Model.PumpPendingSnapshots());

		std::filesystem::create_directories(std::filesystem::path(Directory) / "Next");
		Model.RefreshItemsSnapshot();
		Model.RequestDirectoryChildrenSnapshot(Directory);
		FContentBrowserModelFixtureAccess::Wait(Model);
		EXPECT_EQ(Model.GetItems().size(), 2);
		const auto NextTree = Model.GetDirectorySnapshot(Directory);
		ASSERT_TRUE(NextTree);
		EXPECT_EQ(NextTree->Children.size(), 2);
		EXPECT_NE(NextTree, RetainedTree);
	}
	ASSERT_EQ(RetainedItems.size(), 1);
	EXPECT_EQ(RetainedItems.front().GetItemName(), "Original");
	EXPECT_EQ(RetainedItems.front().GetVirtualPath(), "/ContentBrowserTests/Owned/Original");
	ASSERT_EQ(RetainedTree->Children.size(), 1);
	EXPECT_EQ(RetainedTree->Children.front().filename(), "Original");
}

TEST_F(FContentBrowserModelTests, AsyncNavigationCancelsAndCoalescesOldRequests)
{
	const auto A = Root / "Content/A";
	const auto B = Root / "Content/B";
	const auto C = Root / "Content/C";
	std::filesystem::create_directories(A / "Old");
	std::filesystem::create_directories(B / "Skipped");
	std::filesystem::create_directories(C / "Latest");
	FProviderQueryFixture ModelSource;
	auto& Observer = AddCaptureObserver(ModelSource);
	FContentBrowserModel Model(ModelSource);
	FScopedCapturePause Pause(Observer);
	ASSERT_TRUE(Model.NavigateToPhysical(A.generic_string()));
	ASSERT_TRUE(Pause.Gate->WaitUntilStarted());
	EXPECT_TRUE(Model.IsLoading());
	EXPECT_TRUE(Model.GetItems().empty());
	ASSERT_TRUE(Model.NavigateToPhysical(B.generic_string()));
	ASSERT_TRUE(Model.NavigateToPhysical(C.generic_string()));
	Pause.Gate->Release();
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_FALSE(Model.IsLoading());
	ASSERT_EQ(Model.GetItems().size(), 1);
	EXPECT_EQ(Model.GetItems().front().GetItemName(), "Latest");
	EXPECT_TRUE(Pause.Gate->bCanceled);
	EXPECT_EQ(Observer.CaptureCalls->load(), 2);
	EXPECT_EQ(Model.GetCurrentPhysicalPath(), C.generic_string());
}

TEST_F(FContentBrowserModelTests, AsyncSearchPublishesUsingLatestQueryWithoutRestartingCapture)
{
	const auto A = Root / "Content/A";
	std::filesystem::create_directories(A / "Nested/Needle");
	FProviderQueryFixture ModelSource;
	FContentBrowserModel Model(ModelSource);
	ASSERT_TRUE(Model.NavigateToPhysical(A.generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	auto& Observer = AddCaptureObserver(ModelSource);
	FScopedCapturePause Pause(Observer);
	Model.SetSearch("unmatched");
	ASSERT_TRUE(Pause.Gate->WaitUntilStarted());
	Model.SetSearch("Needle");
	Model.SetSort(EContentBrowserSortColumn::Name, false);
	Pause.Gate->Release();
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_EQ(Observer.CaptureCalls->load(), 1);
	ASSERT_EQ(Model.GetItems().size(), 1);
	EXPECT_EQ(Model.GetItems().front().GetItemName(), "Needle");
}

TEST_F(FContentBrowserModelTests, AsyncTreeDiscardsResultsInvalidatedDuringEnumeration)
{
	const auto A = Root / "Content/A";
	std::filesystem::create_directory(A / "Old");
	FProviderQueryFixture ModelSource;
	FContentBrowserModel Model(ModelSource);
	FScopedCapturePause Pause(AddCaptureObserver(ModelSource));
	Model.RequestDirectoryChildrenSnapshot(A.generic_string());
	(void)Model.PumpPendingSnapshots();
	ASSERT_TRUE(Pause.Gate->WaitUntilStarted());
	Model.CancelPendingSnapshots();
	Pause.Gate->Release();
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_FALSE(Model.HasDirectoryChildrenSnapshot(A.generic_string()));
	std::filesystem::create_directory(A / "New");
	Model.RequestDirectoryChildrenSnapshot(A.generic_string());
	FContentBrowserModelFixtureAccess::Wait(Model);
	const auto Published = Model.GetDirectorySnapshot(A.generic_string());
	ASSERT_NE(Published, nullptr);
	EXPECT_EQ(Published->Children.size(), 2);
	Model.CancelPendingSnapshots();
	EXPECT_EQ(Published->Children.size(), 2);
}

TEST_F(FContentBrowserModelTests, AsyncRevealReturnsIdentityBeforeDirectoryCaptureCompletes)
{
	const auto Folder = Root / "Content/A/Revealed";
	std::filesystem::create_directory(Folder);
	FProviderQueryFixture ModelSource;
	FContentBrowserModel Model(ModelSource);
	FScopedCapturePause Pause(AddCaptureObserver(ModelSource));
	const auto Revealed = Model.RevealPhysicalItem(Folder.generic_string());
	ASSERT_TRUE(Revealed.IsValid());
	EXPECT_EQ(Revealed.GetVirtualPath(), "/ContentBrowserTests/A/Revealed");
	// Reveal can replace a capture whose cancellation has not yet retired.
	// Keep the normal owner pump progressing so the replacement can be submitted.
	ASSERT_TRUE(Pause.Gate->WaitUntilStarted([&] { (void)Model.PumpPendingSnapshots(); }));
	EXPECT_TRUE(Model.IsLoading());
	Pause.Gate->Release();
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_EQ(Model.GetItems().size(), 1);
	EXPECT_EQ(Model.GetItems().front().GetItemKey(), Revealed);
}

TEST_F(FContentBrowserModelTests, RetainedDirectorySnapshotSurvivesInvalidationAndModelDestruction)
{
	std::shared_ptr<const FContentBrowserDirectorySnapshot> Published;
	const std::string TreeRoot = (Root / "Content").generic_string();
	{
		FProviderQueryFixture ModelSource;
		FContentBrowserModel Model(ModelSource);
		ASSERT_TRUE(Model.NavigateToPhysical(TreeRoot));
		FContentBrowserModelFixtureAccess::Wait(Model);
		Model.RequestDirectoryChildrenSnapshot(TreeRoot);
		FContentBrowserModelFixtureAccess::Wait(Model);
		Published = Model.GetDirectorySnapshot(TreeRoot);
		ASSERT_NE(Published, nullptr);
		ASSERT_EQ(Published->Children.size(), 2);
		std::filesystem::create_directory(Root / "Content/C");
		Model.RefreshItemsSnapshot();
		FContentBrowserModelFixtureAccess::Wait(Model);
		EXPECT_FALSE(Model.HasDirectoryChildrenSnapshot(TreeRoot));
		Model.RequestDirectoryChildrenSnapshot(TreeRoot);
		FContentBrowserModelFixtureAccess::Wait(Model);
		const auto Next = Model.GetDirectorySnapshot(TreeRoot);
		ASSERT_NE(Next, nullptr);
		EXPECT_NE(Next, Published);
		EXPECT_EQ(Next->Children.size(), 3);
	}
	EXPECT_EQ(Published->Children.size(), 2);
	EXPECT_EQ(Published->Children.front().filename(), "A");
}

TEST_F(FContentBrowserModelTests, SearchEditsAndViewSettingsReuseCapturedData)
{
	std::filesystem::create_directories(Root / "Content/A/Nested");
	FProviderQueryFixture ModelSource;
	auto& Observer = AddCaptureObserver(ModelSource);
	FContentBrowserModel Model(ModelSource);
	ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	Model.SetSearch("Nested");
	FContentBrowserModelFixtureAccess::Wait(Model);
	const auto Captures = Observer.CaptureCalls->load();
	ASSERT_EQ(Model.GetItems().size(), 1);
	Model.SetSearch("Nest");
	FContentBrowserModelFixtureAccess::Wait(Model);
	Model.SetSort(EContentBrowserSortColumn::Modified, false);
	FContentBrowserModelFixtureAccess::Wait(Model);
	Model.SetShowHiddenFiles(true);
	FContentBrowserModelFixtureAccess::Wait(Model);
	Model.SetTypeFilter(EContentBrowserTypeFilter::Files);
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_EQ(Observer.CaptureCalls->load(), Captures);
	ASSERT_EQ(Model.GetItems().size(), 1);
	EXPECT_EQ(Model.GetItems().front().GetItemName(), "Nested");
}

TEST_F(FContentBrowserModelTests, LimitsTraversalDiagnosticsAcrossTreeRequests)
{
	FProviderQueryFixture Query;
	FContentBrowserModel Model(Query);
	for (int Index = 0; Index < 12; ++Index)
	{
		const auto Path = Root / "Content" / std::format("NotADirectory{}", Index);
		std::ofstream(Path) << "file";
		Model.RequestDirectoryChildrenSnapshot(Path.generic_string());
	}
	FContentBrowserModelFixtureAccess::Wait(Model);
	const auto& Diagnostics = Model.GetEnumerationDiagnostics();
	ASSERT_EQ(Diagnostics.size(), 8u);
	EXPECT_FALSE(Diagnostics.front().Message.empty());
	EXPECT_FALSE(Diagnostics.front().PhysicalPath.empty());
}

TEST_F(FContentBrowserModelTests, StagesDeepTreeRequestsWithoutInvalidatingAncestorSpan)
{
	const std::filesystem::path TreeRoot = Root / "Content/DeepStableTreeCache";
	constexpr size_t Depth = 16;
	std::vector<std::filesystem::path> Chain;
	Chain.reserve(Depth);
	std::filesystem::path Parent = TreeRoot;
	for (size_t Level = 0; Level < Depth; ++Level)
	{
		const size_t SiblingCount = Level == 0 ? 64 : 8;
		for (size_t Sibling = 0; Sibling < SiblingCount; ++Sibling)
			std::filesystem::create_directories(
				Parent / std::format("Sibling{:02}", Sibling));
		std::filesystem::path Child = Parent / std::format("Chain{:02}", Level);
		std::filesystem::create_directories(Child);
		Chain.push_back(Child);
		Parent = std::move(Child);
	}

	FProviderQueryFixture ModelSource;

	FContentBrowserModel Model(ModelSource);
	ASSERT_TRUE(Model.NavigateToPhysical(TreeRoot.generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	Model.RequestDirectoryChildrenSnapshot(TreeRoot.generic_string());
	EXPECT_FALSE(Model.HasDirectoryChildrenSnapshot(TreeRoot.generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	const auto RootChildrenSnapshot = Model.GetDirectorySnapshot(TreeRoot.generic_string());
	ASSERT_TRUE(RootChildrenSnapshot);
	const auto& RootChildren = RootChildrenSnapshot->Children;
	ASSERT_EQ(RootChildren.size(), 65);
	const std::filesystem::path* RootStorage = RootChildren.data();
	const std::vector<std::filesystem::path> ExpectedRootChildren(
		RootChildren.begin(), RootChildren.end());

	for (const std::filesystem::path& Directory : Chain)
	{
		Model.RequestDirectoryChildrenSnapshot(Directory.generic_string());
		EXPECT_FALSE(Model.HasDirectoryChildrenSnapshot(Directory.generic_string()));
		EXPECT_EQ(RootChildren.data(), RootStorage);
		EXPECT_TRUE(std::ranges::equal(RootChildren, ExpectedRootChildren));

		FContentBrowserModelFixtureAccess::Wait(Model);
		EXPECT_TRUE(Model.HasDirectoryChildrenSnapshot(Directory.generic_string()));
		EXPECT_EQ(RootChildren.data(), RootStorage);
		EXPECT_TRUE(std::ranges::equal(RootChildren, ExpectedRootChildren));
	}
}

TEST_F(FContentBrowserModelTests, FiltersFilesSeparatelyAndKeepsHiddenContentOptIn)
{
	const std::string RootPath =
		std::filesystem::absolute(Root / "Content").lexically_normal().generic_string();
	FProviderQueryFixture ModelSource;
	const auto Snapshot = ModelSource.MakeSnapshot(ItemDescriptions({
		{.Kind = EContentBrowserItemKind::Folder,
			.Name = ".internal",
			.PhysicalPath = RootPath + "/.internal"},
		{.Kind = EContentBrowserItemKind::Asset,
			.Name = "Stone",
			.PhysicalPath = RootPath + "/Stone.dasset",
			.AssetClassName = "Durin::DTexture2D"},
		{.Kind = EContentBrowserItemKind::File,
			.Name = "Stone.png",
			.PhysicalPath = RootPath + "/Stone.png",
			.Extension = ".png"},
		{.Kind = EContentBrowserItemKind::File,
			.Name = "notes.txt",
			.PhysicalPath = RootPath + "/.internal/notes.txt",
			.Extension = ".txt"},
	}));
	auto Items = ContentBrowserQuery::Project(Snapshot, RootPath, {});
	ASSERT_EQ(Items.size(), 2);
	Items = ContentBrowserQuery::Project(Snapshot, RootPath, {.TypeFilter = EContentBrowserTypeFilter::Files});
	ASSERT_EQ(Items.size(), 1);
	EXPECT_EQ(Items.front().GetItemName(), "Stone.png");
	Items = ContentBrowserQuery::Project(Snapshot, RootPath, {.TypeFilter = EContentBrowserTypeFilter::Files, .bShowHiddenFiles = true});
	ASSERT_EQ(Items.size(), 2);
	EXPECT_TRUE(std::ranges::any_of(
		Items,
		[](const auto& Item) { return Item.GetItemName() == ".internal"; }));
	Items = ContentBrowserQuery::Project(Snapshot, RootPath, {.Search = "notes", .TypeFilter = EContentBrowserTypeFilter::Files, .bShowHiddenFiles = true});
	ASSERT_EQ(Items.size(), 1);
	EXPECT_EQ(Items.front().GetItemName(), "notes.txt");
}

TEST_F(FContentBrowserModelTests, HidesRedirectorsButPreservesFoldersAndSupportsExplicitFilter)
{
	const std::string RootPath =
		std::filesystem::absolute(Root / "Content").lexically_normal().generic_string();
	FSoftObjectPath Destination;
	ASSERT_TRUE(FSoftObjectPath::TryCreate(
		"/ContentBrowserTests/Final/Stone.Stone", Destination));
	FPackagePath RedirectorPackagePath;
	ASSERT_TRUE(FPackagePath::TryCreate(
		"/ContentBrowserTests/OldStone", RedirectorPackagePath));
	FProviderQueryFixture ModelSource;
	const auto Snapshot = ModelSource.MakeSnapshot(ItemDescriptions({
		{.Kind = EContentBrowserItemKind::Folder,
			.Name = "Aliases",
			.VirtualPath = "/ContentBrowserTests/Aliases",
			.PhysicalPath = RootPath + "/Aliases"},
		{.Kind = EContentBrowserItemKind::Redirector,
			.Name = "OldStone",
			.VirtualPath = "/ContentBrowserTests/OldStone.OldStone",
			.PackagePath = RedirectorPackagePath,
			.PhysicalPath = RootPath + "/OldStone.dasset",
			.AssetClassName = "Durin::DAssetRedirector",
			.RedirectDestination = Destination},
	}));
	auto Items = ContentBrowserQuery::Project(Snapshot, RootPath, {});
	ASSERT_EQ(Items.size(), 1u);
	EXPECT_TRUE(Items.front().IsFolder());
	Items = ContentBrowserQuery::Project(Snapshot, RootPath, {.bShowRedirectors = true});
	ASSERT_EQ(Items.size(), 2u);
	EXPECT_TRUE(std::ranges::any_of(
		Items, [](const auto& Item) {
			return Item.IsRedirector();
		}));
	Items = ContentBrowserQuery::Project(Snapshot, RootPath, {.TypeFilter = EContentBrowserTypeFilter::Redirectors});
	ASSERT_EQ(Items.size(), 2u);
	EXPECT_TRUE(std::ranges::any_of(
		Items, [](const auto& Item) {
			return Item.IsRedirector()
				&& Item.GetItemName() == "OldStone";
		}));
	Items = ContentBrowserQuery::Project(Snapshot, RootPath, {.Search = "Final/Stone", .TypeFilter = EContentBrowserTypeFilter::Redirectors});
	ASSERT_EQ(Items.size(), 1u);
}

TEST_F(FContentBrowserModelTests, KeepsFoldersFirstAndSortsEqualKeysStably)
{
	const std::string RootPath =
		std::filesystem::absolute(Root / "Content").lexically_normal().generic_string();
	FProviderQueryFixture ModelSource;
	const auto Snapshot = ModelSource.MakeSnapshot(ItemDescriptions({
		{.Kind = EContentBrowserItemKind::Asset,
			.Name = "Same",
			.PhysicalPath = RootPath + "/second.dasset",
			.AssetClassName = "Durin::DMaterial",
			.FileSize = 64},
		{.Kind = EContentBrowserItemKind::Folder,
			.Name = "Folder",
			.PhysicalPath = RootPath + "/Folder"},
		{.Kind = EContentBrowserItemKind::Asset,
			.Name = "Same",
			.PhysicalPath = RootPath + "/first.dasset",
			.AssetClassName = "Durin::DMaterial",
			.FileSize = 64},
	}));
	const auto Items = ContentBrowserQuery::Project(Snapshot, RootPath, {.SortColumn = EContentBrowserSortColumn::Size});

	ASSERT_EQ(Items.size(), 3);
	EXPECT_TRUE(Items[0].IsFolder());
	EXPECT_TRUE(ItemAttributes::PhysicalPath(Items[1]).ends_with("second.dasset"));
	EXPECT_TRUE(ItemAttributes::PhysicalPath(Items[2]).ends_with("first.dasset"));
}

TEST_F(FContentBrowserModelTests, RefreshesSnapshotAfterFolderMutation)
{
	FProviderQueryFixture ModelSource;
	FContentBrowserModel Model(ModelSource);
	ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	Model.RequestDirectoryChildrenSnapshot((Root / "Content").generic_string());
	FContentBrowserModelFixtureAccess::Wait(Model);
	const auto BeforeSnapshot = Model.GetDirectorySnapshot((Root / "Content").generic_string());
	ASSERT_TRUE(BeforeSnapshot);
	const size_t ChildrenBefore = BeforeSnapshot->Children.size();
	const auto Created = Root / "Content/New Folder";
	ASSERT_TRUE(std::filesystem::create_directory(Created));
	Model.RefreshItemsSnapshot();
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_FALSE(Model.HasDirectoryChildrenSnapshot(
		(Root / "Content").generic_string()));
	Model.RequestDirectoryChildrenSnapshot((Root / "Content").generic_string());
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_TRUE(Model.GetDirectorySnapshot((Root / "Content").generic_string()));
	EXPECT_EQ(
		Model.GetDirectorySnapshot((Root / "Content").generic_string())->Children.size(),
		ChildrenBefore + 1);
	EXPECT_TRUE(std::ranges::any_of(
		Model.GetItems(),
		[&](const auto& Item) {
			return ItemAttributes::PhysicalPath(Item) == Created.generic_string();
		}));
}

TEST_F(FContentBrowserModelTests, ScopedRefreshPreservesUnrelatedRowsAndTreeIdentity)
{
	const auto A = Root / "Content/A";
	const auto B = Root / "Content/AB";
	std::filesystem::create_directories(A / "Child");
	std::filesystem::create_directories(B);
	FProviderQueryFixture ModelSource;
	auto& Observer = AddCaptureObserver(ModelSource);
	FContentBrowserModel Model(ModelSource);
	ASSERT_TRUE(Model.NavigateToPhysical(A.generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	Model.RequestDirectoryChildrenSnapshot(A.generic_string());
	FContentBrowserModelFixtureAccess::Wait(Model);
	const auto Tree = Model.GetDirectorySnapshot(A.generic_string());
	const auto Captures = Observer.CaptureCalls->load();
	FContentChangeBatch Changes{.Changes = {{EContentChangeKind::Modified,
		(B / "asset.dasset").generic_string(), (B / "asset.dasset").generic_string()}}};
	EXPECT_FALSE(Model.ApplyContentChanges(Changes));
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_EQ(Observer.CaptureCalls->load(), Captures);
	EXPECT_EQ(Model.GetDirectorySnapshot(A.generic_string()), Tree);
	Changes.Changes[0].OldPhysicalPath = Changes.Changes[0].NewPhysicalPath = (A / "asset.dasset").generic_string();
	EXPECT_TRUE(Model.ApplyContentChanges(Changes));
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_GT(Observer.CaptureCalls->load(), Captures);
	EXPECT_EQ(Model.GetDirectorySnapshot(A.generic_string()), Tree);
}

TEST_F(FContentBrowserModelTests, OrdinaryItemDeltasMergeWithoutCaptureAndPreserveUnrelatedRecords)
{
	FProviderQueryFixture Query;
	ASSERT_TRUE(Query.GetServiceForTesting()->DeactivateDataSource(FName("Asset")));
	ASSERT_TRUE(Query.GetServiceForTesting()->DeactivateDataSource(FName("File")));
	auto* Source = NewObject<FVirtualBrowserQuerySource>(Query.GetServiceForTesting(), {});
	Source->UseCompiledCapture = true;
	Source->Rows = ItemDescriptions({{.Name = "First", .VirtualPath = "/ContentBrowserTests/First"},
		{.Name = "Other", .VirtualPath = "/ContentBrowserTests/Other"}});
	Query.AddSource(*Source);
	Query.GetServiceForTesting()->Tick(0.0f);
	FContentBrowserModel Model(Query);
	ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	const auto Calls = Source->CaptureCalls->load();
	const auto Original = Model.GetItems();
	auto Find = [&](std::string_view Path) -> const Durin::ContentBrowser::FContentBrowserItem* {
		const auto It = std::ranges::find_if(Model.GetItemsSnapshot(), [&](const auto& Item) { return Item.GetVirtualPath() == Path; });
		return It == Model.GetItemsSnapshot().end() ? nullptr : &*It;
	};
	const auto* Other = Find("/ContentBrowserTests/Other");
	ASSERT_NE(Other, nullptr);
	auto Description = [&](std::string Path, std::string Name) {
		return Source->BindItemData(ContentBrowser::FContentBrowserItemData(ContentBrowser::EContentBrowserItemFlags::Type_File,
			std::move(Path), std::move(Name), {}, {}));
	};
	auto Publish = [&](ContentBrowser::FContentBrowserItemDataUpdate Update) {
		Source->QueueItemDataUpdate(std::move(Update));
		Query.GetServiceForTesting()->Tick(0.0f);
		Model.PumpPendingSnapshots();
		EXPECT_EQ(Source->CaptureCalls->load(), Calls);
		EXPECT_EQ(Find("/ContentBrowserTests/Other"), Other);
	};
	Publish(ContentBrowser::FContentBrowserItemDataUpdate::MakeItemModifiedUpdate(Description("/ContentBrowserTests/First", "Changed")));
	ASSERT_NE(Find("/ContentBrowserTests/First"), nullptr);
	EXPECT_EQ(Find("/ContentBrowserTests/First")->GetItemName(), "Changed");
	EXPECT_TRUE(std::ranges::any_of(Original, [](const auto& Item) { return Item.GetItemName() == "First"; }));
	Publish(ContentBrowser::FContentBrowserItemDataUpdate::MakeItemAddedUpdate(Description("/ContentBrowserTests/New", "New")));
	Publish(ContentBrowser::FContentBrowserItemDataUpdate::MakeItemAddedUpdate(Description("/ContentBrowserTests/New", "New")));
	EXPECT_EQ(std::ranges::count_if(Model.GetItems(), [](const auto& Item) { return Item.GetVirtualPath() == "/ContentBrowserTests/New"; }), 1);
	Publish(ContentBrowser::FContentBrowserItemDataUpdate::MakeItemMovedUpdate(Description("/ContentBrowserTests/Moved", "Moved"), "/ContentBrowserTests/New"));
	EXPECT_EQ(Find("/ContentBrowserTests/New"), nullptr);
	ASSERT_NE(Find("/ContentBrowserTests/Moved"), nullptr);
	Publish(ContentBrowser::FContentBrowserItemDataUpdate::MakeItemRemovedUpdate(Description("/ContentBrowserTests/Moved", "Moved")));
	EXPECT_EQ(Find("/ContentBrowserTests/Moved"), nullptr);
	Source->Rows[0] = ItemDescriptions({{.Name = "Changed", .VirtualPath = "/ContentBrowserTests/First"}}).front();
	Model.SetSearch("Changed");
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_EQ(Model.GetItems().size(), 1u);
	EXPECT_EQ(Model.GetItems().front().GetItemName(), "Changed");
	const auto SearchCalls = Source->CaptureCalls->load();
	Source->QueueItemDataUpdate(ContentBrowser::FContentBrowserItemDataUpdate::MakeItemModifiedUpdate(Description("/ContentBrowserTests/First", "Hidden")));
	Query.GetServiceForTesting()->Tick(0.0f);
	Model.PumpPendingSnapshots();
	EXPECT_TRUE(Model.GetItems().empty());
	EXPECT_EQ(Source->CaptureCalls->load(), SearchCalls);
}

TEST_F(FContentBrowserModelTests, InFlightBaselineReplaysDeltasWithoutRestartOrResurrection)
{
	FProviderQueryFixture Query;
	auto* Data = Query.GetServiceForTesting();
	ASSERT_TRUE(Data->DeactivateDataSource(FName("Asset")));
	ASSERT_TRUE(Data->DeactivateDataSource(FName("File")));
	auto* Source = NewObject<FVirtualBrowserQuerySource>(Data, {});
	Source->UseCompiledCapture = true;
	Source->Rows = ItemDescriptions({{.Name = "Old", .VirtualPath = "/ContentBrowserTests/First"},
		{.Name = "Gone", .VirtualPath = "/ContentBrowserTests/Gone"},
		{.Name = "From", .VirtualPath = "/ContentBrowserTests/From"}});
	FScopedCapturePause Pause(*Source);
	Query.AddSource(*Source);
	Data->Tick(0.0f);
	FContentBrowserModel Model(Query);
	ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content").generic_string()));
	ASSERT_TRUE(Pause.Gate->WaitUntilStarted());
	const auto Calls = Source->CaptureCalls->load();
	auto Description = [&](std::string Name) {
		return ContentBrowser::FContentBrowserItemData(*Source, ContentBrowser::EContentBrowserItemFlags::Type_File,
			"/ContentBrowserTests/" + Name, Name, {}, {});
	};
	using FUpdate = ContentBrowser::FContentBrowserItemDataUpdate;
	Source->QueueItemDataUpdate(FUpdate::MakeItemModifiedUpdate(Description("First")));
	Source->QueueItemDataUpdate(FUpdate::MakeItemRemovedUpdate(Description("Gone")));
	Source->QueueItemDataUpdate(FUpdate::MakeItemMovedUpdate(Description("To"), "/ContentBrowserTests/From"));
	Source->QueueItemDataUpdate(FUpdate::MakeItemAddedUpdate(Description("Transient")));
	Source->QueueItemDataUpdate(FUpdate::MakeItemRemovedUpdate(Description("Transient")));
	Source->QueueItemDataUpdate(FUpdate::MakeItemAddedUpdate(Description("Live")));
	Source->QueueItemDataUpdate(FUpdate::MakeItemModifiedUpdate(Description("First")));
	Data->Tick(0.0f);
	Model.PumpPendingSnapshots();
	EXPECT_EQ(Source->CaptureCalls->load(), Calls);
	Pause.Gate->Release();
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_EQ(Model.GetItems().size(), 3u);
	for (const auto Name : {"First", "To", "Live"})
		EXPECT_TRUE(std::ranges::any_of(Model.GetItems(), [&](const auto& Item) { return Item.GetItemName() == Name; }));
	for (const auto Name : {"Old", "Gone", "From", "Transient"})
		EXPECT_FALSE(std::ranges::any_of(Model.GetItems(), [&](const auto& Item) { return Item.GetItemName() == Name; }));
	EXPECT_EQ(Source->CaptureCalls->load(), Calls);
	EXPECT_FALSE(Model.IsLoading());
}

TEST_F(FContentBrowserModelTests, BaselineBindingEventsAreReplayedBeforeFirstPublication)
{
	FProviderQueryFixture Query;
	auto* Data = Query.GetServiceForTesting();
	ASSERT_TRUE(Data->DeactivateDataSource(FName("Asset")));
	ASSERT_TRUE(Data->DeactivateDataSource(FName("File")));
	auto* Source = NewObject<FVirtualBrowserQuerySource>(Data, {});
	Source->UseCompiledCapture = true;
	Source->Rows = ItemDescriptions({{.Name = "Keep", .VirtualPath = "/ContentBrowserTests/Keep"},
		{.Name = "Gone", .VirtualPath = "/ContentBrowserTests/Gone"}});
	Query.AddSource(*Source);
	Data->Tick(0.0f);
	FContentBrowserModel Model(Query);
	ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content").generic_string()));
	Source->BeforeBind = [&] {
		Source->QueueItemDataUpdate(ContentBrowser::FContentBrowserItemDataUpdate::MakeItemRemovedUpdate(
			ContentBrowser::FContentBrowserItemData(*Source, ContentBrowser::EContentBrowserItemFlags::Type_File,
				"/ContentBrowserTests/Gone", "Gone", {}, {})));
		Data->Tick(0.0f);
		EXPECT_TRUE(Model.GetItems().empty());
	};
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_EQ(Model.GetItems().size(), 1u);
	EXPECT_EQ(Model.GetItems().front().GetItemName(), "Keep");
	EXPECT_EQ(Source->CaptureCalls->load(), 1);
}

TEST_F(FContentBrowserModelTests, FolderContributionRemovalKeepsOtherOwnerWithoutRecapture)
{
	FProviderQueryFixture Query;
	ASSERT_TRUE(Query.GetServiceForTesting()->DeactivateDataSource(FName("Asset")));
	ASSERT_TRUE(Query.GetServiceForTesting()->DeactivateDataSource(FName("File")));
	auto* Left = NewObject<FVirtualBrowserQuerySource>(Query.GetServiceForTesting(), {});
	auto* Right = NewObject<FVirtualBrowserQuerySource>(Query.GetServiceForTesting(), {});
	Right->SourceName = FName("OtherMemory");
	Left->UseCompiledCapture = Right->UseCompiledCapture = true;
	Left->Rows = Right->Rows = ItemDescriptions({{.Kind = EContentBrowserItemKind::Folder, .Name = "Shared", .VirtualPath = "/ContentBrowserTests/Shared"}});
	Query.AddSource(*Left);
	Query.AddSource(*Right);
	Query.GetServiceForTesting()->Tick(0.0f);
	FContentBrowserModel Model(Query);
	ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_EQ(Model.GetItems().size(), 1u);
	ASSERT_EQ(Model.GetItems().front().InternalItems.size(), 2u);
	const auto Original = Model.GetItems();
	const auto LeftCalls = Left->CaptureCalls->load(), RightCalls = Right->CaptureCalls->load();
	const auto Removed = Left->BindItemData(*Left->Rows.front().GetPrimaryInternalItem());
	Left->QueueItemDataUpdate(ContentBrowser::FContentBrowserItemDataUpdate::MakeItemRemovedUpdate(Removed));
	Query.GetServiceForTesting()->Tick(0.0f);
	Model.PumpPendingSnapshots();
	ASSERT_EQ(Model.GetItems().size(), 1u);
	ASSERT_EQ(Model.GetItems().front().InternalItems.size(), 1u);
	EXPECT_EQ(Model.GetItems().front().InternalItems.front().GetOwnerDataSource(), Right);
	EXPECT_EQ(Model.GetItems().front().GetItemKey(), Original.front().GetItemKey());
	EXPECT_EQ(Original.front().InternalItems.size(), 2u);
	EXPECT_EQ(Left->CaptureCalls->load(), LeftCalls);
	EXPECT_EQ(Right->CaptureCalls->load(), RightCalls);
	Right->QueueItemDataUpdate(ContentBrowser::FContentBrowserItemDataUpdate::MakeItemMovedUpdate(
		ContentBrowser::FContentBrowserItemData(*Right, ContentBrowser::EContentBrowserItemFlags::Type_Folder,
			"/ContentBrowserTests/Renamed", "Renamed", {}, {}), "/ContentBrowserTests/Shared/"));
	Query.GetServiceForTesting()->Tick(0.0f);
	Model.PumpPendingSnapshots();
	ASSERT_EQ(Model.GetItems().size(), 1u);
	EXPECT_EQ(Model.GetItems().front().GetVirtualPath(), "/ContentBrowserTests/Renamed");
	EXPECT_EQ(Left->CaptureCalls->load(), LeftCalls);
	EXPECT_EQ(Right->CaptureCalls->load(), RightCalls);
}

TEST_F(FContentBrowserModelTests, CurrentDirectoryMoveMigratesHistoryWithoutAddingNavigationEntries)
{
	FProviderQueryFixture Query;
	auto* Data = Query.GetServiceForTesting();
	ASSERT_TRUE(Data->DeactivateDataSource(FName("Asset")));
	ASSERT_TRUE(Data->DeactivateDataSource(FName("File")));
	auto* Source = NewObject<FVirtualBrowserQuerySource>(Data, {});
	Source->UseCompiledCapture = true;
	Source->Rows = ItemDescriptions({{.Name = "Leaf", .VirtualPath = "/ContentBrowserTests/Before/Nested/Leaf"}});
	Query.AddSource(*Source);
	Data->Tick(0.0f);
	const auto Before = Root / "Content/Before", After = Root / "Content/After";
	std::filesystem::create_directories(Before / "Nested");
	FContentBrowserModel Model(Query);
	ASSERT_TRUE(Model.NavigateToPhysical((Before / "Nested").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	const auto HistorySize = Model.GetHistory().size();
	const auto HistoryIndex = Model.GetHistoryIndex();
	std::filesystem::rename(Before, After);
	Source->Rows = ItemDescriptions({{.Name = "Leaf", .VirtualPath = "/ContentBrowserTests/After/Nested/Leaf"}});
	Source->QueueItemDataUpdate(ContentBrowser::FContentBrowserItemDataUpdate::MakeItemMovedUpdate(
		ContentBrowser::FContentBrowserItemData(*Source, ContentBrowser::EContentBrowserItemFlags::Type_Folder,
			"/ContentBrowserTests/After", "After", {}, {}), "/ContentBrowserTests/Before/"));
	Data->Tick(0.0f);
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_EQ(Model.GetCurrentPhysicalPath(), (After / "Nested").generic_string());
	EXPECT_EQ(Model.GetHistory().size(), HistorySize);
	EXPECT_EQ(Model.GetHistoryIndex(), HistoryIndex);
	EXPECT_EQ(Model.GetHistory()[HistoryIndex], (After / "Nested").generic_string());
	ASSERT_EQ(Model.GetItems().size(), 1u);
	EXPECT_EQ(Model.GetItems().front().GetVirtualPath(), "/ContentBrowserTests/After/Nested/Leaf");
}

TEST_F(FContentBrowserModelTests, ModifiedItemsRetainThumbnailDemandUntilReplacementIsPublished)
{
	FPackagePath FirstPath, SecondPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/ContentBrowserTests/First", FirstPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/ContentBrowserTests/Second", SecondPath));
	DMaterial *First = nullptr, *Second = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(FirstPath, First));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(SecondPath, Second));
	ASSERT_TRUE(SavePackage(First->GetPackage()));
	ASSERT_TRUE(SavePackage(Second->GetPackage()));
	auto Renderer = FThumbnailManagerTestAccess::RegisterScoped(GetDefaultThumbnailManager(),
		MakeThumbnailRenderer<FRouteOnlyThumbnailRenderer>().Get(), "Durin::DMaterial");
	ASSERT_TRUE(Renderer);
	const auto File = Root / "Content/marker.txt";
	std::ofstream(File) << "before";
	FProviderQueryFixture Query;
	FContentBrowserModel Model(Query);
	ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	const auto Original = Model.GetItems();
	ASSERT_EQ(std::ranges::count_if(Original, [](const auto& Item) { return Item.IsAsset() && !Item.IsFolder(); }), 2);
	FContentBrowserThumbnailReferences References;
	auto RequestFrame = [&] {
		References.BeginFrame();
		for (const auto& Item : Model.GetItems()) References.Request(Item, EAssetThumbnailPriority::Visible);
		References.EndFrame();
	};
	RequestFrame();
	FScopedCapturePause Pause(AddCaptureObserver(Query));
	std::ofstream(File) << "after, with updated size";
	EXPECT_TRUE(Model.ApplyContentChanges({.Changes = {{EContentChangeKind::Modified,
		File.generic_string(), File.generic_string()}}}));
	ASSERT_TRUE(Pause.Gate->WaitUntilStarted());
	for (int Frame = 0; Frame < 8; ++Frame)
	{
		RequestFrame();
		EXPECT_EQ(Model.GetItems().size(), Original.size());
		for (const auto& Item : Original)
			if (Item.IsAsset() && !Item.IsFolder()) EXPECT_EQ(References.Find(Item.GetItemKey()).State, EAssetThumbnailState::Pending);
	}
	Pause.Gate->Release();
	FContentBrowserModelFixtureAccess::Wait(Model);
	RequestFrame();
	const auto Updated = std::ranges::find_if(Model.GetItems(), [](const auto& Item) { return Item.GetItemName() == "marker.txt"; });
	ASSERT_NE(Updated, Model.GetItems().end());
	EXPECT_EQ(ItemAttributes::Unsigned(*Updated, ContentBrowser::ContentBrowserItemAttributes::ItemDiskSize), std::filesystem::file_size(File));
	// Explicit refresh/navigation still retires actionable rows immediately.
	Model.RefreshItemsSnapshot();
	EXPECT_TRUE(Model.GetItems().empty());
	FContentBrowserModelFixtureAccess::Wait(Model);
}

TEST_F(FContentBrowserModelTests, ScopedRefreshDistinguishesRecursiveSearchAndDirectoryStructure)
{
	const auto A = Root / "Content/A";
	std::filesystem::create_directories(A / "Nested");
	FProviderQueryFixture ModelSource;
	FContentBrowserModel Model(ModelSource);
	ASSERT_TRUE(Model.NavigateToPhysical(A.generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	FContentChangeBatch Changes{.Changes = {{EContentChangeKind::Added, {},
		(A / "Nested/file.txt").generic_string()}}};
	EXPECT_FALSE(Model.ApplyContentChanges(Changes));
	FContentBrowserModelFixtureAccess::Wait(Model);
	Model.SetSearch("file");
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_TRUE(Model.ApplyContentChanges(Changes));
	FContentBrowserModelFixtureAccess::Wait(Model);
	Model.SetSearch("");
	FContentBrowserModelFixtureAccess::Wait(Model);
	Model.RequestDirectoryChildrenSnapshot(A.generic_string());
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_TRUE(Model.HasDirectoryChildrenSnapshot(A.generic_string()));
	std::filesystem::create_directory(A / "New");
	EXPECT_TRUE(Model.ApplyContentChanges({.Changes = {{EContentChangeKind::Added, {},
		(A / "New").generic_string(), {}, {}, true}}}));
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_FALSE(Model.HasDirectoryChildrenSnapshot(A.generic_string()));
}

TEST_F(FContentBrowserModelTests, DirectoryRenameMigratesNavigationAndDeletionFallsBack)
{
	const auto A = Root / "Content/A";
	const auto B = Root / "Content/Renamed";
	std::filesystem::create_directories(A / "Nested");
	FProviderQueryFixture ModelSource;
	FContentBrowserModel Model(ModelSource);
	ASSERT_TRUE(Model.NavigateToPhysical(A.generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_TRUE(Model.NavigateToPhysical((A / "Nested").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	std::filesystem::rename(A, B);
	EXPECT_TRUE(Model.ApplyContentChanges({.Changes = {{EContentChangeKind::Renamed,
		A.generic_string(), B.generic_string(), {}, {}, true}}}));
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_EQ(Model.GetCurrentPhysicalPath(), (B / "Nested").generic_string());
	EXPECT_EQ(Model.GetHistory().front(), B.generic_string());
	std::filesystem::remove(B / "Nested");
	std::filesystem::remove(B);
	EXPECT_TRUE(Model.ApplyContentChanges({.Changes = {{EContentChangeKind::Removed,
		B.generic_string(), {}, {}, {}, true}}}));
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_EQ(Model.GetCurrentPhysicalPath(), (Root / "Content").generic_string());
}

TEST_F(FContentBrowserModelTests, UnrelatedChangesPreserveInFlightCaptureAndRelatedChangesCoalesce)
{
	const auto A = Root / "Content/A";
	const auto B = Root / "Content/B";
	std::filesystem::create_directory(A / "Original");
	FProviderQueryFixture ModelSource;
	FContentBrowserModel Model(ModelSource);
	auto& Observer = AddCaptureObserver(ModelSource);
	FScopedCapturePause Pause(Observer);
	ASSERT_TRUE(Model.NavigateToPhysical(A.generic_string()));
	ASSERT_TRUE(Pause.Gate->WaitUntilStarted());
	EXPECT_FALSE(Model.ApplyContentChanges({.Changes = {{EContentChangeKind::Added, {},
		(B / "Other").generic_string(), {}, {}, true}}}));
	std::filesystem::create_directory(A / "Latest");
	EXPECT_TRUE(Model.ApplyContentChanges({.Changes = {{EContentChangeKind::Added, {},
		(A / "Latest").generic_string(), {}, {}, true}}}));
	Pause.Gate->Release();
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_EQ(Observer.CaptureCalls->load(), 2);
	EXPECT_EQ(Model.GetItems().size(), 2u);
	EXPECT_FALSE(Model.IsLoading());
}

TEST_F(FContentBrowserModelTests, CatalogChangesValidateInFlightScopeWithoutGlobalCancellation)
{
	FPackagePath APath, BPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/ContentBrowserTests/A/Asset", APath));
	ASSERT_TRUE(FPackagePath::TryCreate("/ContentBrowserTests/B/Asset", BPath));
	DMaterial *AAsset = nullptr, *BAsset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(APath, AAsset));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(BPath, BAsset));
	ASSERT_TRUE(SavePackage(AAsset->GetPackage()));
	ASSERT_TRUE(SavePackage(BAsset->GetPackage()));
	FProviderQueryFixture ModelSource;
	FContentBrowserModel Model(ModelSource);
	ModelSource.GetServiceForTesting()->Tick(0.0f);
	// Retire the initial source refresh before blocking the scan of A.
	FContentBrowserModelFixtureAccess::Wait(Model);

	auto& Observer = AddCaptureObserver(ModelSource);
	FScopedCapturePause Pause(Observer);
	ASSERT_TRUE(Model.NavigateToPhysical((Root / "Content/A").generic_string()));
	ASSERT_TRUE(Pause.Gate->WaitUntilStarted());

	// Deliver each catalog delta directly. Ticking the file source here can also
	// deliver a full refresh when its initial directory scan completes.
	const auto Revision = GetAssetCatalogRevision();
	auto Publication = CaptureAssetRegistryPublication();
	Publication.Assets.at(BPath).SearchableNames = {"ChangedOutsideScope"};
	ASSERT_TRUE(PublishAssetRegistryPublication(Publication));
	const auto OutsideChanges = CaptureAssetCatalogChanges(Revision);
	ASSERT_FALSE(OutsideChanges.bFullRefresh);
	ASSERT_EQ(OutsideChanges.Changes.size(), 1u);
	EXPECT_EQ(OutsideChanges.Changes[0].Kind, EContentChangeKind::Modified);
	EXPECT_EQ(OutsideChanges.Changes[0].NewAssetPath, BPath.ToString());
	EXPECT_FALSE(Model.ApplyContentChanges(OutsideChanges));

	const auto CommittedRevision = GetAssetCatalogRevision();
	EXPECT_FALSE(PublishAssetRegistryPublication(Publication));
	EXPECT_EQ(GetAssetCatalogRevision(), CommittedRevision);
	EXPECT_TRUE(CaptureAssetCatalogChanges(CommittedRevision).Changes.empty());

	Publication = CaptureAssetRegistryPublication();
	Publication.Assets.at(APath).SearchableNames = {"ChangedInsideScope"};
	ASSERT_TRUE(PublishAssetRegistryPublication(std::move(Publication)));
	const auto InsideChanges = CaptureAssetCatalogChanges(CommittedRevision);
	ASSERT_FALSE(InsideChanges.bFullRefresh);
	ASSERT_EQ(InsideChanges.Changes.size(), 1u);
	EXPECT_EQ(InsideChanges.Changes[0].Kind, EContentChangeKind::Modified);
	EXPECT_EQ(InsideChanges.Changes[0].NewAssetPath, APath.ToString());
	EXPECT_TRUE(Model.ApplyContentChanges(InsideChanges));
	Pause.Gate->Release();
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_EQ(Observer.CaptureCalls->load(), 2);
	EXPECT_FALSE(Model.IsLoading());
	EXPECT_EQ(Model.GetCurrentPhysicalPath(), (Root / "Content/A").generic_string());
}

TEST_F(FContentBrowserModelTests, LocalTreeInvalidationPreservesUnrelatedInFlightEnumeration)
{
	const auto A = Root / "Content/A";
	const auto B = Root / "Content/B";
	std::filesystem::create_directory(A / "Child");
	FProviderQueryFixture ModelSource;
	FContentBrowserModel Model(ModelSource);
	ASSERT_TRUE(Model.NavigateToPhysical(B.generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	FScopedCapturePause Pause(AddCaptureObserver(ModelSource));
	Model.RequestDirectoryChildrenSnapshot(A.generic_string());
	(void)Model.PumpPendingSnapshots();
	ASSERT_TRUE(Pause.Gate->WaitUntilStarted());
	std::filesystem::create_directory(B / "New");
	Model.ApplyContentChanges({.Changes = {{EContentChangeKind::Added, {},
		(B / "New").generic_string(), {}, {}, true}}});
	Pause.Gate->Release();
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_TRUE(Model.HasDirectoryChildrenSnapshot(A.generic_string()));
	EXPECT_EQ(Model.GetDirectorySnapshot(A.generic_string())->Children.size(), 1u);
}

TEST_F(FContentBrowserModelTests, SourceThumbnailRequestsUseFileIdentityAndInvalidateOnChange)
{
	FProviderQueryFixture Query;
	FContentBrowserThumbnailReferences References;
	const auto Image = Query.BindItemForTesting(Durin::ContentBrowser::Private::FStorageItemFixture{.Kind = EContentBrowserItemKind::File,
		.PhysicalPath = (Root / "Content/Preview.png").generic_string(), .Extension = ".png",
		.FileSize = 128, .LastWriteTime = std::filesystem::file_time_type::clock::now()});
	References.BeginFrame();
	References.Request(Image, EAssetThumbnailPriority::Visible);
	EXPECT_EQ(References.Find(Image.GetItemKey()).State, EAssetThumbnailState::Pending);
	References.ApplyContentChanges({.Changes = {{EContentChangeKind::Modified, ItemAttributes::PhysicalPath(Image), ItemAttributes::PhysicalPath(Image)}}});
	EXPECT_EQ(References.Find(Image.GetItemKey()).State, EAssetThumbnailState::None);
	const auto Text = Query.BindItemForTesting(Durin::ContentBrowser::Private::FStorageItemFixture{.Kind = EContentBrowserItemKind::File,
		.PhysicalPath = (Root / "Content/Notes.txt").generic_string(), .Extension = ".txt"});
	References.Request(Text, EAssetThumbnailPriority::Visible);
	EXPECT_EQ(References.Find(Text.GetItemKey()).State, EAssetThumbnailState::None);
}

TEST_F(FContentBrowserModelTests, ThumbnailReferencesReleaseCardsOutsideCurrentFrame)
{
	FPackagePath BasePath, OwnerPath, OtherPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/ContentBrowserTests/Base", BasePath));
	ASSERT_TRUE(FPackagePath::TryCreate("/ContentBrowserTests/Owner", OwnerPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/ContentBrowserTests/Other", OtherPath));
	DMaterial *Base = nullptr, *Other = nullptr;
	DMaterialInstanceConstant* Owner = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(BasePath, Base));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(OtherPath, Other));
	ASSERT_TRUE(Owner->SetParentEditorOnly(Base));
	ASSERT_TRUE(SavePackage(Base->GetPackage()));
	ASSERT_TRUE(SavePackage(Owner->GetPackage()));
	ASSERT_TRUE(SavePackage(Other->GetPackage()));
	const auto OwnerData = FindPackageExact(OwnerPath);
	const auto OtherData = FindPackageExact(OtherPath);
	auto OwnerRenderer = Durin::FThumbnailManagerTestAccess::RegisterScoped(GetDefaultThumbnailManager(),
		Durin::MakeThumbnailRenderer<FRouteOnlyThumbnailRenderer>().Get(), OwnerData->TopLevelAssets.front().AssetClassName);
	auto OtherRenderer = Durin::FThumbnailManagerTestAccess::RegisterScoped(GetDefaultThumbnailManager(),
		Durin::MakeThumbnailRenderer<FRouteOnlyThumbnailRenderer>().Get(), OtherData->TopLevelAssets.front().AssetClassName);
	ASSERT_TRUE(OwnerRenderer);
	ASSERT_TRUE(OtherRenderer);
	FProviderQueryFixture Query;
	FContentBrowserThumbnailReferences References;
	const auto OwnerItem = Query.BindItemForTesting(AssetItem(OwnerPath));
	const auto OtherItem = Query.BindItemForTesting(AssetItem(OtherPath));
	const auto& Pool = GetDefaultThumbnailManager().GetSharedPool();
	const auto Baseline = Pool.GetStats().Referencers;
	References.BeginFrame();
	References.Request(OwnerItem, EAssetThumbnailPriority::Prefetch);
	References.Request(OtherItem, EAssetThumbnailPriority::Prefetch);
	References.EndFrame();
	ASSERT_EQ(Pool.GetStats().Referencers, Baseline + 2);
	FContentBrowserThumbnailReferences SecondPanel;
	SecondPanel.BeginFrame();
	SecondPanel.Request(OtherItem, EAssetThumbnailPriority::Visible);
	SecondPanel.EndFrame();
	References.BeginFrame();
	References.Request(OwnerItem, EAssetThumbnailPriority::Visible);
	References.EndFrame();
	EXPECT_EQ(References.Find(OwnerItem.GetItemKey()).State, EAssetThumbnailState::Pending);
	EXPECT_EQ(References.Find(OtherItem.GetItemKey()).State, EAssetThumbnailState::None);
	EXPECT_EQ(SecondPanel.Find(OtherItem.GetItemKey()).State, EAssetThumbnailState::Pending);
	References.BeginFrame();
	References.Request(OtherItem, EAssetThumbnailPriority::Prefetch);
	References.EndFrame();
	EXPECT_EQ(References.Find(OwnerItem.GetItemKey()).State, EAssetThumbnailState::None);
	References.BeginFrame();
	References.EndFrame();
	EXPECT_EQ(References.Find(OtherItem.GetItemKey()).State, EAssetThumbnailState::None);
	EXPECT_EQ(SecondPanel.Find(OtherItem.GetItemKey()).State, EAssetThumbnailState::Pending);
	SecondPanel.Clear();
	EXPECT_EQ(Pool.GetStats().Referencers, Baseline);
}

TEST_F(FContentBrowserModelTests, AssetAdditionIntroducesMissingDirectoryWithoutInvalidatingExistingChildren)
{
	const auto A = Root / "Content/A";
	FProviderQueryFixture ModelSource;
	FContentBrowserModel Model(ModelSource);
	ASSERT_TRUE(Model.NavigateToPhysical(A.generic_string()));
	FContentBrowserModelFixtureAccess::Wait(Model);
	Model.RequestDirectoryChildrenSnapshot(A.generic_string());
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_TRUE(Model.HasDirectoryChildrenSnapshot(A.generic_string()));
	std::filesystem::create_directories(A / "New/Nested");
	EXPECT_TRUE(Model.ApplyContentChanges({.Changes = {{EContentChangeKind::Added, {},
		(A / "New/Nested/Asset.dasset").generic_string()}}}));
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_FALSE(Model.HasDirectoryChildrenSnapshot(A.generic_string()));
	ASSERT_EQ(Model.GetItems().size(), 1u);
	EXPECT_EQ(Model.GetItems().front().GetItemName(), "New");
	Model.RequestDirectoryChildrenSnapshot(A.generic_string());
	FContentBrowserModelFixtureAccess::Wait(Model);
	const auto Tree = Model.GetDirectorySnapshot(A.generic_string());
	EXPECT_FALSE(Model.ApplyContentChanges({.Changes = {{EContentChangeKind::Added, {},
		(A / "New/Nested/Another.dasset").generic_string()}}}));
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_EQ(Model.GetDirectorySnapshot(A.generic_string()), Tree);
}

TEST_F(FContentBrowserModelTests, DataSourceShutdownCancelsPublicationAndRejectsNewCaptures)
{
	const auto Directory = Root / "Content/A";
	std::filesystem::create_directory(Directory / "Child");
	FProviderQueryFixture Source;
	FContentBrowserModel Model(Source);
	FScopedCapturePause Pause(AddCaptureObserver(Source));
	ASSERT_TRUE(Model.NavigateToPhysical(Directory.generic_string()));
	ASSERT_TRUE(Pause.Gate->WaitUntilStarted());
	Source.StopRequestAdmission();
	EXPECT_FALSE(Source.PrepareItemsCapture("/ContentBrowserTests/", false));
	Model.RefreshItemsSnapshot();
	Model.RequestDirectoryChildrenSnapshot(Directory.generic_string());
	Pause.Gate->Release();
	FContentBrowserModelFixtureAccess::Wait(Model);
	EXPECT_FALSE(Model.IsLoading());
	EXPECT_TRUE(Model.GetItems().empty());
	EXPECT_FALSE(Model.HasDirectoryChildrenSnapshot(Directory.generic_string()));
	FContentBrowserModel ClosedModel(Source);
	ClosedModel.RefreshItemsSnapshot();
	FContentBrowserModelFixtureAccess::Wait(ClosedModel);
	EXPECT_FALSE(ClosedModel.IsLoading());
}

TEST_F(FContentBrowserModelTests, PreparedDiscoveryOwnsInputsAfterSourceDestruction)
{
	const auto Directory = Root / "Content/A";
	std::filesystem::create_directory(Directory / "Child");
	FContentBrowserDataQuery::FItemsCapture Work;
	FContentBrowserDataQuery::FDirectoryCapture TreeWork;
	{
		FProviderQueryFixture Source;
		Work = Source.PrepareItemsCapture("/ContentBrowserTests/A/", false);
		TreeWork = Source.PrepareDirectoryCapture("/ContentBrowserTests/A/");
		Source.StopRequestAdmission();
		EXPECT_FALSE(Source.PrepareItemsCapture("/ContentBrowserTests/A/", false));
		EXPECT_FALSE(Source.PrepareDirectoryCapture("/ContentBrowserTests/A/"));
	}
	ASSERT_TRUE(Work);
	auto Snapshot = Work();
	ASSERT_EQ(Snapshot->Items.size(), 1u);
	EXPECT_EQ(Snapshot->Items.front().GetItemName(), "Child");
	ASSERT_TRUE(TreeWork);
	EXPECT_EQ(TreeWork()->Children.size(), 1u);
}

TEST_F(FContentBrowserModelTests, DirectoryCapturesPrepareCurrentCatalogWithoutItemRefresh)
{
	{
		const std::string Folder = "Tree";
		const auto Physical = Root / "Content" / Folder;
		FPackagePath FirstPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/ContentBrowserTests/" + Folder + "/First/Material", FirstPath));
		DMaterial* First = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(FirstPath, First));
		FProviderQueryFixture Source;
		FContentBrowserModel Model(Source);
		// No navigation or item capture has prepared a catalog yet.
		Model.RequestDirectoryChildrenSnapshot(Physical.generic_string());
		FContentBrowserModelFixtureAccess::Wait(Model);
		auto Tree = Model.GetDirectorySnapshot(Physical.generic_string());
		ASSERT_NE(Tree, nullptr);
		ASSERT_EQ(Tree->Children.size(), 1u);
		EXPECT_EQ(Tree->Children.front(), Physical / "First");

		ASSERT_TRUE(Model.NavigateToPhysical(Physical.generic_string()));
		FContentBrowserModelFixtureAccess::Wait(Model);
		FPackagePath LaterPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/ContentBrowserTests/" + Folder + "/Later/Material", LaterPath));
		DMaterial* Later = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(LaterPath, Later));
		// The item catalog predates Later; tree preparation must refresh its owned inputs.
		Model.RequestDirectoryChildrenSnapshot(Physical.generic_string());
		FContentBrowserModelFixtureAccess::Wait(Model);
		Tree = Model.GetDirectorySnapshot(Physical.generic_string());
		ASSERT_NE(Tree, nullptr);
		EXPECT_EQ(Tree->Children.size(), 2u);
		EXPECT_TRUE(std::ranges::contains(Tree->Children, Physical / "Later"));
		EXPECT_FALSE(std::filesystem::exists(Physical));
	}
}

TEST_F(FContentBrowserModelTests, NonphysicalProviderUsesNormalListTreeNavigationSearchAndCommands)
{
	FProviderQueryFixture Query;
	auto *Source = NewObject<FVirtualBrowserQuerySource>(Query.GetServiceForTesting(), {});
	Source->Rows = ItemDescriptions({{.Kind = EContentBrowserItemKind::Folder, .Name = "Memory", .VirtualPath = "/Memory"},
					{.Kind = EContentBrowserItemKind::Folder, .Name = "Sub", .VirtualPath = "/Memory/Sub"},
					{.Name = "Leaf", .VirtualPath = "/Memory/Sub/Leaf"}});
	Query.AddSource(*Source);
	FContentBrowserModel First(Query), Second(Query);
	ASSERT_TRUE(First.NavigateToVirtual("/Memory"));
	ASSERT_TRUE(Second.NavigateToVirtual("/Memory/Sub"));
	First.SetSearch("Leaf");
	First.CancelPendingSnapshots();
	FContentBrowserModelFixtureAccess::Wait(Second);
	ASSERT_EQ(Second.GetItems().size(), 1u);
	EXPECT_TRUE(ItemAttributes::PhysicalPath(Second.GetItems().front()).empty());
	EXPECT_EQ(ContentBrowserQuery::TypeLabel(Second.GetItems().front()), "Memory object");
	EXPECT_TRUE(Second.GetItems().front().Copy("/Memory/Target"));
	EXPECT_EQ(Source->Copies, 1);
	First.SetSearch("Leaf");
	First.RefreshItemsSnapshot();
	FContentBrowserModelFixtureAccess::Wait(First);
	ASSERT_EQ(First.GetItems().size(), 1u);
	EXPECT_EQ(First.GetItems().front().GetVirtualPath(), "/Memory/Sub/Leaf");
	First.RequestDirectoryChildrenSnapshot("/");
	First.RequestDirectoryChildrenSnapshot("/Memory");
	FContentBrowserModelFixtureAccess::Wait(First);
	const auto Roots = First.GetDirectorySnapshot("/");
	ASSERT_NE(Roots, nullptr);
	EXPECT_TRUE(std::ranges::contains(Roots->Children, std::filesystem::path("/Memory")));
	const auto Tree = First.GetDirectorySnapshot("/Memory");
	ASSERT_NE(Tree, nullptr);
	ASSERT_EQ(Tree->Children.size(), 1u);
	EXPECT_EQ(Tree->Children.front(), std::filesystem::path("/Memory/Sub"));
}

TEST_F(FContentBrowserModelTests, PreparedProviderCapturesRejectExplicitRefresh)
{
	FProviderQueryFixture Query;
	auto *Source = NewObject<FVirtualBrowserQuerySource>(Query.GetServiceForTesting(), {});
	Source->Rows = ItemDescriptions({{.Kind = EContentBrowserItemKind::Folder, .Name = "Memory", .VirtualPath = "/Memory"},
					{.Name = "Leaf", .VirtualPath = "/Memory/Leaf"}});
	Query.AddSource(*Source);
	auto Work = Query.PrepareItemsCapture("/Memory", false);
	ASSERT_TRUE(Work);
	Source->NotifyItemDataRefreshed();
	Query.GetServiceForTesting()->Tick(0.0f);
	auto Old = Query.ProjectItems(std::move(*Work()), "/Memory", false);
	EXPECT_TRUE(Old.bStale);
	EXPECT_TRUE(Old.Items.empty());
	auto TreeWork = Query.PrepareDirectoryCapture("/Memory");
	ASSERT_TRUE(TreeWork);
	Source->Rows.push_back(Durin::ContentBrowser::Private::FStorageItemFixture{.Kind = EContentBrowserItemKind::Folder, .Name = "Later", .VirtualPath = "/Memory/Later"});
	Source->NotifyItemDataRefreshed();
	Query.GetServiceForTesting()->Tick(0.0f);
	auto OldTree = Query.ProjectDirectory(std::move(*TreeWork()), "/Memory");
	EXPECT_TRUE(OldTree.bStale);
	EXPECT_TRUE(OldTree.Children.empty());
	FContentBrowserModel Model(Query);
	ASSERT_TRUE(Model.NavigateToVirtual("/Memory"));
	Model.RequestDirectoryChildrenSnapshot("/Memory");
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_EQ(Model.GetItems().size(), 2u);
	const auto Tree = Model.GetDirectorySnapshot("/Memory");
	ASSERT_NE(Tree, nullptr);
	ASSERT_EQ(Tree->Children.size(), 1u);
}

TEST_F(FContentBrowserModelTests, MountRefreshCancelsPreparedCaptures)
{
	FProviderQueryFixture Query;
	auto* Source = NewObject<FVirtualBrowserQuerySource>(Query.GetServiceForTesting(), {});
	Source->Rows = ItemDescriptions({{.Name = "Leaf", .VirtualPath = "/Memory/Leaf"}});
	Query.AddSource(*Source);
	auto Work = Query.PrepareItemsCapture("/Memory", false);
	ASSERT_TRUE(Work);
	{ Testing::FScopedMountRegistryFixture Temporary; }
	Query.GetServiceForTesting()->Tick(0.0f);
	auto Old = Query.ProjectItems(std::move(*Work()), "/Memory", false);
	EXPECT_TRUE(Old.bStale); EXPECT_TRUE(Old.Items.empty());
	auto Fresh = Query.PrepareItemsCapture("/Memory", false);
	ASSERT_TRUE(Fresh);
	EXPECT_EQ(1u, Query.ProjectItems(std::move(*Fresh()), "/Memory", false).Items.size());
}

TEST_F(FContentBrowserModelTests, TwoServiceQueriesShareProviderDataWithoutSharingAdmissionOrCancellation)
{
	FModuleManager::Get().LoadModuleChecked("ContentBrowserData");
	FModuleManager::Get().LoadModuleChecked("ContentBrowser");
	struct FEditorScope
	{
		TStrongObjectPtr<DEditorEngine> Editor;
		TStrongObjectPtr<FVirtualBrowserQuerySource> Source;
		~FEditorScope()
		{
			if (Source.Get())
				Source->Shutdown();
			if (Editor.Get())
				Editor->PreExit();
		}
	} Scope;
	Scope.Editor = TStrongObjectPtr<DEditorEngine>(NewObject<DEditorEngine>());
	FEditorEngineTestAccess::StartEditor(*Scope.Editor);
	auto *Data = Scope.Editor->GetEditorSubsystem<DContentBrowserDataSubsystem>();
	ASSERT_NE(Data, nullptr);
	Scope.Source = TStrongObjectPtr<FVirtualBrowserQuerySource>(NewObject<FVirtualBrowserQuerySource>(Scope.Editor.Get(), {}));
	Scope.Source->Rows = ItemDescriptions({{.Kind = EContentBrowserItemKind::Folder, .Name = "Memory", .VirtualPath = "/Memory"},
						  {.Name = "Leaf", .VirtualPath = "/Memory/Leaf"}});
	Scope.Source->Initialize();
	ASSERT_TRUE(Data->ActivateDataSource(FName("Memory")));
	FContentBrowserDataQuery FirstQuery(Data), SecondQuery(Data);
	FContentBrowserModel First(FirstQuery), Second(SecondQuery);
	ASSERT_TRUE(First.NavigateToVirtual("/Memory"));
	ASSERT_TRUE(Second.NavigateToVirtual("/Memory"));
	FirstQuery.StopRequestAdmission();
	FContentBrowserModelFixtureAccess::Wait(First);
	FContentBrowserModelFixtureAccess::Wait(Second);
	EXPECT_TRUE(First.GetItems().empty());
	ASSERT_EQ(Second.GetItems().size(), 1u);
	EXPECT_EQ(Second.GetItems().front().GetVirtualPath(), "/Memory/Leaf");
	EXPECT_TRUE(Second.GetItems().front().Copy("/Memory/Target"));
	EXPECT_EQ(Scope.Source->Copies, 1);
}

TEST_F(FContentBrowserModelTests, SynchronousEnumerationRejectsWithdrawalDuringPolicyBinding)
{
	FProviderQueryFixture Query;
	auto* Source = NewObject<FVirtualBrowserQuerySource>(Query.GetServiceForTesting(), {});
	Source->Rows = Durin::ContentBrowser::Private::ItemDescriptions({{.Name="Leaf", .VirtualPath="/Memory/Leaf"}});
	Query.AddSource(*Source);
	// The first binding is provider enumeration; the second attaches caller policy.
	Source->BeforeBind = [&] {
		Source->BeforeBind = [&] { Source->UnregisterDataSource(); };
	};
	std::vector<Durin::ContentBrowser::FContentBrowserItem> Items;
	auto Collect = [&](Durin::ContentBrowser::FContentBrowserItem&& Item) { Items.push_back(std::move(Item)); return true; };
	Query.GetServiceForTesting()->EnumerateItemsUnderPath("/Memory", {}, Collect);
	EXPECT_TRUE(Items.empty());
	Query.AddSource(*Source);
	Query.GetServiceForTesting()->EnumerateItemsUnderPath("/Memory", {}, Collect);
	ASSERT_EQ(1u, Items.size());
	EXPECT_EQ("/Memory/Leaf", Items.front().GetVirtualPath());
}

TEST_F(FContentBrowserModelTests, OwnerBindingRejectsWithdrawalDuringPublication)
{
	FProviderQueryFixture Query;
	auto* Source=NewObject<FVirtualBrowserQuerySource>(Query.GetServiceForTesting(), {});
	Source->Rows=Durin::ContentBrowser::Private::ItemDescriptions({{.Name="Leaf", .VirtualPath="/Memory/Leaf"}});
	Source->UseCompiledCapture=true;
	Query.AddSource(*Source);
	auto Work=Query.PrepareItemsCapture("/Memory", false);
	ASSERT_TRUE(Work);
	Source->BeforeBind=[&] { Source->UnregisterDataSource(); };
	auto Old=Query.ProjectItems(std::move(*Work()), "/Memory", false);
	EXPECT_TRUE(Old.bStale);
	EXPECT_TRUE(Old.Items.empty());
	Query.AddSource(*Source);
	auto Fresh=Query.PrepareItemsCapture("/Memory", false);
	ASSERT_TRUE(Fresh);
	EXPECT_EQ(Query.ProjectItems(std::move(*Fresh()), "/Memory", false).Items.size(), 1u);
}

TEST_F(FContentBrowserModelTests, SourceImagePreviewUsesProviderAttributesRatherThanLegacyMetadataFields)
{
	FProviderQueryFixture Query;
	auto* Source=NewObject<FVirtualBrowserQuerySource>(Query.GetServiceForTesting(), {});
	Source->PreviewPath=(Root/"Preview.png").generic_string(); Query.AddSource(*Source);
	Durin::ContentBrowser::FContentBrowserItem Item;
	Item.InternalItems.emplace_back(*Source, Durin::ContentBrowser::EContentBrowserItemFlags::Type_File | Durin::ContentBrowser::EContentBrowserItemFlags::Category_Misc, "/Memory/Preview", std::string{}, std::string{}, nullptr);
	EXPECT_EQ(ItemAttributes::PhysicalPath(Item), Source->PreviewPath); EXPECT_EQ(ItemAttributes::String(Item, ContentBrowser::ContentBrowserItemAttributes::Extension), ".png");
	FContentBrowserThumbnailReferences References; References.BeginFrame();
	References.Request(Item, EAssetThumbnailPriority::Visible);
	EXPECT_EQ(References.Find(Item.GetItemKey()).State, EAssetThumbnailState::Pending);
}

TEST_F(FContentBrowserModelTests, BindingRefreshKeepsTheReentrantTaskOwnedAndRejectsOldRows)
{
	FProviderQueryFixture Query;
	auto* Source = NewObject<FVirtualBrowserQuerySource>(Query.GetServiceForTesting(), {});
	Source->UseCompiledCapture = true;
	Source->Rows = ItemDescriptions({{.Kind = EContentBrowserItemKind::Folder, .Name = "Memory", .VirtualPath = "/Memory"},
		{.Name = "Old", .VirtualPath = "/Memory/Old"}});
	Query.AddSource(*Source);
	Query.GetServiceForTesting()->Tick(0.0f);
	FContentBrowserModel Model(Query);
	ASSERT_TRUE(Model.NavigateToVirtual("/Memory"));
	bool Reentered = false;
	Source->BeforeBind = [&] {
		Reentered = true;
		Source->Rows = ItemDescriptions({{.Kind = EContentBrowserItemKind::Folder, .Name = "Memory", .VirtualPath = "/Memory"},
			{.Name = "New", .VirtualPath = "/Memory/New"}});
		Model.SetSearch("New");
	};
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (Model.IsLoading() && std::chrono::steady_clock::now() < Deadline)
	{
		Model.PumpPendingSnapshots();
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_TRUE(Reentered);
	ASSERT_FALSE(Model.IsLoading());
	ASSERT_EQ(1u, Model.GetItems().size());
	EXPECT_EQ("/Memory/New", Model.GetItems().front().GetVirtualPath());
}

TEST_F(FContentBrowserModelTests, BindingCancellationRejectsTheCaptureBeforePublication)
{
	FProviderQueryFixture Query;
	auto* Source = NewObject<FVirtualBrowserQuerySource>(Query.GetServiceForTesting(), {});
	Source->UseCompiledCapture = true;
	Source->Rows = ItemDescriptions({{.Name = "Leaf", .VirtualPath = "/Memory/Leaf"}});
	Query.AddSource(*Source);
	auto Token = std::make_shared<Tasks::FCancellationToken>();
	auto Work = Query.PrepareItemsCapture("/Memory", false, Token);
	ASSERT_TRUE(Work);
	Source->BeforeBind = [Token] { Token->Cancel(); };
	auto Result = Query.ProjectItems(std::move(*Work()), "/Memory", false);
	EXPECT_TRUE(Result.bStale); EXPECT_TRUE(Result.Items.empty());
}

TEST_F(FContentBrowserModelTests, OrdinaryFolderMetadataDoesNotCancelPreparedBaseline)
{
	FProviderQueryFixture Query;
	auto* Data = Query.GetServiceForTesting();
	ASSERT_TRUE(Data->DeactivateDataSource(FName("Asset")));
	ASSERT_TRUE(Data->DeactivateDataSource(FName("File")));
	auto* Source = NewObject<FVirtualBrowserQuerySource>(Data, {});
	Source->UseCompiledCapture = true;
	Source->Rows = ItemDescriptions({{.Name = "Leaf", .VirtualPath = "/Memory/Sub/Leaf"}});
	Query.AddSource(*Source);
	Data->Tick(0.0f);
	for (const auto Path : {"/Memory/", "/"})
	{
		auto Work = Query.PrepareItemsCapture("/Memory/Sub/", false);
		ASSERT_TRUE(Work);
		Source->QueueItemDataUpdate(ContentBrowser::FContentBrowserItemDataUpdate::MakeItemModifiedUpdate(
			ContentBrowser::FContentBrowserItemData(*Source, ContentBrowser::EContentBrowserItemFlags::Type_Folder, Path, "", "", {})));
		Data->Tick(0.0f);
		auto Result = Query.ProjectItems(std::move(*Work()), "/Memory/Sub/", false);
		EXPECT_FALSE(Result.bStale) << Path;
		EXPECT_EQ(Result.Items.size(), 1u) << Path;
	}
}

TEST_F(FContentBrowserModelTests, DeltaBindingMayDestroyTheReceivingModel)
{
	FProviderQueryFixture Query;
	ASSERT_TRUE(Query.GetServiceForTesting()->DeactivateDataSource(FName("Asset")));
	ASSERT_TRUE(Query.GetServiceForTesting()->DeactivateDataSource(FName("File")));
	auto* Source = NewObject<FVirtualBrowserQuerySource>(Query.GetServiceForTesting(), {});
	Query.AddSource(*Source);
	Query.GetServiceForTesting()->Tick(0.0f);
	auto Model = std::make_unique<FContentBrowserModel>(Query);
	ASSERT_TRUE(Model->NavigateToPhysical((Root / "Content").generic_string()));
	FContentBrowserModelFixtureAccess::Wait(*Model);
	bool Destroyed = false;
	Source->BeforeBind = [&] { Model.reset(); Destroyed = true; };
	Source->QueueItemDataUpdate(ContentBrowser::FContentBrowserItemDataUpdate::MakeItemModifiedUpdate(
		ContentBrowser::FContentBrowserItemData(*Source, ContentBrowser::EContentBrowserItemFlags::Type_File, "/ContentBrowserTests/Leaf", "Leaf", "Leaf", {})));
	Query.GetServiceForTesting()->Tick(0.0f);
	Model->PumpPendingSnapshots();
	EXPECT_TRUE(Destroyed);
	EXPECT_EQ(nullptr, Model);
}

TEST_F(FContentBrowserModelTests, TreeBindingKeepsTheReentrantTreeTaskOwned)
{
	FProviderQueryFixture Query;
	auto* Source = NewObject<FVirtualBrowserQuerySource>(Query.GetServiceForTesting(), {});
	Source->UseCompiledCapture = true;
	Source->Rows = ItemDescriptions({{.Kind = EContentBrowserItemKind::Folder, .Name = "Memory", .VirtualPath = "/Memory"},
		{.Kind = EContentBrowserItemKind::Folder, .Name = "Sub", .VirtualPath = "/Memory/Sub"}});
	Query.AddSource(*Source);
	Query.GetServiceForTesting()->Tick(0.0f);
	FContentBrowserModel Model(Query);
	Model.RequestDirectoryChildrenSnapshot("/Memory");
	Model.PumpPendingSnapshots();
	bool Reentered = false;
	Source->BeforeBind = [&] {
		Reentered = true;
		Model.RequestDirectoryChildrenSnapshot("/Memory/Sub");
		Model.PumpPendingSnapshots();
	};
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (!Model.HasDirectoryChildrenSnapshot("/Memory/Sub") && std::chrono::steady_clock::now() < Deadline)
	{
		Model.PumpPendingSnapshots();
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	EXPECT_TRUE(Reentered);
	EXPECT_TRUE(Model.HasDirectoryChildrenSnapshot("/Memory/Sub"));
}

TEST_F(FContentBrowserModelTests, ProviderPreparationMayDestroyQueryDuringCompileOrEnumeration)
{
	FProviderQueryFixture Fixture;
	auto* Source = NewObject<FVirtualBrowserQuerySource>(Fixture.GetServiceForTesting(), {});
	Source->Rows = ItemDescriptions({{.Name = "Leaf", .VirtualPath = "/Memory/Leaf"}});
	Fixture.AddSource(*Source);
	for (bool Compiled : {false, true})
	{
		auto Query = std::make_unique<FContentBrowserDataQuery>(Fixture.GetServiceForTesting());
		Source->UseCompiledCapture = Compiled;
		if (Compiled) Source->BeforeCompile = [&](const auto&) { Query.reset(); };
		else Source->BeforeBind = [&] { Query.reset(); };
		auto* Preparing = Query.get();
		auto Work = Preparing->PrepareItemsCapture("/Memory", false);
		EXPECT_EQ(nullptr, Query);
		EXPECT_FALSE(Work);
	}
}

TEST_F(FContentBrowserModelTests, BindingPolicyRemainsOwnedAfterQueryDestruction)
{
	FProviderQueryFixture Fixture;
	auto* Source = NewObject<FVirtualBrowserQuerySource>(Fixture.GetServiceForTesting(), {});
	Source->UseCompiledCapture = true;
	Source->Rows = ItemDescriptions({{.Name = "Leaf", .VirtualPath = "/Memory/Leaf"}});
	Fixture.AddSource(*Source);
	bool Inspected = false;
	auto Query = std::make_unique<FContentBrowserDataQuery>(Fixture.GetServiceForTesting(),
		ContentBrowser::FContentBrowserOperationContext{.CanMutateContent = [&] { Inspected = true; return false; }});
	auto Work = Query->PrepareItemsCapture("/Memory", false);
	ASSERT_TRUE(Work);
	Source->BeforeBind = [&] { Query.reset(); };
	Source->InspectBindingPolicy = [&](const auto& Policy) {
		ASSERT_TRUE(Policy.CanMutateContent);
		EXPECT_FALSE(Policy.CanMutateContent());
	};
	auto* Publishing = Query.get();
	auto Result = Publishing->ProjectItems(std::move(*Work()), "/Memory", false);
	EXPECT_EQ(nullptr, Query);
	EXPECT_TRUE(Inspected);
	EXPECT_TRUE(Result.bStale); EXPECT_TRUE(Result.Items.empty());
}

TEST_F(FContentBrowserModelTests, ProjectionReentryKeepsTheLatestSortAndOwnedInputs)
{
	FProviderQueryFixture Query;
	auto* Source = NewObject<FVirtualBrowserQuerySource>(Query.GetServiceForTesting(), {});
	Source->Rows = ItemDescriptions({{.Kind = EContentBrowserItemKind::Folder, .Name = "Memory", .VirtualPath = "/Memory"},
		{.Name = "A", .VirtualPath = "/Memory/A"}, {.Name = "B", .VirtualPath = "/Memory/B"}});
	Query.AddSource(*Source);
	FContentBrowserModel Model(Query);
	ASSERT_TRUE(Model.NavigateToVirtual("/Memory"));
	FContentBrowserModelFixtureAccess::Wait(Model);
	ASSERT_EQ(2u, Model.GetItems().size());
	bool Reentered = false;
	Source->BeforePhysicalPath = [&] { Reentered = true; Model.SetSort(EContentBrowserSortColumn::Type, false); };
	Model.RebuildItems();
	EXPECT_TRUE(Reentered);
	ASSERT_EQ(2u, Model.GetItems().size());
	EXPECT_EQ("B", Model.GetItems().front().GetItemName());
}

TEST_F(FContentBrowserModelTests, ProjectionProviderCallbackMayDestroyModel)
{
	FProviderQueryFixture Query;
	auto* Source = NewObject<FVirtualBrowserQuerySource>(Query.GetServiceForTesting(), {});
	Source->Rows = ItemDescriptions({{.Kind = EContentBrowserItemKind::Folder, .Name = "Memory", .VirtualPath = "/Memory"},
		{.Name = "A", .VirtualPath = "/Memory/A"}, {.Name = "B", .VirtualPath = "/Memory/B"}});
	Query.AddSource(*Source);
	auto Model = std::make_unique<FContentBrowserModel>(Query);
	ASSERT_TRUE(Model->NavigateToVirtual("/Memory"));
	FContentBrowserModelFixtureAccess::Wait(*Model);
	Source->BeforePhysicalPath = [&] { Model.reset(); };
	auto* Projecting = Model.get();
	Projecting->RebuildItems();
	EXPECT_EQ(nullptr, Model);
}

TEST_F(FContentBrowserModelTests, SortingPrefetchesProviderAttributesBeforeComparingRows)
{
	FProviderQueryFixture Query;
	auto* Source = NewObject<FVirtualBrowserQuerySource>(Query.GetServiceForTesting(), {});
	Source->PreviewPath = "/Preview.png";
	Source->Rows = ItemDescriptions({{.Kind = EContentBrowserItemKind::Folder, .Name = "Memory", .VirtualPath = "/Memory"},
		{.Name = "A", .VirtualPath = "/Memory/A"}, {.Name = "B", .VirtualPath = "/Memory/B"}});
	Query.AddSource(*Source);
	FContentBrowserModel Model(Query);
	ASSERT_TRUE(Model.NavigateToVirtual("/Memory"));
	FContentBrowserModelFixtureAccess::Wait(Model);
	Source->DiskSizeReads = 0;
	Model.SetSort(EContentBrowserSortColumn::Size, true);
	EXPECT_EQ(2, Source->DiskSizeReads);
	ASSERT_EQ(2u, Model.GetItems().size());
	EXPECT_EQ("A", Model.GetItems().front().GetItemName());
}
