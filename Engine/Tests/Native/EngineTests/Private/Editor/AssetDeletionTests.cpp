#include "AssetDeleteModel.h"
#include "AssetDeleteModelPrivate.h"
#include "AssetTools/AssetCompanionOwnership.h"
#include "AssetTools/DeleteItemsHost.h"
#include "AssetTools/IAssetTools.h"
#include "ObjectTools.h"
#include "Asset/AssetWriteErrors.h"
#include "Asset/Load.h"
#include "Asset/PackageRemoval.h"
#include "Asset/PackageInventory.h"
#include "Asset/PackageSerialization.h"
#include "AssetRegistry/Catalog.h"
#include "AssetRegistry/Publication.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Editor/AssetPackageTestSupport.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Misc/FeedbackContext.h"
#include "Misc/FileHelper.h"
#include "Misc/MountPathTestSupport.h"
#include "Misc/PackageWriter.h"
#include "Misc/UnifiedError.h"
#include "Modules/ModuleManager.h"
#include "NativeAssetRenameTestSupport.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativePackageUnloadTestSupport.h"
#include "NativeTestSupport.h"

#include <gtest/gtest.h>

namespace
{
	using namespace Durin;

	class FAssetDeletionTests : public testing::Test
	{
	protected:
		static void SetUpTestSuite()
		{
			Testing::InitializeAssetSystemForTests();
			FModuleManager::Get().LoadModuleChecked("ShaderBuild");
		}

		void SetUp() override
		{
			Root = Testing::GetTestWorkDirectory() / "AssetDeletion" / testing::UnitTest::GetInstance()->current_test_info()->name();
			std::filesystem::create_directories(Root / "Content");
			Mount(true);
		}

		void Mount(bool Writable)
		{
			const std::array Definitions{FMountPoint{
				.VirtualRoot = "/AssetDeletionTests/",
				.Owner = EMountOwner::Test,
				.Root = Root / "Content",
				.bAutoScan = true,
				.bContentWritable = Writable}};
			Registry.emplace(Definitions);
			ASSERT_TRUE(Registry->IsValid()) << Registry->GetError();
			Testing::ResetMountedAssetRuntime("/AssetDeletionTests/");
		}

		static auto PackagePath(std::string_view Name) -> FPackagePath
		{
			FPackagePath Path;
			EXPECT_TRUE(FPackagePath::TryCreate("/AssetDeletionTests/" + std::string(Name), Path)) << Name;
			return Path;
		}

		static void TearDownTestSuite()
		{
			Testing::ResetMountedAssetRuntime("/AssetDeletionTests/");
		}

		std::filesystem::path Root;
		std::optional<Testing::FScopedMountRegistryFixture> Registry;
	};

	class FObjectToolsTests : public FAssetDeletionTests
	{
	protected:
		void TearDown() override { ObjectTools::SetDeletePrompt({}); }
	};

	using FAssetDeleteModelTests = FAssetDeletionTests;
}

TEST_F(FObjectToolsTests, FolderDeletionWithoutBrowserModulesRevalidatesAndCountsActualRemovals)
{
	auto& Modules = FModuleManager::Get();
	ASSERT_FALSE(Modules.IsModuleLoaded(FName("ContentBrowserAssetDataSource")));
	ASSERT_FALSE(Modules.IsModuleLoaded(FName("ContentBrowserFileDataSource")));
	auto* Object = IAssetTools::Get().CreateAsset("Asset", "/AssetDeletionTests/HeadlessDelete", DObject::StaticClass(), nullptr);
	auto* Explicit = IAssetTools::Get().CreateAsset("FolderDeleteExplicit", "/AssetDeletionTests", DObject::StaticClass(), nullptr);
	ASSERT_NE(Object, nullptr);
	ASSERT_NE(Explicit, nullptr);
	auto* Sibling = NewObject<DObject>(Object->GetPackage(), FName("Sibling"), EObjectFlags::Public);
	ASSERT_NE(Sibling, nullptr);
	ASSERT_TRUE(SavePackage(Object->GetPackage()));
	ASSERT_TRUE(SavePackage(Explicit->GetPackage()));
	const auto Folder = Root / "Content/HeadlessDelete";
	std::filesystem::create_directories(Folder / "Empty");
	std::ofstream(Folder / "note.txt") << "ordinary";
	ObjectTools::FDeleteItemsParameters Parameters{
		.ObjectsToDelete = {Explicit}, .FoldersToDelete = {"/AssetDeletionTests/HeadlessDelete"}};
	int Prompts = 0;
	ObjectTools::SetDeletePrompt([&](auto*, auto, auto) {
		++Prompts;
		std::ofstream(Folder / "new.txt") << "unconfirmed";
		return true;
	});
	const auto Stale = ObjectTools::DeleteItems(Parameters);
	EXPECT_EQ(Stale.ObjectsDeleted, 0);
	EXPECT_EQ(Stale.FoldersDeleted, 0);
	EXPECT_EQ(Prompts, 1);
	EXPECT_TRUE(std::filesystem::exists(Folder / "Asset.dasset"));
	EXPECT_TRUE(std::filesystem::exists(Folder / "new.txt"));
	EXPECT_FALSE(Explicit->IsGarbage());
	ObjectTools::SetDeletePrompt([&](auto*, auto, auto) {
		const auto File = Folder / "note.txt";
		const auto Time = std::filesystem::last_write_time(File);
		std::ofstream(File, std::ios::trunc) << "modified";
		std::filesystem::last_write_time(File, Time);
		return true;
	});
	EXPECT_EQ(ObjectTools::DeleteItems(Parameters).ObjectsDeleted, 0);
	EXPECT_FALSE(Explicit->IsGarbage());
	Parameters.FoldersToDelete.push_back("/AssetDeletionTests/HeadlessDelete/Empty");
	Parameters.FoldersToDelete.push_back("/AssetDeletionTests/HeadlessDelete/Empty");
	Parameters.bShowConfirmation = false;
	const auto Deleted = ObjectTools::DeleteItems(Parameters);
	EXPECT_EQ(Deleted.ObjectsDeleted, 3);
	EXPECT_EQ(Deleted.FoldersDeleted, 1);
	EXPECT_EQ(Prompts, 1);
	EXPECT_TRUE(std::filesystem::exists(Folder / "note.txt"));
	EXPECT_TRUE(std::filesystem::exists(Folder / "new.txt"));
	EXPECT_FALSE(std::filesystem::exists(Folder / "Empty"));
	const auto RootResult = ObjectTools::DeleteItems({.FoldersToDelete = {"/AssetDeletionTests/"}, .bShowConfirmation = false});
	EXPECT_EQ(RootResult.ObjectsDeleted, 0);
	EXPECT_EQ(RootResult.FoldersDeleted, 0);
	EXPECT_TRUE(std::filesystem::is_directory(Folder.parent_path()));
	EXPECT_FALSE(Modules.IsModuleLoaded(FName("ContentBrowserAssetDataSource")));
	EXPECT_FALSE(Modules.IsModuleLoaded(FName("ContentBrowserFileDataSource")));
}

TEST_F(FObjectToolsTests, BlocksUnknownPackagesWithoutOmittingThem)
{
	const std::filesystem::path Folder = Root / "Content/UnknownPackage";
	std::filesystem::create_directories(Folder);
	{
		std::ofstream Package(Folder / "Unregistered.dasset");
		Package << "not a registered package";
	}
	std::filesystem::create_directory(Folder / "Empty");
	const auto Result = ObjectTools::DeleteItems({.FoldersToDelete = {"/AssetDeletionTests/UnknownPackage"}, .bShowConfirmation = false});
	EXPECT_EQ(Result.ObjectsDeleted, 0);
	EXPECT_EQ(Result.FoldersDeleted, 0);
	EXPECT_TRUE(std::filesystem::exists(Folder / "Empty"));
}

TEST_F(FObjectToolsTests, RejectsReadOnlyMountBeforeMutation)
{
	std::filesystem::create_directories(Root / "Content/Folder");
	ASSERT_NO_FATAL_FAILURE(Mount(false));
	const auto Result = ObjectTools::DeleteItems({.FoldersToDelete = {"/AssetDeletionTests/Folder"}, .bShowConfirmation = false});
	EXPECT_EQ(Result.FoldersDeleted, 0);
	EXPECT_TRUE(std::filesystem::is_directory(Root / "Content/Folder"));
}

TEST_F(FObjectToolsTests, BlocksDirectoryReparseTraversal)
{
	const std::filesystem::path Folder = Root / "Content/ReparseRoot";
	const std::filesystem::path Target = Root / "ReparseTarget";
	const std::filesystem::path Link = Folder / "Linked";
	std::filesystem::create_directories(Folder);
	std::filesystem::create_directories(Target);
	std::error_code Ec;
	std::filesystem::create_directory_symlink(Target, Link, Ec);
	if (Ec) GTEST_SKIP() << "Directory symlinks are unavailable: " << Ec.message();

	std::filesystem::create_directory(Folder / "Empty");
	const auto Result = ObjectTools::DeleteItems({.FoldersToDelete = {"/AssetDeletionTests/ReparseRoot"}, .bShowConfirmation = false});
	EXPECT_EQ(Result.ObjectsDeleted, 0);
	EXPECT_EQ(Result.FoldersDeleted, 0);
	EXPECT_TRUE(std::filesystem::exists(Folder / "Empty"));
}

TEST_F(FObjectToolsTests, RejectsBulkCompanionReparsePoint)
{
	const auto Folder = Root / "Content/ReparseCompanion";
	const auto Target = Root / "Outside/Texture.dbulk";
	const auto Companion = Folder / "Texture.dbulk";
	std::filesystem::create_directories(Folder);
	std::filesystem::create_directories(Target.parent_path());
	const auto AssetPath = PackagePath("ReparseCompanion/Texture");
	ASSERT_TRUE(Testing::SaveTextureWithExternalBulk(AssetPath));
	std::filesystem::rename(Companion, Target);
	std::error_code Ec;
	std::filesystem::create_symlink(Target, Companion, Ec);
	if (Ec)
	{
		std::filesystem::rename(Target, Companion);
		GTEST_SKIP() << "File symlinks are unavailable: " << Ec.message();
	}

	std::filesystem::create_directory(Folder / "Empty");
	const auto Result = ObjectTools::DeleteItems({.FoldersToDelete = {"/AssetDeletionTests/ReparseCompanion"}, .bShowConfirmation = false});
	EXPECT_EQ(Result.ObjectsDeleted, 0);
	EXPECT_EQ(Result.FoldersDeleted, 0);
	EXPECT_TRUE(std::filesystem::exists(Folder / "Empty"));
}

TEST_F(FObjectToolsTests, SharedDeleteScanHonorsCancellationWithoutExecutingTheModel)
{
	for (const bool AllowCancel : {true, false})
	{
		const auto Path = PackagePath(AllowCancel ? "CancelScan" : "RequiredScan");
		DObject* Object = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Object));
		FAssetDeleteModel Model(std::array{Object});
		FFeedbackContext Feedback;
		FScopedFeedbackContext Scope(Feedback);
		bool ObservedProgress = false;
		Model.OnStateChanged().AddLambda([&](auto State) {
			if (State != FAssetDeleteModel::EState::Scanning) return;
			const auto Progress = Feedback.GetVisibleTask();
			ASSERT_TRUE(Progress);
			ObservedProgress = true;
			EXPECT_EQ(Progress->bCanCancel, AllowCancel);
			EXPECT_EQ(Feedback.RequestCancel(Progress->Id), AllowCancel);
		});
		EXPECT_EQ(ObjectTools::Private::ScanDeleteModel(Model, AllowCancel
			? ObjectTools::EAllowCancelDuringDelete::AllowCancel : ObjectTools::EAllowCancelDuringDelete::CancelNotAllowed), !AllowCancel);
		EXPECT_TRUE(ObservedProgress);
		EXPECT_TRUE(IsValid(Object));
		EXPECT_EQ(Model.GetDeletedObjectCount(), 0);
		EXPECT_EQ(Model.CanDelete(), !AllowCancel);
		EXPECT_FALSE(Feedback.GetVisibleTask());
	}
}

TEST_F(FObjectToolsTests, ConfirmationGuardsCancellationAndReentry)
{
	const auto Path = PackagePath("PromptedDelete");
	DObject* Object = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Object));
	const std::array Selection{Object};
	ObjectTools::SetDeletePrompt({});
	EXPECT_EQ(ObjectTools::DeleteObjects(Selection), 0);
	EXPECT_TRUE(IsValid(Object));
	ObjectTools::SetDeletePrompt([](auto*, auto, auto) { return false; });
	EXPECT_EQ(ObjectTools::DeleteObjects(Selection), 0);
	EXPECT_TRUE(IsValid(Object));
	ObjectTools::SetDeletePrompt([&](auto*, auto, auto) {
		EXPECT_EQ(ObjectTools::DeleteObjects(Selection, false), 0);
		return true;
	});
	EXPECT_EQ(ObjectTools::DeleteObjects(Selection), 1);
	ObjectTools::SetDeletePrompt({});
	DObject* Headless = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(PackagePath("ExplicitDelete"), Headless));
	EXPECT_EQ(ObjectTools::DeleteObjects(std::array{Headless}, false), 1);
}

TEST_F(FObjectToolsTests, DeleteAssetsSharesObjectOrchestrationAndRetainsTheExactSelection)
{
	const auto Path = PackagePath("DeleteAssetSelection");
	DObject* Object = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Object));
	auto* Sibling = NewObject<DObject>(Object->GetPackage(), FName("Sibling"), EObjectFlags::Public | EObjectFlags::Standalone);
	ASSERT_NE(Sibling, nullptr);
	ASSERT_TRUE(SavePackage(Object->GetPackage()));
	FTopLevelAssetPath AssetPath;
	ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Path, Object->GetName(), AssetPath));
	const auto Entry = FindAssetExact(AssetPath);
	ASSERT_TRUE(Entry);
	std::vector<FAssetData> Selection{*Entry.Asset};
	int Prompts = 0;
	ObjectTools::SetDeletePrompt([&](auto* Model, auto, auto) {
		++Prompts;
		EXPECT_EQ(Model->GetState(), FAssetDeleteModel::EState::Finished);
		const auto& Pending = Model->GetPendingDeletedAssets();
		EXPECT_EQ(Pending.size(), 1u);
		if (Pending.size() != 1) return false;
		EXPECT_EQ(Pending.front()->GetObject(), Object);
		Selection.clear();
		EXPECT_EQ(ObjectTools::DeleteItems({.ObjectsToDelete = {Sibling}, .bShowConfirmation = false}).ObjectsDeleted, 0);
		return true;
	});
	EXPECT_EQ(ObjectTools::DeleteAssets(Selection), 1);
	EXPECT_EQ(Prompts, 1);
	EXPECT_TRUE(IsValid(Sibling));
	const auto Remaining = FindPackageExact(Path);
	ASSERT_TRUE(Remaining);
	ASSERT_EQ(Remaining->TopLevelAssets.size(), 1u);
	EXPECT_EQ(Remaining->TopLevelAssets.front().AssetPath.GetAssetName(), "Sibling");
}

TEST_F(FAssetDeleteModelTests, BatchAnalysisExcludesInternalReferences)
{
	const auto BasePath = PackagePath("Base");
	const auto InternalPath = PackagePath("Internal");
	const auto ExternalPath = PackagePath("External");
	DMaterial* Base = nullptr;
	DMaterialInstanceConstant* Internal = nullptr;
	DMaterialInstanceConstant* External = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(BasePath, Base));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(InternalPath, Internal));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(ExternalPath, External));
	ASSERT_TRUE(Internal->SetParentEditorOnly(Base));
	ASSERT_TRUE(External->SetParentEditorOnly(Base));
	ASSERT_TRUE(SavePackage(Base->GetPackage()));
	ASSERT_TRUE(SavePackage(Internal->GetPackage()));
	ASSERT_TRUE(SavePackage(External->GetPackage()));

	FAssetDeleteModel DeleteModel(std::span<DObject* const>{});
	auto& Packages = AssetToolsPrivate::FAssetDeleteModelAccess::GetImpl(DeleteModel);
	EXPECT_FALSE(Packages.PreparePackages({BasePath, InternalPath}));
	ASSERT_TRUE(Packages.PreparePackages({BasePath, InternalPath, ExternalPath}));
}

TEST_F(FAssetDeleteModelTests, ConfirmationSurvivesOnlyUnrelatedPublications)
{
	const auto Path = PackagePath("Confirmed");
	DMaterial* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	const auto Other = PackagePath("Independent");
	DMaterial* Independent = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Other, Independent));
	ASSERT_TRUE(SavePackage(Independent->GetPackage()));

	{
		FAssetDeleteModel Changed(std::array<DObject*, 1>{Asset});
		ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Changed));
		ASSERT_TRUE(Changed.CanDelete());
		auto Record = *FindPackageExact(Path);
		++Record.FileSize;
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {Record}}));
		EXPECT_FALSE(Changed.DoDelete());
		ASSERT_TRUE(IsValid(Asset));
		--Record.FileSize;
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {Record}}));
	}
	FAssetDeleteModel Accepted(std::array<DObject*, 1>{Asset});
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Accepted));
	auto Edit = *FindPackageExact(Other);
	++Edit.FileSize;
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {Edit}}));
	ASSERT_TRUE(Accepted.DoDelete());
	EXPECT_FALSE(FindPackageExact(Path));
	EXPECT_EQ(FindPackageExact(Other).Data, Edit);
}

TEST_F(FAssetDeleteModelTests, PartialConfirmationTracksAbsentTargetsAndSoftSourceIdentity)
{
	const auto Path = PackagePath("Partial");
	DObject* Selected = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Selected));
	auto* Package = Selected->GetPackage();
	ASSERT_TRUE(NewObject<DObject>(Package, FName("Kept"), EObjectFlags::Public | EObjectFlags::Standalone));
	ASSERT_TRUE(SavePackage(Package));
	const auto Record = *FindPackageExact(Path);
	const std::array Selection{Selected};
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Removes = {Path}}));
	{
		FAssetDeleteModel Model(Selection);
		ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
		ASSERT_TRUE(Model.CanDelete());
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Adds = {Record}}));
		EXPECT_FALSE(Model.DoDelete());
		ASSERT_TRUE(IsValid(Selected));
	}

	const auto First = PackagePath("First");
	const auto Second = PackagePath("Second");
	for (const auto& Source : {First, Second})
	{
		DObject* Object = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Source, Object));
		ASSERT_TRUE(SavePackage(Object->GetPackage()));
	}
	auto A = *FindPackageExact(First);
	auto B = *FindPackageExact(Second);
	A.SoftDependencies = {Path};
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {A}}));
	{
		FAssetDeleteModel Model(Selection);
		ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
		ASSERT_TRUE(Model.CanDelete());
		A.SoftDependencies.clear();
		B.SoftDependencies = {Path};
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {A, B}}));
		EXPECT_FALSE(Model.DoDelete());
		ASSERT_TRUE(IsValid(Selected));
	}
	{
		FAssetDeleteModel Model(Selection);
		ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
		ASSERT_TRUE(Model.CanDelete());
		FenceAssetRegistryProjection(std::array{Second});
		EXPECT_FALSE(Model.DoDelete());
		ClearAssetRegistryProjectionFence(std::array{Second});
		ASSERT_TRUE(IsValid(Selected));
	}
	FAssetDeleteModel Retry(Selection);
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Retry));
	++B.LastWriteTimeTicks;
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {B}}));
	ASSERT_TRUE(Retry.DoDelete());
	EXPECT_EQ(Retry.GetDeletedObjectCount(), 1);
	EXPECT_EQ(FindPackageExact(Path)->TopLevelAssets.size(), 1u);
}

TEST_F(FAssetDeleteModelTests, MixedConfirmationRechecksPartialOwnerBeforeRetiringWholePackage)
{
	const auto Path = PackagePath("Texture");
	ASSERT_TRUE(Testing::SaveTextureWithExternalBulk(Path));
	auto* Package = FindResidentPackage(Path);
	ASSERT_NE(Package, nullptr);
	auto* Selected = NewObject<DObject>(Package, FName("Selected"), EObjectFlags::Public | EObjectFlags::Standalone);
	ASSERT_NE(Selected, nullptr);
	ASSERT_TRUE(SavePackage(Package));
	const auto WholePath = PackagePath("Whole");
	const auto OtherPath = PackagePath("Other");
	DObject* Whole = nullptr;
	DObject* Other = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(WholePath, Whole));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(OtherPath, Other));
	ASSERT_TRUE(SavePackage(Whole->GetPackage()));
	ASSERT_TRUE(SavePackage(Other->GetPackage()));
	const auto Original = *FindPackageExact(OtherPath);
	const std::array Selection{Whole, Selected};
	{
		FAssetDeleteModel Model(Selection);
		ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
		ASSERT_TRUE(Model.CanDelete());
		auto Alias = Original;
		Alias.PhysicalPath = FindPackageExact(Path)->PhysicalPath;
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {Alias}}));
		EXPECT_FALSE(Model.DoDelete());
		ASSERT_TRUE(IsValid(Whole));
		ASSERT_TRUE(IsValid(Selected));
	}
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {Original}}));
	FAssetDeleteModel Retry(Selection);
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Retry));
	ASSERT_TRUE(Retry.CanDelete());
	auto Edit = Original;
	++Edit.LastWriteTimeTicks;
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {Edit}}));
	ASSERT_TRUE(Retry.DoDelete());
	EXPECT_EQ(Retry.GetDeletedObjectCount(), 2);
	EXPECT_FALSE(FindPackageExact(WholePath));
	const auto Kept = FindPackageExact(Path);
	ASSERT_TRUE(Kept);
	ASSERT_EQ(Kept->TopLevelAssets.size(), 1u);
	EXPECT_EQ(Kept->TopLevelAssets.front().AssetPath.GetAssetName(), "Texture");
	EXPECT_GT(Kept->BulkSegmentExtent, 0u);
}

TEST_F(FAssetDeleteModelTests, ConfirmationTracksSoftEdgesWithoutDependingOnSourceMetadata)
{
	const auto Path = PackagePath("SoftTarget");
	const auto SourcePath = PackagePath("SoftOwner");
	DMaterial* Target = nullptr;
	DMaterial* Owner = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Target));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(SourcePath, Owner));
	ASSERT_TRUE(SavePackage(Target->GetPackage()));
	ASSERT_TRUE(SavePackage(Owner->GetPackage()));
	auto Source = *FindPackageExact(SourcePath);
	auto Publish = [&] {
		return PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {Source}});
	};

	const std::array<DObject*, 1> Selection{Target};
	{
		FAssetDeleteModel Model(Selection);
		ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
		ASSERT_TRUE(Model.CanDelete());
		Source.SoftDependencies = {Path};
		ASSERT_TRUE(Publish());
		EXPECT_FALSE(Model.DoDelete());
	}
	{
		FAssetDeleteModel Model(Selection);
		ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
		ASSERT_TRUE(Model.CanDelete());
		EXPECT_TRUE(Model.GetProgressText().contains("1 package(s) with dangling soft references"));
		Source.SoftDependencies.clear();
		ASSERT_TRUE(Publish());
		EXPECT_FALSE(Model.DoDelete());
	}
	Source.SoftDependencies = {Path};
	ASSERT_TRUE(Publish());
	FAssetDeleteModel Model(Selection);
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
	ASSERT_TRUE(Model.CanDelete());
	++Source.FileSize;
	ASSERT_TRUE(Publish());
	EXPECT_TRUE(Model.DoDelete());
	EXPECT_FALSE(FindPackageExact(Path));
	EXPECT_EQ(FindPackageExact(SourcePath).Data, Source);
}

TEST_F(FAssetDeleteModelTests, UnrelatedReleasePublicationAdvancesRemovalWithoutReplayingCallbacks)
{
	const auto Path = PackagePath("ReleaseTexture");
	ASSERT_TRUE(Testing::SaveTextureWithExternalBulk(Path));
	const auto Other = PackagePath("Independent");
	DObject* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Other, Source));
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	auto Edit = *FindPackageExact(Other);
	++Edit.LastWriteTimeTicks;
	auto File = std::filesystem::path(FindPackageExact(Path)->PhysicalPath);
	auto* Package = FindResidentPackage(Path);
	ASSERT_NE(Package, nullptr);
	FAssetDeleteModel Model(Package->GetTopLevelAssets());
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
	ASSERT_TRUE(Model.CanDelete());
	int Calls = 0;
	const auto Handle = OnPackageDeleted().AddLambda([&](DPackage& Deleted) {
		if (&Deleted != Package) return;
		++Calls;
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {Edit}}));
	});
	const bool Accepted = Model.DoDelete();
	EXPECT_FALSE(Model.DoDelete());
	OnPackageDeleted().Remove(Handle);
	EXPECT_TRUE(Accepted);
	EXPECT_EQ(Calls, 1);
	EXPECT_EQ(Model.GetDeletedObjectCount(), 1);
	EXPECT_FALSE(FindPackageExact(Path));
	EXPECT_FALSE(std::filesystem::exists(File));
	EXPECT_FALSE(std::filesystem::exists(File.replace_extension(".dbulk")));
	EXPECT_EQ(FindPackageExact(Other).Data, Edit);
}

TEST_F(FAssetDeleteModelTests, PublicationDuringReleaseRetainsFilesAndPreventsRetry)
{
	const auto Path = PackagePath("Release");
	DMaterial* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	const auto File = FindPackageExact(Path)->PhysicalPath;
	const auto Other = PackagePath("NewSource");
	DMaterial* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Other, Source));
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	FAssetDeleteModel Model(std::array<DObject*, 1>{Asset});
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
	ASSERT_TRUE(Model.CanDelete());
	const auto Handle = OnPackageDeleted().AddLambda([&](DPackage& Package) {
		if (Package.GetPackagePathIdentity() != Path) return;
		auto Edit = *FindPackageExact(Other);
		Edit.Dependencies.push_back(Path);
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {Edit}}));
	});
	const bool Deleted = Model.DoDelete();
	OnPackageDeleted().Remove(Handle);
	EXPECT_FALSE(Deleted);
	EXPECT_EQ(Model.GetDeletedObjectCount(), 1);
	EXPECT_FALSE(Model.DoDelete());
	EXPECT_TRUE(std::filesystem::is_regular_file(File));
	EXPECT_TRUE(FindPackageExact(Path));
	EXPECT_EQ(GetAssetReferencers(Path).size(), 1u);
}

TEST_F(FAssetDeleteModelTests, ReleaseTimeCompanionEditStopsPhysicalRemovalAtChangedFile)
{
	const auto Path = PackagePath("EditedTexture");
	ASSERT_TRUE(Testing::SaveTextureWithExternalBulk(Path));
	const auto Main = FindPackageExact(Path)->PhysicalPath;
	auto Bulk = std::filesystem::path(Main);
	Bulk.replace_extension(".dbulk");
	auto Bytes = FFileHelper::LoadFileToArray(Bulk);
	ASSERT_TRUE(Bytes && !Bytes->empty());
	Bytes->front() ^= std::byte{1};

	FAssetDeleteModel Model(std::span<DObject* const>{});
	auto& Packages = AssetToolsPrivate::FAssetDeleteModelAccess::GetImpl(Model);
	ASSERT_TRUE(Packages.PreparePackages({Path}));
	const auto Handle = OnPackageDeleted().AddLambda([&](DPackage& Package) {
		if (Package.GetPackagePathIdentity() != Path) return;
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Bytes, Bulk));
	});
	const auto Error = Packages.DeletePackages().Error;
	OnPackageDeleted().Remove(Handle);

	ASSERT_TRUE(Error);
	EXPECT_TRUE(Error->Is(AssetWriteErrors::StaleData));
	EXPECT_FALSE(std::filesystem::exists(Main));
	EXPECT_TRUE(std::filesystem::exists(Bulk));
	EXPECT_TRUE(IsAssetRegistryProjectionFenced(Path));
}

TEST_F(FAssetDeleteModelTests, BatchRevalidationDetectsNewExternalReference)
{
	const auto BasePath = PackagePath("RevalidateBase");
	const auto ExternalPath = PackagePath("RevalidateExternal");
	DMaterial* Base = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(BasePath, Base));
	ASSERT_TRUE(SavePackage(Base->GetPackage()));
	FAssetDeleteModel Model(std::array<DObject*, 1>{Base});
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
	ASSERT_TRUE(Model.CanDelete());

	DMaterialInstanceConstant* External = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(ExternalPath, External));
	ASSERT_TRUE(External->SetParentEditorOnly(Base));
	ASSERT_TRUE(SavePackage(External->GetPackage()));
	EXPECT_FALSE(Model.DoDelete());
	EXPECT_TRUE(IsValid(Base));
	EXPECT_NE(FindPackageExact(BasePath), nullptr);
}

#ifdef _WIN32
TEST_F(FAssetDeleteModelTests, LockedSecondPackageFencesPartialDeletionAndPreventsRetry)
{
	const auto First = PackagePath("DeleteFirst");
	const auto Second = PackagePath("DeleteSecond");
	for (const auto& Path : {First, Second})
	{
		DMaterial* Material = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
		ASSERT_TRUE(SavePackage(Material->GetPackage()));
	}
	const auto Removed = FindPackageExact(First)->PhysicalPath;
	const auto Locked = FindPackageExact(Second)->PhysicalPath;
	FAssetDeleteModel Model(std::span<DObject* const>{});
	auto& Packages = AssetToolsPrivate::FAssetDeleteModelAccess::GetImpl(Model);
	ASSERT_TRUE(Packages.PreparePackages({First, Second}));
	// On Windows an open input stream allows hashing but prevents removal.
	std::ifstream Reader(Locked, std::ios::binary);
	ASSERT_TRUE(Reader.is_open());
	const auto Removal = Packages.DeletePackages();
	Reader.close();
	EXPECT_TRUE(Removal.bAccepted);
	ASSERT_TRUE(Removal.Error);
	EXPECT_TRUE(Removal.Error->Is(AssetWriteErrors::IoError));
	EXPECT_FALSE(std::filesystem::exists(Removed));
	EXPECT_TRUE(std::filesystem::exists(Locked));
	EXPECT_TRUE(IsAssetRegistryProjectionFenced(First));
	EXPECT_TRUE(IsAssetRegistryProjectionFenced(Second));
	const auto Retry = Packages.DeletePackages();
	EXPECT_FALSE(Retry.bAccepted);
	ASSERT_TRUE(Retry.Error);
	EXPECT_TRUE(Retry.Error->Is(AssetWriteErrors::StaleData));
	EXPECT_TRUE(std::filesystem::exists(Locked));
}
#endif

TEST_F(FAssetDeleteModelTests, DeletionBlocksFailedCompanionInspection)
{
	const auto Path = PackagePath("CorruptDeletion");
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Path));
	const std::filesystem::path File = FindPackageExact(Path)->PhysicalPath;
	{
		std::ofstream Corrupt(File, std::ios::binary | std::ios::trunc);
		Corrupt << "invalid package";
	}
	FAssetDeleteModel DeleteModel(std::span<DObject* const>{});
	auto& Packages = AssetToolsPrivate::FAssetDeleteModelAccess::GetImpl(DeleteModel);
	EXPECT_FALSE(Packages.PreparePackages({Path}));
	EXPECT_TRUE(std::filesystem::exists(File));
	EXPECT_NE(FindPackageExact(Path), nullptr);
}

TEST_F(FAssetDeleteModelTests, StandardCompanionOwnershipUsesMetadataWithoutValidatingPayload)
{
	const auto Path = PackagePath("MetadataCompanion");
	ASSERT_TRUE(Testing::SaveTextureWithExternalBulk(Path));
	ASSERT_TRUE(UnloadPackage(Path));
	const auto Data = FindPackageExact(Path);
	ASSERT_NE(Data, nullptr);
	ASSERT_GT(Data->BulkSegmentExtent, 0u);
	std::filesystem::path BulkPath = Data->PhysicalPath;
	BulkPath.replace_extension(".dbulk");
	{
		// Same-size payload damage changes integrity, but not package ownership.
		auto Bytes = FFileHelper::LoadFileToArray(BulkPath);
		ASSERT_TRUE(Bytes && !Bytes->empty());
		Bytes->front() ^= std::byte{1};
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Bytes, BulkPath));
	}
	EXPECT_FALSE(ReadValidatedAssetPackageHeader(Data->PhysicalPath, Path));
	FAssetCompanionOwnership Ownership;
	ASSERT_FALSE(QueryAssetCompanionOwnership(BulkPath, Ownership));
	EXPECT_EQ(Ownership.State, EAssetCompanionOwnershipState::Owned);
	ASSERT_EQ(Ownership.Owners.size(), 1u);
	EXPECT_EQ(Ownership.Owners.front(), Path);
	FAssetDeleteModel DeleteModel(std::span<DObject* const>{});
	auto& Packages = AssetToolsPrivate::FAssetDeleteModelAccess::GetImpl(DeleteModel);
	ASSERT_TRUE(Packages.PreparePackages({Path}));

	// Fresh metadata inspection must still reject a missing/truncated segment,
	// even though the catalog has not been refreshed.
	std::filesystem::resize_file(BulkPath, Data->BulkSegmentExtent - 1);
	EXPECT_TRUE(QueryAssetCompanionOwnership(BulkPath, Ownership));
	EXPECT_TRUE(Packages.DeletePackages().Error);
	EXPECT_TRUE(std::filesystem::exists(Data->PhysicalPath));
}

TEST_F(FAssetDeleteModelTests, DeletionPreparationDoesNotLoadPackageDependencies)
{
	const auto BasePath = PackagePath("CompanionBase");
	const auto OwnerPath = PackagePath("CompanionOwner");
	DMaterial* Base = nullptr;
	DMaterialInstanceConstant* Owner = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(BasePath, Base));
	ASSERT_TRUE(SavePackage(Base->GetPackage()));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(OwnerPath, Owner));
	ASSERT_TRUE(Owner->SetParentEditorOnly(Base));
	ASSERT_TRUE(SavePackage(Owner->GetPackage()));
	// Unloading runs GC and can also collect the other unreferenced saved packages.
	if (FindResidentPackage(OwnerPath)) ASSERT_TRUE(UnloadPackage(OwnerPath));
	ASSERT_EQ(FindResidentPackage(OwnerPath), nullptr);
	if (FindResidentPackage(BasePath)) ASSERT_TRUE(UnloadPackage(BasePath));
	ASSERT_EQ(FindResidentPackage(BasePath), nullptr);
	FAssetDeleteModel DeleteModel(std::span<DObject* const>{});
	auto& Packages = AssetToolsPrivate::FAssetDeleteModelAccess::GetImpl(DeleteModel);
	ASSERT_TRUE(Packages.PreparePackages({OwnerPath}));
	EXPECT_EQ(FindResidentPackage(BasePath), nullptr);
	EXPECT_EQ(FindResidentPackage(OwnerPath), nullptr);
}

TEST_F(FAssetDeleteModelTests, UnrelatedStandardPackageDamageDoesNotInvalidateDeletion)
{
	const auto SelectedPath = PackagePath("ScopedDelete");
	const auto OutsidePath = PackagePath("UnrelatedDelete");
	DMaterial* Selected = nullptr;
	DMaterial* Outside = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(SelectedPath, Selected));
	ASSERT_TRUE(SavePackage(Selected->GetPackage()));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(OutsidePath, Outside));
	ASSERT_TRUE(SavePackage(Outside->GetPackage()));
	ASSERT_TRUE(UnloadPackage(OutsidePath));
	const auto SelectedFile = FindPackageExact(SelectedPath)->PhysicalPath;
	const auto OutsideFile = FindPackageExact(OutsidePath)->PhysicalPath;
	auto* Package = LoadPackage(SelectedPath);
	ASSERT_NE(Package, nullptr);
	auto* Object = Package->FindTopLevelAsset(FName("ScopedDelete"));
	ASSERT_NE(Object, nullptr);
	FAssetDeleteModel Model(std::array{Object});
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
	ASSERT_TRUE(Model.CanDelete());
	std::ofstream(OutsideFile, std::ios::binary | std::ios::trunc) << "unrelated corrupt package";
	FAssetCompanionOwnership Ownership;
	ASSERT_FALSE(QueryAssetCompanionOwnership(Root / "Content/unclaimed.txt", Ownership));
	EXPECT_EQ(Ownership.State, EAssetCompanionOwnershipState::Unclaimed);
	ASSERT_TRUE(Model.DoDelete());
	EXPECT_FALSE(std::filesystem::exists(SelectedFile));
	EXPECT_TRUE(std::filesystem::exists(OutsideFile));
}

TEST_F(FAssetDeleteModelTests, OpenLevelBlocksPreparationAndCommitUntilClosed)
{
	const auto Path = PackagePath("OpenLevelDeletion");
	DWorld* World = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, World));
	auto* Level = World->GetPersistentLevel();
	ASSERT_TRUE(SavePackage(Level->GetPackage()));
	const std::filesystem::path File = FindPackageExact(Path)->PhysicalPath;
	{
		FAssetDeleteModel Model(std::span<DObject* const>{});
		auto& Packages = AssetToolsPrivate::FAssetDeleteModelAccess::GetImpl(Model);
		ASSERT_TRUE(Packages.PreparePackages({Path}));
		ASSERT_TRUE(World->InitWorld());
		const auto Error = Packages.DeletePackages().Error;
		ASSERT_TRUE(Error);
		EXPECT_TRUE(Error->Is(AssetWriteErrors::InUse));
		EXPECT_EQ(FindResidentPackage(Path), Level->GetPackage());
		EXPECT_EQ(World->GetCurrentLevel(), Level);
		EXPECT_FALSE(Level->IsGarbage());
		EXPECT_TRUE(std::filesystem::exists(File));
	}

	FAssetDeleteModel Retry(std::span<DObject* const>{});
	auto& Packages = AssetToolsPrivate::FAssetDeleteModelAccess::GetImpl(Retry);
	EXPECT_FALSE(Packages.PreparePackages({Path}));
	World->CleanupWorld();
	ASSERT_TRUE(Packages.PreparePackages({Path}));
	ASSERT_FALSE(Packages.DeletePackages().Error);
	EXPECT_FALSE(std::filesystem::exists(File));
	EXPECT_EQ(FindPackageExact(Path), nullptr);
}

TEST_F(FAssetDeleteModelTests, ConfirmationRejectsNewCompanionCandidateWithoutReferences)
{
	const auto Path = PackagePath("ConfirmedBulk");
	ASSERT_TRUE(Testing::SaveTextureWithExternalBulk(Path));
	const auto Other = PackagePath("PossibleOwner");
	DMaterial* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Other, Asset));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));

	FAssetDeleteModel Model(std::span<DObject* const>{});
	auto& Packages = AssetToolsPrivate::FAssetDeleteModelAccess::GetImpl(Model);
	ASSERT_TRUE(Packages.PreparePackages({Path}));
	auto Candidate = *FindPackageExact(Other);
	Candidate.PhysicalPath = FindPackageExact(Path)->PhysicalPath;
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {Candidate}}));
	EXPECT_TRUE(Packages.DeletePackages().Error);
	EXPECT_TRUE(std::filesystem::is_regular_file(Candidate.PhysicalPath));
}

TEST_F(FAssetDeleteModelTests, ConflictingBulkAliasBlocksInspectionDeletionAndSave)
{
	const auto Path = PackagePath("BulkAlias");
	ASSERT_TRUE(Testing::SaveTextureWithExternalBulk(Path));
	auto* Package = FindResidentPackage(Path);
	ASSERT_NE(Package, nullptr);
	auto* Sibling = NewObject<DObject>(Package, FName("Sibling"), EObjectFlags::Public | EObjectFlags::Standalone);
	ASSERT_TRUE(SavePackage(Package));
	const std::filesystem::path Main = FindPackageExact(Path)->PhysicalPath;
	auto Bulk = Main;
	Bulk.replace_extension(".dbulk");
	const auto MainHash = FFileHelper::HashFileXx128(Main);
	const auto BulkHash = FFileHelper::HashFileXx128(Bulk);
	ASSERT_TRUE(MainHash && BulkHash);

	// A malformed record with no cached bulk cannot establish that the file is safe.
	const auto Other = PackagePath("Other");
	DMaterial* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Other, Asset));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	auto Candidate = *FindPackageExact(Other);
	ASSERT_EQ(Candidate.BulkSegmentExtent, 0u);
	auto Alias = Main.parent_path() / "." / Main.filename();
#ifdef _WIN32
	Alias.replace_filename("bulkalias.dasset");
#endif
	Candidate.PhysicalPath = Alias.generic_string();
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {Candidate}}));

	FAssetCompanionOwnership Ownership;
	EXPECT_TRUE(QueryAssetCompanionOwnership(Bulk, Ownership));
	FAssetDeleteModel Whole(std::span<DObject* const>{});
	EXPECT_FALSE(AssetToolsPrivate::FAssetDeleteModelAccess::GetImpl(Whole).PreparePackages({Path}));
	FAssetDeleteModel Partial(std::array{Sibling});
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Partial));
	EXPECT_FALSE(Partial.CanDelete());
	Package->MarkDirty();
	const auto Report = SavePackageDetailed(Package);
	ASSERT_TRUE(Report.Error);
	EXPECT_TRUE(Report.Error->Is(AssetWriteErrors::InUse)) << Report.Error->ToString();
	EXPECT_EQ(FFileHelper::HashFileXx128(Main).value(), *MainHash);
	EXPECT_EQ(FFileHelper::HashFileXx128(Bulk).value(), *BulkHash);
}

TEST_F(FAssetDeleteModelTests, MissingAlternateCompanionCandidateDoesNotBlockDeletion)
{
	const auto Path = PackagePath("SoleOwner");
	ASSERT_TRUE(Testing::SaveTextureWithExternalBulk(Path));
	const auto Other = PackagePath("MissingMap");
	DWorld* World = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Other, World));
	ASSERT_TRUE(SavePackage(World->GetPackage()));
	auto Candidate = *FindPackageExact(Other);
	auto Bulk = std::filesystem::path(FindPackageExact(Path)->PhysicalPath);
	Candidate.PhysicalPath = Bulk.replace_extension(".dmap").generic_string();
	ASSERT_FALSE(std::filesystem::exists(Candidate.PhysicalPath));
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {Candidate}}));
	Bulk.replace_extension(".dbulk");
	FAssetCompanionOwnership Ownership;
	ASSERT_FALSE(QueryAssetCompanionOwnership(Bulk, Ownership));
	EXPECT_EQ(Ownership.Owners, std::vector{Path});

	FAssetDeleteModel Model(std::span<DObject* const>{});
	auto& Job = AssetToolsPrivate::FAssetDeleteModelAccess::GetImpl(Model);
	ASSERT_TRUE(Job.PreparePackages({Path}));
	++Candidate.LastWriteTimeTicks;
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {Candidate}}));
	EXPECT_FALSE(Job.DeletePackages().Error);
	EXPECT_FALSE(std::filesystem::exists(Bulk));
}

TEST_F(FAssetDeleteModelTests, RevalidatesAndDeletesBulkCompanion)
{
	const std::filesystem::path Folder = Root / "Content/Mixed";
	const std::filesystem::path Nested = Folder / "Nested";
	const std::filesystem::path OrdinaryFile = Folder / "notes.txt";
	const auto Companion = Nested / "Texture.dbulk";
	std::filesystem::create_directories(Nested);
	std::ofstream(OrdinaryFile) << "ordinary file";

	const auto AssetPath = PackagePath("Mixed/Nested/Texture");
	ASSERT_TRUE(Testing::SaveTextureWithExternalBulk(AssetPath));

	auto* Package = FindResidentPackage(AssetPath);
	ASSERT_NE(Package, nullptr);
	const std::array Selection{Package->FindTopLevelAsset(FName("Texture"))};
	ASSERT_NE(Selection.front(), nullptr);
	{
		FAssetDeleteModel Model(Selection);
		ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
		ASSERT_TRUE(Model.CanDelete());
		const auto Time = std::filesystem::last_write_time(Companion);
		auto Bytes = FFileHelper::LoadFileToArray(Companion);
		ASSERT_TRUE(Bytes && !Bytes->empty());
		Bytes->front() ^= std::byte{1};
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Bytes, Companion));
		std::filesystem::last_write_time(Companion, Time);
		EXPECT_FALSE(Model.DoDelete());
		ASSERT_TRUE(std::filesystem::exists(Companion));
		Bytes->front() ^= std::byte{1};
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Bytes, Companion));
	}
	FAssetDeleteModel Retry(Selection);
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Retry));
	ASSERT_TRUE(Retry.DoDelete());
	EXPECT_EQ(FindResidentPackage(AssetPath), nullptr);
	EXPECT_FALSE(std::filesystem::exists(Companion));
	EXPECT_TRUE(std::filesystem::exists(OrdinaryFile));
	EXPECT_EQ(FindPackageExact(AssetPath), nullptr);
}

TEST_F(FAssetDeleteModelTests, UnusedRedirectorCanBeSelectedAloneAndTargetRequiresIncomingAliases)
{
	const auto OldPath = PackagePath("DeleteRedirectOld");
	const auto FinalPath = PackagePath("DeleteRedirectFinal");
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(OldPath, Material));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(Testing::RenamePackageLeafAssetForTesting(OldPath, FinalPath));

	auto* AliasPackage = LoadPackage(OldPath);
	auto* TargetPackage = LoadPackage(FinalPath);
	ASSERT_NE(AliasPackage, nullptr);
	ASSERT_NE(TargetPackage, nullptr);
	auto* Alias = AliasPackage->FindTopLevelAsset(FName("DeleteRedirectOld"));
	auto* Target = TargetPackage->FindTopLevelAsset(FName("DeleteRedirectFinal"));
	ASSERT_NE(Alias, nullptr);
	ASSERT_NE(Target, nullptr);
	{
		FAssetDeleteModel AliasOnly(std::array{Alias});
		ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(AliasOnly));
		EXPECT_TRUE(AliasOnly.CanDelete());
	}
	{
		FAssetDeleteModel TargetOnly(std::array{Target});
		ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(TargetOnly));
		EXPECT_FALSE(TargetOnly.CanDelete());
	}
	FAssetDeleteModel Both(std::array{Alias, Target});
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Both));
	ASSERT_TRUE(Both.DoDelete());
	EXPECT_EQ(FindPackageExact(OldPath), nullptr);
	EXPECT_EQ(FindPackageExact(FinalPath), nullptr);
}

TEST_F(FAssetDeleteModelTests, DeletionReconfirmsChangedDirtySelectionThenAllowsExplicitLoss)
{
	const auto Path = PackagePath("DirtyConfirmation");
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	const std::array<DObject*, 1> Selection{Material};
	{
		FAssetDeleteModel Model(Selection);
		ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
		ASSERT_TRUE(Model.CanDelete());
		Material->GetPackage()->MarkDirty();
		EXPECT_FALSE(Model.DoDelete());
	}
	FAssetDeleteModel Retry(Selection);
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Retry));
	ASSERT_TRUE(Retry.DoDelete());
	EXPECT_EQ(FindPackageExact(Path), nullptr);
}

TEST_F(FAssetDeleteModelTests, AdvancesStatesExcludesOwnRetentionAndNeverForcesCollection)
{
	const auto Path = PackagePath("DeleteModel");
	DObject* Object = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Object));
	const std::array Selection{Object};
	FAssetDeleteModel Model(Selection);
	std::vector<FAssetDeleteModel::EState> States;
	Model.OnStateChanged().AddLambda([&](auto State) { States.push_back(State); });
	EXPECT_FALSE(Model.CanDelete());
	EXPECT_EQ(Model.GetProgress(), 0.f);
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
	ASSERT_TRUE(Model.CanDelete()) << Model.GetProgressText();
	EXPECT_EQ(States, (std::vector{FAssetDeleteModel::EState::StartScanning, FAssetDeleteModel::EState::Scanning,
		FAssetDeleteModel::EState::UpdateActions, FAssetDeleteModel::EState::Finished}));
	EXPECT_EQ(Model.GetProgress(), 1.f);
	ASSERT_EQ(Model.GetPendingDeletedAssets().size(), 1u);
	EXPECT_FALSE(Model.GetPendingDeletedAssets().front()->IsReferencedByNativeOwner());
	const auto CollectionTime = GetLastGarbageCollectionStats().CollectionTime;
	EXPECT_TRUE(Model.DoDelete());
	EXPECT_EQ(Model.GetDeletedObjectCount(), 1);
	EXPECT_FALSE(Model.DoDelete());
	EXPECT_EQ(Model.GetDeletedObjectCount(), 1);
	EXPECT_EQ(GetLastGarbageCollectionStats().CollectionTime, CollectionTime);
}

TEST_F(FAssetDeleteModelTests, PreservesExternalStrongOwnersOfTheSameObject)
{
	const auto Path = PackagePath("NativeOwner");
	DObject* Object = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Object));
	const std::array Selection{Object};
	TStrongObjectPtr<DObject> External(Object);
	{
		FAssetDeleteModel Model(Selection);
		ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
		EXPECT_FALSE(Model.CanDelete());
		ASSERT_EQ(Model.GetPendingDeletedAssets().size(), 1u);
		EXPECT_TRUE(Model.GetPendingDeletedAssets().front()->IsReferencedByNativeOwner());
		EXPECT_TRUE(Model.GetPendingDeletedAssets().front()->MemoryReferences.ExternalReferences.empty());
	}
	External.Reset();
	FAssetDeleteModel Model(Selection);
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
	ASSERT_TRUE(Model.CanDelete()) << Model.GetProgressText();
	External = TStrongObjectPtr<DObject>(Object);
	EXPECT_FALSE(Model.DoDelete());
	EXPECT_EQ(Model.GetDeletedObjectCount(), 0);
	EXPECT_TRUE(IsValid(Object));
	EXPECT_FALSE(Model.DoDelete());
}

TEST_F(FAssetDeleteModelTests, PreservesDirtyUnselectedSiblingAndPersistsItsPackage)
{
	const auto Path = PackagePath("DeleteSibling");
	DObject* Object = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Object));
	auto* Package = Object->GetPackage();
	auto* Sibling = NewObject<DObject>(Package, FName("Sibling"), EObjectFlags::Public | EObjectFlags::Standalone);
	ASSERT_NE(Sibling, nullptr);
	ASSERT_TRUE(SavePackage(Package));
	Package->MarkDirty();
	const auto SiblingIdentity = Sibling->GetObjectPath();
	TStrongObjectPtr<DObject> SiblingOwner(Sibling);
	const std::array Selection{Object};
	FAssetDeleteModel Model(Selection);
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
	ASSERT_TRUE(Model.CanDelete()) << Model.GetProgressText();
	ASSERT_TRUE(Model.DoDelete());
	EXPECT_EQ(Model.GetDeletedObjectCount(), 1);
	EXPECT_TRUE(IsValid(Sibling));
	EXPECT_EQ(Sibling->GetObjectPath(), SiblingIdentity);
	EXPECT_TRUE(Package->IsDirty());
	ASSERT_EQ(Package->GetTopLevelAssets().size(), 1u);
	EXPECT_EQ(Package->GetTopLevelAssets().front(), Sibling);
	const auto Entry = FindPackageExact(Path);
	ASSERT_TRUE(Entry);
	ASSERT_EQ(Entry->TopLevelAssets.size(), 1u);
	EXPECT_EQ(Entry->TopLevelAssets.front().AssetPath.GetAssetName(), "Sibling");
}

TEST_F(FAssetDeleteModelTests, MixedDeletionRechecksPartialBulkBeforeBatchAndBeforeSiblingSave)
{
	const auto WholePath = PackagePath("Whole");
	DObject* Whole = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(WholePath, Whole));
	ASSERT_TRUE(SavePackage(Whole->GetPackage()));

	const auto Path = PackagePath("PartialTexture");
	ASSERT_TRUE(Testing::SaveTextureWithExternalBulk(Path));
	auto* Package = FindResidentPackage(Path);
	ASSERT_NE(Package, nullptr);
	auto* Sibling = NewObject<DObject>(Package, FName("Sibling"), EObjectFlags::Public | EObjectFlags::Standalone);
	ASSERT_NE(Sibling, nullptr);
	ASSERT_TRUE(SavePackage(Package));
	auto Bulk = std::filesystem::path(FindPackageExact(Path)->PhysicalPath);
	Bulk.replace_extension(".dbulk");
	auto Bytes = FFileHelper::LoadFileToArray(Bulk);
	ASSERT_TRUE(Bytes && !Bytes->empty());
	const std::array Selection{Whole, Sibling};
	{
		FAssetDeleteModel Model(Selection);
		ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
		ASSERT_TRUE(Model.CanDelete());
		Bytes->front() ^= std::byte{1};
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Bytes, Bulk));
		EXPECT_FALSE(Model.DoDelete());
		ASSERT_TRUE(IsValid(Whole));
		ASSERT_TRUE(IsValid(Sibling));
		Bytes->front() ^= std::byte{1};
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Bytes, Bulk));
	}

	FAssetDeleteModel Retry(Selection);
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Retry));
	ASSERT_TRUE(Retry.CanDelete());
	Bytes->front() ^= std::byte{1};
	const auto Handle = OnPackageDeleted().AddLambda([&](DPackage& Deleted) {
		if (Deleted.GetPackagePathIdentity() != WholePath) return;
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Bytes, Bulk));
	});
	const bool Executed = Retry.DoDelete();
	OnPackageDeleted().Remove(Handle);
	EXPECT_TRUE(Executed);
	EXPECT_EQ(Retry.GetDeletedObjectCount(), 1);
	EXPECT_FALSE(FindPackageExact(WholePath));
	EXPECT_TRUE(IsValid(Sibling));
	EXPECT_EQ(Package->GetTopLevelAssets().size(), 2u);
}

TEST_F(FAssetDeleteModelTests, EarlierSiblingSaveCannotTurnARegisteredDeletionIntoAnUnsavedEdit)
{
	const auto A = PackagePath("FirstPair");
	const auto B = PackagePath("SecondPair");
	DObject* First = nullptr;
	DObject* Second = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(A, First));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(B, Second));
	for (auto* Object : {First, Second})
	{
		auto* Package = Object->GetPackage();
		ASSERT_TRUE(NewObject<DObject>(Package, FName("Sibling"), EObjectFlags::Public | EObjectFlags::Standalone));
		ASSERT_TRUE(SavePackage(Package));
	}
	FAssetDeleteModel Model(std::array{First, Second});
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
	ASSERT_TRUE(Model.CanDelete());
	DObject* Remaining = nullptr;
	std::filesystem::path File;
	FXxHash128 Hash;
	const auto Handle = OnPackageSaved().AddLambda([&](DPackage& Saved) {
		if (Remaining) return;
		Remaining = Saved.GetPackagePathIdentity() == A ? Second : First;
		const auto Path = Remaining->GetPackage()->GetPackagePathIdentity();
		File = FindPackageExact(Path)->PhysicalPath;
		Hash = FFileHelper::HashFileXx128(File).value();
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Removes = {Path}}));
	});
	const bool Accepted = Model.DoDelete();
	OnPackageSaved().Remove(Handle);
	EXPECT_TRUE(Accepted);
	EXPECT_FALSE(Model.DoDelete());
	EXPECT_EQ(Model.GetDeletedObjectCount(), 1);
	ASSERT_TRUE(IsValid(Remaining));
	EXPECT_EQ(Remaining->GetPackage()->GetTopLevelAssets().size(), 2u);
	EXPECT_FALSE(Remaining->GetPackage()->IsDirty());
	EXPECT_EQ(FFileHelper::HashFileXx128(File).value(), Hash);
}

TEST_F(FAssetDeleteModelTests, PartialDeletionKeepsInitiallyUnsavedPackageInMemory)
{
	const auto Path = PackagePath("UnsavedPair");
	DObject* Selected = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Selected));
	auto* Package = Selected->GetPackage();
	auto* Kept = NewObject<DObject>(Package, FName("Kept"), EObjectFlags::Public | EObjectFlags::Standalone);
	ASSERT_NE(Kept, nullptr);
	ASSERT_FALSE(FindPackageExact(Path));
	FAssetDeleteModel Model(std::array{Selected});
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
	ASSERT_TRUE(Model.DoDelete());
	EXPECT_EQ(Model.GetDeletedObjectCount(), 1);
	EXPECT_TRUE(IsValid(Kept));
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_FALSE(FindPackageExact(Path));
}

TEST_F(FAssetDeleteModelTests, RejectsExportsAddedAfterAnalysis)
{
	const auto Path = PackagePath("DeleteExpansion");
	DObject* Object = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Object));
	ASSERT_TRUE(SavePackage(Object->GetPackage()));
	const std::array Selection{Object};
	FAssetDeleteModel Model(Selection);
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
	ASSERT_TRUE(Model.CanDelete()) << Model.GetProgressText();
	auto* Sibling = NewObject<DObject>(Object->GetPackage(), FName("LateSibling"), EObjectFlags::Public);
	ASSERT_NE(Sibling, nullptr);
	EXPECT_FALSE(Model.DoDelete());
	EXPECT_TRUE(IsValid(Object));
	EXPECT_TRUE(IsValid(Sibling));
	EXPECT_EQ(Model.GetDeletedObjectCount(), 0);
}

TEST_F(FAssetDeleteModelTests, IgnoresPersistentReferencesToUnselectedSiblings)
{
	const auto Path = PackagePath("PartialReferences");
	const auto RefPath = PackagePath("SiblingReferencer");
	DMaterial* Object = nullptr;
	DMaterialInstanceConstant* Referencer = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Object));
	auto* Sibling = NewObject<DMaterial>(Object->GetPackage(), FName("Sibling"), EObjectFlags::Public | EObjectFlags::Standalone);
	ASSERT_NE(Sibling, nullptr);
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(RefPath, Referencer));
	ASSERT_TRUE(Referencer->SetParentEditorOnly(Sibling));
	ASSERT_TRUE(SavePackage(Object->GetPackage()));
	ASSERT_TRUE(SavePackage(Referencer->GetPackage()));
	const std::array<DObject*, 1> Selection{Object};
	FAssetDeleteModel Model(Selection);
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
	ASSERT_TRUE(Model.CanDelete()) << Model.GetProgressText();
	EXPECT_TRUE(Model.DoDelete());
	EXPECT_EQ(Model.GetDeletedObjectCount(), 1);
	EXPECT_TRUE(IsValid(Sibling));
}

TEST_F(FAssetDeleteModelTests, BatchDeletionRechecksWriteLocksBeforeCommit)
{
	const auto Path = PackagePath("BatchRead");
	DMaterial* First = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, First));
	auto* Second = NewObject<DMaterialInstanceConstant>(First->GetPackage(), FName("Second"), EObjectFlags::Public);
	ASSERT_NE(Second, nullptr);
	ASSERT_TRUE(Second->SetParentEditorOnly(First));
	ASSERT_TRUE(SavePackage(First->GetPackage()));
	const auto Data = FindPackageExact(Path);
	ASSERT_TRUE(Data);
	const std::array Files{std::filesystem::path(Data->PhysicalPath)};
	const std::array<DObject*, 2> Selection{First, Second};
	FAssetDeleteModel Model(Selection);
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
	ASSERT_TRUE(Model.CanDelete()) << Model.GetProgressText();
	auto Write = FPackageFileAccess::TryAcquire(Files, true);
	ASSERT_TRUE(Write);
	EXPECT_FALSE(Model.DoDelete());
	EXPECT_EQ(Model.GetDeletedObjectCount(), 0);
	EXPECT_TRUE(IsValid(First));
	EXPECT_TRUE(IsValid(Second));
	EXPECT_TRUE(std::filesystem::exists(Files.front()));
}

TEST_F(FAssetDeleteModelTests, ReportsSamePackageReferencersByObjectGraph)
{
	const auto Path = PackagePath("InternalDiskRef");
	DMaterial* Object = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Object));
	auto* Sibling = NewObject<DMaterialInstanceConstant>(Object->GetPackage(), FName("Sibling"), EObjectFlags::Public);
	ASSERT_NE(Sibling, nullptr);
	ASSERT_TRUE(Sibling->SetParentEditorOnly(Object));
	ASSERT_TRUE(SavePackage(Object->GetPackage()));
	const std::array<DObject*, 1> Selection{Object};
	FAssetDeleteModel Model(Selection);
	ASSERT_TRUE(ObjectTools::Private::ScanDeleteModel(Model));
	EXPECT_FALSE(Model.CanDelete());
	const auto& Pending = Model.GetPendingDeletedAssets();
	ASSERT_EQ(Pending.size(), 1u);
	const auto& References = Pending.front()->MemoryReferences.ExternalReferences;
	const auto Found = std::ranges::find_if(References, [&](const auto& Ref) { return Ref.Referencer.Get() == Sibling; });
	ASSERT_NE(Found, References.end());
	EXPECT_FALSE(Found->ReferencingProperties.empty());
	EXPECT_EQ(Pending.front()->DiskReferences, std::vector{Path});
}
