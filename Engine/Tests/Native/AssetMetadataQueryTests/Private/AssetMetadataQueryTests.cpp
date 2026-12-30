#include "NativeTestEnvironments.h"
#include "NativeObjectEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "AssetRegistry/Catalog.h"
#include "DObject/PackageFormat.h"
#include "DObject/Package.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/Class.h"
#include "AssetRegistry/PackageHeader.h"
#include "AssetRegistry/PackageTypes.h"
#include "AssetRegistry/References.h"
#include "AssetRegistry/Publication.h"
#include "AssetRegistry/RegistryResult.h"
#include "Misc/Paths.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"

#include <gtest/gtest.h>

namespace Durin::Testing
{
	static TTestEnvironments<FObjectEnvironment> Environments;
}

namespace
{
	using namespace Durin;
	struct FQueryEvents
	{
		FContentChangeBatch Changes;
		FDelegateHandle Handle;
		FQueryEvents() { (void)CaptureAssetQuerySnapshot(); Handle = OnAssetQueryChanged().AddLambda([this](const FContentChangeBatch& Batch) { Changes.bFullRefresh |= Batch.bFullRefresh; Changes.Changes.insert(Changes.Changes.end(), Batch.Changes.begin(), Batch.Changes.end()); }); }
		~FQueryEvents() { OnAssetQueryChanged().Remove(Handle); }
		auto Take() -> FContentChangeBatch { (void)CaptureAssetQuerySnapshot(); return std::exchange(Changes, {}); }
	};
}

namespace
{
	using namespace Durin;

	auto MakeAssetData(const Durin::FPackagePath& Path,
		std::vector<Durin::FPackagePath> Hard = {},
		std::vector<Durin::FPackagePath> Soft = {}) -> FPackageData
	{
		FTopLevelAssetPath AssetPath;
		EXPECT_TRUE(FTopLevelAssetPath::TryCreate(Path, "Asset", AssetPath));
		return {.PackagePath = Path,
			.TopLevelAssets = {{AssetPath, "Example::MetadataAsset", {}}},
			.FormatVersion = Durin::ObjectPackage::DastFormatVersion,
			.Dependencies = std::move(Hard),
			.SoftDependencies = std::move(Soft),
			.ObjectCount = 1,
			.FileSize = 128,
			.LastWriteTimeTicks = 42};
	}

	TEST(FAssetMetadataQueryTests, CompanionCandidatesFollowSharedStemsAcrossPublicationAndDeltas)
	{
		Testing::FScopedMountRegistryFixture Mounts;
		Testing::RegisterMountPointForTests("/MetadataTests/", "MetadataTests/");
		FPackagePath A, B;
		ASSERT_TRUE(FPackagePath::TryCreate("/MetadataTests/A", A));
		ASSERT_TRUE(FPackagePath::TryCreate("/MetadataTests/B", B));
		const auto Root = std::filesystem::absolute("MetadataTests");
		auto First = MakeAssetData(A);
		auto Second = MakeAssetData(B);
		First.PhysicalPath = (Root / "Shared.dasset").generic_string();
		Second.PhysicalPath = (Root / "Sub" / ".." / "Shared.dasset").generic_string();
		auto Publication = CaptureAssetRegistryPublication();
		Publication.Assets.emplace(A, First);
		Publication.Assets.emplace(B, Second);
		ASSERT_TRUE(PublishAssetRegistryPublication(std::move(Publication)));

		const std::array Shared{Root / "Shared.dbulk", Root / "Shared.dbulk"};
		const std::array Moved{Root / "Moved.dbulk"};
		EXPECT_EQ(CaptureCompanionCandidates(Shared).Assets.size(), 2u);
		const auto Outside = CaptureCompanionCandidates(Shared, {A});
		ASSERT_EQ(Outside.Assets.size(), 1u);
		EXPECT_TRUE(Outside.Assets.contains(B));

		First.PhysicalPath = (Root / "sHARED.dasset").generic_string();
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = Outside.Revision, .Replaces = {First}}));
		const std::array Recased{Root / "sHARED.dbulk"};
#ifdef _WIN32
		EXPECT_EQ(CaptureCompanionCandidates(Recased).Assets.size(), 2u);
#else
		EXPECT_EQ(CaptureCompanionCandidates(Recased).Assets.size(), 1u);
		EXPECT_FALSE(CaptureCompanionCandidates(Shared).Assets.contains(A));
#endif
		First.PhysicalPath = (Root / "Moved.dasset").generic_string();
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {First}}));
		EXPECT_FALSE(CaptureCompanionCandidates(Recased).Assets.contains(A));
		EXPECT_TRUE(CaptureCompanionCandidates(Shared, {B}).Assets.empty());
		EXPECT_TRUE(CaptureCompanionCandidates(Moved).Assets.contains(A));
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Removes = {B}}));
		EXPECT_TRUE(CaptureCompanionCandidates(Shared).Assets.empty());

		auto Reset = CaptureAssetRegistryPublication();
		Reset.Assets.erase(A);
		ASSERT_TRUE(PublishAssetRegistryPublication(std::move(Reset)));
		EXPECT_TRUE(CaptureCompanionCandidates(Moved).Assets.empty());
	}

	TEST(FAssetMetadataQueryTests, PublishesWholeStateAgainstExpectedRevision)
	{
		Durin::Testing::FScopedMountRegistryFixture Mounts;
		Durin::Testing::RegisterMountPointForTests("/MetadataTests/", "MetadataTests/");
		Durin::FPackagePath Path;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate("/MetadataTests/Published", Path));

		FAssetRegistryPublication First = CaptureAssetRegistryPublication();
		const uint64 Revision = First.ExpectedRevision;
		First.Assets.insert_or_assign(Path, MakeAssetData(Path));
		ASSERT_TRUE(PublishAssetRegistryPublication(std::move(First)));
		EXPECT_EQ(GetAssetCatalogRevision(), Revision + 1);
		ASSERT_TRUE(FindPackageExact(Path));

		FAssetRegistryPublication Stale = CaptureAssetRegistryPublication();
		Stale.ExpectedRevision = Revision;
		const auto Rejected = PublishAssetRegistryPublication(std::move(Stale));
		EXPECT_EQ(Rejected.Error, EAssetRegistryError::StaleData);
		EXPECT_TRUE(ToError(Rejected).Is({"AssetRegistry", "StaleData"}));
		EXPECT_EQ(Rejected.Context.Reason, EAssetRegistryFailure::PublicationRevision);
		EXPECT_EQ(Rejected.Context.Actual, Revision + 1);
		EXPECT_EQ(Rejected.Context.Expected, Revision);
		EXPECT_TRUE(FindPackageExact(Path));

		auto Invalid = CaptureAssetRegistryPublication();
		Invalid.Assets.at(Path).ObjectCount = 0;
		const auto Failure = PublishAssetRegistryPublication(std::move(Invalid));
		EXPECT_EQ(Failure.Error, EAssetRegistryError::CorruptFile);
		EXPECT_EQ(Failure.Context.Reason, EAssetRegistryFailure::InconsistentMetadata);
		const auto Prior = FindPackageExact(Path);
		ASSERT_TRUE(Prior);
		EXPECT_EQ(Prior->ObjectCount, 1u);
		EXPECT_EQ(GetAssetCatalogRevision(), Revision + 1);
	}

	TEST(FAssetMetadataQueryTests, ConcurrentExpectedRevisionPublishesAtMostOnce)
	{
		Durin::Testing::FScopedMountRegistryFixture Mounts;
		Durin::Testing::RegisterMountPointForTests("/MetadataTests/", "MetadataTests/");
		Durin::FPackagePath FirstPath, SecondPath;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate("/MetadataTests/ConcurrentA", FirstPath));
		ASSERT_TRUE(Durin::FPackagePath::TryCreate("/MetadataTests/ConcurrentB", SecondPath));
		const FAssetRegistryPublication Base = CaptureAssetRegistryPublication();
		const uint64 Revision = Base.ExpectedRevision;
		std::atomic<uint32> Successes = 0;
		auto Publish = [&](const Durin::FPackagePath& InAssetPathValue) {
			FAssetRegistryPublication Publication = Base;
			FPackageData Data = MakeAssetData(InAssetPathValue);
			Publication.Assets.insert_or_assign(InAssetPathValue, std::move(Data));
			if (PublishAssetRegistryPublication(std::move(Publication))) ++Successes;
		};
		std::thread First([&] { Publish(FirstPath); });
		std::thread Second([&] { Publish(SecondPath); });
		First.join();
		Second.join();
		EXPECT_EQ(Successes.load(), 1u);
		EXPECT_EQ(GetAssetCatalogRevision(), Revision + 1);
		const auto Snapshot = CaptureAssetReferencers(std::array{FirstPath, SecondPath}, EAssetReferencerRecords::Targets);
		EXPECT_EQ(Snapshot.Revision, Revision + 1);
		EXPECT_NE(Snapshot.FindExact(FirstPath) == nullptr, Snapshot.FindExact(SecondPath) == nullptr);
	}

	TEST(FAssetMetadataQueryTests, IncomingQueriesKeepMissingTargetsAndOwnOneRevision)
	{
		Testing::FScopedMountRegistryFixture Mounts;
		Testing::RegisterMountPointForTests("/MetadataTests/", "MetadataTests/");
		FPackagePath Source, Target, Empty;
		ASSERT_TRUE(FPackagePath::TryCreate("/MetadataTests/Source", Source));
		ASSERT_TRUE(FPackagePath::TryCreate("/MetadataTests/Target", Target));
		ASSERT_TRUE(FPackagePath::TryCreate("/MetadataTests/Empty", Empty));
		auto Data = MakeAssetData(Source, {Target}, {Target});
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(),
			.Adds = {Data, MakeAssetData(Target), MakeAssetData(Empty)}}));
		const auto Prior = CaptureAssetReferencers(std::array{Target, Empty, Target}, EAssetReferencerRecords::TargetsAndSources);
		const auto Targets = CaptureAssetReferencers(std::array{Target, Empty}, EAssetReferencerRecords::Targets);
		EXPECT_EQ(Targets.Incoming, Prior.Incoming);
		EXPECT_TRUE(Targets.FindExact(Target));
		EXPECT_TRUE(Targets.FindExact(Empty));
		EXPECT_FALSE(Targets.FindExact(Source));
		EXPECT_EQ(GetAssetReferencerPaths(Target), std::vector{Source});
		const auto Counts = GetPackageReferenceCounts(Target);
		ASSERT_TRUE(Counts);
		EXPECT_EQ(Counts->HardReferencers, 1u);
		EXPECT_EQ(Counts->SoftReferencers, 1u);
		EXPECT_EQ(Counts->RedirectReferencers, 0u);
		EXPECT_TRUE(Prior.Incoming.at(Empty).empty());
		EXPECT_FALSE(Prior.Incoming.contains(Source));
		EXPECT_EQ(Prior.Incoming.at(Target).size(), 2u);
		ASSERT_TRUE(TryCaptureAssetPackagesAtRevision({Source}, Prior.Revision));

		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = Prior.Revision, .Removes = {Target}}));
		EXPECT_FALSE(TryCaptureAssetPackagesAtRevision({Source}, Prior.Revision));
		EXPECT_TRUE(Prior.FindExact(Target));
		auto Missing = CaptureAssetReferencers(std::array{Target}, EAssetReferencerRecords::TargetsAndSources);
		FenceAssetRegistryProjection(std::array{Source});
		EXPECT_FALSE(RevalidateAssetReferencers(Missing));
		ClearAssetRegistryProjectionFence(std::array{Source});
		EXPECT_TRUE(RevalidateAssetReferencers(Missing));
		EXPECT_FALSE(GetPackageReferenceCounts(Target));
		EXPECT_EQ(GetAssetReferencerPaths(Target), std::vector{Source});
		EXPECT_FALSE(Missing.FindExact(Target));
		EXPECT_TRUE(Missing.FindExact(Source));
		EXPECT_EQ(Missing.Incoming.at(Target), Prior.Incoming.at(Target));

		auto Edges = CaptureAssetReferencers(std::array{Target}, EAssetReferencerRecords::None);
		auto TargetRecords = CaptureAssetReferencers(std::array{Target}, EAssetReferencerRecords::Targets);
		++Data.FileSize;
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = Missing.Revision, .Replaces = {Data}}));
		EXPECT_FALSE(RevalidateAssetReferencers(Missing));
		ASSERT_TRUE(RevalidateAssetReferencers(TargetRecords));
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = TargetRecords.Revision,
			.Adds = {MakeAssetData(Target)}}));
		EXPECT_FALSE(RevalidateAssetReferencers(TargetRecords));
		EXPECT_TRUE(RevalidateAssetReferencers(Edges));
		EXPECT_EQ(Edges.Revision, GetAssetCatalogRevision());
		EXPECT_EQ(GetAssetReferencers(Target), Prior.Incoming.at(Target));
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Removes = {Source}}));
		EXPECT_FALSE(RevalidateAssetReferencers(Edges));
		EXPECT_TRUE(GetAssetReferencers(Target).empty());
	}

	TEST(FAssetMetadataQueryTests, UpstreamQueryStopsAtRedirectCyclesAndIncludesSharedOwners)
	{
		Testing::FScopedMountRegistryFixture Mounts;
		Testing::RegisterMountPointForTests("/MetadataTests/", "MetadataTests/");
		FPackagePath A, B, Owner;
		ASSERT_TRUE(FPackagePath::TryCreate("/MetadataTests/A", A));
		ASSERT_TRUE(FPackagePath::TryCreate("/MetadataTests/B", B));
		ASSERT_TRUE(FPackagePath::TryCreate("/MetadataTests/Owner", Owner));
		auto Alias = [](const FPackagePath& From, const FPackagePath& To) {
			auto Data = MakeAssetData(From, {To});
			auto& Asset = Data.TopLevelAssets.front();
			Asset.AssetClassName = "Durin::DAssetRedirector";
			EXPECT_TRUE(FSoftObjectPath::TryCreate(To.ToString() + ".Asset", Asset.RedirectDestination));
			return Data;
		};
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(),
			.Adds = {Alias(A, B), Alias(B, A), MakeAssetData(Owner, {A, B})}}));
		const auto Query = CaptureAssetReferencers(std::array{A},
			EAssetReferencerRecords::TargetsAndSources, EAssetReferencerScope::UpstreamRedirectors);
		const auto Edges = CaptureAssetReferencers(std::array{A},
			EAssetReferencerRecords::None, EAssetReferencerScope::UpstreamRedirectors);
		EXPECT_EQ(Edges.Incoming, Query.Incoming);
		EXPECT_TRUE(Edges.Packages.empty());
		EXPECT_EQ(GetAssetReferencerPaths(A), (std::vector{B, Owner}));
		const auto Counts = GetPackageReferenceCounts(A);
		ASSERT_TRUE(Counts);
		EXPECT_EQ(Counts->RedirectReferencers, 1u);
		EXPECT_EQ(Counts->HardReferencers, 1u);
		EXPECT_EQ(Counts->HardDependencies, 1u);
		EXPECT_EQ(Query.Incoming.size(), 2u);
		EXPECT_TRUE(Query.FindExact(Owner));
		for (const auto& Target : {A, B})
			EXPECT_EQ(Query.Incoming.at(Target), GetAssetReferencers(Target));
	}

	TEST(FAssetMetadataQueryTests, CapturesOnlyRevisionConsistentTransitiveDependencies)
	{
		Durin::Testing::FScopedMountRegistryFixture Mounts;
		Durin::Testing::RegisterMountPointForTests(
			"/MetadataTests/", "MetadataTests/");
		Durin::FPackagePath Root, Dependency, Unrelated;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate(
			"/MetadataTests/ClosureRoot", Root));
		ASSERT_TRUE(Durin::FPackagePath::TryCreate(
			"/MetadataTests/ClosureDependency", Dependency));
		ASSERT_TRUE(Durin::FPackagePath::TryCreate(
			"/MetadataTests/ClosureUnrelated", Unrelated));

		FAssetRegistryPublication Publication = CaptureAssetRegistryPublication();
		Publication.Assets.insert_or_assign(Root,
			MakeAssetData(Root, {Dependency}));
		Publication.Assets.insert_or_assign(Dependency, MakeAssetData(Dependency));
		Publication.Assets.insert_or_assign(Unrelated, MakeAssetData(Unrelated));
		ASSERT_TRUE(PublishAssetRegistryPublication(std::move(Publication)));

		const FAssetDependencyClosureSnapshot Closure =
			CaptureAssetDependencyClosure(Root);
		ASSERT_TRUE(Closure) << FormatAssetRegistryError(Closure.Result);
		EXPECT_EQ(Closure.Revision, GetAssetCatalogRevision());
		ASSERT_EQ(Closure.Assets.size(), 2u);
		EXPECT_EQ(std::ranges::count(Closure.Assets, Root,
			&FPackageData::PackagePath), 1);
		EXPECT_EQ(std::ranges::count(Closure.Assets, Dependency,
			&FPackageData::PackagePath), 1);
		EXPECT_EQ(std::ranges::count(Closure.Assets, Unrelated,
			&FPackageData::PackagePath), 0);
	}

	TEST(FAssetMetadataQueryTests, PublishesCanonicalPackageLevelDependenciesWithoutEngine)
	{
		Durin::Testing::FScopedMountRegistryFixture Mounts;
		Durin::Testing::RegisterMountPointForTests(
			"/MetadataTests/", "MetadataTests/");
		Durin::FPackagePath SourcePath, TargetPath, SoftPath;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate(
			"/MetadataTests/ReferenceOwner", SourcePath));
		ASSERT_TRUE(Durin::FPackagePath::TryCreate(
			"/MetadataTests/HardTarget", TargetPath));
		ASSERT_TRUE(Durin::FPackagePath::TryCreate(
			"/MetadataTests/SoftTarget", SoftPath));

		Durin::FPackagePath RedirectPath;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate(
			"/MetadataTests/Redirect", RedirectPath));
		FAssetRegistryPublication Publication = CaptureAssetRegistryPublication();
		Publication.Assets.insert_or_assign(SourcePath,
			MakeAssetData(SourcePath, {TargetPath}, {SoftPath}));
		FPackageData Redirect = MakeAssetData(RedirectPath, {TargetPath});
		Redirect.TopLevelAssets.front().AssetClassName = "Durin::DAssetRedirector";
		ASSERT_TRUE(FSoftObjectPath::TryCreate(TargetPath.ToString() + ".Asset",
			Redirect.TopLevelAssets.front().RedirectDestination));
		Publication.Assets.insert_or_assign(RedirectPath, std::move(Redirect));
		ASSERT_TRUE(PublishAssetRegistryPublication(std::move(Publication)));
		const auto Query = CaptureAssetReferencers(std::array{TargetPath, SoftPath},
			EAssetReferencerRecords::None, EAssetReferencerScope::UpstreamRedirectors);
		const auto Records = EAssetReferencerRecords::TargetsAndNonSoftSources;
		auto SoftOnly = CaptureAssetReferencers(std::array{SoftPath}, Records);
		EXPECT_FALSE(SoftOnly.FindExact(SourcePath));
		EXPECT_EQ(SoftOnly.Incoming.at(SoftPath), Query.Incoming.at(SoftPath));
		FenceAssetRegistryProjection(std::array{SourcePath});
		EXPECT_FALSE(RevalidateAssetReferencers(SoftOnly));
		ClearAssetRegistryProjectionFence(std::array{SourcePath});
		EXPECT_TRUE(RevalidateAssetReferencers(SoftOnly));

		const auto Mixed = CaptureAssetReferencers(std::array{TargetPath, SoftPath}, Records);
		EXPECT_TRUE(Mixed.FindExact(SourcePath));
		EXPECT_TRUE(Mixed.FindExact(RedirectPath));
		EXPECT_TRUE(Query.Incoming.at(RedirectPath).empty());
		EXPECT_FALSE(Query.Incoming.contains(SourcePath));
		const auto& Soft = Query.Incoming.at(SoftPath);
		ASSERT_EQ(Soft.size(), 1u);
		EXPECT_EQ(Soft.front().SourcePackage, SourcePath);
		EXPECT_EQ(Soft.front().Kind, EAssetReferenceKind::SoftObject);
		const auto& Referencers = Query.Incoming.at(TargetPath);
		ASSERT_EQ(Referencers.size(), 2u);
		EXPECT_EQ(std::ranges::count(Referencers,
			EAssetReferenceKind::HardObject, &FAssetPackageReferenceEdge::Kind), 1);
		EXPECT_EQ(std::ranges::count(Referencers,
			EAssetReferenceKind::Redirect, &FAssetPackageReferenceEdge::Kind), 1);
	}
}

namespace
{
	TEST(FAssetMetadataQueryTests, UnsavedAssetQueriesOwnMetadataAndNotifyLifecycle)
	{
		Testing::FScopedMountRegistryFixture Mounts;
		Testing::RegisterMountPointForTests("/QueryLive/", "QueryLive/");
		FPackagePath Path, Moved;
		ASSERT_TRUE(FPackagePath::TryCreate("/QueryLive/Original", Path));
		ASSERT_TRUE(FPackagePath::TryCreate("/QueryLive/Moved", Moved));
		FQueryEvents Events;
		TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
		ASSERT_TRUE(Package);
		auto* Asset = NewObject<DObject>(Package.Get(), "Asset");
		FTopLevelAssetPath Original, Renamed, Relocated;
		ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Path, "Asset", Original));
		ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Path, "Renamed", Renamed));
		ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Moved, "Renamed", Relocated));
		const auto Snapshot = CaptureAssetQuerySnapshot();
		ASSERT_NE(Snapshot.FindAssetExact(Original), nullptr);
		EXPECT_EQ(Snapshot.FindPackageExact(Path), nullptr);
		const auto Entry = FindAssetExact(Original);
		ASSERT_TRUE(Entry);
		EXPECT_FALSE(Entry.Package);
		EXPECT_FALSE(FindAssetExact(Original, EAssetQuerySource::OnDisk));
		EXPECT_TRUE(FindAssetExact(Original, EAssetQuerySource::InMemory));
		auto Changes = Events.Take();
		EXPECT_FALSE(Changes.bFullRefresh);
		EXPECT_TRUE(std::ranges::any_of(Changes.Changes, [&](const auto& Change) {
			return Change.Kind == EContentChangeKind::Added && Change.NewAssetPath == Original.ToString();
		}));
		Asset->SetTransient(true);
		EXPECT_FALSE(FindAssetExact(Original));
		Asset->SetTransient(false);
		EXPECT_TRUE(FindAssetExact(Original));
		Package->SetPlayInEditor(true);
		EXPECT_FALSE(FindAssetExact(Original));
		Package->SetPlayInEditor(false);
		EXPECT_TRUE(FindAssetExact(Original));
		(void)Events.Take();
		Asset->Rename("Renamed");
		EXPECT_FALSE(FindAssetExact(Original));
		EXPECT_TRUE(FindAssetExact(Renamed));
		Changes = Events.Take();
		EXPECT_TRUE(std::ranges::any_of(Changes.Changes, [&](const auto& Change) {
			return Change.Kind == EContentChangeKind::Renamed && Change.OldAssetPath == Original.ToString()
				&& Change.NewAssetPath == Renamed.ToString();
		}));
		ASSERT_TRUE(Package->RelocateAssetPackage(Moved));
		EXPECT_FALSE(FindAssetExact(Renamed));
		EXPECT_TRUE(FindAssetExact(Relocated));
		(void)Events.Take();
		MarkObjectHierarchyAsGarbage(Package.Get());
		EXPECT_FALSE(FindAssetExact(Relocated));
		Changes = Events.Take();
		EXPECT_TRUE(std::ranges::any_of(Changes.Changes, [&](const auto& Change) {
			return Change.Kind == EContentChangeKind::Removed && Change.OldAssetPath == Relocated.ToString();
		}));
		EXPECT_NE(Snapshot.FindAssetExact(Original), nullptr);
	}

	TEST(FAssetMetadataQueryTests, LiveMetadataOverridesDiskWithoutInventingPackageMetadata)
	{
		Testing::FScopedMountRegistryFixture Mounts;
		Testing::RegisterMountPointForTests("/QueryOverride/", "QueryOverride/");
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/QueryOverride/Asset", Path));
		auto Publication = CaptureAssetRegistryPublication();
		Publication.Assets.insert_or_assign(Path, MakeAssetData(Path));
		ASSERT_TRUE(PublishAssetRegistryPublication(std::move(Publication)));
		FTopLevelAssetPath AssetPath;
		ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Path, "Asset", AssetPath));
		const auto DiskClass = FindAssetExact(AssetPath, EAssetQuerySource::OnDisk)->AssetClassName;
		TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
		EXPECT_FALSE(FindAssetExact(AssetPath)); // The empty live export set shadows disk.
		NewObject<DObject>(Package.Get(), "Asset");
		const auto All = CaptureAssetQuerySnapshot();
		ASSERT_NE(All.FindAssetExact(AssetPath), nullptr);
		EXPECT_NE(All.FindAssetExact(AssetPath)->AssetClassName, DiskClass);
		ASSERT_NE(All.FindPackageExact(Path), nullptr);
		EXPECT_EQ(All.FindPackageExact(Path)->TopLevelAssets.front().AssetClassName, DiskClass);
		FQueryEvents Events;
		Package->MarkDirty();
		EXPECT_TRUE(Events.Take().Changes.empty());
		Package->GetTopLevelAssets().front()->SetTransient(true);
		EXPECT_FALSE(FindAssetExact(AssetPath));
		MarkObjectHierarchyAsGarbage(Package.Get());
		ASSERT_TRUE(FindAssetExact(AssetPath));
		EXPECT_EQ(FindAssetExact(AssetPath)->AssetClassName, DiskClass);
		EXPECT_FALSE(FindAssetExact(AssetPath, EAssetQuerySource::InMemory));
	}

	TEST(FAssetMetadataQueryTests, SingleDiskPackageDeltaAddsModifiesAndRemovesMergedRows)
	{
		Testing::FScopedMountRegistryFixture Mounts;
		Testing::RegisterMountPointForTests("/QueryDiskDelta/", "QueryDiskDelta/");
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/QueryDiskDelta/Package", Path));
		auto Data = MakeAssetData(Path);
		const auto Asset = Data.TopLevelAssets.front().AssetPath;
		FQueryEvents Events;
		std::vector<FAssetData> Updates;
		auto& Updated = OnAssetUpdated();
		const auto Handle = Updated.AddLambda([&](const FAssetData& Payload) {
			if (Payload.AssetPath != Asset) return;
			Updates.push_back(Payload);
			const auto Merged = FindAssetExact(Asset);
			const auto Disk = FindAssetExact(Asset, EAssetQuerySource::OnDisk);
			ASSERT_TRUE(Merged);
			ASSERT_TRUE(Disk);
			EXPECT_EQ(*Merged.Asset, Payload);
			EXPECT_EQ(*Disk.Asset, Payload);
			EXPECT_FALSE(FindAssetExact(Asset, EAssetQuerySource::InMemory));
		});
		struct FUnsubscribe
		{
			FAssetUpdatedEvent& Event;
			FDelegateHandle Handle;
			~FUnsubscribe() { Event.Remove(Handle); }
		} Unsubscribe{Updated, Handle};
		auto ExpectChange = [&](EContentChangeKind Kind) {
			const auto Batch = Events.Take();
			EXPECT_FALSE(Batch.bFullRefresh);
			ASSERT_EQ(Batch.Changes.size(), 1u);
			EXPECT_EQ(Batch.Changes.front().Kind, Kind);
		};
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Adds = {Data}}));
		ExpectChange(EContentChangeKind::Added);
		EXPECT_TRUE(FindAssetExact(Asset));
		EXPECT_FALSE(FindAssetExact(Asset, EAssetQuerySource::InMemory));
		++Data.FileSize;
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {Data}}));
		ExpectChange(EContentChangeKind::Modified);
		auto Row = FindAssetExact(Asset);
		ASSERT_TRUE(Row.Package);
		EXPECT_EQ(Row.Package->FileSize, Data.FileSize);
		EXPECT_TRUE(Updates.empty());
		Data.TopLevelAssets.front().AssetClassName = "Example::UpdatedAsset";
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {Data}}));
		ExpectChange(EContentChangeKind::Modified);
		EXPECT_EQ(Updates, Data.TopLevelAssets);
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Removes = {Path}}));
		ExpectChange(EContentChangeKind::Removed);
		EXPECT_EQ(Updates, Data.TopLevelAssets);
		const auto Snapshot = CaptureAssetQuerySnapshot();
		EXPECT_EQ(Snapshot.FindPackageExact(Path), nullptr);
		EXPECT_EQ(Snapshot.FindAssetExact(Asset), nullptr);
	}

	TEST(FAssetMetadataQueryTests, CoalescedDiskReplacementAndRemovalUseFinalRevision)
	{
		Testing::FScopedMountRegistryFixture Mounts;
		Testing::RegisterMountPointForTests("/QueryPair/", "QueryPair/");
		FPackagePath First, Second;
		ASSERT_TRUE(FPackagePath::TryCreate("/QueryPair/First", First));
		ASSERT_TRUE(FPackagePath::TryCreate("/QueryPair/Second", Second));
		auto Changed = MakeAssetData(First);
		const auto Removed = MakeAssetData(Second);
		FQueryEvents Events;
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Adds = {Changed, Removed}}));
		ASSERT_EQ(Events.Take().Changes.size(), 2u);
		++Changed.FileSize;
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {Changed}}));
		ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Removes = {Second}}));
		const auto ExpectedRevision = GetAssetCatalogRevision();
		const auto Batch = Events.Take();
		EXPECT_FALSE(Batch.bFullRefresh);
		ASSERT_EQ(Batch.Changes.size(), 2u);
		EXPECT_EQ(std::ranges::count(Batch.Changes, EContentChangeKind::Modified, &FContentChange::Kind), 1);
		EXPECT_EQ(std::ranges::count(Batch.Changes, EContentChangeKind::Removed, &FContentChange::Kind), 1);
		const auto Present = FindAssetExact(Changed.TopLevelAssets.front().AssetPath);
		const auto Absent = FindAssetExact(Removed.TopLevelAssets.front().AssetPath);
		ASSERT_TRUE(Present.Package);
		EXPECT_EQ(*Present.Package, Changed);
		EXPECT_FALSE(Absent);
		EXPECT_FALSE(Absent.Package);
		EXPECT_EQ(Present.Revision, ExpectedRevision);
		EXPECT_EQ(Absent.Revision, ExpectedRevision);
	}

	TEST(FAssetMetadataQueryTests, SwitchingSourceForSamePathPublishesOneModifiedEvent)
	{
		Testing::FScopedMountRegistryFixture Mounts;
		Testing::RegisterMountPointForTests("/QueryResidency/", "QueryResidency/");
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/QueryResidency/Package", Path));
		auto Publication = CaptureAssetRegistryPublication();
		auto Disk = MakeAssetData(Path);
		const auto AssetPath = Disk.TopLevelAssets.front().AssetPath;
		Disk.TopLevelAssets.front().AssetClassName = DObject::StaticClass()->GetQualifiedName().ToString();
		Publication.Assets.insert_or_assign(Path, std::move(Disk));
		ASSERT_TRUE(PublishAssetRegistryPublication(std::move(Publication)));
		FQueryEvents Events;
		auto ExpectModified = [&] {
			const auto Batch = Events.Take();
			EXPECT_FALSE(Batch.bFullRefresh);
			ASSERT_EQ(Batch.Changes.size(), 1u);
			EXPECT_EQ(Batch.Changes.front().Kind, EContentChangeKind::Modified);
			EXPECT_EQ(Batch.Changes.front().OldAssetPath, AssetPath.ToString());
			EXPECT_EQ(Batch.Changes.front().NewAssetPath, AssetPath.ToString());
		};
		TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
		NewObject<DObject>(Package.Get(), "Asset");
		ExpectModified();
		MarkObjectHierarchyAsGarbage(Package.Get());
		ExpectModified();
	}

	TEST(FAssetMetadataQueryTests, RestoredExportIsVisibleDuringQueryPublication)
	{
		Testing::FScopedMountRegistryFixture Mounts;
		Testing::RegisterMountPointForTests("/QueryRestore/", "QueryRestore/");
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/QueryRestore/Package", Path));
		TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
		auto* Asset = NewObject<DObject>(Package.Get(), "Asset");
		FTopLevelAssetPath Export;
		ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Path, "Asset", Export));
		ASSERT_TRUE(FindAssetExact(Export));
		Asset->MarkAsGarbage();
		ASSERT_FALSE(FindAssetExact(Export));

		bool bObserved = false;
		const auto Handle = OnAssetQueryChanged().AddLambda([&](const FContentChangeBatch&) {
			bObserved = static_cast<bool>(FindAssetExact(Export));
		});
		Asset->ClearGarbage();
		EXPECT_TRUE(FindAssetExact(Export));
		OnAssetQueryChanged().Remove(Handle);
		EXPECT_TRUE(bObserved);
	}

	TEST(FAssetMetadataQueryTests, PrivateCandidatesAppearOnlyAfterRegistration)
	{
		Testing::FScopedMountRegistryFixture Mounts;
		Testing::RegisterMountPointForTests("/QueryPrivate/", "QueryPrivate/");
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate("/QueryPrivate/Asset", Path));
		TStrongObjectPtr<DPackage> Package(CreatePreparedPackage(Path));
		ASSERT_TRUE(Package);
		NewObject<DObject>(Package.Get(), "Asset");
		FTopLevelAssetPath AssetPath;
		ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Path, "Asset", AssetPath));
		FQueryEvents Events;
		EXPECT_FALSE(FindAssetExact(AssetPath));
		ASSERT_TRUE(PublishNewPackages(std::array{Package.Get()}));
		EXPECT_TRUE(FindAssetExact(AssetPath));
		EXPECT_FALSE(Events.Take().Changes.empty());
		MarkObjectHierarchyAsGarbage(Package.Get());
	}
}

namespace
{
	TEST(FAssetMetadataQueryTests, GameMainWaitPublishesEventsWithoutPollingAQueryRevision)
	{
		Testing::FScopedTaskEnvironment Workers({.bGameThreadExecutor = true});
		Testing::FScopedMountRegistryFixture Mounts;
		Testing::RegisterMountPointForTests("/QueryEvents/", "QueryEvents/");
		FPackagePath Path; ASSERT_TRUE(FPackagePath::TryCreate("/QueryEvents/Asset", Path));
		FTopLevelAssetPath AssetPath; ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Path, "Asset", AssetPath));
		FQueryEvents Events;
		TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
		NewObject<DObject>(Package.Get(), "Asset");
		Tasks::FTaskEvent Done("Game main serviced");
		auto Marker = Tasks::Launch("After registry publication", [&] { Done.Trigger(); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		ASSERT_TRUE(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Done, 2, Tasks::ETaskThread::GameThread));
		EXPECT_TRUE(Marker.IsCompleted());
		EXPECT_EQ(1, std::ranges::count_if(Events.Changes.Changes, [&](const auto& Change) { return Change.Kind == EContentChangeKind::Added && Change.NewAssetPath == AssetPath.ToString(); }));
		Events.Changes = {};
		auto Unrelated = Tasks::Launch("Unrelated Game task", [] {}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		MarkObjectHierarchyAsGarbage(Package.Get());
		SetAssetQueryPublicationEnabled(false);
		EXPECT_FALSE(Unrelated.IsCompleted());
		EXPECT_EQ(1, std::ranges::count_if(Events.Changes.Changes, [&](const auto& Change) { return Change.Kind == EContentChangeKind::Removed && Change.OldAssetPath == AssetPath.ToString(); }));
		Events.Changes = {};
		{
			Testing::FScopedMountRegistryFixture Replacement;
			ProcessThreadUntilIdle();
			EXPECT_FALSE(Events.Changes.bFullRefresh);
			SetAssetQueryPublicationEnabled(true);
			ProcessThreadUntilIdle();
			EXPECT_FALSE(Events.Changes.bFullRefresh);
			Events.Changes = {};
		}
		ProcessThreadUntilIdle();
		EXPECT_TRUE(Events.Changes.bFullRefresh);
	}
}
