#include "NativeTaskEnvironment.h"
#include <gtest/gtest.h>
#include "NativePackageUnloadTestSupport.h"

#include "AssetMaintenance/CanonicalResave.h"
#include "AssetMaintenance/CompatibilityAudit.h"
#include "Asset/Load.h"
#include "Engine/Level.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/PackageFormat.h"
#include "DObject/StrongObjectPtr.h"
#include "Hash/XxHash.h"
#include "Json/Json.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"
#include "Misc/MountPathTestSupport.h"

#include "NativeTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "AssetRegistry/Publication.h"
#include "AssetRegistry/References.h"
#include "AssetRegistry/Catalog.h"
#include "DObject/DObjectGlobals.h"
#include "Texture/Texture2D.h"
#include "Asset/PackageSerialization.h"
#include "Misc/FileTime.h"

namespace
{
	namespace Package = Durin::ObjectPackage;

	auto MakePath(std::string_view Value) -> Durin::FPackagePath
	{
		Durin::FPackagePath Path;
		EXPECT_TRUE(Durin::FPackagePath::TryCreate(Value, Path));
		return Path;
	}

	auto MakeProbeResult(const Durin::FAssetPackageCompatibilityProbeInput& Input)
		-> Durin::FAssetPackageCompatibilityProbeResult
	{
		return {.Record = Durin::FAssetPackageCompatibilityRecord{
			.PackagePath = Input.PackagePath,
			.PhysicalPath = Input.PhysicalPath,
			.Inspection = Durin::EAssetCompatibilityInspection::Ready,
			.Compatibility = Durin::EAssetPackageCompatibility::Compatible}};
	}

	class FAssetMaintenanceContractTests : public Durin::Testing::FTaskTest
	{
	protected:
		void SetUp() override
		{
			const std::array Definitions{Durin::FMountPoint{
				.VirtualRoot = "/Maintenance/",
				.Owner = Durin::EMountOwner::Test,
				.Root = Durin::Testing::GetTestWorkDirectory(),
				.bAutoScan = false, .bContentWritable = true}};
			Mounts = std::make_unique<Durin::Testing::FScopedMountRegistryFixture>(Definitions);
			ASSERT_TRUE(Mounts->IsValid()) << Mounts->GetError();
		}

		std::unique_ptr<Durin::Testing::FScopedMountRegistryFixture> Mounts;
	};
}

TEST_F(FAssetMaintenanceContractTests, BatchAuditSortsInputsAndStreamsDeterministicProgress)
{
	const std::array Inputs{
		Durin::FAssetPackageCompatibilityProbeInput{
			.PackagePath = MakePath("/Maintenance/B"), .PhysicalPath = "B.dasset"},
		Durin::FAssetPackageCompatibilityProbeInput{
			.PackagePath = MakePath("/Maintenance/A"), .PhysicalPath = "A.dasset"}};
	std::vector<std::string> Published;
	std::vector<uint64> Progress;
	const auto Result = Durin::RunAssetCompatibilityAudit(
		Inputs, {}, {},
		[&](const Durin::FAssetPackageCompatibilityRecord& Record,
			uint64 Completed, uint64 Total) {
			Published.push_back(Record.PackagePath.ToString());
			Progress.push_back(Completed);
			EXPECT_EQ(Total, Inputs.size());
		},
		[](const auto& Input, const auto&, const auto&) {
			return MakeProbeResult(Input);
		});

	EXPECT_EQ(Result.Status, Durin::EAssetCompatibilityAuditStatus::Completed);
	ASSERT_EQ(Result.Records.size(), 2u);
	EXPECT_EQ(Result.Records[0].PackagePath.ToString(), "/Maintenance/A");
	EXPECT_EQ(Result.Records[1].PackagePath.ToString(), "/Maintenance/B");
	EXPECT_EQ(Published, (std::vector<std::string>{"/Maintenance/A", "/Maintenance/B"}));
	EXPECT_EQ(Progress, (std::vector<uint64>{1, 2}));
}

TEST_F(FAssetMaintenanceContractTests, BatchAuditCancelsBeforeAdmittingTheNextPackage)
{
	const std::array Inputs{
		Durin::FAssetPackageCompatibilityProbeInput{
			.PackagePath = MakePath("/Maintenance/A"), .PhysicalPath = "A.dasset"},
		Durin::FAssetPackageCompatibilityProbeInput{
			.PackagePath = MakePath("/Maintenance/B"), .PhysicalPath = "B.dasset"}};
	uint32 CancellationChecks = 0;
	const auto Result = Durin::RunAssetCompatibilityAudit(
		Inputs, {}, [&] { return ++CancellationChecks > 1; }, {},
		[](const auto& Input, const auto&, const auto&) {
			return MakeProbeResult(Input);
		});

	EXPECT_EQ(Result.Status, Durin::EAssetCompatibilityAuditStatus::Cancelled);
	ASSERT_EQ(Result.Records.size(), 1u);
	EXPECT_EQ(Result.Records.front().PackagePath.ToString(), "/Maintenance/A");
}

TEST_F(FAssetMaintenanceContractTests, CompatibilityReportKeepsStableSchemaAndPathOrder)
{
	const std::array Records{
		Durin::FAssetPackageCompatibilityRecord{
			.PackagePath = MakePath("/Maintenance/B"), .PhysicalPath = "B.dasset",
			.Inspection = Durin::EAssetCompatibilityInspection::Ready,
			.Compatibility = Durin::EAssetPackageCompatibility::Compatible},
		Durin::FAssetPackageCompatibilityRecord{
			.PackagePath = MakePath("/Maintenance/A"), .PhysicalPath = "A.dasset",
			.Inspection = Durin::EAssetCompatibilityInspection::Ready,
			.Compatibility = Durin::EAssetPackageCompatibility::Incompatible}};
	const std::string Report = Durin::SerializeAssetCompatibilityReport(Records);

	Durin::FJsonDocument Document;
	ASSERT_TRUE(Document.Parse(Report));
	const Durin::FJsonNodeView Root = Document.GetRootView();
	EXPECT_EQ(Root.GetView("schemaVersion").GetUInt(), 3u);
	const Durin::FJsonNodeView Packages = Root.GetView("packages");
	ASSERT_EQ(Packages.Num(), 2u);
	EXPECT_EQ(Packages.GetView(0).GetView("packagePath").GetString(), "/Maintenance/A");
	EXPECT_EQ(Packages.GetView(1).GetView("packagePath").GetString(), "/Maintenance/B");
}

TEST_F(FAssetMaintenanceContractTests, CoreJsonSerializationPreservesControlCharacters)
{
	const std::string ControlCharacters = std::string("before\b\f") + '\x01' + "after";
	Durin::FAssetPackageCompatibilityRecord CompatibilityRecord{
		.PackagePath = MakePath("/Maintenance/Compatibility"),
		.PhysicalPath = ControlCharacters};
	CompatibilityRecord.Findings.push_back({.Diagnostic = ControlCharacters});

	Durin::FJsonDocument CompatibilityDocument;
	ASSERT_TRUE(CompatibilityDocument.Parse(
		Durin::SerializeAssetCompatibilityReport(
			std::array{CompatibilityRecord})));
	const Durin::FJsonNodeView CompatibilityPackage =
		CompatibilityDocument.GetRootView().GetView("packages").GetView(0);
	EXPECT_EQ(CompatibilityPackage.GetView("physicalPath").GetString(), ControlCharacters);
	EXPECT_EQ(CompatibilityPackage.GetView("findings").GetView(0)
		.GetView("diagnostic").GetString(), ControlCharacters);

	Durin::FAssetCanonicalResaveApplyResult ApplyResult;
	ApplyResult.Diagnostic = ControlCharacters;
	ApplyResult.Plan.Packages.push_back({
		.PackagePath = MakePath("/Maintenance/Canonical"),
		.PhysicalPath = ControlCharacters,
		.Diagnostics = {ControlCharacters}});
	Durin::FJsonDocument CanonicalDocument;
	ASSERT_TRUE(CanonicalDocument.Parse(
		Durin::SerializeAssetCanonicalResaveApplyReport(ApplyResult)));
	const Durin::FJsonNodeView CanonicalRoot = CanonicalDocument.GetRootView();
	EXPECT_EQ(CanonicalRoot.GetView("diagnostic").GetString(), ControlCharacters);
	const Durin::FJsonNodeView CanonicalPackage =
		CanonicalRoot.GetView("packages").GetView(0);
	EXPECT_EQ(CanonicalPackage.GetView("physicalPath").GetString(), ControlCharacters);
	EXPECT_EQ(CanonicalPackage.GetView("diagnostics").GetView(0).GetString(),
		ControlCharacters);
}

TEST_F(FAssetMaintenanceContractTests, RecompressionSelectsCurrentPackagesAndHonorsCancellation)
{
	using namespace Durin;
	const auto Path = MakePath("/Maintenance/Current");
	FAssetPackageCompatibilityRecord Record{
		.PackagePath = Path,
		.TopLevelAssets = {{Testing::MakePackageLeafTopLevelAssetPathForTests(Path), "Durin::DTexture2D", {}}},
		.Inspection = EAssetCompatibilityInspection::Ready,
		.Compatibility = EAssetPackageCompatibility::Compatible};
	const std::array Records{Record};
	const auto Ordinary = PlanAssetCanonicalResaves(Records, {.bWholeProject = true});
	ASSERT_EQ(Ordinary.Packages.size(), 1u);
	EXPECT_EQ(Ordinary.Packages[0].Status, EAssetCanonicalResavePackageStatus::Skipped);
	const auto Plan = PlanAssetCanonicalResaves(Records,
		{.bWholeProject = true, .bRecompressTextureSources = true});
	EXPECT_EQ(Plan.Packages[0].Status, EAssetCanonicalResavePackageStatus::Ready);
	const auto Cancelled = ApplyAssetCanonicalResaves(Plan, {}, {}, [] { return true; });
	EXPECT_EQ(Cancelled.Status, EAssetCanonicalResaveApplyStatus::Cancelled);
	EXPECT_TRUE(Cancelled.ChangedPaths.empty());
}

static auto InitializeBulkTexture(Durin::DTexture2D* Texture, Durin::FTextureSource& Source) -> void
{
	using namespace Durin;
	Image::FImage Image;
	auto ImageResult1 = Image::FImage::TryCreate({.Width = 1024, .Height = 1024,
		.Format = Image::ERawImageFormat::RGBA8}, FByteBuffer(1024 * 1024 * 4, std::byte{17}));
	ASSERT_TRUE(ImageResult1);
	Image = std::move(*ImageResult1);
	ASSERT_TRUE(Source.Init2D(Image.GetView(), 4, 0, ETextureSourceCompression::Raw));
	Texture->SetSource(Source);
	auto Platform = std::make_unique<FTexturePlatformData>();
	Platform->PixelFormat = EPixelFormat::RGBA8_UNORM;
	Platform->Mips.push_back({.Pixels = FSharedByteBuffer::Take(FByteBuffer(4, std::byte{17})),
		.Width = 1, .Height = 1, .RowPitch = 4});
	Texture->SetPlatformData(std::move(Platform));
}

static auto MakeRecompressionPlan(const Durin::FPackageData& Entry, Durin::FByteView Before)
{
	using namespace Durin;
	const FAssetPackageCompatibilityRecord Record{
		.PackagePath = Entry.PackagePath, .PhysicalPath = Entry.PhysicalPath,
		.Fingerprint = {.FileSize = Before.size(),
			.LastWriteTimeTicks = FileTime::ToStableTicks(std::filesystem::last_write_time(Entry.PhysicalPath)),
			.ContentHash = FXxHash128::HashBuffer(Before)},
		.TopLevelAssets = Entry.TopLevelAssets,
		.Inspection = EAssetCompatibilityInspection::Ready,
		.Compatibility = EAssetPackageCompatibility::Compatible};
	return PlanAssetCanonicalResaves(std::array{Record},
		{.bWholeProject = true, .bRecompressTextureSources = true});
}

TEST_F(FAssetMaintenanceContractTests, FailedVerificationPreservesCallbackEditsAndFencesOnlyFailedRestores)
{
	using namespace Durin;
	const auto Other = MakePath("/Maintenance/Other");
	DTexture2D* Unrelated = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Other, Unrelated));
	FTextureSource Source;
	ASSERT_NO_FATAL_FAILURE(InitializeBulkTexture(Unrelated, Source));
	ASSERT_TRUE(SavePackageDetailed(Unrelated->GetPackage()));
	for (const bool bFailRestore : {false, true})
	{
		const auto Path = MakePath(bFailRestore ? "/Maintenance/Broken" : "/Maintenance/Restored");
		DTexture2D* Texture = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Texture));
		FTextureSource TextureSource;
		ASSERT_NO_FATAL_FAILURE(InitializeBulkTexture(Texture, TextureSource));
		auto Saved = SavePackageDetailed(Texture->GetPackage());
		ASSERT_TRUE(Saved) << (Saved.Error ? Saved.Error->ToString() : std::string{});
		const auto Entry = FindPackageExact(Path);
		ASSERT_TRUE(Entry);
		FByteBuffer Before;
		auto BeforeRead = FFileHelper::LoadFileToArray(Entry->PhysicalPath);
		ASSERT_TRUE(BeforeRead) << BeforeRead.error().GetMessage();
		Before = std::move(*BeforeRead);
		std::filesystem::path BulkPath = Entry->PhysicalPath;
		BulkPath.replace_extension(".dbulk");
		const auto Handle = OnPackageSaved().AddLambda([&](DPackage& Package) {
			if (&Package != Texture->GetPackage()) return;
			auto Changed = *FindPackageExact(Other);
			Changed.SoftDependencies = {Path};
			auto Target = *FindPackageExact(Path);
			Target.SoftDependencies = {Other};
			ASSERT_TRUE(PublishAssetRegistryDelta({.ExpectedRevision = GetAssetCatalogRevision(),
				.Replaces = {Changed, Target}}));
			ASSERT_TRUE(std::filesystem::remove(Entry->PhysicalPath));
			if (bFailRestore) ASSERT_TRUE(std::filesystem::create_directory(Entry->PhysicalPath));
		});
		const auto Result = ApplyAssetCanonicalResaves(MakeRecompressionPlan(*Entry, Before), {});
		OnPackageSaved().Remove(Handle);
		EXPECT_EQ(Result.Status, bFailRestore ? EAssetCanonicalResaveApplyStatus::RecoveryRequired
			: EAssetCanonicalResaveApplyStatus::Failed) << ::testing::PrintToString(Result.Plan.Packages.front().Diagnostics);
		EXPECT_EQ(IsAssetRegistryProjectionFenced(Path), bFailRestore);
		EXPECT_FALSE(IsAssetRegistryProjectionFenced(Other));
		EXPECT_EQ(GetAssetReferencers(Path).size(), 1u);
		if (bFailRestore)
		{
			ClearAssetRegistryProjectionFence(std::array{Path});
			EXPECT_TRUE(std::filesystem::remove(Entry->PhysicalPath));
		}
		else
		{
			EXPECT_EQ(FindPackageExact(Path).Data, Entry.Data);
			EXPECT_TRUE(GetAssetReferencers(Other).empty());
			EXPECT_TRUE(std::filesystem::is_regular_file(BulkPath));
			EXPECT_EQ(FFileHelper::LoadFileToArray(Entry->PhysicalPath).value(), Before);
		}
	}
}

TEST_F(FAssetMaintenanceContractTests, RecompressionPreviewLeavesSourceUnchangedAndApplyIsIdempotent)
{
	using namespace Durin;
	const auto Path = MakePath("/Maintenance/TextureStorage");
	DTexture2D* Texture = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Texture));
	FTextureSource TextureSource;
	ASSERT_NO_FATAL_FAILURE(InitializeBulkTexture(Texture, TextureSource));
	auto Saved = SavePackageDetailed(Texture->GetPackage());
	ASSERT_TRUE(Saved) << (Saved.Error ? Saved.Error->ToString() : std::string{});
	const auto Entry = FindPackageExact(Path);
	ASSERT_TRUE(Entry);
	FByteBuffer Before;
	auto BeforeRead = FFileHelper::LoadFileToArray(Entry->PhysicalPath);
	ASSERT_TRUE(BeforeRead) << BeforeRead.error().GetMessage();
	Before = std::move(*BeforeRead);
	std::filesystem::path BulkPath = Entry->PhysicalPath;
	BulkPath.replace_extension(".dbulk");
	const auto Preview = ApplyAssetCanonicalResaves(MakeRecompressionPlan(*Entry, Before), {}, {.bPreview = true});
	ASSERT_EQ(Preview.Status, EAssetCanonicalResaveApplyStatus::Succeeded) << Preview.Diagnostic;
	ASSERT_EQ(Preview.Plan.Packages[0].TextureSources.size(), 1u);
	EXPECT_TRUE(Preview.Plan.Packages[0].TextureSources[0].bChanged);
	EXPECT_EQ(Texture->GetSource().GetCompression(), ETextureSourceCompression::Raw);
	EXPECT_EQ(Texture->GetSource().GetIdentity(), TextureSource.GetIdentity());
	EXPECT_EQ(Texture->GetSource().GetBulkData().GetInstanceId(), TextureSource.GetBulkData().GetInstanceId());
	EXPECT_TRUE(std::filesystem::is_regular_file(BulkPath));
	const auto Applied = ApplyAssetCanonicalResaves(MakeRecompressionPlan(*Entry, Before), {});
	ASSERT_EQ(Applied.Status, EAssetCanonicalResaveApplyStatus::Succeeded) << Applied.Diagnostic;
	EXPECT_EQ(Texture->GetSource().GetCompression(), ETextureSourceCompression::Zstd);
	EXPECT_FALSE(std::filesystem::exists(BulkPath));
	auto BeforeRead2 = FFileHelper::LoadFileToArray(Entry->PhysicalPath);
	ASSERT_TRUE(BeforeRead2) << BeforeRead2.error().GetMessage();
	Before = std::move(*BeforeRead2);
	const auto Repeated = ApplyAssetCanonicalResaves(MakeRecompressionPlan(*Entry, Before), {});
	ASSERT_EQ(Repeated.Status, EAssetCanonicalResaveApplyStatus::Succeeded);
	EXPECT_TRUE(Repeated.ChangedPaths.empty());
	FByteBuffer AfterRepeat;
	auto AfterRepeatRead = FFileHelper::LoadFileToArray(Entry->PhysicalPath);
	ASSERT_TRUE(AfterRepeatRead) << AfterRepeatRead.error().GetMessage();
	AfterRepeat = std::move(*AfterRepeatRead);
	EXPECT_EQ(AfterRepeat, Before);
	ASSERT_TRUE(UnloadPackage(Path));
}

TEST_F(FAssetMaintenanceContractTests, CanonicalResaveRestoresAndRetainsPartiallyResidentExports)
{
	using namespace Durin;
	const auto Path = MakePath("/Maintenance/PartialResidency");
	DTexture2D* Kept = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Kept));
	auto* Package = Kept->GetPackage();
	auto* Missing = NewObject<DTexture2D>(Package, "Missing", EObjectFlags::Public);
	ASSERT_NE(Missing, nullptr);
	const auto SourceImage = Image::FImage::TryCreate({.Width = 1, .Height = 1,
		.Format = Image::ERawImageFormat::RGBA8}, FByteBuffer(4, std::byte{17}));
	ASSERT_TRUE(SourceImage);
	for (auto* Texture : {Kept, Missing})
	{
		FTextureSource Source;
		ASSERT_TRUE(Source.Init2D(SourceImage->GetView(), 4, 0, ETextureSourceCompression::Raw));
		Texture->SetSource(std::move(Source));
		auto Platform = std::make_unique<FTexturePlatformData>();
		Platform->PixelFormat = EPixelFormat::RGBA8_UNORM;
		Platform->Mips.push_back({.Pixels = FSharedByteBuffer::Take(FByteBuffer(4, std::byte{17})),
			.Width = 1, .Height = 1, .RowPitch = 4});
		Texture->SetPlatformData(std::move(Platform));
	}
	ASSERT_TRUE(SavePackageDetailed(Package));
	ASSERT_EQ(Package->GetTopLevelAssets().size(), 2u);
	TStrongObjectPtr<DTexture2D> KeptOwner(Kept);
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_EQ(FindResidentPackage(Path), Package);
	ASSERT_FALSE(Package->IsFullyLoaded());
	ASSERT_EQ(Package->FindTopLevelAsset(FName("Missing")), nullptr);

	const auto Entry = FindPackageExact(Path);
	ASSERT_TRUE(Entry);
	const auto Before = FFileHelper::LoadFileToArray(Entry->PhysicalPath);
	ASSERT_TRUE(Before);
	const FAssetPackageCompatibilityRecord Record{
		.PackagePath = Path, .PhysicalPath = Entry->PhysicalPath,
		.Fingerprint = {.FileSize = Before->size(),
			.LastWriteTimeTicks = FileTime::ToStableTicks(std::filesystem::last_write_time(Entry->PhysicalPath)),
			.ContentHash = FXxHash128::HashBuffer(*Before)},
		.TopLevelAssets = Entry->TopLevelAssets,
		.Inspection = EAssetCompatibilityInspection::Ready,
		.Compatibility = EAssetPackageCompatibility::Compatible};
	auto Plan = PlanAssetCanonicalResaves(std::array{Record}, {.Packages = {Path}, .bAllowPlainResave = true});
	std::vector<FName> Prepared;
	const auto Result = ApplyAssetCanonicalResaves(std::move(Plan), {},
		{.PrepareLoadedAsset = [&](const FPackagePath&, DObject* Asset) -> std::expected<void, UnifiedError::FError> {
			CollectGarbage(EObjectFlags::Standalone);
			EXPECT_TRUE(Package->IsFullyLoaded());
			EXPECT_NE(Package->FindTopLevelAsset(FName("Missing")), nullptr);
			Prepared.push_back(Asset->GetFName());
			return {};
		}});
	ASSERT_EQ(Result.Status, EAssetCanonicalResaveApplyStatus::Succeeded) << Result.Diagnostic;
	ASSERT_EQ(Result.Plan.Packages.size(), 1u);
	EXPECT_EQ(Result.Plan.Packages[0].Status, EAssetCanonicalResavePackageStatus::Resaved);
	EXPECT_EQ(Prepared.size(), 2u);
	EXPECT_TRUE(std::ranges::contains(Prepared, FName("Missing")));
	EXPECT_TRUE(std::ranges::contains(Prepared, Kept->GetFName()));
	EXPECT_EQ(Package->FindTopLevelAsset(Kept->GetFName()), Kept);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(Package->FindTopLevelAsset(FName("Missing")), nullptr);
	KeptOwner.Reset();
	EXPECT_TRUE(UnloadPackage(Path));
}
