#include "NativeTestEnvironments.h"
#include "NativeObjectEnvironment.h"
#include "AssetRegistry/PackageHeader.h"
#include "AssetRegistry/References.h"
#include "AssetRegistry/Publication.h"
#include "AssetRegistry/Scan.h"
#include "DObject/PackageFormat.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/BinaryFormat.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativeTestSupport.h"

#include <gtest/gtest.h>

namespace Durin::Testing
{
	static TTestEnvironments<FObjectEnvironment> Environments;
}

namespace
{
	using namespace Durin;
	namespace Package = Durin::ObjectPackage;

	auto MakeRegistryFixture(
		std::string_view PackageName = "/Game/RegistryFixture",
		std::initializer_list<std::string_view> Hard = {"/Game/HardB", "/Game/HardA"},
		std::initializer_list<std::string_view> Soft = {"/Game/SoftB", "/Game/SoftA"})
		-> Package::FLinkerTables
	{
		Package::FLinkerTables Linker;
		EXPECT_TRUE(Durin::FPackagePath::TryCreate(PackageName, Linker.Metadata.PackagePath));
		Linker.Metadata.SearchableNames = {"Tag.Z", "Tag.A"};
		Package::FPackageIndex MainExport;
		Package::FPackageIndex::TryExport(0, MainExport);
		Linker.Exports = {{.ObjectName = "RegistryFixture", .ClassName = "Example::RegistryAsset"}};
		Durin::FTopLevelAssetPath AssetPath;
		EXPECT_TRUE(Durin::FTopLevelAssetPath::TryCreate(
			Linker.Metadata.PackagePath, "RegistryFixture", AssetPath));
		Linker.Metadata.TopLevelAssets.push_back({
			.Export = MainExport,
			.AssetPath = AssetPath,
			.AssetClassName = "Example::RegistryAsset"});
		for (std::string_view Value : Hard)
		{
			Durin::FPackagePath Dependency;
			EXPECT_TRUE(Durin::FPackagePath::TryCreate(Value, Dependency));
			Linker.Metadata.HardPackageDependencies.push_back(std::move(Dependency));
		}
		for (std::string_view Value : Soft)
		{
			Durin::FPackagePath Dependency;
			EXPECT_TRUE(Durin::FPackagePath::TryCreate(Value, Dependency));
			Linker.Metadata.SoftPackageDependencies.push_back(std::move(Dependency));
		}
		return Linker;
	}

	auto Path(std::string_view Value) -> Durin::FPackagePath
	{
		Durin::FPackagePath Result;
		EXPECT_TRUE(Durin::FPackagePath::TryCreate(Value, Result));
		return Result;
	}
}

TEST(FPackageRegistryContractTests, HeaderProjectionChecksCookedDomainAndSavedIdentity)
{
	Durin::Testing::FScopedMountRegistryFixture Mounts;
	Durin::Testing::RegisterMountPointForTests("/Game/", ".");
	Durin::FByteBuffer Main;
	Durin::FByteBuffer Bulk;
	ASSERT_TRUE(Package::WritePackage(MakeRegistryFixture(), Main, Bulk));
	Package::FPackageFileSummary Summary;
	ASSERT_TRUE(Summary.Read(Main, Main.size()));
	const uint64 HeaderBytes = Summary.ImportOffset;
	Durin::FPackagePath PackagePath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/Game/RegistryFixture", PackagePath));
	FAssetPackageHeader Header;
	const FAssetRegistryResult Result = ReadAssetPackageHeaderBytes(
		std::span(Main).first(static_cast<size_t>(HeaderBytes)), Main.size(), Bulk.size(),
		PackagePath, Header);
	ASSERT_TRUE(Result) << FormatAssetRegistryError(Result);
	ASSERT_EQ(Header.TopLevelAssets.size(), 1u);
	EXPECT_EQ(Header.TopLevelAssets.front().AssetPath.ToString(),
		"/Game/RegistryFixture.RegistryFixture");
	EXPECT_EQ(Header.TopLevelAssets.front().AssetClassName,
		"Example::RegistryAsset");
	EXPECT_EQ(Header.SourceMetadata.SavedHash, Summary.SavedHash);
	EXPECT_EQ(Header.SourceMetadata.ExportClasses, (std::vector<std::string>{"Example::RegistryAsset"}));
	EXPECT_EQ(Header.BytesRead, HeaderBytes);
	EXPECT_FALSE(ReadAssetPackageHeaderBytes(Main, Main.size(), Bulk.size(), PackagePath, Header, true));
	auto Cooked = MakeRegistryFixture("/Game/RegistryFixture", {});
	Cooked.Metadata.Summary.bCooked = true;
	ASSERT_TRUE(Package::WritePackage(Cooked, Main, Bulk));
	EXPECT_FALSE(ReadAssetPackageHeaderBytes(Main, Main.size(), Bulk.size(), PackagePath, Header, false));
	EXPECT_TRUE(ReadAssetPackageHeaderBytes(Main, Main.size(), Bulk.size(), PackagePath, Header, true));
}

TEST(FPackageRegistryContractTests, ProjectionRejectsInvalidExtentsIdentityAndVersion)
{
	Durin::Testing::FScopedMountRegistryFixture Mounts;
	Durin::Testing::RegisterMountPointForTests("/Game/", ".");
	Durin::FByteBuffer Main;
	Durin::FByteBuffer Bulk;
	ASSERT_TRUE(Package::WritePackage(MakeRegistryFixture(), Main, Bulk));
	Package::FPackageFileSummary Summary;
	ASSERT_TRUE(Summary.Read(Main, Main.size()));
	const uint64 HeaderBytes = Summary.ImportOffset;
	Durin::FPackagePath Correct;
	Durin::FPackagePath Wrong;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/Game/RegistryFixture", Correct));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/Game/Wrong", Wrong));
	FAssetPackageHeader Header;
	const auto BulkFailure = ReadAssetPackageHeaderBytes(
		std::span(Main).first(static_cast<size_t>(HeaderBytes)), Main.size(), 1, Correct, Header);
	EXPECT_FALSE(BulkFailure);
	EXPECT_EQ(BulkFailure.Context.Reason, EAssetRegistryFailure::Reader);
	ASSERT_TRUE(BulkFailure.Context.ReaderCause);
	EXPECT_EQ(BulkFailure.Context.ReaderCause->Reason, Package::EPackageReaderReason::RegistryBulk);
	EXPECT_EQ(BulkFailure.Context.ReaderCause->LogicalPath, "Summary.Bulk");
	const auto Truncated = ReadAssetPackageHeaderBytes({}, 0, 0, Correct, Header);
	ASSERT_TRUE(Truncated.Context.ReaderCause);
	EXPECT_EQ(Truncated.Context.ReaderCause->Reason, Package::EPackageReaderReason::InputExtent);
	EXPECT_FALSE(ReadAssetPackageHeaderBytes(
		std::span(Main).first(static_cast<size_t>(HeaderBytes)), Main.size(), 0, Wrong, Header));

	constexpr uint32 Previous = Package::DastFormatVersion - 1;
	std::memcpy(Main.data() + sizeof(uint32), &Previous, sizeof(Previous));
	const FAssetRegistryResult Result = ReadAssetPackageHeaderBytes(
		Main, Main.size(), Bulk.size(), Correct, Header);
	EXPECT_EQ(Result.Error, EAssetRegistryError::UnsupportedVersion);
	EXPECT_EQ(Result.Context.Reason, EAssetRegistryFailure::UnsupportedVersion);
	EXPECT_EQ(Result.Context.Actual, Previous);
	EXPECT_EQ(Header.FormatVersion, 0u);
}

TEST(FPackageRegistryContractTests, RefreshReusesHeaderMetadataAndRecoversFromCacheCorruption)
{
	const std::filesystem::path WorkRoot =
		Durin::Testing::GetTestWorkDirectory() / "PackageLevelRegistry";
	const std::filesystem::path ContentRoot = WorkRoot / "Content";
	const std::filesystem::path CacheRoot = WorkRoot / "DerivedDataCache";
	Durin::Testing::RemoveTestWorkDirectory(WorkRoot);
	std::filesystem::create_directories(ContentRoot);
	Durin::Testing::FScopedMountRegistryFixture Mounts;
	Durin::Testing::RegisterMountPointForTests(
		"/P3/", ContentRoot.generic_string() + "/");

	Package::FLinkerTables Linker = MakeRegistryFixture(
		"/P3/Owner", {"/P3/HardB", "/P3/HardA"},
		{"/P3/SoftB", "/P3/SoftA"});
	Package::FPackageIndex SecondaryExport;
	ASSERT_TRUE(Package::FPackageIndex::TryExport(1, SecondaryExport));
	Durin::FTopLevelAssetPath SecondaryPath;
	ASSERT_TRUE(Durin::FTopLevelAssetPath::TryCreate(
		Linker.Metadata.PackagePath, "Secondary", SecondaryPath));
	Linker.Exports.push_back({
		.ObjectName = "Secondary", .ClassName = "Example::SecondaryAsset"});
	Linker.Metadata.TopLevelAssets.push_back({
		.Export = SecondaryExport,
		.AssetPath = SecondaryPath,
		.AssetClassName = "Example::SecondaryAsset",
		.TagsAndValues = {{"Dimensions", "512x256"}}});
	Durin::FByteBuffer Main;
	Durin::FByteBuffer Bulk;
	ASSERT_TRUE(Package::WritePackage(Linker, Main, Bulk));
	Package::FPackageFileSummary Summary;
	ASSERT_TRUE(Summary.Read(Main, Main.size()));
	const uint64 HeaderBytes = Summary.ImportOffset;
	ASSERT_LT(HeaderBytes, Main.size());
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(
		Main, ContentRoot / "Owner.dasset"));
	if (!Bulk.empty()) ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(
		Bulk, ContentRoot / "Owner.dbulk"));

	Durin::FPaths::SetDerivedDataCacheDir(CacheRoot.generic_string());
	const Durin::FPackagePath Owner = Path("/P3/Owner");
	FenceAssetRegistryProjection(std::span{&Owner, 1});
	const auto Handle = OnAssetCatalogChanged().AddLambda([&](const FContentChangeBatch&) {
		EXPECT_FALSE(IsAssetRegistryProjectionFenced(Owner));
		FenceAssetRegistryProjection(std::span{&Owner, 1});
	});
	const FAssetCatalogRefreshResult Cold = RefreshAssetRegistry(
		EAssetRegistryScanMode::FullValidation);
	OnAssetCatalogChanged().Remove(Handle);
	EXPECT_TRUE(IsAssetRegistryProjectionFenced(Owner));
	ASSERT_TRUE(Cold) << (Cold.Errors.empty() ? "" : FormatAssetRegistryError(Cold.Errors.front()));
	EXPECT_EQ(Cold.CatalogStats.Enumerated, 1u);
	EXPECT_EQ(Cold.CatalogStats.Reparsed, 1u);
	EXPECT_EQ(Cold.CatalogStats.HeaderFileBytesRead, HeaderBytes);
	EXPECT_LT(Cold.CatalogStats.HeaderFileBytesRead, Main.size());
	const FPackageCatalogEntry Data = FindPackageExact(Owner);
	ASSERT_TRUE(Data);
	ASSERT_EQ(Data->TopLevelAssets.size(), 2u);
	EXPECT_EQ(Data->TopLevelAssets.front().AssetPath.ToString(),
		"/P3/Owner.RegistryFixture");
	EXPECT_EQ(Data->TopLevelAssets.back().AssetPath, SecondaryPath);
	const FAssetCatalogEntry Secondary =
		FindAssetExact(SecondaryPath, EAssetQuerySource::OnDisk);
	ASSERT_TRUE(Secondary);
	EXPECT_EQ(Secondary->AssetClassName, "Example::SecondaryAsset");
	ASSERT_NE(Secondary->FindTag("Dimensions"), nullptr);
	EXPECT_EQ(*Secondary->FindTag("Dimensions"), "512x256");
	EXPECT_EQ(Data->TopLevelAssets.front().FindTag("Dimensions"), nullptr);
	ASSERT_TRUE(Secondary.Package.has_value());
	EXPECT_EQ(Secondary.Package->PackagePath, Owner);
	EXPECT_EQ(Data->Dependencies, (std::vector<Durin::FPackagePath>{
		Path("/P3/HardA"), Path("/P3/HardB")}));
	EXPECT_EQ(Data->SoftDependencies, (std::vector<Durin::FPackagePath>{
		Path("/P3/SoftA"), Path("/P3/SoftB")}));
	EXPECT_EQ(Data->SearchableNames,
		(std::vector<std::string>{"Tag.A", "Tag.Z"}));
	const std::array Targets{Path("/P3/HardA"), Path("/P3/HardB"), Path("/P3/SoftA"), Path("/P3/SoftB")};
	const auto ColdEdges = CaptureAssetReferencers(Targets, EAssetReferencerRecords::None).Incoming;
	for (const auto& Target : Targets)
	{
		const auto& Edges = ColdEdges.at(Target);
		ASSERT_EQ(Edges.size(), 1u);
		EXPECT_EQ(Edges.front().SourcePackage, Owner);
		EXPECT_EQ(Edges.front().Kind, std::ranges::contains(Data->Dependencies, Target)
			? EAssetReferenceKind::HardObject : EAssetReferenceKind::SoftObject);
	}

	const FAssetCatalogRefreshResult Warm = RefreshAssetRegistry();
	ASSERT_TRUE(Warm);
	EXPECT_FALSE(IsAssetRegistryProjectionFenced(Owner));
	EXPECT_EQ(Warm.CatalogStats.Reused, 1u);
	EXPECT_EQ(Warm.CatalogStats.Reparsed, 0u);
	EXPECT_EQ(Warm.CatalogStats.HeaderReadAttempts, 0u);
	const auto Cached = FindAssetExact(SecondaryPath, EAssetQuerySource::OnDisk);
	ASSERT_TRUE(Cached);
	EXPECT_EQ(Cached->TagsAndValues, Secondary->TagsAndValues);
	EXPECT_EQ(CaptureAssetReferencers(Targets, EAssetReferencerRecords::None).Incoming, ColdEdges);

	const std::filesystem::path CacheFile =
		CacheRoot / "AssetRegistry" / "Registry.bin";
	Durin::FByteBuffer CorruptCache;
	auto CorruptCacheRead = Durin::FFileHelper::LoadFileToArray(CacheFile);
	ASSERT_TRUE(CorruptCacheRead) << CorruptCacheRead.error().GetMessage();
	CorruptCache = std::move(*CorruptCacheRead);
	ASSERT_GE(CorruptCache.size(), sizeof(uint32) * 2);
	const uint32 UnknownSchema = 99;
	std::memcpy(CorruptCache.data() + sizeof(uint32), &UnknownSchema,
		sizeof(UnknownSchema));
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(CorruptCache, CacheFile));
	const FAssetCatalogRefreshResult Recovered = RefreshAssetRegistry();
	ASSERT_TRUE(Recovered);
	EXPECT_EQ(Recovered.CatalogStats.Reparsed, 1u);
	EXPECT_FALSE(Recovered.CatalogCacheWarning.empty());
	EXPECT_EQ(CaptureAssetReferencers(Targets, EAssetReferencerRecords::None).Incoming, ColdEdges);
}

TEST(FPackageRegistryContractTests, MultiAssetRedirectsAreExactAcrossScansAndPublications)
{
	const auto WorkRoot = Durin::Testing::GetTestWorkDirectory() / "MultiAssetRedirects";
	Durin::Testing::RemoveTestWorkDirectory(WorkRoot);
	const auto ContentRoot = WorkRoot / "Content";
	std::filesystem::create_directories(ContentRoot);
	Durin::Testing::FScopedMountRegistryFixture Mounts;
	Durin::Testing::RegisterMountPointForTests("/Multi/", ContentRoot.generic_string() + "/");
	Durin::FPaths::SetDerivedDataCacheDir((WorkRoot / "Cache").generic_string());
	auto ObjectPath = [](std::string_view Value) {
		FSoftObjectPath Result;
		EXPECT_TRUE(FSoftObjectPath::TryCreate(Value, Result));
		return Result;
	};
	auto Save = [&](const Package::FLinkerTables& Linker, std::string_view Name) {
		FByteBuffer Main, Bulk;
		EXPECT_TRUE(Package::WritePackage(Linker, Main, Bulk));
		EXPECT_TRUE(FFileHelper::SaveArrayToFile(Main,
			ContentRoot / (std::string(Name) + ".dasset")));
	};
	for (const std::string Name : {"TargetA", "TargetB"})
	{
		auto Linker = MakeRegistryFixture("/Multi/" + Name, {}, {});
		Linker.Exports.front().ClassName = "Durin::DObject";
		Linker.Metadata.TopLevelAssets.front().AssetClassName = "Durin::DObject";
		Save(Linker, Name);
	}
	for (const std::string Name : {"Aliases", "MixedFirst", "MixedLast"})
	{
		auto Linker = MakeRegistryFixture("/Multi/" + Name,
			{"/Multi/TargetA", "/Multi/TargetB"}, {});
		Linker.Exports.clear();
		Linker.Metadata.TopLevelAssets.clear();
		auto Add = [&](std::string_view AssetName, std::string_view Destination) {
			Package::FPackageIndex Export;
			EXPECT_TRUE(Package::FPackageIndex::TryExport(
				static_cast<uint32>(Linker.Exports.size()), Export));
			FTopLevelAssetPath AssetPath;
			EXPECT_TRUE(FTopLevelAssetPath::TryCreate(Linker.Metadata.PackagePath,
				AssetName, AssetPath));
			const std::string ClassName = Destination.empty()
				? "Durin::DObject" : "Durin::DAssetRedirector";
			Linker.Exports.push_back({.ObjectName = std::string(AssetName), .ClassName = ClassName});
			Linker.Metadata.TopLevelAssets.push_back({.Export = Export,
				.AssetPath = AssetPath, .AssetClassName = ClassName,
				.RedirectDestination = Destination.empty() ? FSoftObjectPath{} : ObjectPath(Destination)});
		};
		Add("MAlias", "/Multi/TargetA.RegistryFixture");
		Add("NAlias", "/Multi/TargetB.RegistryFixture");
		if (Name != "Aliases") Add(Name == "MixedFirst" ? "AOrdinary" : "ZOrdinary", {});
		Save(Linker, Name);
	}
	const auto Cold = RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation);
	ASSERT_TRUE(Cold) << (Cold.Errors.empty() ? "" : FormatAssetRegistryError(Cold.Errors.front()));
	EXPECT_EQ(Cold.CatalogStats.Redirectors, 6u);
	const auto ColdPublication = CaptureAssetRegistryPublication();
	const std::array Targets{Path("/Multi/TargetA"), Path("/Multi/TargetB")};
	const auto ColdEdges = CaptureAssetReferencers(Targets, EAssetReferencerRecords::None).Incoming;
	for (const std::string Name : {"Aliases", "MixedFirst", "MixedLast"})
	{
		const auto Source = Path("/Multi/" + Name);
		const auto Data = FindPackageExact(Source);
		ASSERT_TRUE(Data);
		const auto Alias = FindAssetExact(ObjectPath("/Multi/" + Name + ".MAlias").GetAssetPath());
		ASSERT_TRUE(Alias);
		EXPECT_TRUE(Alias->IsRedirector());
		ASSERT_TRUE(Alias.Package);
		EXPECT_EQ(Alias.Package->PackagePath, Source);
		const auto First = ResolveAssetObjectPath(ObjectPath("/Multi/" + Name + ".MAlias"));
		ASSERT_TRUE(First);
		EXPECT_EQ(First.FinalPath, ObjectPath("/Multi/TargetA.RegistryFixture"));
		const auto Second = ResolveAssetObjectPath(ObjectPath("/Multi/" + Name + ".NAlias"));
		ASSERT_TRUE(Second);
		EXPECT_EQ(Second.FinalPath, ObjectPath("/Multi/TargetB.RegistryFixture"));
		for (const auto& Target : Targets)
		{
			const auto& Edges = ColdEdges.at(Target);
			EXPECT_TRUE(std::ranges::any_of(Edges, [&](const auto& Edge) {
				return Edge.SourcePackage == Source && Edge.Kind == EAssetReferenceKind::Redirect;
			}));
			EXPECT_EQ(std::ranges::any_of(Edges, [&](const auto& Edge) {
				return Edge.SourcePackage == Source && Edge.Kind == EAssetReferenceKind::HardObject;
			}), Name != "Aliases");
		}
	}
	const auto Incoming = GetAssetReferencers(Path("/Multi/TargetB"));
	EXPECT_EQ(std::ranges::count(Incoming, EAssetReferenceKind::Redirect, &FAssetPackageReferenceEdge::Kind), 3);
	const auto Warm = RefreshAssetRegistry();
	ASSERT_TRUE(Warm);
	EXPECT_EQ(Warm.CatalogStats.Reused, 5u);
	EXPECT_EQ(CaptureAssetRegistryPublication().Assets, ColdPublication.Assets);
	EXPECT_EQ(CaptureAssetReferencers(Targets, EAssetReferencerRecords::None).Incoming, ColdEdges);
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	EXPECT_EQ(CaptureAssetReferencers(Targets, EAssetReferencerRecords::None).Incoming, ColdEdges);

	FPackageData Reordered = *FindPackageExact(Path("/Multi/MixedFirst"));
	std::ranges::reverse(Reordered.TopLevelAssets);
	FAssetRegistryDelta Delta{.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {Reordered}};
	const auto Published = PublishAssetRegistryDelta(std::move(Delta));
	ASSERT_TRUE(Published) << FormatAssetRegistryError(Published);
	EXPECT_EQ(CaptureAssetReferencers(Targets, EAssetReferencerRecords::None).Incoming, ColdEdges);
	const uint64 Revision = GetAssetCatalogRevision();
	Reordered.TopLevelAssets.back().AssetClassName = "Durin::DAssetRedirector";
	const auto Rejected = PublishAssetRegistryDelta({.ExpectedRevision = Revision, .Replaces = {Reordered}});
	EXPECT_FALSE(Rejected);
	EXPECT_EQ(GetAssetCatalogRevision(), Revision);

	const auto BeforeDelta = CaptureAssetRegistryPublication();
	FPackageData Changed = BeforeDelta.Assets.at(Path("/Multi/TargetA"));
	Changed.SoftDependencies = {Path("/Multi/TargetB")};
	Changed.FileSize += 1;
	const std::vector<FPackagePath> Fenced{Changed.PackagePath, Path("/Multi/Aliases")};
	FenceAssetRegistryProjection(Fenced);
	FPackageData Invalid = Changed;
	Invalid.ObjectCount = 0;
	EXPECT_FALSE(PublishAssetRegistryDelta({.ExpectedRevision = Revision,
		.Replaces = {Changed, Invalid}}));
	EXPECT_EQ(CaptureAssetRegistryPublication().Assets, BeforeDelta.Assets);
	EXPECT_TRUE(IsAssetRegistryProjectionFenced(Changed.PackagePath));
	EXPECT_FALSE(PublishAssetRegistryDelta({.ExpectedRevision = Revision,
		.Replaces = {Invalid}, .Removes = {Path("/Multi/Aliases")}}));
	EXPECT_EQ(CaptureAssetReferencers(Targets, EAssetReferencerRecords::None).Incoming, ColdEdges);
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = Revision,
		.Replaces = {Changed}, .Removes = {Path("/Multi/Aliases")},
		.ReferenceInvalidations = Fenced}));
	EXPECT_EQ(GetAssetCatalogRevision(), Revision + 1);
	for (const auto& PackagePath : Fenced)
		EXPECT_FALSE(IsAssetRegistryProjectionFenced(PackagePath));
	const auto AfterDelta = CaptureAssetRegistryPublication();
	EXPECT_FALSE(AfterDelta.Assets.contains(Path("/Multi/Aliases")));
	auto ExpectedEdges = ColdEdges;
	for (auto& [Target, Edges] : ExpectedEdges)
		std::erase_if(Edges, [&](const auto& Edge) { return Edge.SourcePackage == Path("/Multi/Aliases"); });
	ExpectedEdges.at(Targets[1]).push_back({Changed.PackagePath, EAssetReferenceKind::SoftObject, Targets[1]});
	EXPECT_EQ(CaptureAssetReferencers(Targets, EAssetReferencerRecords::None).Incoming, ExpectedEdges);
	// Republishing the same package metadata leaves the revision unchanged.
	ASSERT_TRUE(PublishAssetRegistryPublication(AfterDelta));
	EXPECT_EQ(GetAssetCatalogRevision(), Revision + 1);
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = Revision + 1, .Replaces = {Changed}}));
	EXPECT_EQ(GetAssetCatalogRevision(), Revision + 1);
	EXPECT_FALSE(PublishAssetRegistryDelta({.ExpectedRevision = Revision, .Replaces = {Changed}}));
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = Revision + 1,
		.Adds = {BeforeDelta.Assets.at(Path("/Multi/Aliases"))}}));
	ASSERT_TRUE(PublishAssetRegistryPublication(CaptureAssetRegistryPublication()));
}

TEST(FPackageRegistryContractTests, ProjectionFenceBlocksEveryRedirectHop)
{
	const auto WorkRoot = Durin::Testing::GetTestWorkDirectory() / "ProjectionFences";
	Durin::Testing::RemoveTestWorkDirectory(WorkRoot);
	std::filesystem::create_directories(WorkRoot / "Content");
	Durin::Testing::FScopedMountRegistryFixture Mounts;
	Durin::Testing::RegisterMountPointForTests("/Fences/",
		(WorkRoot / "Content").generic_string() + "/");
	Durin::FPaths::SetDerivedDataCacheDir((WorkRoot / "Cache").generic_string());
	auto ObjectPath = [](std::string_view Name) {
		FSoftObjectPath Result;
		EXPECT_TRUE(FSoftObjectPath::TryCreate(
			std::string(Name) + ".RegistryFixture", Result));
		return Result;
	};
	const std::string Names[] = {"/Fences/Source", "/Fences/Middle", "/Fences/Target"};
	for (size_t Index = 0; Index < 3; ++Index)
	{
		auto Linker = MakeRegistryFixture(Names[Index], {}, {});
		const bool bRedirect = Index < 2;
		const std::string ClassName = bRedirect ? "Durin::DAssetRedirector" : "Durin::DObject";
		Linker.Exports.front().ClassName = ClassName;
		Linker.Metadata.TopLevelAssets.front().AssetClassName = ClassName;
		if (bRedirect)
		{
			Linker.Metadata.HardPackageDependencies.push_back(Path(Names[Index + 1]));
			Linker.Metadata.TopLevelAssets.front().RedirectDestination = ObjectPath(Names[Index + 1]);
		}
		FByteBuffer Main, Bulk;
		ASSERT_TRUE(Package::WritePackage(Linker, Main, Bulk));
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(Main,
			WorkRoot / "Content" / (std::filesystem::path(Names[Index]).filename().string() + ".dasset")));
	}
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	const auto Snapshot = CaptureAssetCatalogSnapshot();
	ASSERT_TRUE(ResolveAssetObjectPath(ObjectPath(Names[0])));
	for (size_t Index = 0; Index < 3; ++Index)
	{
		const FPackagePath Fenced[] = {Path(Names[Index])};
		FenceAssetRegistryProjection(Fenced);
		const auto Exact = ResolveAssetObjectPath(ObjectPath(Names[0]));
		EXPECT_EQ(Exact.State, EAssetPathResolveState::ProjectionPending);
		EXPECT_EQ(Exact.FinalPath, ObjectPath(Names[Index]));
		EXPECT_EQ(Exact.RedirectChain.size(), Index);
		EXPECT_FALSE(Exact.FinalPackageData.has_value());
		const auto PackageResult = ResolvePackagePath(Path(Names[0]));
		EXPECT_EQ(PackageResult.State, EAssetPathResolveState::ProjectionPending);
		EXPECT_EQ(PackageResult.FinalPath, Fenced[0]);
		EXPECT_EQ(Snapshot.ResolvePackagePath(Path(Names[0])).State,
			EAssetPathResolveState::Resolved);
		EXPECT_TRUE(CaptureAssetCatalogSnapshot().ResolveAssetObjectPath(ObjectPath(Names[0])));
		const auto Admission = ValidateAssetRegistryParticipants(Snapshot, Fenced);
		EXPECT_EQ(Admission.State, EAssetRegistryAdmissionState::ProjectionPending);
		EXPECT_EQ(Admission.FailedParticipant, Fenced[0]);
		EXPECT_EQ(ResolveAssetObjectPath(ObjectPath(Names[Index])).State,
			EAssetPathResolveState::ProjectionPending);
		ClearAssetRegistryProjectionFence(Fenced);
		EXPECT_TRUE(ResolvePackagePath(Path(Names[0])));
		EXPECT_TRUE(ResolveAssetObjectPath(ObjectPath(Names[0])));
	}
	const FPackagePath Participants[] = {Path(Names[0]), Path(Names[1]), Path(Names[2])};
	EXPECT_TRUE(ValidateAssetRegistryParticipants(Snapshot, Participants));
	auto Unrelated = Snapshot.Assets.at(Path(Names[2]));
	Unrelated.PackagePath = Path("/Fences/Unrelated");
	Unrelated.TopLevelAssets.front().AssetPath = ObjectPath("/Fences/Unrelated").GetAssetPath();
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Adds = {Unrelated}}));
	EXPECT_NE(Snapshot.Revision, GetAssetCatalogRevision());
	EXPECT_TRUE(ValidateAssetRegistryParticipants(Snapshot, Participants));
	auto Changed = Snapshot.Assets.at(Path(Names[1]));
	Changed.PhysicalPath = (WorkRoot / "Content/Changed.dmap").generic_string();
	EXPECT_FALSE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {Changed}}));
	Changed.PhysicalPath = (WorkRoot / "Content/Changed.dasset").generic_string();
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Replaces = {Changed}}));
	EXPECT_EQ(ValidateAssetRegistryParticipants(Snapshot, Participants).State,
		EAssetRegistryAdmissionState::ParticipantChanged);
	EXPECT_TRUE(Snapshot.ResolvePackagePath(Path(Names[0])));
	ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(), .Removes = {Path(Names[1])}}));
	EXPECT_EQ(ValidateAssetRegistryParticipants(Snapshot, Participants).State,
		EAssetRegistryAdmissionState::NotFound);
	EXPECT_TRUE(Snapshot.ResolveAssetObjectPath(ObjectPath(Names[0])));
}

TEST(FPackageRegistryContractTests, SingleAssetPackageWithInvalidAssetPathReturnsNotFound)
{
	Durin::Testing::FScopedMountRegistryFixture Mounts;
	Durin::Testing::RegisterMountPointForTests("/Owned/", ".");
	const auto PackagePath = Path("/Owned/InvalidAsset");
	ASSERT_TRUE(PackagePath.IsValid());
	const FSoftObjectPath PackageOnly(PackagePath);
	const auto& InvalidAssetPath = PackageOnly.GetAssetPath();
	ASSERT_FALSE(InvalidAssetPath.IsValid());

	FAssetCatalogSnapshot Snapshot;
	Snapshot.Revision = 123;
	Snapshot.Assets.emplace(PackagePath, FPackageData{
		.PackagePath = PackagePath,
		.TopLevelAssets = {{.AssetPath = InvalidAssetPath, .AssetClassName = "Example::RegistryAsset"}},
		.ObjectCount = 1});

	const auto Result = Snapshot.ResolvePackagePath(PackagePath);

	EXPECT_FALSE(Result);
	EXPECT_EQ(Result.State, EAssetPathResolveState::NotFound);
	EXPECT_FALSE(Result.FinalPackageData.has_value());
}

TEST(FPackageRegistryContractTests, OwnedQueriesResolveUnloadedTypesAndExactRedirectSuffixes)
{
	Durin::Testing::FScopedMountRegistryFixture Mounts;
	Durin::Testing::RegisterMountPointForTests("/Owned/", ".");
	auto Object = [](std::string_view Value) {
		FSoftObjectPath Result;
		EXPECT_TRUE(FSoftObjectPath::TryCreate(Value, Result));
		return Result;
	};
	FAssetCatalogSnapshot Snapshot;
	Snapshot.Revision = 123;
	auto Add = [&](std::string_view Name, std::string Class, FSoftObjectPath Destination = {}) {
		const auto Asset = Object(std::string(Name) + ".Asset");
		FPackageData Data;
		Data.PackagePath = Asset.GetPackagePath();
		Data.ObjectCount = 1;
		Data.TopLevelAssets.push_back({Asset.GetAssetPath(), std::move(Class), Destination});
		Snapshot.Assets.emplace(Data.PackagePath, std::move(Data));
	};
	Add("/Owned/Source", "Durin::DAssetRedirector", Object("/Owned/Middle.Asset"));
	Add("/Owned/Middle", "Durin::DAssetRedirector", Object("/Owned/Target.Asset:Parent"));
	Add("/Owned/Target", "NotLoaded::AssetType");
	const auto Input = Object("/Owned/Source.Asset:Child");
	const auto Expected = Object("/Owned/Target.Asset:Parent.Child");
	const auto Resolution = Snapshot.ResolveAssetObjectPath(Input);
	ASSERT_TRUE(Resolution);
	EXPECT_EQ(Resolution.FinalPath, Expected);
	EXPECT_EQ(Resolution.RedirectChain.size(), 2u);
	EXPECT_EQ(Resolution.CatalogRevision, 123u);
	EXPECT_EQ(Resolution.FinalAssetData->AssetClassName, "NotLoaded::AssetType");
	EXPECT_TRUE(Snapshot.ResolvePackagePath(Path("/Owned/Source")));
	EXPECT_EQ(Snapshot.ResolveAssetObjectPath(Input, {.MaximumRedirectDepth = 1}).State,
		EAssetPathResolveState::RedirectDepthExceeded);
	const FPackagePath Fenced[] = {Path("/Owned/Middle")};
	FenceAssetRegistryProjection(Fenced);
	EXPECT_EQ(Snapshot.ResolveAssetObjectPath(Input).FinalPath, Expected);
	ClearAssetRegistryProjectionFence(Fenced);
	EXPECT_EQ(Snapshot.ResolveAssetObjectPath(Input).FinalPath, Expected);

	auto Changed = Snapshot;
	Changed.Assets.erase(Path("/Owned/Target"));
	EXPECT_EQ(Changed.ResolveAssetObjectPath(Input).State, EAssetPathResolveState::MissingRedirectTarget);
	EXPECT_EQ(Snapshot.ResolveAssetObjectPath(Input).FinalPath, Expected);
	Changed = Snapshot;
	Changed.Assets.at(Path("/Owned/Middle")).TopLevelAssets.front().RedirectDestination =
		Object("/Owned/Source.Asset");
	EXPECT_EQ(Changed.ResolveAssetObjectPath(Input).State, EAssetPathResolveState::RedirectCycle);
	Changed.Assets.at(Path("/Owned/Middle")).TopLevelAssets.front().RedirectDestination = {};
	EXPECT_EQ(Changed.ResolveAssetObjectPath(Input).State, EAssetPathResolveState::CorruptRedirector);
}

TEST(FPackageRegistryContractTests, AssetsSavedUpdatesCurrentRecordsAndPreservesUnrelatedReferences)
{
	const auto Root = Testing::CreateTestFixtureDirectory("AssetsSaved");
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/Saved/", Root.generic_string() + "/");
	FPaths::SetDerivedDataCacheDir((Root / "Cache").generic_string());
	FByteBuffer Main, Bulk;
	ASSERT_TRUE(Package::WritePackage(MakeRegistryFixture("/Saved/Original", {}, {}), Main, Bulk));
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Main, Root / "Original.dasset"));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	auto Expected = CaptureAssetRegistryPublication();
	auto Changed = Expected.Assets.at(Path("/Saved/Original"));
	Changed.FileSize += 1;
	Changed.SoftDependencies = {Path("/Saved/Target")};
	const std::vector<FAssetPackageReferenceEdge> ExpectedEdges{
		{Changed.PackagePath, EAssetReferenceKind::SoftObject, Changed.SoftDependencies.front()}};
	AssetsSaved({});
	EXPECT_EQ(GetAssetCatalogRevision(), Expected.ExpectedRevision);
	auto Invalid = Changed;
	Invalid.TopLevelAssets.clear();
	EXPECT_FALSE(PublishAssetRegistryDelta({.ExpectedRevision = Expected.ExpectedRevision, .Replaces = {Invalid}}));
	EXPECT_EQ(CaptureAssetRegistryPublication().Assets, Expected.Assets);
	int Notifications = 0;
	const auto Handle = OnAssetCatalogChanged().AddLambda([&](const FContentChangeBatch& Batch) {
		++Notifications;
		EXPECT_EQ(Batch.Changes.size(), 1u);
		auto Current = FindPackageExact(Changed.PackagePath);
		ASSERT_TRUE(Current);
		EXPECT_EQ(Current->FileSize, Changed.FileSize);
		EXPECT_EQ(GetAssetReferencers(Changed.SoftDependencies.front()), ExpectedEdges);
	});
	AssetsSaved({Changed});
	const auto UpdatedRevision = GetAssetCatalogRevision();
	AssetsSaved({Changed});
	OnAssetCatalogChanged().Remove(Handle);
	EXPECT_EQ(Notifications, 1);
	EXPECT_EQ(GetAssetCatalogRevision(), UpdatedRevision);
	EXPECT_FALSE(PublishAssetRegistryDelta({.ExpectedRevision = Expected.ExpectedRevision, .Replaces = {Changed}}));
	EXPECT_EQ(GetAssetReferencers(Changed.SoftDependencies.front()), ExpectedEdges);
	auto Added = Changed; Added.PackagePath = Path("/Saved/Added");
	FTopLevelAssetPath AssetPath;
	ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Added.PackagePath, "RegistryFixture", AssetPath));
	Added.TopLevelAssets.front().AssetPath = AssetPath;
	AssetsSaved({Added});
	EXPECT_TRUE(FindPackageExact(Added.PackagePath));
}
