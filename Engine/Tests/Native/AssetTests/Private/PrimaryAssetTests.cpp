#include "NativeTaskEnvironment.h"
#include "Engine/World.h"
#include "Tasks/TaskScheduler.h"
#include "Serialization/BinaryFormat.h"
#include "DObject/AssetManagementSerialization.h"
#include "Engine/AssetManager.h"
#include "Asset/Load.h"
#include "Engine/PrimaryDataAsset.h"
#include "Engine/Level.h"
#include "Asset/Asset.h"
#include "Asset/PackageEditing.h"
#include "Asset/PackageSerialization.h"
#include "AssetRegistry/Catalog.h"
#include "DObject/Package.h"
#include "Misc/PackageFilePath.h"
#include "DObject/PackageFormat.h"
#include "DObject/PackageLinker.h"
#include "DObject/DObjectArray.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/WeakObjectPtr.h"
#include "DObject/ObjectLifecycle.h"
#include "Misc/FileHelper.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativeTestSupport.h"
#include <gtest/gtest.h>

namespace
{
	using namespace Durin;
	auto Id(std::string_view Text) -> FPrimaryAssetId
	{
		FPrimaryAssetId Result;
		EXPECT_TRUE(FPrimaryAssetId::TryParse(Text, Result));
		return Result;
	}
	auto Path(std::string_view Name) -> FTopLevelAssetPath
	{
		FTopLevelAssetPath Result;
		EXPECT_TRUE(FTopLevelAssetPath::TryCreate("/Primary/" + std::string(Name) + "." + std::string(Name), Result));
		return Result;
	}
	class FPrimaryAssetTests : public Testing::FTaskTest
	{
	protected:
		std::filesystem::path Root;
		TStrongObjectPtr<DAssetManager> Manager;
		auto SetUp() -> void override
		{
			Testing::InitializeDObjectSystemForTests();
			ShutdownAssetRuntime(); CollectGarbage(Durin::EObjectFlags::NoFlags);
			Root = Testing::CreateTestFixtureDirectory("PrimaryAssets");
			Testing::RegisterMountPointForTests("/Primary/", Root.generic_string() + "/");
			ASSERT_TRUE(InitializeAssetRuntime());
			ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
			Manager = TStrongObjectPtr<DAssetManager>(NewObject<DAssetManager>());
		}
		auto TearDown() -> void override
		{
			if (Manager) Manager->Shutdown();
			Manager.Reset();
			ShutdownAssetRuntime(); CollectGarbage(Durin::EObjectFlags::NoFlags);
		}
		auto Write(std::string_view Name, FPrimaryAssetId Primary = {}, FAssetBundleData Bundles = {},
			std::vector<FPackagePath> Dependencies = {}) -> void
		{
			ObjectPackage::FLinkerTables Linker;
			const auto Asset = Path(Name);
			Linker.Metadata.PackagePath = Asset.GetPackagePath();
			Linker.Metadata.HardPackageDependencies = std::move(Dependencies);
			ObjectPackage::FPackageIndex Export;
			ASSERT_TRUE(ObjectPackage::FPackageIndex::TryExport(0, Export));
			Linker.Metadata.TopLevelAssets.push_back({Export, Asset, "Durin::DObject", {}, Primary, Bundles});
			Linker.Exports.push_back({.ObjectName = std::string(Name), .ClassName = "Durin::DObject"});
			FByteBuffer Main, Bulk;
			const auto Result = ObjectPackage::WritePackage(Linker, Main, Bulk);
			ASSERT_TRUE(Result) << ObjectPackage::FormatPackageError(Result);
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(Main, Root / (std::string(Name) + ".dasset")));
			ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
		}
		auto Pump(const std::shared_ptr<FStreamableHandle>& Handle) -> void
		{
			if (!Handle) return;
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (!Handle->IsComplete() && std::chrono::steady_clock::now() < Deadline)
			{
				ProcessAsyncLoading(10, 100);
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			ASSERT_TRUE(Handle->IsComplete());
		}
		auto BundleFixture() -> void
		{
			Write("A"); Write("B");
			FAssetBundleData Data;
			ASSERT_TRUE(Data.AddBundleAsset(FName("A"), Path("A")));
			ASSERT_TRUE(Data.AddBundleAsset(FName("B"), Path("B")));
			ASSERT_TRUE(Data.AddBundleAsset(FName("Broken"), Path("Absent")));
			Write("Root", Id("Scenario:Root"), Data);
			ASSERT_TRUE(Manager->StartInitialLoading());
		}
	};
}

TEST_F(FPrimaryAssetTests, ErrorHandlesDoNotRegisterOrLoadAndPreserveTheirError)
{
	const auto Before = GDObjectArray.GetAll(EObjectQueryScope::IncludeTemplates).size();
	auto Error = FStreamableManager::CreateErrorHandle(Durin::UnifiedError::FError{Durin::AssetLoadErrors::NotFound, "Missing primary"}, {.DebugName = "Primary lookup"});
	EXPECT_TRUE(Error->IsComplete()); EXPECT_TRUE(Error->WasCanceled());
	EXPECT_FALSE(Error->IsActive()); EXPECT_FALSE(Error->HasLoadCompleted());
	EXPECT_EQ(Error->GetOwningManager(), nullptr);
	EXPECT_TRUE(Error->GetRequestedAssets().empty());
	int32 LoadedCount = -1, RequestedCount = -1;
	Error->GetLoadedCount(LoadedCount, RequestedCount);
	EXPECT_EQ(LoadedCount, 0);
	EXPECT_EQ(RequestedCount, 0);
	EXPECT_FLOAT_EQ(Error->GetProgress(), 0.0f);
	Error->CancelHandle();
	EXPECT_TRUE(Error->GetError().has_value());
	ASSERT_TRUE(Error->GetError());
	EXPECT_TRUE(Error->GetError()->Is(AssetLoadErrors::NotFound));
	EXPECT_EQ(GDObjectArray.GetAll(EObjectQueryScope::IncludeTemplates).size(), Before);
}

TEST_F(FPrimaryAssetTests, InvalidAndMissingIdsDoNotCreateUnloadableEntries)
{
	ASSERT_TRUE(Manager->StartInitialLoading());
	auto Invalid = Manager->LoadPrimaryAsset({}); Pump(Invalid);
	ASSERT_TRUE(Invalid->GetError());
	EXPECT_TRUE(Invalid->GetError()->Is(AssetLoadErrors::InvalidPath));
	EXPECT_FALSE(Manager->UnloadPrimaryAsset({}));
	const auto Missing = Id("Scenario:Absent");
	auto Unknown = Manager->LoadPrimaryAsset(Missing); Pump(Unknown);
	ASSERT_TRUE(Unknown->GetError());
	EXPECT_TRUE(Unknown->GetError()->Is(AssetLoadErrors::NotFound));
	EXPECT_TRUE(std::ranges::any_of(Unknown->GetError()->GetContexts(), [&](const auto& Context) {
		return Context.Key == "primary asset" && Context.Value == Missing.ToString();
	}));
	EXPECT_TRUE(Unknown->GetRequestedAssets().empty());
	EXPECT_FALSE(Manager->UnloadPrimaryAsset(Missing));
	const std::array MissingIds{Missing};
	auto Preload = Manager->PreloadPrimaryAssets(MissingIds);
	EXPECT_TRUE(Preload->WasCanceled()); EXPECT_TRUE(Preload->GetError().has_value());
	// Failed observation handles stay active until their callers release them;
	// they do not create primary-asset entries that UnloadPrimaryAsset can unload.
	EXPECT_TRUE(Invalid->IsActive());
	EXPECT_TRUE(Unknown->IsActive());
	Invalid->ReleaseHandle();
	Unknown->ReleaseHandle();
	EXPECT_FALSE(Invalid->IsActive());
	EXPECT_FALSE(Unknown->IsActive());
}

TEST_F(FPrimaryAssetTests, MixedIdentityFailuresLeaveValidPrimaryLoadsIndependent)
{
	Write("Root", Id("Scenario:Root"));
	ASSERT_TRUE(Manager->StartInitialLoading());
	const std::array Ids{Id("Scenario:AbsentA"), Id("Scenario:Root"), Id("Scenario:AbsentB")};
	auto Batch = Manager->LoadPrimaryAssets(Ids); Pump(Batch);
	ASSERT_TRUE(Batch->GetError());
	EXPECT_TRUE(Batch->GetError()->Is(AssetLoadErrors::NotFound));
	EXPECT_TRUE(std::ranges::any_of(Batch->GetError()->GetContexts(), [&](const auto& Context) {
		return Context.Key == "primary asset" && Context.Value == Ids[0].ToString();
	}));
	EXPECT_FALSE(Manager->UnloadPrimaryAsset(Ids[0])); EXPECT_FALSE(Manager->UnloadPrimaryAsset(Ids[2]));
	EXPECT_NE(Manager->GetPrimaryAssetObject(Ids[1]), nullptr);
	EXPECT_EQ(Batch->GetRequestedAssets(), std::vector<FSoftObjectPath>{FSoftObjectPath(Path("Root"))});
}

TEST_F(FPrimaryAssetTests, FailedOrCanceledFirstLoadsDoNotLeaveEmptyPrimaryState)
{
	BundleFixture();
	const auto Primary = Id("Scenario:Root");
	const std::array Broken{FName("Broken")};
	auto Failed = Manager->LoadPrimaryAsset(Primary, Broken); Pump(Failed);
	ASSERT_TRUE(Failed->HasError()); EXPECT_FALSE(Manager->UnloadPrimaryAsset(Primary));
	auto Canceled = Manager->LoadPrimaryAsset(Primary); Canceled->CancelHandle();
	EXPECT_FALSE(Manager->UnloadPrimaryAsset(Primary));
	auto Good = Manager->LoadPrimaryAsset(Primary); Pump(Good);
	ASSERT_FALSE(Good->HasError());
	Failed->CancelHandle();
	EXPECT_NE(Manager->GetPrimaryAssetObject(Primary), nullptr);
}

TEST_F(FPrimaryAssetTests, ShutdownIsIdempotentAndRestartDetachesOldCallbacks)
{
	Write("Root", Id("Scenario:Root"));
	const auto Primary = Id("Scenario:Root");
	auto* StreamableOwner = &Manager->GetStreamableManager();
	auto Raw = StreamableOwner->RequestAsyncLoad(FSoftObjectPath(Path("Root"))); Pump(Raw);
	ASSERT_FALSE(Raw->HasError());
	auto BeforeInit = Manager->LoadPrimaryAsset(Primary);
	EXPECT_TRUE(BeforeInit->GetError().has_value());
	Manager->Shutdown(); Manager->Shutdown();
	EXPECT_EQ(&Manager->GetStreamableManager(), StreamableOwner);
	EXPECT_TRUE(Raw->WasCanceled());
	ASSERT_TRUE(Manager->StartInitialLoading());
	bool bOldCallback = false;
	auto Old = Manager->LoadPrimaryAsset(Primary, {}, {.OnComplete = [&](FStreamableHandle&) { bOldCallback = true; }});
	Manager->Shutdown(); Manager->Shutdown();
	EXPECT_EQ(&Manager->GetStreamableManager(), StreamableOwner);
	EXPECT_TRUE(Old->WasCanceled());
	auto Stopped = Manager->LoadPrimaryAsset(Primary);
	EXPECT_TRUE(Stopped->WasCanceled()); EXPECT_TRUE(Stopped->GetError().has_value());
	ASSERT_TRUE(Manager->StartInitialLoading());
	auto New = Manager->LoadPrimaryAsset(Primary); Pump(New);
	ASSERT_FALSE(New->HasError()); ProcessAsyncLoading(10, 100);
	EXPECT_FALSE(bOldCallback);
	EXPECT_NE(Manager->GetPrimaryAssetObject(Primary), nullptr);
}

TEST_F(FPrimaryAssetTests, MetadataDiscoveryConstructsNoAssetsAndAllowsAbsentPrimaryIdentity)
{
	Write("Root", Id("Scenario:Root"));
	Write("Secondary");
	const auto Before = GDObjectArray.GetAll(EObjectQueryScope::IncludeTemplates).size();
	ASSERT_TRUE(Manager->StartInitialLoading());
	EXPECT_EQ(Manager->GetPrimaryAssetPath(Id("Scenario:Root")).GetAssetPath(), Path("Root"));
	EXPECT_EQ(Manager->GetPrimaryAssetIdList(FPrimaryAssetType(FName("Scenario"))).size(), 1u);
	EXPECT_EQ(GDObjectArray.GetAll(EObjectQueryScope::IncludeTemplates).size(), Before);
	EXPECT_EQ(FindResidentPackage(Path("Root").GetPackagePath()), nullptr);
	EXPECT_FALSE(FindAssetExact(Path("Secondary"))->PrimaryAssetId.IsValid());
}

TEST_F(FPrimaryAssetTests, PrimaryDataAssetsAndMapsPublishNativeIdsOnSave)
{
	auto* Package = CreatePackage(Path("Data").GetPackagePath());
	TStrongObjectPtr<DPackage> Owner(Package);
	auto* Data = NewObject<DPrimaryDataAsset>(Package, FName("Data"), EObjectFlags::Public);
	ASSERT_EQ(Package->FindTopLevelAsset(FName("Data")), Data);
	auto Saved = SavePackageDetailed(Package);
	ASSERT_TRUE(Saved) << (Saved.Error ? Saved.Error->ToString() : std::string{});
	const auto Entry = FindAssetExact(Path("Data"));
	ASSERT_TRUE(Entry);
	EXPECT_EQ(Entry->PrimaryAssetId, Data->GetPrimaryAssetId());
	EXPECT_TRUE(Entry->PrimaryAssetId.IsValid());
	auto* MapPackage = CreatePackage(Path("Map").GetPackagePath());
	TStrongObjectPtr<DPackage> MapOwner(MapPackage);
	auto* Map = NewObject<DWorld>(MapPackage, FName("Map"), EObjectFlags::Public);
	ASSERT_EQ(MapPackage->FindTopLevelAsset(FName("Map")), Map);
	EXPECT_FALSE(Package->ContainsMap());
	EXPECT_TRUE(MapPackage->ContainsMap());
	EXPECT_TRUE(EnumHasAnyFlags(MapPackage->GetPackageFlags(), EPackageFlags::ContainsMap));
	auto MapSaved = SavePackageDetailed(MapPackage);
	ASSERT_TRUE(MapSaved) << (MapSaved.Error ? MapSaved.Error->ToString() : std::string{});
	EXPECT_EQ(FindAssetExact(Path("Map"))->PrimaryAssetId, Id("Map:Map"));
	for (auto Mode : {EAssetRegistryScanMode::FullValidation, EAssetRegistryScanMode::Incremental})
	{
		ASSERT_TRUE(RefreshAssetRegistry(Mode));
		const auto Disk = FindPackageExact(Path("Map").GetPackagePath());
		ASSERT_TRUE(Disk);
		EXPECT_TRUE(Disk->ContainsMap());
		ASSERT_EQ(Disk->TopLevelAssets.size(), 1u);
		EXPECT_EQ(Disk->PackageFlags, EPackageFlags::ContainsMap);
		EXPECT_FALSE(Disk->TopLevelAssets.front().FindTag("Durin.MapRole"));
		EXPECT_FALSE(Disk->TopLevelAssets.front().FindTag("Durin.PackageFlags"));
		EXPECT_EQ(std::filesystem::path(Disk->PhysicalPath).extension(), ".dmap");
	}
	EXPECT_FALSE(FindPackageExact(Path("Data").GetPackagePath())->ContainsMap());
}

TEST_F(FPrimaryAssetTests, OnlyOneLiveWorldCanBeAnExport)
{
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path("Maps").GetPackagePath()));
	auto* First = NewObject<DWorld>(Package.Get(), "First", EObjectFlags::Public);
	auto* Other = NewObject<DWorld>(Package.Get(), "Other", EObjectFlags::Transient);
	ASSERT_EQ(Package->GetMapAsset(), First);
	Other->ClearFlags(EObjectFlags::Transient);
	EXPECT_TRUE(Other->HasAnyObjectFlags(EObjectFlags::Transient));
	EXPECT_EQ(Package->FindTopLevelAsset("Other"), nullptr);
	First->MarkAsGarbage();
	EXPECT_FALSE(Package->ContainsMap());
	Other->SetTransient(false);
	First->ClearGarbage();
	EXPECT_TRUE(First->IsGarbage());
	EXPECT_EQ(Package->GetMapAsset(), Other);
	EXPECT_EQ(Package->FindTopLevelAsset("First"), nullptr);
	Other->SetTransient(true);
	First->ClearGarbage();
	EXPECT_EQ(Package->GetMapAsset(), First);
	ASSERT_EQ(Package->GetTopLevelAssets().size(), 1u);
	EXPECT_EQ(Package->GetTopLevelAssets().front(), First);
}

TEST_F(FPrimaryAssetTests, MovingWorldSwitchesOwnedMainFileInBothDirections)
{
	TStrongObjectPtr<DPackage> Source(CreatePackage(Path("Source").GetPackagePath()));
	auto* Map = NewObject<DWorld>(Source.Get(), "Level", EObjectFlags::Public);
	ASSERT_NE(Map, nullptr);
	EXPECT_FALSE(Source->Save({.Destination = Root / "Source.dasset"}));
	EXPECT_FALSE(std::filesystem::exists(Root / "Source.dasset"));
	ASSERT_TRUE(SavePackage(Source.Get()));
	TStrongObjectPtr<DPackage> Destination(CreatePackage(Path("Next").GetPackagePath()));
	ASSERT_NE(NewObject<DPrimaryDataAsset>(Destination.Get(), "Sibling", EObjectFlags::Public), nullptr);
	ASSERT_TRUE(SavePackage(Destination.Get()));
	ASSERT_TRUE(Map->Rename("Level", Destination.Get()));
	const auto Prior = FFileHelper::LoadFileToArray(Root / "Next.dasset");
	ASSERT_TRUE(Prior);
	const FByteBuffer Changed{std::byte{1}};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Changed, Root / "Next.dasset"));
	EXPECT_FALSE(SavePackage(Destination.Get()));
	EXPECT_FALSE(std::filesystem::exists(Root / "Next.dmap"));
	EXPECT_EQ(FFileHelper::LoadFileToArray(Root / "Next.dasset").value(), Changed);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Prior, Root / "Next.dasset"));
	ASSERT_TRUE(SavePackage(Destination.Get()));
	EXPECT_TRUE(std::filesystem::exists(Root / "Next.dmap"));
	EXPECT_FALSE(std::filesystem::exists(Root / "Next.dasset"));
	EXPECT_TRUE(Destination->ContainsMap());
	EXPECT_FALSE(Source->ContainsMap());
	ASSERT_TRUE(Map->Rename("Level", Source.Get()));
	ASSERT_TRUE(SavePackage(Destination.Get()));
	EXPECT_FALSE(std::filesystem::exists(Root / "Next.dmap"));
	EXPECT_TRUE(std::filesystem::exists(Root / "Next.dasset"));
	ASSERT_TRUE(RefreshAssetRegistry());
	EXPECT_FALSE(FindPackageExact(Path("Next").GetPackagePath())->ContainsMap());
}

TEST_F(FPrimaryAssetTests, CompetingMapAndAssetRejectScanAndSaveUntilResolved)
{
	const auto Identity = Path("Conflict").GetPackagePath();
	TStrongObjectPtr<DPackage> Owner(CreatePackage(Identity));
	ASSERT_TRUE(NewObject<DWorld>(Owner.Get(), "DifferentName", EObjectFlags::Public));
	ASSERT_TRUE(SavePackage(Owner.Get()));
	const auto Map = Root / "Conflict.dmap";
	const auto Asset = Root / "Conflict.dasset";
	ASSERT_TRUE(RefreshAssetRegistry());
	ASSERT_TRUE(std::filesystem::copy_file(Map, Asset));
	const auto Conflict = PackageFiles::FindExisting(Root / "Conflict");
	ASSERT_FALSE(Conflict);
	EXPECT_EQ(Conflict.error(), std::errc::file_exists);
	EXPECT_FALSE(RefreshAssetRegistry());
	EXPECT_FALSE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	EXPECT_FALSE(SavePackage(Owner.Get()));
	EXPECT_TRUE(std::filesystem::exists(Map));
	ASSERT_TRUE(std::filesystem::remove(Map));
	EXPECT_FALSE(RefreshAssetRegistry());
	EXPECT_FALSE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	std::filesystem::rename(Asset, Map);
	ASSERT_TRUE(RefreshAssetRegistry());
	FSoftObjectPath Target;
	ASSERT_TRUE(ResolveLevelPackage(Identity, Target));
	EXPECT_EQ(Target.GetAssetPath().GetAssetName(), "DifferentName");
}

TEST_F(FPrimaryAssetTests, ManagerOwnershipOutlivesObservationAndUnloadPreservesNativeOwner)
{
	Write("Root", Id("Scenario:Root"));
	ASSERT_TRUE(Manager->StartInitialLoading());
	auto Handle = Manager->LoadPrimaryAsset(Id("Scenario:Root")); Pump(Handle);
	ASSERT_FALSE(Handle->HasError()) << (Handle->GetError() ? Handle->GetError()->ToString() : std::string{});
	Handle->ReleaseHandle(); Handle.reset(); CollectGarbage(Durin::EObjectFlags::Standalone);
	auto* Asset = Manager->GetPrimaryAssetObject(Id("Scenario:Root"));
	ASSERT_NE(Asset, nullptr);
	TStrongObjectPtr<DObject> Native(Asset);
	TWeakObjectPtr<DObject> Weak(Asset);
	EXPECT_TRUE(Manager->UnloadPrimaryAsset(Id("Scenario:Root")));
	CollectGarbage(Durin::EObjectFlags::Standalone); EXPECT_NE(Weak.Get(), nullptr);
	Native.Reset(); CollectGarbage(Durin::EObjectFlags::Standalone); EXPECT_EQ(Weak.Get(), nullptr);
}

TEST_F(FPrimaryAssetTests, PreloadOwnershipIsIndependentOfGlobalBundleChangesAndUnload)
{
	BundleFixture();
	const std::array Ids{Id("Scenario:Root")};
	const std::array A{FName("A")}, B{FName("B")};
	auto Global = Manager->LoadPrimaryAsset(Ids[0], A); Pump(Global);
	ASSERT_FALSE(Global->HasError()); Global.reset();
	auto Preload = Manager->PreloadPrimaryAssets(Ids, B); Pump(Preload);
	ASSERT_FALSE(Preload->HasError());
	EXPECT_EQ(Manager->GetPrimaryAssetBundleState(Ids[0]), std::vector<FName>(A.begin(), A.end()));
	auto Change = Manager->ChangeBundleStateForPrimaryAssets(Ids, {}, {}, true); Pump(Change);
	ASSERT_FALSE(Change->HasError()); Change.reset();
	ASSERT_TRUE(Manager->UnloadPrimaryAsset(Ids[0])); CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_FALSE(Manager->UnloadPrimaryAsset(Ids[0]));
	EXPECT_EQ(FindResidentPackage(Path("A").GetPackagePath()), nullptr);
	EXPECT_NE(FindResidentPackage(Path("B").GetPackagePath()), nullptr);
	EXPECT_NE(FindResidentPackage(Path("Root").GetPackagePath()), nullptr);
	Preload->ReleaseHandle(); CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path("B").GetPackagePath()), nullptr);
	EXPECT_EQ(FindResidentPackage(Path("Root").GetPackagePath()), nullptr);
}

TEST_F(FPrimaryAssetTests, CancelingPreloadDoesNotSupersedePendingPrimaryLoads)
{
	BundleFixture();
	const std::array Ids{Id("Scenario:Root")};
	const std::array A{FName("A")}, B{FName("B")};
	auto Global = Manager->LoadPrimaryAsset(Ids[0], A);
	auto Preload = Manager->PreloadPrimaryAssets(Ids, B);
	Preload->CancelHandle(); Pump(Global);
	ASSERT_FALSE(Global->HasError());
	EXPECT_EQ(Manager->GetPrimaryAssetBundleState(Ids[0]), std::vector<FName>(A.begin(), A.end()));
	EXPECT_NE(Manager->GetPrimaryAssetObject(Ids[0]), nullptr);
}

TEST_F(FPrimaryAssetTests, PrimaryStatePublishesAtLoadCompletionBeforePublicDelegateDelivery)
{
	BundleFixture();
	const auto Primary = Id("Scenario:Root");
	const std::array A{FName("A")};
	bool bDelivered = false;
	auto Handle = Manager->LoadPrimaryAsset(Primary, A, {.OnComplete = [&](FStreamableHandle&) {
		bDelivered = true;
		EXPECT_EQ(Manager->GetPrimaryAssetBundleState(Primary), std::vector<FName>(A.begin(), A.end()));
	}});
	Pump(Handle);
	ASSERT_FALSE(Handle->HasError());
	EXPECT_FALSE(bDelivered);
	EXPECT_NE(Manager->GetPrimaryAssetObject(Primary), nullptr);
	EXPECT_EQ(Manager->GetPrimaryAssetBundleState(Primary), std::vector<FName>(A.begin(), A.end()));
	ProcessAsyncLoading(10, 100);
	EXPECT_TRUE(bDelivered);
}

TEST_F(FPrimaryAssetTests, EquivalentPendingBundleRequestsShareTheLoad)
{
	BundleFixture();
	const auto Primary = Id("Scenario:Root");
	const std::array Requested{FName("A"), FName("B")};
	const std::array Reordered{FName("B"), FName("A"), FName("B")};
	auto Original = Manager->LoadPrimaryAsset(Primary, Requested);
	ASSERT_NE(Original, nullptr);
	ASSERT_FALSE(Original->IsComplete());

	int32 Completions = 0, Cancellations = 0;
	auto Joined = Manager->LoadPrimaryAsset(Primary, Reordered,
		{.OnComplete = [&](FStreamableHandle&) { ++Completions; }});
	auto Abandoned = Manager->ChangeBundleStateForPrimaryAssets(std::span(&Primary, 1), Requested, {}, false,
		{.OnCancel = [&](FStreamableHandle&) { ++Cancellations; }});
	ASSERT_NE(Joined, nullptr);
	ASSERT_NE(Abandoned, nullptr);
	EXPECT_FALSE(Joined->IsComplete());
	Abandoned->CancelHandle();
	EXPECT_EQ(Cancellations, 1);

	Pump(Original);
	Pump(Joined);
	ASSERT_NE(Original->GetLoadedAsset(), nullptr);
	EXPECT_EQ(Joined->GetLoadedAsset(), Original->GetLoadedAsset());
	EXPECT_FALSE(Original->HasError());
	EXPECT_FALSE(Joined->HasError());
	EXPECT_EQ(Completions, 0);
	EXPECT_EQ(Manager->GetPrimaryAssetBundleState(Primary), std::vector<FName>(Requested.begin(), Requested.end()));
	ProcessAsyncLoading(10, 100);
	EXPECT_EQ(Completions, 1);
}

TEST_F(FPrimaryAssetTests, InitiatorCanCancelAJoinedBundleLoad)
{
	BundleFixture();
	const auto Primary = Id("Scenario:Root");
	const std::array Bundles{FName("A")};
	auto Original = Manager->LoadPrimaryAsset(Primary, Bundles);
	auto Joined = Manager->LoadPrimaryAsset(Primary, Bundles);
	ASSERT_NE(Original, nullptr);
	ASSERT_NE(Joined, nullptr);
	Original->CancelHandle();
	Pump(Joined);
	EXPECT_TRUE(Joined->WasCanceled());
	EXPECT_FALSE(Joined->HasError());
	EXPECT_FALSE(Manager->UnloadPrimaryAsset(Primary));
}

TEST_F(FPrimaryAssetTests, BundlesLoadOnlyDeclaredTargetsAndFailuresPreserveCurrentState)
{
	BundleFixture();
	const std::array A{FName("A")}, Broken{FName("Broken")};
	auto First = Manager->LoadPrimaryAsset(Id("Scenario:Root"), A); Pump(First);
	ASSERT_FALSE(First->HasError()); First.reset();
	EXPECT_NE(FindResidentPackage(Path("A").GetPackagePath()), nullptr);
	EXPECT_EQ(FindResidentPackage(Path("B").GetPackagePath()), nullptr);
	auto Failed = Manager->LoadPrimaryAsset(Id("Scenario:Root"), Broken); Pump(Failed);
	ASSERT_TRUE(Failed->HasError());
	EXPECT_EQ(Manager->GetPrimaryAssetBundleState(Id("Scenario:Root")), std::vector<FName>(A.begin(), A.end()));
	EXPECT_NE(Manager->GetPrimaryAssetObject(Id("Scenario:Root")), nullptr);
}

TEST_F(FPrimaryAssetTests, SupersededTransitionsAndUnloadReloadIgnoreStaleCallbacks)
{
	BundleFixture();
	const std::array Ids{Id("Scenario:Root")};
	const std::array A{FName("A")}, B{FName("B")};
	auto Old = Manager->LoadPrimaryAsset(Ids[0], A);
	auto New = Manager->LoadPrimaryAsset(Ids[0], B); Pump(New); Pump(Old);
	ASSERT_FALSE(New->HasError());
	EXPECT_EQ(Manager->GetPrimaryAssetBundleState(Ids[0]), std::vector<FName>(B.begin(), B.end()));
	auto Pending = Manager->LoadPrimaryAsset(Ids[0], A);
	ASSERT_TRUE(Manager->UnloadPrimaryAsset(Ids[0]));
	auto Reload = Manager->LoadPrimaryAsset(Ids[0], B); Pump(Reload); Pump(Pending);
	EXPECT_EQ(Manager->GetPrimaryAssetBundleState(Ids[0]), std::vector<FName>(B.begin(), B.end()));
}

TEST_F(FPrimaryAssetTests, BundleRemovalAndCancellationPreserveLastUsableState)
{
	BundleFixture();
	const std::array Ids{Id("Scenario:Root")};
	const std::array A{FName("A")}, B{FName("B")};
	auto First = Manager->LoadPrimaryAsset(Ids[0], A); Pump(First); First.reset();
	auto Canceled = Manager->LoadPrimaryAsset(Ids[0], B); Canceled->CancelHandle();
	ProcessAsyncLoading(10, 100);
	EXPECT_EQ(Manager->GetPrimaryAssetBundleState(Ids[0]), std::vector<FName>(A.begin(), A.end()));
	auto Removed = Manager->ChangeBundleStateForPrimaryAssets(Ids, B, A); Pump(Removed);
	ASSERT_FALSE(Removed->HasError());
	EXPECT_EQ(Manager->GetPrimaryAssetBundleState(Ids[0]), std::vector<FName>(B.begin(), B.end()));
	Removed.reset(); CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path("A").GetPackagePath()), nullptr);
}

TEST_F(FPrimaryAssetTests, IndependentPrimariesDoNotRetainEachOthersPackagesAndShutdownDrainsPending)
{
	Write("A", Id("Scenario:A")); Write("B", Id("Scenario:B"));
	ASSERT_TRUE(Manager->StartInitialLoading());
	const std::array Ids{Id("Scenario:A"), Id("Scenario:B")};
	auto Batch = Manager->LoadPrimaryAssets(Ids); Pump(Batch); ASSERT_FALSE(Batch->HasError()); Batch.reset();
	EXPECT_TRUE(Manager->UnloadPrimaryAsset(Ids[0])); CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(FindResidentPackage(Path("A").GetPackagePath()), nullptr);
	EXPECT_NE(FindResidentPackage(Path("B").GetPackagePath()), nullptr);
	auto Pending = Manager->LoadPrimaryAsset(Ids[0]);
	Manager->Shutdown(); Pump(Pending); CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Manager->GetPrimaryAssetObject(Ids[1]), nullptr);
}

TEST_F(FPrimaryAssetTests, DuplicateIdsAreDiagnosedWithBothPathsAndInvalidationRemovesStaleMappings)
{
	Write("A", Id("Scenario:Same"));
	ASSERT_TRUE(Manager->StartInitialLoading());
	Write("B", Id("Scenario:Same"));
	EXPECT_FALSE(Manager->GetPrimaryAssetPath(Id("Scenario:Same")).IsValid());
	const auto Diagnostics = Manager->GetDiagnostics();
	ASSERT_FALSE(Diagnostics.empty());
	EXPECT_NE(Diagnostics[0].find(Path("A").ToString()), std::string::npos);
	EXPECT_NE(Diagnostics[0].find(Path("B").ToString()), std::string::npos);
	ASSERT_TRUE(std::filesystem::remove(Root / "B.dasset"));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	EXPECT_EQ(Manager->GetPrimaryAssetPath(Id("Scenario:Same")).GetAssetPath(), Path("A"));
	Write("A", Id("Scenario:Renamed"));
	EXPECT_FALSE(Manager->GetPrimaryAssetPath(Id("Scenario:Same")).IsValid());
	EXPECT_EQ(Manager->GetPrimaryAssetPath(Id("Scenario:Renamed")).GetAssetPath(), Path("A"));
}

TEST_F(FPrimaryAssetTests, RedirectsApplyTypeThenIdAndRejectCycles)
{
	Write("Root", Id("Scenario:Root"));
	FAssetManagerSettings Settings;
	Settings.PrimaryAssetTypeRedirects.emplace(FPrimaryAssetType(FName("Old")), FPrimaryAssetType(FName("Scenario")));
	Settings.PrimaryAssetIdRedirects.emplace(Id("Scenario:Old"), Id("Scenario:Root"));
	ASSERT_TRUE(Manager->StartInitialLoading(Settings));
	EXPECT_EQ(Manager->GetPrimaryAssetPath(Id("Old:Old")).GetAssetPath(), Path("Root"));
	EXPECT_FALSE(Manager->GetPrimaryAssetPath(Id("Old:Missing")).IsValid());
	Manager->Shutdown();
	Settings.PrimaryAssetIdRedirects.emplace(Id("Scenario:Root"), Id("Scenario:Old"));
	EXPECT_FALSE(Manager->StartInitialLoading(Settings));
}

TEST_F(FPrimaryAssetTests, StableLogicalIdsFollowRelocationAndNoWorkCompletesImmediately)
{
	Write("A", Id("Scenario:Stable"));
	ASSERT_TRUE(Manager->StartInitialLoading());
	auto First = Manager->LoadPrimaryAsset(Id("Scenario:Stable")); Pump(First);
	ASSERT_FALSE(First->HasError()); First.reset();
	bool bCalled = false;
	auto NoWork = Manager->LoadPrimaryAsset(Id("Scenario:Stable"), {}, {.OnComplete = [&](FStreamableHandle&) { bCalled = true; }});
	EXPECT_EQ(NoWork, nullptr); EXPECT_TRUE(bCalled);
	ASSERT_TRUE(Manager->UnloadPrimaryAsset(Id("Scenario:Stable"))); CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(std::filesystem::remove(Root / "A.dasset"));
	Write("B", Id("Scenario:Stable"));
	EXPECT_EQ(Manager->GetPrimaryAssetPath(Id("Scenario:Stable")).GetAssetPath(), Path("B"));
	ASSERT_TRUE(std::filesystem::remove(Root / "B.dasset"));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	EXPECT_FALSE(Manager->GetPrimaryAssetPath(Id("Scenario:Stable")).IsValid());
	auto Missing = Manager->LoadPrimaryAsset(Id("Scenario:Stable")); Pump(Missing);
	ASSERT_NE(Missing, nullptr); EXPECT_TRUE(Missing->HasError());
}

TEST_F(FPrimaryAssetTests, ChangingPrimaryIdCancelsPendingLoadAndPreservesCommittedState)
{
	const auto OldPath = Path("Data");
	TStrongObjectPtr<DPackage> Package(CreatePackage(OldPath.GetPackagePath()));
	auto* Data = NewObject<DPrimaryDataAsset>(Package.Get(), FName("Data"), EObjectFlags::Public);
	const auto OldId = Data->GetPrimaryAssetId();
	ASSERT_TRUE(SavePackageDetailed(Package.Get()));
	ASSERT_TRUE(Manager->StartInitialLoading());

	const std::array Committed{FName("Committed")}, InFlight{FName("InFlight")};
	auto First = Manager->LoadPrimaryAsset(OldId, Committed);
	ASSERT_NE(First, nullptr);
	Pump(First);
	ASSERT_FALSE(First->HasError());
	First.reset();
	auto Pending = Manager->LoadPrimaryAsset(OldId, InFlight);
	ASSERT_NE(Pending, nullptr);
	ASSERT_FALSE(Pending->IsComplete());
	ASSERT_EQ(Manager->GetPrimaryAssetBundleState(OldId, true), std::vector<FName>(InFlight.begin(), InFlight.end()));

	ASSERT_TRUE(Data->Rename(FName("Renamed")));
	const auto NewId = Data->GetPrimaryAssetId();
	ASSERT_NE(OldId, NewId);
	PublishAssetRenamed(*Data, FSoftObjectPath(OldPath));
	EXPECT_FALSE(Manager->UnloadPrimaryAsset(OldId));
	EXPECT_EQ(Manager->GetPrimaryAssetObject(NewId), Data);
	EXPECT_EQ(Manager->GetPrimaryAssetBundleState(NewId), std::vector<FName>(Committed.begin(), Committed.end()));
	EXPECT_TRUE(Manager->GetPrimaryAssetBundleState(NewId, true).empty());
	ASSERT_TRUE(SavePackageDetailed(Package.Get()));

	auto Reload = Manager->LoadPrimaryAsset(NewId, InFlight);
	ASSERT_NE(Reload, nullptr);
	Pump(Pending);
	EXPECT_TRUE(Pending->WasCanceled());
	EXPECT_FALSE(Pending->HasError());
	Pump(Reload);
	ASSERT_FALSE(Reload->HasError());
	EXPECT_EQ(Manager->GetPrimaryAssetObject(NewId), Data);
	EXPECT_EQ(Manager->GetPrimaryAssetBundleState(NewId), std::vector<FName>(InFlight.begin(), InFlight.end()));
}

TEST_F(FPrimaryAssetTests, ChangingPrimaryIdDuringFirstLoadLeavesNoLoadedEntry)
{
	const auto OldPath = Path("Data");
	TStrongObjectPtr<DPackage> Package(CreatePackage(OldPath.GetPackagePath()));
	auto* Data = NewObject<DPrimaryDataAsset>(Package.Get(), FName("Data"), EObjectFlags::Public);
	const auto OldId = Data->GetPrimaryAssetId();
	ASSERT_TRUE(SavePackageDetailed(Package.Get()));
	ASSERT_TRUE(Manager->StartInitialLoading());
	auto Pending = Manager->LoadPrimaryAsset(OldId);
	ASSERT_NE(Pending, nullptr);
	ASSERT_FALSE(Pending->IsComplete());

	ASSERT_TRUE(Data->Rename(FName("Renamed")));
	const auto NewId = Data->GetPrimaryAssetId();
	ASSERT_NE(OldId, NewId);
	PublishAssetRenamed(*Data, FSoftObjectPath(OldPath));
	Pump(Pending);
	EXPECT_TRUE(Pending->WasCanceled());
	EXPECT_FALSE(Pending->HasError());
	EXPECT_FALSE(Manager->UnloadPrimaryAsset(OldId));
	EXPECT_FALSE(Manager->UnloadPrimaryAsset(NewId));
}

TEST_F(FPrimaryAssetTests, DeletingLoadedMetadataDoesNotTurnTheNextLoadIntoStaleNoWork)
{
	Write("Root", Id("Scenario:Root"));
	ASSERT_TRUE(Manager->StartInitialLoading());
	auto First = Manager->LoadPrimaryAsset(Id("Scenario:Root")); Pump(First);
	ASSERT_FALSE(First->HasError()); First.reset();
	ASSERT_TRUE(std::filesystem::remove(Root / "Root.dasset"));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	auto Missing = Manager->LoadPrimaryAsset(Id("Scenario:Root"));
	ASSERT_NE(Missing, nullptr); Pump(Missing); EXPECT_TRUE(Missing->HasError());
	EXPECT_NE(Manager->GetPrimaryAssetObject(Id("Scenario:Root")), nullptr);
}

TEST_F(FPrimaryAssetTests, DuplicateAdmissionAndTypeRedirectCyclesFailExplicitly)
{
	Write("A", Id("Scenario:Same")); Write("B", Id("Scenario:Same"));
	EXPECT_FALSE(Manager->StartInitialLoading());
	ASSERT_TRUE(std::filesystem::remove(Root / "B.dasset"));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	FAssetManagerSettings Settings;
	Settings.PrimaryAssetTypeRedirects.emplace(FPrimaryAssetType(FName("A")), FPrimaryAssetType(FName("B")));
	Settings.PrimaryAssetTypeRedirects.emplace(FPrimaryAssetType(FName("B")), FPrimaryAssetType(FName("A")));
	EXPECT_FALSE(Manager->StartInitialLoading(Settings));
}

TEST_F(FPrimaryAssetTests, TypeSettingsAndExplicitRuleDefaultsAreAppliedWithoutLoading)
{
	Write("Root", Id("Scenario:Root")); Write("Other", Id("Other:Other"));
	FAssetManagerSettings Settings;
	Settings.DefaultRules.Priority = 7;
	Settings.PrimaryAssetTypesToScan.push_back({.PrimaryAssetType = FPrimaryAssetType(FName("Scenario")), .AssetBaseClass = "Durin::DObject", .Directories = {"/Primary"}});
	Settings.PrimaryAssetRules[Id("Scenario:Root")].Priority = 0;
	ASSERT_TRUE(Manager->StartInitialLoading(Settings));
	EXPECT_EQ(Manager->GetPrimaryAssetRules(Id("Scenario:Root")).Priority, 0);
	EXPECT_FALSE(Manager->GetPrimaryAssetPath(Id("Other:Other")).IsValid());
	Manager->Shutdown(); Settings.PrimaryAssetTypesToScan[0].bHasBlueprintClasses = true;
	EXPECT_FALSE(Manager->StartInitialLoading(Settings));
}

TEST_F(FPrimaryAssetTests, SettingsStoreRejectsUnsupportedCookAndBlueprintSettings)
{
	const auto File = Root / "Project.yaml";
	const auto Save = [&](std::string_view Text) { return FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Text)), File); };
	ASSERT_TRUE(Save("Game:\n  DefaultLevel: /Primary/Map\nAssetManager:\n  Types:\n    - Type: Scenario\n      Directories: [/Primary]\n      Rules: {Priority: 3}\n"));
	FAssetManagerSettings Settings;
	ASSERT_TRUE(FProjectAssetManagerSettingsStore(File).Load(Settings));
	ASSERT_EQ(Settings.PrimaryAssetTypesToScan.size(), 1u);
	EXPECT_EQ(Settings.PrimaryAssetTypesToScan[0].Rules.Priority, 3);
	ASSERT_TRUE(Save("AssetManager:\n  DefaultRules: {CookRule: ProductionNeverCook}\n"));
	EXPECT_FALSE(FProjectAssetManagerSettingsStore(File).Load(Settings));
	ASSERT_TRUE(Save("AssetManager:\n  Types:\n    - {Type: Scenario, BlueprintClasses: true}\n"));
	EXPECT_FALSE(FProjectAssetManagerSettingsStore(File).Load(Settings));
}

TEST_F(FPrimaryAssetTests, CookUnknownDefersAndBundleReferencesRemainSeparate)
{
	Write("Secondary");
	FAssetBundleData Bundles; ASSERT_TRUE(Bundles.AddBundleAsset(FName("Game"), Path("Secondary")));
	Write("Root", Id("Scenario:Root"), Bundles);
	ASSERT_TRUE(Manager->StartInitialLoading());
	const auto Before = GDObjectArray.GetAll(EObjectQueryScope::IncludeTemplates).size();
	std::vector<FPackagePath> Always, Never;
	ASSERT_TRUE(Manager->ModifyCook(Always, Never));
	EXPECT_TRUE(Always.empty()); EXPECT_TRUE(Never.empty());
	Manager->ModifyCookReferences(Path("Root").GetPackagePath(), Always);
	EXPECT_EQ(Always, std::vector{Path("Secondary").GetPackagePath()});
	EXPECT_EQ(GDObjectArray.GetAll(EObjectQueryScope::IncludeTemplates).size(), Before);
	EXPECT_TRUE(FindPackageExact(Path("Root").GetPackagePath())->Dependencies.empty());
}

TEST_F(FPrimaryAssetTests, CookBundleReferencesFollowCatalogUpdatesAndRelocation)
{
	const auto Primary = Id("Scenario:Root");
	const auto Source = Path("Root");
	const auto Destination = Path("Moved");
	const auto OldBundleAsset = Path("OldBundleAsset");
	const auto NewBundleAsset = Path("NewBundleAsset");
	FAssetBundleData Bundles;
	ASSERT_TRUE(Bundles.AddBundleAsset(FName("Game"), OldBundleAsset));
	Write("Root", Primary, Bundles);
	ASSERT_TRUE(Manager->StartInitialLoading());
	std::vector<FPackagePath> References;
	Manager->ModifyCookReferences(Source.GetPackagePath(), References);
	EXPECT_EQ(References, std::vector{OldBundleAsset.GetPackagePath()});

	FAssetBundleData UpdatedBundles;
	ASSERT_TRUE(UpdatedBundles.AddBundleAsset(FName("Game"), NewBundleAsset));
	ASSERT_TRUE(UpdatedBundles.AddBundleAsset(FName("Editor"), NewBundleAsset));
	Write("Root", Primary, UpdatedBundles);
	References.clear();
	Manager->ModifyCookReferences(Source.GetPackagePath(), References);
	EXPECT_EQ(References, std::vector{NewBundleAsset.GetPackagePath()});

	OnAssetRenamed().Broadcast({.AssetPath = Destination, .AssetClassName = "Durin::DObject",
		.PrimaryAssetId = Primary, .AssetBundleData = UpdatedBundles}, FSoftObjectPath(Source));
	References.clear();
	Manager->ModifyCookReferences(Source.GetPackagePath(), References);
	EXPECT_TRUE(References.empty());
	Manager->ModifyCookReferences(Destination.GetPackagePath(), References);
	EXPECT_EQ(References, std::vector{NewBundleAsset.GetPackagePath()});
}

TEST_F(FPrimaryAssetTests, CookRecursiveManagementIncludesHardClosureAndTerminatesCycles)
{
	Write("Leaf");
	Write("Secondary", {}, {}, {Path("Leaf").GetPackagePath()});
	FAssetBundleData Bundles; ASSERT_TRUE(Bundles.AddBundleAsset(FName("Game"), Path("Secondary")));
	ASSERT_TRUE(Bundles.AddBundleAsset(FName("Cycle"), Path("Root")));
	Write("Root", Id("Scenario:Root"), Bundles);
	FAssetManagerSettings Settings; Settings.DefaultRules.CookRule = EPrimaryAssetCookRule::AlwaysCook;
	ASSERT_TRUE(Manager->StartInitialLoading(Settings));
	std::vector<FPackagePath> Always, Never;
	ASSERT_TRUE(Manager->ModifyCook(Always, Never));
	EXPECT_EQ(Always, (std::vector{Path("Leaf").GetPackagePath(), Path("Root").GetPackagePath(), Path("Secondary").GetPackagePath()}));
	EXPECT_TRUE(Never.empty());
	Manager->Shutdown(); Settings.DefaultRules.bApplyRecursively = false;
	ASSERT_TRUE(Manager->StartInitialLoading(Settings)); Always.clear();
	ASSERT_TRUE(Manager->ModifyCook(Always, Never));
	EXPECT_EQ(Always, (std::vector{Path("Root").GetPackagePath(), Path("Secondary").GetPackagePath()}));
}

TEST_F(FPrimaryAssetTests, CookPriorityResolvesBeforeReportingDeterministicConflicts)
{
	Write("Secondary");
	FAssetBundleData Bundles; ASSERT_TRUE(Bundles.AddBundleAsset(FName("Game"), Path("Secondary")));
	for (const auto* Name : {"A", "B", "C"}) Write(Name, Id(std::string("Scenario:") + Name), Bundles);
	FAssetManagerSettings Settings;
	Settings.PrimaryAssetRules[Id("Scenario:A")].CookRule = EPrimaryAssetCookRule::AlwaysCook;
	Settings.PrimaryAssetRules[Id("Scenario:B")].CookRule = EPrimaryAssetCookRule::NeverCook;
	Settings.PrimaryAssetRules[Id("Scenario:C")] = {.Priority = 1, .CookRule = EPrimaryAssetCookRule::AlwaysCook};
	ASSERT_TRUE(Manager->StartInitialLoading(Settings));
	std::vector<FPackagePath> Always, Never;
	ASSERT_TRUE(Manager->ModifyCook(Always, Never));
	EXPECT_TRUE(std::ranges::contains(Always, Path("Secondary").GetPackagePath()));
	EXPECT_FALSE(std::ranges::contains(Never, Path("Secondary").GetPackagePath()));
	Manager->Shutdown(); Settings.PrimaryAssetRules[Id("Scenario:C")].Priority = 0;
	ASSERT_TRUE(Manager->StartInitialLoading(Settings)); Always.clear(); Never.clear();
	const auto Conflict = Manager->ModifyCook(Always, Never);
	ASSERT_FALSE(Conflict);
	EXPECT_NE(Conflict.error().find("Scenario:A"), std::string::npos);
	EXPECT_NE(Conflict.error().find("Scenario:B"), std::string::npos);
	EXPECT_NE(Conflict.error().find("/Primary/Secondary"), std::string::npos);
	EXPECT_TRUE(Always.empty()); EXPECT_TRUE(Never.empty());
	EXPECT_EQ(Manager->ModifyCook(Always, Never).error(), Conflict.error());
}

TEST_F(FPrimaryAssetTests, HigherPriorityPrimaryStopsLowerPriorityRecursiveManagement)
{
	Write("Leaf");
	FAssetBundleData ChildBundles; ASSERT_TRUE(ChildBundles.AddBundleAsset(FName("Game"), Path("Leaf")));
	Write("Child", Id("Scenario:Child"), ChildBundles);
	FAssetBundleData RootBundles; ASSERT_TRUE(RootBundles.AddBundleAsset(FName("Game"), Path("Child")));
	Write("Root", Id("Scenario:Root"), RootBundles);
	FAssetManagerSettings Settings;
	Settings.PrimaryAssetRules[Id("Scenario:Root")] = {.Priority = -2, .CookRule = EPrimaryAssetCookRule::AlwaysCook};
	Settings.PrimaryAssetRules[Id("Scenario:Child")].Priority = -1;
	ASSERT_TRUE(Manager->StartInitialLoading(Settings));
	std::vector<FPackagePath> Always, Never;
	ASSERT_TRUE(Manager->ModifyCook(Always, Never));
	EXPECT_EQ(Always, std::vector{Path("Root").GetPackagePath()});
	EXPECT_TRUE(Never.empty());
}

TEST_F(FPrimaryAssetTests, EditorOnlyTypesIgnoreAlwaysCookAndStillApplyNeverCook)
{
	Write("Root", Id("Scenario:Root"));
	FAssetManagerSettings Settings;
	Settings.PrimaryAssetTypesToScan.push_back({.PrimaryAssetType = FPrimaryAssetType(FName("Scenario")), .bIsEditorOnly = true,
		.Rules = {.CookRule = EPrimaryAssetCookRule::AlwaysCook}});
	ASSERT_TRUE(Manager->StartInitialLoading(Settings));
	std::vector<FPackagePath> Always, Never;
	ASSERT_TRUE(Manager->ModifyCook(Always, Never));
	EXPECT_TRUE(Always.empty()); EXPECT_TRUE(Never.empty());
	Manager->Shutdown(); Settings.PrimaryAssetRules[Id("Scenario:Root")].CookRule = EPrimaryAssetCookRule::NeverCook;
	ASSERT_TRUE(Manager->StartInitialLoading(Settings));
	ASSERT_TRUE(Manager->ModifyCook(Always, Never));
	EXPECT_TRUE(Always.empty());
#if DURIN_WITH_EDITOR
	EXPECT_EQ(Never, std::vector{Path("Root").GetPackagePath()});
#else
	EXPECT_TRUE(Never.empty()); // Cooked games do not discover editor-only primary types.
#endif
}

TEST_F(FPrimaryAssetTests, CookRejectsUnsupportedRulesAndChunksEvenWithoutMatchingAssets)
{
	for (const auto Rules : {FPrimaryAssetRules{.ChunkId = 0}, FPrimaryAssetRules{.CookRule = static_cast<EPrimaryAssetCookRule>(255)}})
	{
		FAssetManagerSettings Settings; Settings.DefaultRules = Rules;
		ASSERT_TRUE(Manager->StartInitialLoading(Settings));
		std::vector<FPackagePath> Always, Never;
		EXPECT_FALSE(Manager->ModifyCook(Always, Never));
		EXPECT_TRUE(Always.empty()); EXPECT_TRUE(Never.empty());
		Manager->Shutdown();
	}
	const auto File = Root / "Install.yaml";
	const std::string Text = "AssetManager:\n  AcquireMissingChunksOnLoad: true\n";
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Text)), File));
	FAssetManagerSettings Settings;
	const auto Result = FProjectAssetManagerSettingsStore(File).Load(Settings);
	ASSERT_FALSE(Result); EXPECT_NE(Result.error().find("chunk/install"), std::string::npos);
	const std::string Disabled = "AssetManager:\n  AcquireMissingChunksOnLoad: false\n";
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Disabled)), File));
	EXPECT_TRUE(FProjectAssetManagerSettingsStore(File).Load(Settings));
}

TEST(PrimaryAssetValueTests, IdentityAndBundleEncodingRejectMalformedInputs)
{
	FPrimaryAssetId Value;
	for (auto Text : {"", ":A", "A:", "A:B:C", "None:A"}) EXPECT_FALSE(FPrimaryAssetId::TryParse(Text, Value));
	ASSERT_TRUE(FPrimaryAssetId::TryParse("Scenario:Root", Value));
	FAssetBundleData Data;
	ASSERT_TRUE(Data.AddBundleAsset(FName("Game"), Path("B")));
	ASSERT_TRUE(Data.AddBundleAsset(FName("Game"), Path("A")));
	ASSERT_TRUE(Data.AddBundleAsset(FName("Game"), Path("A")));
	ASSERT_EQ(Data.Bundles[0].BundleAssets.size(), 2u);
	FBinaryWriter Writer;
	ASSERT_TRUE(WriteAssetManagementMetadata(Writer, Value, Data));
	FBinaryReader Reader(Writer.GetBytes());
	FPrimaryAssetId Loaded; FAssetBundleData LoadedData;
	ASSERT_TRUE(ReadAssetManagementMetadata(Reader, Loaded, LoadedData));
	EXPECT_EQ(Loaded, Value); EXPECT_EQ(LoadedData, Data);
	Data.Bundles.push_back(Data.Bundles[0]);
	FBinaryWriter Bad;
	ASSERT_TRUE(WriteAssetManagementMetadata(Bad, Value, Data));
	FBinaryReader BadReader(Bad.GetBytes()); LoadedData = {};
	EXPECT_FALSE(ReadAssetManagementMetadata(BadReader, Loaded, LoadedData));
}
