#include "AssetRegistry/Catalog.h"
#include "Asset/Redirector.h"
#include "NativeCookFixture.h"
#include <gtest/gtest.h>
#include "Asset/PackageLoadTransaction.h"
#include "Asset/Load.h"
#include "Asset/LoadErrors.h"
#include "Asset/CookedAssetRegistry.h"
#include "Engine/AssetManager.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/PackageFileSummary.h"
#include "DObject/PackageFormat.h"
#include "DObject/PackageLinker.h"
#include "NativePackageUnloadTestSupport.h"
#include <gtest/gtest-spi.h>

#include "Asset/PackageSerialization.h"
#include "Asset/Mutation.h"
#include "Asset/AssetCook.h"
#include "../../../../Source/Runtime/Engine/Private/Asset/CookMemoryBudget.h"
#include "../../../../Source/Runtime/Engine/Private/Asset/CookDependencyDiscovery.h"
#include "CoreGlobals.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/Object.h"
#include "DObject/Package.h"
#include "HAL/PlatformLTS.h"
#include "Hash/XxHash.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/MountPathTestSupport.h"
#include "Materials/Material.h"
#include "NativeTestSupport.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "StaticMesh/StaticMesh.h"
#include "Serialization/Archive.h"
#include "Texture/Texture2D.h"
#include "Texture/TextureCube.h"
#include "Texture/VolumeTexture.h"

namespace
{
	using namespace Durin;

	class FTextureSourceResource final : public FPackageResource
	{
	public:
		explicit FTextureSourceResource(const FByteBuffer& Source)
			: FPackageResource(Source.size()), Bytes(FSharedByteBuffer::Copy(Source)) {}
		auto ReadRangeImpl(uint64, uint64, const std::atomic_bool&) -> FPackageResourceReadResult override
		{
			return Bytes;
		}
		FSharedByteBuffer Bytes;
	};

	template<typename T>
	concept HasPublicAddToCook = requires(
		T& Value, FCookContext& Context, std::string& Error)
	{
		Value.AddToCook(Context, std::string_view{}, Error);
	};

	auto MakePackageBytes(std::string_view OutputPath = {}) -> Durin::FByteBuffer
	{
		static const bool bInitialized = [] {
			Testing::InitializeAssetSystemForTests();
			return true;
		}();
		(void)bInitialized;
		static const bool bMounted = [] {
			const std::filesystem::path Root = Durin::Testing::GetTestWorkDirectory()
											   / "CookPackageFixtureMount";
			std::filesystem::create_directories(Root);
			Testing::RegisterMountPointForTests("/TestCook/", Root.generic_string() + "/");
			const auto GameRoot = Testing::GetTestWorkDirectory() / "CookGameFixtureMount";
			std::filesystem::create_directories(GameRoot);
			Testing::RegisterMountPointForTests("/Game/", GameRoot.generic_string() + "/");
			return true;
		}();
		(void)bMounted;
		static uint64 NextPackage = 1;
		FPackagePath Path;
		if (OutputPath.empty())
			EXPECT_TRUE(FPackagePath::TryCreate(std::format("/TestCook/Fixture{}", NextPackage++), Path));
		else
			EXPECT_TRUE(FPackagePath::TryCreate(OutputPath, Path));
		DPackage* Package = CreatePackage(Path);
		EXPECT_NE(Package, nullptr);
		DObject* Asset = NewObject<DObject>(Package, "Root");
		EXPECT_NE(Asset, nullptr);
		EXPECT_EQ(Package->FindTopLevelAsset(Asset->GetFName()), Asset);
		Durin::FByteBuffer Bytes;
		const auto Result = SerializeAssetPackageBytes(Package, Bytes);
		EXPECT_TRUE(Result) << Result.Message;
		EXPECT_TRUE(UnloadPackage(Package, EAssetPackageUnloadPolicy::DiscardUnsaved));
		return Bytes;
	}

	template<class TTexture, class TPlatformData>
	auto ExpectCookedTextureDecodeBoundaries(
		TPlatformData PlatformData
	) -> void
	{
		auto* Texture = NewObject<TTexture>();
		ASSERT_NE(Texture, nullptr);
		Texture->SetPlatformData(std::make_unique<TPlatformData>(PlatformData));
		auto Installed = Texture->GetPlatformData();
		auto RevisionIdentity = Texture->GetPlatformDataShared();
		FByteBuffer ValidBytes;
		FCanonicalMemoryWriter Writer(ValidBytes, EArchivePurpose::CookedPayload,
			{.Target = {"Win64", "Game"}});
		PlatformData.Serialize(Writer);
		ASSERT_FALSE(Writer.IsError()) << Writer.GetError();
		FByteBuffer TrailingBytes = ValidBytes;
		TrailingBytes.push_back(std::byte{0x7f});

		auto& Bulk = const_cast<FBulkData&>(Texture->GetCookedPlatformData());
		Texture->CachePlatformData();
		EXPECT_EQ(Texture->GetPlatformData(), Installed);
		for (const FByteBuffer& InvalidBytes : {FByteBuffer{std::byte{0xff}}, TrailingBytes})
		{
			{
				auto ValueResult = FBulkData::TryCreateDetached(InvalidBytes);
				ASSERT_TRUE(ValueResult);
				Bulk = std::move(*ValueResult);
			}
			// Installed data makes another cache request a no-op.
			Texture->CachePlatformData();
			EXPECT_EQ(Texture->GetPlatformData(), Installed);
			EXPECT_EQ(Texture->GetPlatformDataShared(), RevisionIdentity);
			Texture->SetPlatformData(nullptr);
			Texture->CachePlatformData();
			EXPECT_FALSE(Texture->HasPlatformData());
			// A failed decoder must release its lock so the payload can be retried.
			Durin::FByteView LockedBytes;

			auto LockedBytesLease = Bulk.AcquireRead();
			ASSERT_TRUE(LockedBytesLease) << LockedBytesLease.error().Message;
			LockedBytes = LockedBytesLease->GetBytes();
			LockedBytesLease->Reset();
			Texture->SetPlatformData(std::make_unique<TPlatformData>(PlatformData));
			Installed = Texture->GetPlatformData();
			RevisionIdentity = Texture->GetPlatformDataShared();
		}
		// Valid platform bytes with the wrong identity must never reach the decoder.
		auto Attached = FBulkData::TryAttach({.LogicalSize = ValidBytes.size(),
			.Range = {.Resource = std::make_shared<FTextureSourceResource>(ValidBytes), .StoredSize = ValidBytes.size()},
			.ContentHash = FXxHash128::HashBuffer(TrailingBytes)});
		ASSERT_TRUE(Attached);
		Bulk = std::move(*Attached);
		Texture->SetPlatformData(nullptr);
		Texture->CachePlatformData();
		EXPECT_FALSE(Texture->HasPlatformData());
		EXPECT_EQ(Bulk.GetState(), EBulkDataState::Failed);
		{
			auto ValueResult = FBulkData::TryCreateDetached(ValidBytes);
			ASSERT_TRUE(ValueResult);
			Bulk = std::move(*ValueResult);
		}
		Texture->SetPlatformData(nullptr);
		Texture->CachePlatformData();
		EXPECT_TRUE(Texture->HasPlatformData());
		EXPECT_NE(Texture->GetPlatformDataShared(), RevisionIdentity);
		EXPECT_NE(Bulk.GetState(), EBulkDataState::ReadLocked);
	}

} // namespace

TEST(FCookedPathTests, OutputRootValidationRetainsPathsAndSystemFailure)
{
	const auto Relative = ValidateCookOutputRoot("relative-output");
	EXPECT_FALSE(Relative);
	EXPECT_EQ(Relative.Error, ECookOutputRootError::AbsolutePath);
	EXPECT_EQ(Relative.OutputRoot, std::filesystem::path("relative-output"));
	(void)MakePackageBytes();
	const auto Authored = std::filesystem::absolute(Testing::GetTestWorkDirectory() / "CookPackageFixtureMount" / "Shaders");
	const auto Overlap = ValidateCookOutputRoot(Authored);
	EXPECT_FALSE(Overlap);
	EXPECT_EQ(Overlap.Error, ECookOutputRootError::AuthoredOverlap);
	EXPECT_EQ(Overlap.OutputRoot, Authored);
	EXPECT_EQ(Overlap.RelatedPath, std::filesystem::weakly_canonical(Authored.parent_path()));
	const auto Root = std::filesystem::absolute(Testing::GetTestWorkDirectory() / "CookRootValidation");
	Testing::RemoveTestWorkDirectory(Root);
	std::filesystem::create_directories(Root);
	const auto File = Root / "file";
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(FByteBuffer{std::byte{1}}, File));
	const auto NotDirectory = ValidateCookOutputRoot(File);
	EXPECT_FALSE(NotDirectory);
	EXPECT_EQ(NotDirectory.Error, ECookOutputRootError::EnumerateTree);
	EXPECT_EQ(NotDirectory.OutputRoot, File);
	EXPECT_TRUE(NotDirectory.SystemError);
	EXPECT_TRUE(ValidateCookOutputRoot(Root));
	Testing::RemoveTestWorkDirectory(Root);
}

TEST(FCookedPathTests, WorkspaceRejectsInternalRedirectsWithoutScanningPersistentCache)
{
	const auto Root = Testing::CreateTestFixtureDirectory("CookInternalRedirect");
	std::filesystem::create_directories(Root / "Content/Engine");
	std::error_code Error;
	std::filesystem::create_directory_symlink(Root / "Content/Engine", Root / "Content/Game", Error);
	if (Error) GTEST_SKIP() << Error.message();
	EXPECT_TRUE(ValidateCookWriteRoot(Root));
	const auto Result = ValidateCookOutputRoot(Root);
	EXPECT_EQ(Result.Error, ECookOutputRootError::Redirect);
	EXPECT_EQ(Result.RelatedPath, Root / "Content/Game");
}

#if DURIN_WITH_EDITOR
TEST(FCookedPathTests, CoordinatorRetainsRootCauseAndResetsItOnNextRun)
{
	(void)MakePackageBytes();
	const auto Root = std::filesystem::absolute(Testing::GetTestWorkDirectory() / "CookPackageFixtureMount");
	FCookRequest Request{.OutputRoot = Root, .TargetPlatform = ECookTargetPlatform::Win64,
		.TargetProfile = ECookTargetProfile::Game};
	FCookRunResult Result;
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	ASSERT_TRUE(Result.OutputRootCause);
	EXPECT_EQ(Result.OutputRootCause->Error, ECookOutputRootError::AuthoredOverlap);
	EXPECT_EQ(Result.OutputRootCause->OutputRoot, Root);
	EXPECT_EQ(Result.OutputRootCause->RelatedPath, std::filesystem::weakly_canonical(Root));
	const auto Retained = Result.OutputRootCause;
	Request.TargetPlatform = ECookTargetPlatform::Invalid;
	EXPECT_FALSE(FCookCoordinator().Run(Request, Result));
	EXPECT_FALSE(Result.OutputRootCause);
	EXPECT_EQ(Retained->OutputRoot, Root);
}
#endif

TEST(FCookedPathTests, ResolvesMountedCompanionsAndRejectsTraversal)
{
	const std::filesystem::path Root = Durin::Testing::GetTestWorkDirectory() / "CookedPath";
	std::filesystem::path Package, Companion;
	ASSERT_TRUE(ResolveCookedPackagePath(std::filesystem::absolute(Root), "/Game/Textures/T", EPackageExtension::Asset, Package));
	ASSERT_TRUE(ResolveCookedCompanionPath(std::filesystem::absolute(Root), Package, Companion));
	EXPECT_EQ(Package.filename(), "T.dasset");
	ASSERT_TRUE(ResolveCookedPackagePath(std::filesystem::absolute(Root), "/Game/Maps/L", EPackageExtension::Map, Package));
	EXPECT_EQ(Package.filename(), "L.dmap");
	EXPECT_FALSE(ResolveCookedPackagePath(std::filesystem::absolute(Root), "/Game/Maps/L", EPackageExtension::Unspecified, Package));
	EXPECT_EQ(Companion.filename(), "T.dbulk");
	ASSERT_TRUE(ResolveCookedPackagePath(
		std::filesystem::absolute(Root), "/Plugins/PCG/Textures/T", EPackageExtension::Asset, Package
	));
	EXPECT_NE(Package.generic_string().find("Plugins/PCG/Textures/T.dasset"), std::string::npos);
	EXPECT_FALSE(ResolveCookedPackagePath(std::filesystem::absolute(Root), "/Game/../Escape", EPackageExtension::Asset, Package));
	EXPECT_FALSE(ResolveCookedPackagePath(std::filesystem::absolute(Root), "/Game/CON", EPackageExtension::Asset, Package));
	EXPECT_FALSE(ResolveCookedPackagePath(std::filesystem::absolute(Root), "G:/Source/T", EPackageExtension::Asset, Package));
}

TEST(FCookedPathTests, RejectionsOwnContextAndClearOutput)
{
	const auto Root = std::filesystem::absolute(Testing::GetTestWorkDirectory() / "CookedPaths");
	std::filesystem::path Output = "sentinel";
	std::string Input = "/Game/../Escape";
	const auto Traversal = ResolveCookedPackagePath(Root, Input, EPackageExtension::Asset, Output);
	Input.clear();
	EXPECT_FALSE(Traversal);
	EXPECT_EQ(Traversal.Error, ECookedPathError::NotNormalized);
	EXPECT_EQ(Traversal.VirtualPath, "/Game/../Escape");
	EXPECT_EQ(Traversal.CookRoot, Root);
	EXPECT_TRUE(Output.empty());
	EXPECT_EQ(ResolveCookedPackagePath("relative", "/Game/Test", EPackageExtension::Asset, Output).Error, ECookedPathError::Root);
	EXPECT_EQ(ResolveCookedPackagePath(Root, "relative", EPackageExtension::Asset, Output).Error, ECookedPathError::VirtualPath);
	EXPECT_EQ(ResolveCookedPackagePath(Root, "/Game", EPackageExtension::Asset, Output).Error, ECookedPathError::Mount);
	Output = "sentinel";
	const auto Extension = ResolveCookedCompanionPath(Root, Root / "Test.bin", Output);
	EXPECT_EQ(Extension.Error, ECookedPathError::PackageExtension);
	EXPECT_EQ(Extension.PackagePath, Root / "Test.bin");
	EXPECT_TRUE(Output.empty());
	Output = "sentinel";
	const auto Escape = ResolveCookedCompanionPath(Root, Root.parent_path() / "Outside.dasset", Output);
	EXPECT_EQ(Escape.Error, ECookedPathError::Escape);
	EXPECT_TRUE(Output.empty());
}

TEST(FCookedPathTests, ImmutableRuntimeConfigurationRejectsReplacementAndPackageMutation)
{
	Testing::InitializeAssetSystemForTests();
	const std::filesystem::path Root = std::filesystem::absolute(
		Durin::Testing::GetTestWorkDirectory() / "CookedMode"
	);
	FAssetRuntimeConfiguration Runtime = FAssetRuntimeConfiguration::Authored();
	FAssetRuntimeConfiguration Invalid = Runtime;
	EXPECT_FALSE(FAssetRuntimeConfiguration::Cooked("relative/cook", Invalid));
	EXPECT_EQ(Invalid, Runtime);
	ASSERT_TRUE(Testing::WriteCookFixtureManifest(Root));
	ASSERT_TRUE(FAssetRuntimeConfiguration::Cooked(Root, Runtime));
	EXPECT_FALSE(Runtime.AllowsSourceFallback());
	EXPECT_FALSE(Runtime.AllowsDerivedDataFallback());
	FCookManifest Replacement{ECookTargetPlatform::Win64, ECookTargetProfile::Game,
		{{ECookManifestEntryKind::ShaderLibrary, "Content/Shaders/ShaderLibrary.dslb", 16, 3, 4}}};
	ASSERT_TRUE(Testing::WriteCookFixtureManifest(Root, {}, Replacement));
	ShutdownAssetRuntime();
	EXPECT_FALSE(InitializeAssetRuntime(Runtime));
	ASSERT_TRUE(Testing::WriteCookFixtureManifest(Root));
	ASSERT_TRUE(InitializeAssetRuntime(Runtime));
	EXPECT_TRUE(GetAssetRuntimeConfiguration().RequiresCookedPayload());
	EXPECT_FALSE(InitializeAssetRuntime(FAssetRuntimeConfiguration::Authored()));
	{
		const auto Report = SavePackageDetailed(nullptr);
		EXPECT_FALSE(Report);
		EXPECT_TRUE(Report.Error && Report.Error->Is(AssetWriteErrors::ReadOnlyMode));
	}
	ShutdownAssetRuntime();
	ASSERT_TRUE(InitializeAssetRuntime());
}

TEST(FCookedPathTests, RuntimeConfigurationUsesPublishedMacOSTarget)
{
	const auto Root = Testing::CreateTestFixtureDirectory("MacOSCookedRuntimeTarget");
	FCookManifest Manifest{ECookTargetPlatform::MacOS, ECookTargetProfile::Game, {}};
	ASSERT_TRUE(Testing::WriteCookFixtureManifest(Root, {}, Manifest));
	auto Bytes = FFileHelper::LoadFileToArray(Root / "CookManifest.bin").value();
	FAssetRuntimeConfiguration Runtime = FAssetRuntimeConfiguration::Authored();
	ASSERT_TRUE(FAssetRuntimeConfiguration::Cooked(Root, Runtime));
	EXPECT_EQ(Runtime.GetCookTargetPlatform(), ECookTargetPlatform::MacOS);
	Bytes.back() ^= std::byte{1};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Bytes, Root / "CookManifest.bin"));
	const auto Invalid = FAssetRuntimeConfiguration::Cooked(Root, Runtime);
	EXPECT_FALSE(Invalid);
	EXPECT_EQ(Runtime.GetCookTargetPlatform(), ECookTargetPlatform::MacOS);
}

TEST(FCookedPathTests, ManifestCancellationIsDistinctFromSuccess)
{
	EXPECT_TRUE(FormatCookManifestError({}).empty());
	EXPECT_EQ(FormatCookManifestError({.Error = ECookManifestError::Canceled}), "Cook was cancelled.");
}

TEST(FCookedPathTests, RejectsUnreadableAndMissingManifest)
{
	const auto Root = Testing::CreateTestFixtureDirectory("CookedManifestReadFailure");
	const auto Path = Root / "CookManifest.bin";
	std::filesystem::create_directory(Path);
	FAssetRuntimeConfiguration Runtime = FAssetRuntimeConfiguration::Authored();
	const auto Original = Runtime;
	EXPECT_FALSE(FAssetRuntimeConfiguration::Cooked(Root, Runtime));
	EXPECT_EQ(Runtime, Original);
	std::filesystem::remove(Path);
	EXPECT_FALSE(FAssetRuntimeConfiguration::Cooked(Root, Runtime));
}

TEST(FCookedPathTests, ScopedRuntimeRejectsInvalidRootAndRestoresNestedConfigurations)
{
	Testing::InitializeAssetSystemForTests();
	ASSERT_TRUE(InitializeAssetRuntime());
	const FAssetRuntimeConfiguration Original = GetAssetRuntimeConfiguration();
	const auto FirstRoot = Testing::CreateTestFixtureDirectory("ScopedCookedRuntimeFirst");
	const auto SecondRoot = Testing::CreateTestFixtureDirectory("ScopedCookedRuntimeSecond");
	ASSERT_TRUE(Testing::WriteCookFixtureManifest(FirstRoot));
	ASSERT_TRUE(Testing::WriteCookFixtureManifest(SecondRoot));
	Testing::FScopedAssetRuntimeForTests Outer;
	ASSERT_TRUE(Outer.RestartCooked(FirstRoot));
	const FAssetRuntimeConfiguration First = GetAssetRuntimeConfiguration();
	{
		Testing::FScopedAssetRuntimeForTests Inner;
		const auto Invalid = Inner.RestartCooked("relative/cook");
		EXPECT_FALSE(Invalid);
		EXPECT_EQ(GetAssetRuntimeConfiguration(), First);
		EXPECT_FALSE(InitializeAssetRuntime(Original));
		ASSERT_TRUE(Inner.Restore());
		EXPECT_EQ(GetAssetRuntimeConfiguration(), First);
		ASSERT_TRUE(Inner.RestartCooked(SecondRoot));
		EXPECT_EQ(GetAssetRuntimeConfiguration().GetCookRoot(), SecondRoot);
	}
	EXPECT_EQ(GetAssetRuntimeConfiguration(), First);
	ASSERT_TRUE(Outer.Restore());
	EXPECT_EQ(GetAssetRuntimeConfiguration(), Original);
	ASSERT_TRUE(Outer.Restore());
	EXPECT_EQ(GetAssetRuntimeConfiguration(), Original);
	// The same scope can switch again after an explicit restore.
	ASSERT_TRUE(Outer.RestartCooked(SecondRoot));
	ASSERT_TRUE(Outer.Restore());
	EXPECT_EQ(GetAssetRuntimeConfiguration(), Original);
}

TEST(FCookedPathTests, ScopedRuntimeRestoresAfterFatalAssertion)
{
	Testing::InitializeAssetSystemForTests();
	ASSERT_TRUE(InitializeAssetRuntime());
	const FAssetRuntimeConfiguration Original = GetAssetRuntimeConfiguration();
	EXPECT_FATAL_FAILURE({
		Testing::FScopedAssetRuntimeForTests Runtime;
		const auto Root = Testing::CreateTestFixtureDirectory("ScopedCookedRuntimeEarlyExit");
		ASSERT_TRUE(Testing::WriteCookFixtureManifest(Root));
		ASSERT_TRUE(Runtime.RestartCooked(Root));
		FAIL() << "intentional runtime scope exit";
	}, "intentional runtime scope exit");
	EXPECT_EQ(GetAssetRuntimeConfiguration(), Original);
	ASSERT_TRUE(InitializeAssetRuntime(Original));
}

TEST(FCookedTextureDataTests, DecodeFailureUnlocksBulkAndInstalledDataSkipsReload)
{
	Testing::InitializeAssetSystemForTests();
	Testing::FScopedAssetRuntimeForTests Runtime;
	const auto Root = Testing::CreateTestFixtureDirectory("CookedTextureDecodeBoundaries");
	ASSERT_TRUE(Testing::WriteCookFixtureManifest(Root));
	ASSERT_TRUE(Runtime.RestartCooked(Root));
	FTexturePlatformData Texture2D;
	Texture2D.PixelFormat = EPixelFormat::BC1_UNORM;
	const FPixelFormatLayout Texture2DLayout =
		GetPixelFormatLayout(Texture2D.PixelFormat, 1, 1);
	Texture2D.Mips.push_back({FSharedByteBuffer::Take(FByteBuffer(Texture2DLayout.DataSize, std::byte{0x7f})),
		1, 1, static_cast<uint32>(Texture2DLayout.RowPitch)});
	ASSERT_NO_FATAL_FAILURE(ExpectCookedTextureDecodeBoundaries<DTexture2D>(Texture2D));
	FTextureCubePlatformData Cube;
	Cube.PixelFormat = Texture2D.PixelFormat;
	Cube.Faces.fill(Texture2D);
	ASSERT_NO_FATAL_FAILURE(ExpectCookedTextureDecodeBoundaries<DTextureCube>(Cube));
	FVolumeTexturePlatformData Volume;
	Volume.PixelFormat = EPixelFormat::R8_UNORM;
	Volume.Mips.push_back({FSharedByteBuffer::Take(FByteBuffer(1, std::byte{0x7f})), 1, 1, 1, 1, 1});
	ASSERT_NO_FATAL_FAILURE(ExpectCookedTextureDecodeBoundaries<DVolumeTexture>(Volume));
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FCookManifestTests, IsDeterministicAndRejectsCorruptRecords)
{
	FCookManifest Manifest{
		ECookTargetPlatform::Win64,
		ECookTargetProfile::Game,
		{{ECookManifestEntryKind::RegistryIndex, "Content/CookedRegistry.bin", 16, 3, 4},
		 {ECookManifestEntryKind::CookedPackage, "Content/Game/A.dasset", 1, 5, 6}}
	};
	Durin::FByteBuffer First, Second;
	ASSERT_TRUE(EncodeCookManifest(Manifest, First));
	ASSERT_TRUE(EncodeCookManifest(Manifest, Second));
	EXPECT_EQ(First, Second);
	EXPECT_EQ(First[4], std::byte{4});
	EXPECT_EQ(First.size(), 48u + 2u * 27u + std::string_view("Content/CookedRegistry.binContent/Game/A.dasset").size());
	FCookManifest Decoded;
	ASSERT_TRUE(DecodeCookManifest(First, Decoded));
	ASSERT_EQ(Decoded.Entries.size(), 2u);
	EXPECT_EQ(Decoded.Entries[1].RelativePath, "Content/Game/A.dasset");
	auto Legacy = First;
	for (const auto Version : {std::byte{1}, std::byte{2}, std::byte{3}})
	{
		Legacy[4] = Version;
		EXPECT_EQ(DecodeCookManifest(Legacy, Decoded).Error, ECookManifestError::Header);
		EXPECT_TRUE(Decoded.Entries.empty());
	}
	Manifest.Entries.push_back(Manifest.Entries.front());
	EXPECT_FALSE(EncodeCookManifest(Manifest, Second));
	Manifest.Entries.pop_back();
	Manifest.Entries.erase(Manifest.Entries.begin());
	EXPECT_FALSE(EncodeCookManifest(Manifest, Second));
	EXPECT_TRUE(Second.empty());
	First.back() ^= std::byte{1};
	const auto Corrupt = DecodeCookManifest(First, Decoded);
	EXPECT_FALSE(Corrupt);
	EXPECT_EQ(Corrupt.Error, ECookManifestError::Checksum);
	EXPECT_NE(Corrupt.Actual, Corrupt.Expected);
	EXPECT_TRUE(Decoded.Entries.empty());
}

TEST(FCookManifestTests, RejectsNonPortablePackageComponents)
{
	FCookManifest Manifest{ECookTargetPlatform::Win64, ECookTargetProfile::Game,
		{{ECookManifestEntryKind::RegistryIndex, "Content/CookedRegistry.bin", 16, 1, 2},
		 {ECookManifestEntryKind::CookedPackage, "", 4, 3, 4}}};
	FByteBuffer Bytes;
	for (const auto* Component : {"Bad?", "Bad*", "Bad ", "Bad.", "nul.extra.txt", "CON .txt", "COM1", "LPT²", "a:b", "..", "a//b"})
	{
		Manifest.Entries.back().RelativePath = std::string("Content/Game/") + Component + "/Foo.dasset";
		EXPECT_FALSE(EncodeCookManifest(Manifest, Bytes)) << Component;
	}
}

TEST(FCookManifestTests, RejectsAmbiguousAndForeignLayoutsBeforePublication)
{
	const auto Root = Testing::CreateTestFixtureDirectory("WrongCookLayout");
	FCookManifest Manifest{ECookTargetPlatform::Win64, ECookTargetProfile::Game,
		{{ECookManifestEntryKind::RegistryIndex, "Content/CookedRegistry.bin", 16, 1, 2},
		 {ECookManifestEntryKind::CookedPackage, "Content/Game/Foo.dasset", 4, 3, 4}}};
	FByteBuffer Bytes;
	ASSERT_TRUE(EncodeCookManifest(Manifest, Bytes));
	Bytes[4] = std::byte{3};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Bytes, Root / "CookManifest.bin"));
	EXPECT_EQ(ValidateCookOutputRoot(Root).Error, ECookOutputRootError::IncompatibleManifest);
	EXPECT_EQ(FFileHelper::LoadFileToArray(Root / "CookManifest.bin").value(), Bytes);
	Manifest.Entries.push_back({ECookManifestEntryKind::CookedPackage, "Content/game/FOO.dasset", 4, 3, 4});
	EXPECT_FALSE(EncodeCookManifest(Manifest, Bytes));
	Manifest.Entries.back().RelativePath = "Content/ShAdErS/Foo.dasset";
	EXPECT_FALSE(EncodeCookManifest(Manifest, Bytes));
	Manifest.Entries.pop_back();
	Manifest.Layout = ECookLayout::Delivery;
	EXPECT_FALSE(EncodeCookManifest(Manifest, Bytes));
	for (auto& Entry : Manifest.Entries) Entry.RelativePath.erase(0, 8);
	ASSERT_TRUE(EncodeCookManifest(Manifest, Bytes));
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Bytes, Root / "CookManifest.bin"));
	EXPECT_EQ(ValidateCookOutputRoot(Root).Error, ECookOutputRootError::IncompatibleManifest);
	auto Runtime = FAssetRuntimeConfiguration::Authored();
	EXPECT_FALSE(FAssetRuntimeConfiguration::Cooked(Root, Runtime));
	EXPECT_TRUE(FAssetRuntimeConfiguration::Cooked(Root, Runtime, ECookLayout::Delivery));
	EXPECT_EQ(Runtime.GetCookContentRoot(), Root);
}

TEST(FCookManifestTests, TypedFailuresClearOutputsAndOwnEntryContext)
{
	FCookManifest Manifest;
	FByteBuffer Bytes{std::byte{1}};
	const auto Target = EncodeCookManifest(Manifest, Bytes);
	EXPECT_FALSE(Target);
	EXPECT_EQ(Target.Error, ECookManifestError::Target);
	EXPECT_EQ(Target.TargetPlatform, ECookTargetPlatform::Invalid);
	EXPECT_TRUE(Bytes.empty());
	Manifest.TargetPlatform = ECookTargetPlatform::Win64;
	Manifest.TargetProfile = ECookTargetProfile::Game;
	Manifest.Entries.push_back({ECookManifestEntryKind::CookedPackage, "../escape", 1, 0, 0});
	const auto Entry = EncodeCookManifest(Manifest, Bytes);
	Manifest.Entries.clear();
	EXPECT_FALSE(Entry);
	EXPECT_EQ(Entry.Error, ECookManifestError::Entry);
	EXPECT_EQ(Entry.RelativePath, "../escape");
	EXPECT_TRUE(Bytes.empty());
	Manifest.Entries.resize(1);
	const auto Truncated = DecodeCookManifest(FByteBuffer{std::byte{1}}, Manifest);
	EXPECT_FALSE(Truncated);
	EXPECT_EQ(Truncated.Error, ECookManifestError::Truncated);
	EXPECT_EQ(Truncated.Actual, 1u);
	EXPECT_GT(Truncated.Expected, Truncated.Actual);
	EXPECT_TRUE(Manifest.Entries.empty());
}

TEST(FCookStateTests, IsCanonicalVersionedAndRejectsCorruption)
{
	FCookState State{
		ECookTargetPlatform::Win64,
		ECookTargetProfile::Game,
		{{"/Game/B", {1, 2}, 2, "texture"},
		 {"/Game/A", {7, 8}, 4, "generic"}}
	};
	State.Entries[1].BuildDependencies = {{ECookBuildDependencyKind::ExternalFile,
		"compiler/include", {std::byte{7}}}};
	Durin::FByteBuffer First, Second;
	std::string Error;
	ASSERT_TRUE(EncodeCookState(State, FXxHash128{1, 2}, First)) << Error;
	ASSERT_TRUE(EncodeCookState(State, FXxHash128{1, 2}, Second)) << Error;
	EXPECT_EQ(First, Second);
	FCookState Decoded;
	ASSERT_TRUE(DecodeCookState(First, FXxHash128{1, 2}, Decoded)) << Error;
	ASSERT_EQ(Decoded.Entries.size(), 2u);
	EXPECT_EQ(Decoded.Entries[0].VirtualPackagePath, "/Game/A");
	EXPECT_EQ(Decoded.Entries[0].BuildDependencies, State.Entries[1].BuildDependencies);
	EXPECT_EQ(First[4], std::byte{9});
	EXPECT_FALSE(DecodeCookState(First, FXxHash128{1, 3}, Decoded));
	EXPECT_TRUE(Decoded.Entries.empty());
	for (size_t Size = 0; Size < First.size(); ++Size)
	{
		EXPECT_FALSE(DecodeCookState(FByteView(First).first(Size), FXxHash128{1, 2}, Decoded));
		EXPECT_TRUE(Decoded.Entries.empty());
	}
	auto Trailing = First; Trailing.push_back(std::byte{0});
	EXPECT_FALSE(DecodeCookState(Trailing, FXxHash128{1, 2}, Decoded));
	First[4] = std::byte{8};
	EXPECT_FALSE(DecodeCookState(First, FXxHash128{1, 2}, Decoded));
}

TEST(FCookTargetTests, MacOSManifestAndStateRetainTargetIdentity)
{
	FCookManifest Manifest{
		ECookTargetPlatform::MacOS,
		ECookTargetProfile::Game,
		{{ECookManifestEntryKind::CookedPackage,
			"Content/Game/Scene.dmap", 16, 7, 8},
		 {ECookManifestEntryKind::RegistryIndex, "Content/CookedRegistry.bin", 16, 3, 4}}
	};
	FByteBuffer ManifestBytes;
	ASSERT_TRUE(EncodeCookManifest(Manifest, ManifestBytes));
	FCookManifest DecodedManifest;
	ASSERT_TRUE(DecodeCookManifest(ManifestBytes, DecodedManifest));
	EXPECT_EQ(DecodedManifest.TargetPlatform, ECookTargetPlatform::MacOS);
	EXPECT_EQ(DecodedManifest.TargetProfile, ECookTargetProfile::Game);
	ASSERT_EQ(DecodedManifest.Entries.size(), 2u);
	EXPECT_EQ(DecodedManifest.Entries[1].RelativePath, "Content/Game/Scene.dmap");

	FCookState State{
		ECookTargetPlatform::MacOS,
		ECookTargetProfile::Game,
		{{"/Game/Scene", {1, 2}, 1, "generic"}}
	};
	FByteBuffer StateBytes;
	ASSERT_TRUE(EncodeCookState(State, FXxHash128::HashBuffer(ManifestBytes), StateBytes));
	FCookState DecodedState;
	ASSERT_TRUE(DecodeCookState(StateBytes, FXxHash128::HashBuffer(ManifestBytes), DecodedState));
	EXPECT_EQ(DecodedState.TargetPlatform, ECookTargetPlatform::MacOS);
	EXPECT_EQ(DecodedState.TargetProfile, ECookTargetProfile::Game);
	ASSERT_EQ(DecodedState.Entries.size(), 1u);
	EXPECT_EQ(DecodedState.Entries[0].VirtualPackagePath, "/Game/Scene");
}

TEST(FCookStateTests, RetainsNestedDependencyErrorsWithoutPartialOutputs)
{
	FCookState State{ECookTargetPlatform::Win64, ECookTargetProfile::Game,
		{{"/Game/State", {}, 1, "generic"}}};
	State.Entries[0].BuildDependencies = {
		{ECookBuildDependencyKind::ExternalFile, "source", {}},
		{ECookBuildDependencyKind::ExternalFile, "source", {}}};
	FByteBuffer Bytes{std::byte{1}};
	const auto Encoded = EncodeCookState(State, FXxHash128{1, 2}, Bytes);
	EXPECT_FALSE(Encoded);
	EXPECT_EQ(Encoded.Error, ECookStateError::Dependency);
	EXPECT_EQ(Encoded.VirtualPath, "/Game/State");
	ASSERT_TRUE(Encoded.DependencyCause);
	EXPECT_EQ(Encoded.DependencyCause->Error, ECookDependencyCodecError::Duplicate);
	EXPECT_EQ(Encoded.DependencyCause->LogicalName, "source");
	EXPECT_TRUE(Bytes.empty());
	State.Entries[0].BuildDependencies.clear();
	ASSERT_TRUE(EncodeCookState(State, FXxHash128{1, 2}, Bytes));
	ASSERT_GE(Bytes.size(), 8u);
	Bytes[Bytes.size() - 28] = std::byte{255}; // Nested version precedes the projection count and state checksum.
	const auto Decoded = DecodeCookState(Bytes, FXxHash128{1, 2}, State);
	EXPECT_FALSE(Decoded);
	EXPECT_EQ(Decoded.Error, ECookStateError::Dependency);
	EXPECT_EQ(Decoded.VirtualPath, "/Game/State");
	ASSERT_TRUE(Decoded.DependencyCause);
	EXPECT_EQ(Decoded.DependencyCause->Error, ECookDependencyCodecError::Header);
	EXPECT_EQ(Decoded.DependencyCause->Version, 255u);
	EXPECT_TRUE(State.Entries.empty());
}

TEST(FCookStateTests, PersistsOmittedInputSelectionsAndReevaluableLocatorsCanonically)
{
	(void)MakePackageBytes();
	FCookState State{ECookTargetPlatform::Win64, ECookTargetProfile::Game};
	State.Inputs.push_back({"/TestCook/BuildOnly", {{1, 2}, {3, 4}, {5, 6}}, {{{"Source", true, false}}}, {
		{ECookBuildDependencyKind::DirectPackage, "/Game/Dependency", {}},
		{ECookBuildDependencyKind::ExternalFile, "source-file", {std::byte{'a'}, std::byte{'.'}, std::byte{'x'}}}}});
	FByteBuffer Bytes;
	ASSERT_TRUE(EncodeCookState(State, FXxHash128{1, 2}, Bytes));
	FCookState Decoded;
	ASSERT_TRUE(DecodeCookState(Bytes, FXxHash128{1, 2}, Decoded));
	EXPECT_TRUE(Decoded.Entries.empty());
	ASSERT_EQ(Decoded.Inputs.size(), 1u);
	EXPECT_EQ(Decoded.Inputs[0].Digest, State.Inputs[0].Digest);
	ASSERT_EQ(Decoded.Inputs[0].Source.Exports.size(), 1u);
	EXPECT_FALSE(Decoded.Inputs[0].Source.Exports.front().bIncluded);
	auto Corrupted = Bytes;
	Corrupted.back() ^= std::byte{1};
	FCookState Rejected;
	EXPECT_FALSE(DecodeCookState(Corrupted, FXxHash128{1, 2}, Rejected));
	FByteBuffer Again;
	ASSERT_TRUE(EncodeCookState(Decoded, FXxHash128{1, 2}, Again));
	EXPECT_EQ(Again, Bytes);
	for (const auto Version : {std::byte{2}, std::byte{3}})
	{
		Bytes[4] = Version;
		EXPECT_FALSE(DecodeCookState(Bytes, FXxHash128{1, 2}, Decoded));
		EXPECT_TRUE(Decoded.Inputs.empty());
		EXPECT_TRUE(Decoded.Entries.empty());
	}
	State.Inputs[0].Records[0].Value = {std::byte{2}};
	EXPECT_FALSE(EncodeCookState(State, FXxHash128{1, 2}, Bytes));
	EXPECT_TRUE(Bytes.empty());
}

TEST(FCookedCatalogTests, CookRequiresKnownWorldClassesAndCanonicalMapFlags)
{
	(void)MakePackageBytes();
	FTopLevelAssetPath Path;
	ASSERT_TRUE(FTopLevelAssetPath::TryCreate("/TestCook/Map.World", Path));
	ObjectPackage::FLinkerTables Linker;
	Linker.Metadata.PackagePath = Path.GetPackagePath();
	Linker.Metadata.Summary.PackageFlags = EPackageFlags::ContainsMap;
	ObjectPackage::FPackageIndex Export;
	ASSERT_TRUE(ObjectPackage::FPackageIndex::TryExport(0, Export));
	Linker.Metadata.TopLevelAssets.push_back({Export, Path, "Missing::DWorld"});
	Linker.Exports.push_back({.ObjectName = "World", .ClassName = "Missing::DWorld"});
	auto Valid = [&] { return ValidateMapExports(Linker.Metadata.Summary.PackageFlags, Linker.Metadata.TopLevelAssets); };
	EXPECT_FALSE(Valid().has_value());
	Linker.Metadata.TopLevelAssets.front().AssetClassName = "Durin::DWorld";
	EXPECT_EQ(Valid(), true);
	Linker.Metadata.Summary.PackageFlags = EPackageFlags::None;
	EXPECT_EQ(Valid(), false);
}

TEST(FCookSavePlanTests, GeneratedPackageHasPersistentFlagBeforeCanonicalization)
{
	(void)MakePackageBytes();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TestCook/Generated", Path));
	auto* Generated = CreatePackage(Path, EPackageFlags::CookGenerated);
	ASSERT_NE(Generated, nullptr);
	EXPECT_TRUE(EnumHasAnyFlags(Generated->GetPackageFlags(), EPackageFlags::CookGenerated));
	EXPECT_EQ(CreatePackage(Path, EPackageFlags::CookGenerated), nullptr);
	ASSERT_TRUE(NewObject<DObject>(Generated, "Generated"));
	FByteBuffer Bytes;
	ASSERT_TRUE(SerializeAssetPackageBytes(Generated, Bytes));
	ObjectPackage::FPackageFileSummary Summary;
	ASSERT_TRUE(Summary.Read(Bytes, Bytes.size()));
	EXPECT_EQ(Summary.PackageFlags, EPackageFlags::CookGenerated);
	ASSERT_TRUE(UnloadPackage(Generated, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST(FCookOutputStoreTests, RetiresOnlyOwnedAlternateAndRestoresItOnCancellation)
{
	(void)MakePackageBytes();
	const auto Root = Testing::CreateTestFixtureDirectory("CookExtensionChange");
	const auto Map = Root / "Content/TestCook/Switch.dmap";
	const auto Asset = Root / "Content/TestCook/Switch.dasset";
	FTopLevelAssetPath Path;
	ASSERT_TRUE(FTopLevelAssetPath::TryCreate("/TestCook/Switch.World", Path));
	ObjectPackage::FLinkerTables Linker;
	Linker.Metadata.PackagePath = Path.GetPackagePath();
	Linker.Metadata.Summary.PackageFlags = EPackageFlags::ContainsMap;
	ObjectPackage::FPackageIndex Export;
	ASSERT_TRUE(ObjectPackage::FPackageIndex::TryExport(0, Export));
	Linker.Metadata.TopLevelAssets.push_back({Export, Path, "Durin::DWorld"});
	Linker.Exports.push_back({.ObjectName = "World", .ClassName = "Durin::DWorld"});
	Linker.Metadata.Summary.bCooked = true;
	FByteBuffer Bytes, Bulk;
	ASSERT_TRUE(ObjectPackage::WritePackage(Linker, Bytes, Bulk));
	auto Store = CreateLocalLooseCookOutputStore(Root, ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	FCookState State{ECookTargetPlatform::Win64, ECookTargetProfile::Game};
	FCookRunResult Result;
	std::vector Plans{Testing::FCookPlanFixture::Make(Path.GetPackagePath(), {Bytes, Bulk}, EPackageExtension::Map)};
	ASSERT_TRUE(Store->Publish(Plans, std::array{BuildCookedRegistryIndex(Plans).value()}, State, Result));
	ASSERT_TRUE(std::filesystem::exists(Map));
	Linker.Metadata.Summary.PackageFlags |= EPackageFlags::CookGenerated;
	ASSERT_TRUE(ObjectPackage::WritePackage(Linker, Bytes, Bulk));
	Plans.front() = Testing::FCookPlanFixture::Make(Path.GetPackagePath(), {Bytes, Bulk});
	const std::array Index{BuildCookedRegistryIndex(Plans).value()};
	const auto Cancelled = Store->Publish(Plans, Index, State, Result, [&] { return !std::filesystem::exists(Map); });
	EXPECT_EQ(Cancelled.Status, ECookPublishStatus::Cancelled);
	EXPECT_TRUE(std::filesystem::exists(Map));
	EXPECT_FALSE(std::filesystem::exists(Asset));
	ASSERT_TRUE(Store->Publish(Plans, Index, State, Result));
	EXPECT_FALSE(std::filesystem::exists(Map));
	EXPECT_TRUE(std::filesystem::exists(Asset));
	const FByteBuffer Unowned{std::byte{7}};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Unowned, Map));
	EXPECT_FALSE(Store->Publish(Plans, Index, State, Result));
	EXPECT_EQ(FFileHelper::LoadFileToArray(Map).value(), Unowned);
}

TEST(FCookedCatalogTests, ManifestHeadersAllowAbsentPrimaryIdentityAndPublishAtomically)
{
	(void)MakePackageBytes();
	const auto Root = Testing::CreateTestFixtureDirectory("CookedCatalogHeaders");
	std::filesystem::create_directories(Root / "Content/TestCook");
	FPackagePath Secondary, Modern;
	FPrimaryAssetId Primary; ASSERT_TRUE(FPrimaryAssetId::TryParse("Scenario:Modern", Primary));
	for (const auto* Name : {"Secondary", "Modern"})
	{
		const bool bSecondary = std::string_view(Name) == "Secondary";
		FTopLevelAssetPath Path; ASSERT_TRUE(FTopLevelAssetPath::TryCreate(std::format("/TestCook/{}.{}", Name, Name), Path));
		(bSecondary ? Secondary : Modern) = Path.GetPackagePath();
		ObjectPackage::FLinkerTables Linker;
		Linker.Metadata.PackagePath = Path.GetPackagePath();
		ObjectPackage::FPackageIndex Export; ASSERT_TRUE(ObjectPackage::FPackageIndex::TryExport(0, Export));
		Linker.Metadata.TopLevelAssets.push_back({Export, Path, "Durin::DObject", {}, bSecondary ? FPrimaryAssetId{} : Primary});
		Linker.Exports.push_back({.ObjectName = Name, .ClassName = "Durin::DObject"});
		Linker.Metadata.Summary.bCooked = true;
		FByteBuffer Bytes, Bulk; ASSERT_TRUE(ObjectPackage::WritePackage(Linker, Bytes, Bulk));
		const auto Relative = std::format("TestCook/{}.dasset", Name);
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(Bytes, Root / "Content" / Relative));
	}
	ASSERT_TRUE(Testing::WriteCookFixtureManifest(Root, {"TestCook/Secondary.dasset", "TestCook/Modern.dasset"}));
	// An unlisted sibling never overrides the catalog path.
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(FByteBuffer{std::byte{0}}, Root / "Content/TestCook/Modern.dmap"));
	Testing::FScopedAssetRuntimeForTests Runtime;
	ASSERT_TRUE(Runtime.RestartCooked(Root));
	const auto Catalog = CaptureAssetCatalogSnapshot();
	ASSERT_EQ(Catalog.Assets.size(), 2u);
	const auto* SecondaryData = Catalog.FindExact(Secondary); ASSERT_NE(SecondaryData, nullptr);
	EXPECT_FALSE(SecondaryData->TopLevelAssets[0].PrimaryAssetId.IsValid());
	EXPECT_TRUE(SecondaryData->TopLevelAssets[0].AssetBundleData.Bundles.empty());
	EXPECT_EQ(Catalog.FindExact(Modern)->TopLevelAssets[0].PrimaryAssetId, Primary);
	EXPECT_EQ(Catalog.FindExact(Modern)->PhysicalPath, (Root / "Content/TestCook/Modern.dasset").generic_string());
	EXPECT_TRUE(CaptureAssetReferenceIndex().IsComplete());
	// A matching package ID cannot substitute for the manifest digest.
	const auto File = Root / "Content/TestCook/Modern.dasset";
	auto Contents = FFileHelper::LoadFileToArray(File);
	ASSERT_TRUE(Contents && !Contents->empty());
	Contents->back() ^= std::byte{1};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Contents, File));
	std::optional<UnifiedError::FError> Error;
	EXPECT_EQ(LoadPackage(Modern, &Error), nullptr);
	ASSERT_TRUE(Error);
	EXPECT_TRUE(Error->Is(PackageReadErrors::CorruptFile)) << Error->ToString();
	Contents->back() ^= std::byte{1};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(*Contents, File));
	// A damaged index cannot fall back to intact loose packages.
	const std::array Corrupt{std::byte{0}};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Corrupt, Root / "Content/CookedRegistry.bin"));
	EXPECT_FALSE(Runtime.RestartCooked(Root));
	EXPECT_EQ(GetAssetCatalogRevision(), Catalog.Revision);
	EXPECT_EQ(CaptureAssetCatalogSnapshot().Assets, Catalog.Assets);
}

#if DURIN_WITH_EDITOR
TEST(FCookInputTests, DiscoveryLimitsRetainFirstCause)
{
	(void)MakePackageBytes();
	TStrongObjectPtr<DAssetManager> Manager(NewObject<DAssetManager>());
	FCookRequest Request;
	FPackageLoadTransaction LoadScope;
	AssetPrivate::FCookDependencyDiscovery Limited(Request, CaptureAssetRegistrySnapshot(), LoadScope);
	std::vector<FPackagePath> Roots(MaximumCookDependencyRecords + 1);
	const auto Rejected = Limited.Acquire(Roots, *Manager);
	EXPECT_FALSE(Rejected);
	ASSERT_TRUE(Limited.GetFailureInfo());
	EXPECT_EQ(Limited.GetFailureInfo()->Error, ECookInputError::RootLimit);
	EXPECT_EQ(Limited.GetFailureInfo()->Actual, Roots.size());
	EXPECT_EQ(Limited.GetFailureInfo()->Maximum, MaximumCookDependencyRecords);
	EXPECT_EQ(Limited.GetStatus(), ECookInputStatus::LimitExceeded);
	Request.IsCancelled = [] { return true; };
	EXPECT_EQ(Limited.CheckCancellation().Status, Rejected.Status);
	EXPECT_EQ(Limited.GetFailureInfo()->Error, ECookInputError::RootLimit);
	EXPECT_EQ(Limited.GetStatus(), ECookInputStatus::LimitExceeded);
	Request.IsCancelled = {};
	AssetPrivate::FCookDependencyDiscovery Empty(Request, CaptureAssetRegistrySnapshot(), LoadScope);
    EXPECT_TRUE(Empty.Acquire({}, *Manager));
    EXPECT_TRUE(Empty.GetPackages().empty());
    EXPECT_FALSE(Empty.GetFailureInfo());
}
#endif

TEST(FCookInputTests, FileErrorsRetainDiagnosticContext)
{
	FCookInputFailure Io{.Error = ECookInputError::FileIo, .File = "input.bin",
		.FileCause = FFileSystemError{"Failed to read input.bin at offset 42, size 7.", std::make_error_code(std::errc::io_error)}};
	const auto Adapted = Io.ToInputResult();
	EXPECT_EQ(Adapted.Status, ECookInputStatus::IoError);
	Io = {};
	ASSERT_TRUE(Adapted.GetDiagnostic());
	ASSERT_TRUE(Adapted.GetDiagnostic()->FileCause);
	EXPECT_NE(Adapted.GetDiagnostic()->FileCause->GetMessage().find("offset 42"), std::string::npos);
	EXPECT_NE(Adapted.ToString().find("input.bin"), std::string::npos);

}

TEST(FCookObjectLifecycleTests, PackageAdmissionOwnsTargetAndPlanDiagnostic)
{
    FCookContext Context(ECookTargetPlatform::Invalid, ECookTargetProfile::Game);
    const auto Rejected = Context.AddPackage(nullptr);
    ASSERT_FALSE(Rejected);
    EXPECT_EQ(Rejected.Error.Code, ECookPlanError::Target);
    EXPECT_EQ(Rejected.Error.TargetPlatform, ECookTargetPlatform::Invalid);
    EXPECT_EQ(Rejected.Error.TargetProfile, ECookTargetProfile::Game);
    EXPECT_FALSE(FormatCookPlanError(Rejected.Error).empty());
    EXPECT_TRUE(FCookPlanResult{});
}

TEST(FCookObjectLifecycleTests, FamilyCookHelpersAreNotPublicApi)
{
	EXPECT_FALSE(HasPublicAddToCook<DTexture2D>);
	EXPECT_FALSE(HasPublicAddToCook<DTextureCube>);
	EXPECT_FALSE(HasPublicAddToCook<DVolumeTexture>);
	EXPECT_FALSE(HasPublicAddToCook<DStaticMesh>);
	EXPECT_FALSE(HasPublicAddToCook<DMaterial>);
}

TEST(FCookDependencyTests, RetainedByteLimitAccumulatesAndRejectsOverflow)
{
	constexpr uint64 Limit = 1024ull * 1024 * 1024;
	uint64 Retained = 0;
	EXPECT_TRUE(AssetPrivate::TryRetainCookBytes(Limit / 2, Retained, Limit));
	EXPECT_TRUE(AssetPrivate::TryRetainCookBytes(Limit / 2 - 1, Retained, Limit));
	EXPECT_FALSE(AssetPrivate::TryRetainCookBytes(2, Retained, Limit));
	EXPECT_EQ(Retained, Limit - 1);
	EXPECT_TRUE(AssetPrivate::TryRetainCookBytes(1, Retained, Limit));
	EXPECT_FALSE(AssetPrivate::TryRetainCookBytes(std::numeric_limits<uint64>::max(), Retained, Limit));
	EXPECT_EQ(Retained, Limit);
}

#if DURIN_WITH_EDITOR
TEST(FCookSavePlanTests, CapturesWithoutAnOutputRootAndIsDeterministic)
{
	std::string Error;
	FCookContext First(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	FCookContext Second(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	(void)MakePackageBytes();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/Game/Detached", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_TRUE(NewObject<DObject>(Package, "Root"));
	ASSERT_TRUE(First.AddPackage(Package));
	ASSERT_TRUE(Second.AddPackage(Package));
	ASSERT_TRUE(UnloadPackage(Package, EAssetPackageUnloadPolicy::DiscardUnsaved));
	std::vector<FCookSavePlan> FirstPlans, SecondPlans;
	ASSERT_TRUE(First.TakeSavePlans(FirstPlans)) << Error;
	ASSERT_TRUE(Second.TakeSavePlans(SecondPlans)) << Error;
	EXPECT_EQ(FirstPlans, SecondPlans);
	ASSERT_EQ(FirstPlans.size(), 1u);
	EXPECT_EQ(FirstPlans[0].GetPackagePath(), Path);
	EXPECT_FALSE(FirstPlans[0].GetPackageDigest().IsZero());
	EXPECT_FALSE(FirstPlans[0].GetSegmentDigest().IsZero());
}

TEST(FCookSavePlanTests, RejectsInvalidAndDuplicatePackagesAndConsumesFailedBatch)
{
	static_assert(!std::is_default_constructible_v<FCookSavePlan>);
	static_assert(std::is_const_v<std::remove_reference_t<decltype(std::declval<FCookSavePlan&>().GetSource())>>);
	(void)MakePackageBytes();
	FCookContext Context(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	EXPECT_EQ(Context.AddPackage(nullptr).Error.Code, ECookPlanError::InvalidPackage);
	FPackagePath Path, AliasPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/Game/Valid", Path));
	ASSERT_TRUE(FPackagePath::TryCreate("/Game/Alias", AliasPath));
	auto* Package = CreatePackage(Path);
	auto* Root = NewObject<DObject>(Package, "Root");
	ASSERT_NE(Root, nullptr);
	ASSERT_TRUE(Context.AddPackage(Package));
	const auto Duplicate = Context.AddPackage(Package);
	EXPECT_EQ(Duplicate.Error.Code, ECookPlanError::DuplicatePath);
	EXPECT_EQ(Duplicate.Error.VirtualPath, Path.ToString());
	EXPECT_EQ(Context.GetPendingPackageCount(), 1u);
	auto* Alias = CreatePackage(AliasPath);
	auto* Redirector = NewObject<DAssetRedirector>(Alias, "Alias");
	ASSERT_NE(Redirector, nullptr);
	Redirector->SetDestinationObject(Root);
	ASSERT_TRUE(Context.AddPackage(Alias));
	std::vector<FCookSavePlan> Plans;
	const auto Result = Context.TakeSavePlans(Plans);
	EXPECT_EQ(Result.Error.Code, ECookPlanError::Canonicalization);
	EXPECT_EQ(Result.Error.VirtualPath, AliasPath.ToString());
	EXPECT_FALSE(Result.Error.CanonicalizationDiagnostic.empty());
	EXPECT_TRUE(Plans.empty());
	EXPECT_EQ(Context.GetPendingPackageCount(), 0u);
	ASSERT_TRUE(Context.AddPackage(Package));
	ASSERT_TRUE(Context.TakeSavePlans(Plans));
	ASSERT_EQ(Plans.size(), 1u);
	EXPECT_EQ(Plans.front().GetPackagePath(), Path);
	FCookContext Invalid(ECookTargetPlatform::Invalid, ECookTargetProfile::Game);
	EXPECT_EQ(Invalid.TakeSavePlans(Plans).Error.Code, ECookPlanError::Target);
	EXPECT_TRUE(Plans.empty());
	ASSERT_TRUE(UnloadPackage(Alias, EAssetPackageUnloadPolicy::DiscardUnsaved));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
}
#else
TEST(FCookSavePlanTests, GameRejectsCookPreparationWithoutRetainingThePackage)
{
	(void)MakePackageBytes();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/Game/Detached", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_TRUE(NewObject<DObject>(Package, "Root"));
	FCookContext Context(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	const auto Result = Context.AddPackage(Package);
	EXPECT_EQ(Result.Error.Code, ECookPlanError::Projection);
	EXPECT_EQ(Context.GetPendingPackageCount(), 0u);
	EXPECT_TRUE(UnloadPackage(Package, EAssetPackageUnloadPolicy::DiscardUnsaved));
}
#endif

namespace
{
	auto MakeBulkPlan(const std::string& Path, FByteBuffer Payload) -> FCookSavePlan
	{
		using namespace ObjectPackage;
		auto Main = MakePackageBytes(Path);
		FPackagePath Identity;
		EXPECT_TRUE(FPackagePath::TryCreate(Path, Identity));
		FLinkerTables Linker;
		EXPECT_TRUE(ReadPackage(Main, {}, Identity, Linker));
		Linker.Metadata.Summary.bCooked = true;
		FSerializedValue External;
		External.Bytes = std::move(Payload);
		External.BulkElementSize = 1;
		External.BulkAlignment = 1;
		External.BulkStorage = EBulkStorageKind::External;
		Linker.Exports.front().Properties.push_back({.DeclaringType = "Durin::DObject", .FieldName = "External",
			.Type = FPropertyTypeName::TryIntern(EValueKind::BulkData), .Value = std::move(External)});
		Linker.Names.clear();
		FCookCapturedPackage Capture;
		EXPECT_TRUE(WritePackage(Linker, Capture.PackageBytes, Capture.BulkBytes));
		return Testing::FCookPlanFixture::Make(Identity, std::move(Capture));
	}
}

TEST(FCookSavePlanTests, ExternalBulkRejectsCorruption)
{
	const auto Plan = MakeBulkPlan("/Game/BulkSource", FByteBuffer(128 * 1024, std::byte{7}));
	const auto& Capture = std::get<FCookCapturedPackage>(Plan.GetSource());
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(ObjectPackage::ReadPackage(Capture.PackageBytes, Capture.BulkBytes, Plan.GetPackagePath(), Linker));
	auto Corrupt = Capture.BulkBytes;
	ASSERT_FALSE(Corrupt.empty());
	Corrupt.back() ^= std::byte{1};
	EXPECT_FALSE(ObjectPackage::ReadPackage(Capture.PackageBytes, Corrupt, Plan.GetPackagePath(), Linker));
}

TEST(FCookOutputStoreTests, ValidationFailuresRetainIdentityWithoutCreatingOutput)
{
	const auto Root = std::filesystem::absolute(Testing::GetTestWorkDirectory() / "CookValidationCause");
	Testing::RemoveTestWorkDirectory(Root);
	auto Store = CreateLocalLooseCookOutputStore(Root, ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	FCookRunResult Run;
	FCookState State{ECookTargetPlatform::Invalid, ECookTargetProfile::Game};
	const auto Request = Store->Publish({}, {}, State, Run);
	EXPECT_FALSE(Request);
	ASSERT_TRUE(Request.ValidationCause);
	EXPECT_EQ(Request.ValidationCause->Error, ECookPublishValidationError::Request);
	EXPECT_EQ(Request.ValidationCause->OutputRoot, Root);
	EXPECT_EQ(Request.ValidationCause->TargetPlatform, ECookTargetPlatform::Invalid);
	State.TargetPlatform = ECookTargetPlatform::Win64;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreateProjectContent("/Game/Invalid", Path));
	std::vector Plans{Testing::FCookPlanFixture::Make(Path, {})};
	const auto Plan = Store->Publish(Plans, {}, State, Run);
	Plans.clear();
	EXPECT_FALSE(Plan);
	ASSERT_TRUE(Plan.ValidationCause);
	EXPECT_EQ(Plan.ValidationCause->Error, ECookPublishValidationError::Plan);
	EXPECT_EQ(Plan.ValidationCause->Path, "/Game/Invalid");
	std::vector<FCookAuxiliaryOutput> Auxiliary(1);
	Auxiliary[0].RelativePath = "../outside";
	const auto Output = Store->Publish({}, Auxiliary, State, Run);
	EXPECT_FALSE(Output);
	ASSERT_TRUE(Output.ValidationCause);
	EXPECT_EQ(Output.ValidationCause->Error, ECookPublishValidationError::AuxiliaryOutput);
	EXPECT_EQ(Output.ValidationCause->Path, "../outside");
	EXPECT_FALSE(std::filesystem::exists(Root));
}

TEST(FCookOutputStoreTests, RetainsStateCodecCauseWithoutPublishing)
{
	const auto Root = std::filesystem::absolute(Testing::GetTestWorkDirectory() / "CookStateCause");
	Testing::RemoveTestWorkDirectory(Root);
	auto Store = CreateLocalLooseCookOutputStore(Root, ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	FCookState State{ECookTargetPlatform::Win64, ECookTargetProfile::Game,
		{{"/Game/Bad", {}, 1, ""}}};
	FCookRunResult Run;
	const auto Missing = Store->Publish({}, {}, State, Run);
	ASSERT_TRUE(Missing.ValidationCause);
	EXPECT_EQ(Missing.ValidationCause->Path, "Content/CookedRegistry.bin");
	const auto Rejected = Store->Publish({}, std::array{BuildCookedRegistryIndex({}).value()}, State, Run);
	State = {};
	EXPECT_FALSE(Rejected);
	EXPECT_EQ(Rejected.Status, ECookPublishStatus::Failed);
	ASSERT_TRUE(Rejected.StateCause);
	EXPECT_EQ(Rejected.StateCause->Error, ECookStateError::String);
	EXPECT_EQ(Rejected.StateCause->VirtualPath, "/Game/Bad");
	EXPECT_FALSE(std::filesystem::exists(Root / "CookManifest.bin"));
	EXPECT_FALSE(std::filesystem::exists(Root / ".durin-cook-writer"));
	Testing::RemoveTestWorkDirectory(Root);
}

TEST(FCookOutputStoreTests, UnicodeRenameCannotRetireNewPackageOrBulk)
{
	const auto Root = Testing::CreateTestFixtureDirectory("UnicodeCookRename");
	auto Store = CreateLocalLooseCookOutputStore(Root, ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	auto Publish = [&](const std::string& Name) {
		std::vector<FCookSavePlan> Plans{MakeBulkPlan("/Game/" + Name, {std::byte{1}})};
		const std::array Auxiliary{BuildCookedRegistryIndex(Plans).value()};
		FCookState State{ECookTargetPlatform::Win64, ECookTargetProfile::Game,
			{{Plans[0].GetPackagePath().ToString(), {}, 1, "bulk-test"}}};
		FCookRunResult Result;
		return Store->Publish(Plans, Auxiliary, State, Result);
	};
	ASSERT_TRUE(Publish("Äpfel"));
	const auto Before = FFileHelper::LoadFileToArray(Root / "CookManifest.bin").value();
	const bool Aliases = std::filesystem::exists(Root / "Content/Game/äpfel.dasset");
	const auto Result = Publish("äpfel");
	EXPECT_EQ(static_cast<bool>(Result), !Aliases) << FormatCookPublishError(Result);
	if (Aliases) EXPECT_EQ(FFileHelper::LoadFileToArray(Root / "CookManifest.bin").value(), Before);
	EXPECT_TRUE(std::filesystem::exists(Root / "Content/Game/äpfel.dasset"));
	EXPECT_TRUE(std::filesystem::exists(Root / "Content/Game/äpfel.dbulk"));
}

TEST(FCookOutputStoreTests, RestoresPriorOutputsOnMidCommitCancellation)
{
	const std::filesystem::path Root = std::filesystem::absolute(
		Durin::Testing::GetTestWorkDirectory() / "CookTransactionalRollback"
	);
	Durin::Testing::RemoveTestWorkDirectory(Root);
	auto MakeState = [](std::span<const FCookSavePlan> Plans) {
		FCookState State{ECookTargetPlatform::Win64, ECookTargetProfile::Game};
		for (const auto& Plan : Plans)
			State.Entries.push_back({Plan.GetPackagePath().ToString(), {}, 1, "bulk-test"});
		return State;
	};
	std::vector<FCookSavePlan> First{
		MakeBulkPlan("/Game/Transactional", {std::byte{1}, std::byte{2}}),
		MakeBulkPlan("/Game/Unchanged", {std::byte{3}})};
	std::vector<FCookAuxiliaryOutput> FirstAuxiliary{{
		ECookManifestEntryKind::ShaderLibrary, "Content/Shaders/ShaderLibrary.dslb",
		{std::byte{1}, std::byte{3}}}};
	FirstAuxiliary[0].Digest = FXxHash128::HashBuffer(FirstAuxiliary[0].Bytes);
	FirstAuxiliary.insert(FirstAuxiliary.begin(), BuildCookedRegistryIndex(First).value());
	auto Store = CreateLocalLooseCookOutputStore(Root, ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	FCookRunResult Result;
	FCookPublishResult PublishResult = Store->Publish(
		First, FirstAuxiliary, MakeState(First), Result);
	ASSERT_TRUE(PublishResult) << FormatCookPublishError(PublishResult);
	const auto PriorManifest = FFileHelper::LoadFileToArray(Root / "CookManifest.bin").value();
	const auto PriorState = FFileHelper::LoadFileToArray(Root / "Metadata/CookState.bin").value();

	std::vector<FCookSavePlan> Second{
		MakeBulkPlan("/Game/Transactional", {std::byte{9}, std::byte{8}, std::byte{7}}), First.back()};
	const auto ExpectedIndex = BuildCookedRegistryIndex(Second).value();
	const auto& Unchanged = std::get<FCookCapturedPackage>(First.back().GetSource());
	ObjectPackage::FPackageFileSummary Summary;
	ASSERT_TRUE(Summary.Read(Unchanged.PackageBytes, Unchanged.PackageBytes.size()));
	const auto FrontMatter = FByteView(Unchanged.PackageBytes).first(Summary.ImportOffset);
	Testing::FCookPlanFixture::Refer(Second.back(), FByteBuffer(FrontMatter.begin(), FrontMatter.end()));
	auto SecondIndex = BuildCookedRegistryIndex(Second).value();
	EXPECT_EQ(SecondIndex.Bytes, ExpectedIndex.Bytes);
	EXPECT_TRUE(std::get<FCookPublishedReference>(Second.back().GetSource()).FrontMatter.empty());
	const auto UnchangedTime = std::filesystem::last_write_time(Root / "Content/Game/Unchanged.dbulk");
	std::vector<FCookAuxiliaryOutput> SecondAuxiliary{{
		ECookManifestEntryKind::ShaderLibrary, "Content/Shaders/ShaderLibrary.dslb",
		{std::byte{9}, std::byte{7}, std::byte{5}}}};
	SecondAuxiliary[0].Digest = FXxHash128::HashBuffer(SecondAuxiliary[0].Bytes);
	SecondAuxiliary.insert(SecondAuxiliary.begin(), std::move(SecondIndex));
	// Cancel once the replacement bulk file is visible, before the package commit.
	PublishResult = Store->Publish(Second, SecondAuxiliary, MakeState(Second), Result, [&] {
		return std::filesystem::file_size(Root / "Content/Game/Transactional.dbulk") == Second.front().GetSegmentFileSize();
	});
	EXPECT_EQ(PublishResult.Status, ECookPublishStatus::Cancelled);
	ASSERT_TRUE(PublishResult.OperationCause);
	EXPECT_EQ(PublishResult.OperationCause->Error, ECookPublishOperationError::CancelledCommit);
	EXPECT_EQ(PublishResult.OperationCause->Stage, ECookOperationStage::CommitPackage);
	EXPECT_EQ(FFileHelper::LoadFileToArray(Root / "Content/Game/Transactional.dasset").value(), std::get<FCookCapturedPackage>(First.front().GetSource()).PackageBytes);
	EXPECT_EQ(FFileHelper::LoadFileToArray(Root / "Content/Game/Transactional.dbulk").value(), std::get<FCookCapturedPackage>(First.front().GetSource()).BulkBytes);
	EXPECT_EQ(FFileHelper::LoadFileToArray(Root / "Content/Shaders/ShaderLibrary.dslb").value(), FirstAuxiliary.back().Bytes);
	EXPECT_EQ(FFileHelper::LoadFileToArray(Root / "CookManifest.bin").value(), PriorManifest);
	EXPECT_EQ(FFileHelper::LoadFileToArray(Root / "Metadata/CookState.bin").value(), PriorState);
	EXPECT_EQ(std::filesystem::last_write_time(Root / "Content/Game/Unchanged.dbulk"), UnchangedTime);

	PublishResult = Store->Publish(Second, SecondAuxiliary, MakeState(Second), Result, [&] {
		return FFileHelper::LoadFileToArray(Root / CookLayout::State).value() != PriorState;
	});
	ASSERT_EQ(PublishResult.Status, ECookPublishStatus::Cancelled);
	ASSERT_TRUE(PublishResult.OperationCause);
	EXPECT_EQ(PublishResult.OperationCause->Stage, ECookOperationStage::CommitManifest);
	EXPECT_EQ(FFileHelper::LoadFileToArray(Root / CookLayout::State).value(), PriorState);
	EXPECT_EQ(FFileHelper::LoadFileToArray(Root / "CookManifest.bin").value(), PriorManifest);
	EXPECT_EQ(FFileHelper::LoadFileToArray(Root / "Content/Game/Transactional.dbulk").value(), std::get<FCookCapturedPackage>(First.front().GetSource()).BulkBytes);
}

TEST(FCookOutputStoreTests, RepairsCorruptReusedOutputAndRejectsCompetingWriter)
{
	const std::filesystem::path Root = std::filesystem::absolute(
		Durin::Testing::GetTestWorkDirectory() / "CookRepairAndLock"
	);
	Durin::Testing::RemoveTestWorkDirectory(Root);
	std::vector<FCookSavePlan> Plans{MakeBulkPlan("/Game/Repair", FByteBuffer(2 * 1024 * 1024 + 17, std::byte{4}))};
	const std::array Auxiliary{BuildCookedRegistryIndex(Plans).value()};
	FCookState State{ECookTargetPlatform::Win64, ECookTargetProfile::Game, {{Plans[0].GetPackagePath().ToString(), {}, 1, "bulk-test"}}};
	auto Store = CreateLocalLooseCookOutputStore(Root, ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	FCookRunResult Result;
	FCookPublishResult PublishResult = Store->Publish(Plans, Auxiliary, State, Result);
	ASSERT_TRUE(PublishResult) << FormatCookPublishError(PublishResult);
	const std::array<std::byte, 1> Corrupt{std::byte{0}};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Corrupt, Root / "Content/Game/Repair.dbulk"));
	PublishResult = Store->Publish(Plans, Auxiliary, State, Result);
	ASSERT_TRUE(PublishResult) << FormatCookPublishError(PublishResult);
	Durin::FByteBuffer Repaired;
	auto RepairedRead = FFileHelper::LoadFileToArray(Root / "Content/Game/Repair.dbulk");
	ASSERT_TRUE(RepairedRead) << RepairedRead.error().GetMessage();
	Repaired = std::move(*RepairedRead);
	EXPECT_EQ(Repaired, std::get<FCookCapturedPackage>(Plans[0].GetSource()).BulkBytes);

	// Metadata-only references never need the old payload in memory. Verify again
	// under the writer lock; a changed reference cannot be repaired from no bytes.
	auto References = Plans;
	Testing::FCookPlanFixture::Refer(References[0]);
	const auto PriorManifest = FFileHelper::LoadFileToArray(Root / "CookManifest.bin");
	const auto PriorState = FFileHelper::LoadFileToArray(Root / "Metadata/CookState.bin");
	ASSERT_TRUE(PriorManifest); ASSERT_TRUE(PriorState);
	PublishResult = Store->Publish(References, Auxiliary, State, Result);
	ASSERT_TRUE(PublishResult) << FormatCookPublishError(PublishResult);
	auto EmptyCapture = References;
	EmptyCapture[0] = Testing::FCookPlanFixture::Make(Plans[0].GetPackagePath(), {});
	PublishResult = Store->Publish(EmptyCapture, Auxiliary, State, Result);
	ASSERT_TRUE(PublishResult.ValidationCause);
	EXPECT_EQ(PublishResult.ValidationCause->Error, ECookPublishValidationError::Plan);
	auto WrongDigest = References;
	Testing::FCookPlanFixture::Refer(WrongDigest[0], {}, true);
	PublishResult = Store->Publish(WrongDigest, Auxiliary, State, Result);
	EXPECT_FALSE(PublishResult);
	ASSERT_TRUE(PublishResult.ValidationCause);
	EXPECT_EQ(PublishResult.ValidationCause->Error, ECookPublishValidationError::ReusedOutput);
	for (const bool Missing : {false, true}) {
		if (Missing) ASSERT_TRUE(std::filesystem::remove(Root / "Content/Game/Repair.dbulk"));
		else {
			auto SameSizeCorrupt = std::get<FCookCapturedPackage>(Plans[0].GetSource()).BulkBytes;
			SameSizeCorrupt.back() ^= std::byte{1};
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(SameSizeCorrupt, Root / "Content/Game/Repair.dbulk"));
		}
		PublishResult = Store->Publish(References, Auxiliary, State, Result);
		EXPECT_FALSE(PublishResult);
		ASSERT_TRUE(PublishResult.ValidationCause);
		EXPECT_EQ(PublishResult.ValidationCause->Error, ECookPublishValidationError::ReusedOutput);
		EXPECT_EQ(PublishResult.ValidationCause->Path, "Content/Game/Repair.dbulk");
		EXPECT_EQ(FFileHelper::LoadFileToArray(Root / "CookManifest.bin").value(), *PriorManifest);
		EXPECT_EQ(FFileHelper::LoadFileToArray(Root / "Metadata/CookState.bin").value(), *PriorState);
		EXPECT_FALSE(std::filesystem::exists(Root / ".durin-cook-writer"));
		ASSERT_TRUE(Store->Publish(Plans, Auxiliary, State, Result));
	}
	PublishResult = Store->Publish(References, Auxiliary, State, Result, [] { return true; });
	EXPECT_EQ(PublishResult.Status, ECookPublishStatus::Cancelled);

	ASSERT_TRUE(std::filesystem::create_directory(Root / ".durin-cook-writer"));
	PublishResult = Store->Publish(Plans, Auxiliary, State, Result);
	EXPECT_FALSE(PublishResult);
	EXPECT_EQ(PublishResult.Status, ECookPublishStatus::Failed);
	ASSERT_TRUE(PublishResult.OperationCause);
	EXPECT_EQ(PublishResult.OperationCause->Error, ECookPublishOperationError::WriterLock);
	EXPECT_EQ(PublishResult.OperationCause->Stage, ECookOperationStage::WriterLock);
	EXPECT_EQ(PublishResult.OperationCause->Path, Root / ".durin-cook-writer");
	std::filesystem::remove(Root / ".durin-cook-writer");
}

TEST(FCookOutputStoreTests, CleansOnlyPreviousManifestOwnedStaleFiles)
{
	const std::filesystem::path Root = std::filesystem::absolute(
		Durin::Testing::GetTestWorkDirectory() / "CookStaleCleanup"
	);
	Durin::Testing::RemoveTestWorkDirectory(Root);
	FCookSavePlan Keep = MakeBulkPlan("/Game/Keep", {std::byte{1}});
	FCookSavePlan Stale = MakeBulkPlan("/Game/Stale", {std::byte{2}});
	auto StateFor = [](std::span<const FCookSavePlan> Plans) {
		FCookState State{ECookTargetPlatform::Win64, ECookTargetProfile::Game};
		for (const FCookSavePlan& Plan : Plans)
			State.Entries.push_back({Plan.GetPackagePath().ToString(), {}, 1, "bulk-test"});
		return State;
	};
	std::vector<FCookSavePlan> First{Keep, Stale};
	auto Store = CreateLocalLooseCookOutputStore(Root, ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	FCookRunResult Result;
	FCookPublishResult PublishResult = Store->Publish(First, std::array{BuildCookedRegistryIndex(First).value()}, StateFor(First), Result);
	ASSERT_TRUE(PublishResult) << FormatCookPublishError(PublishResult);
	const std::array<std::byte, 1> UnownedBytes{std::byte{9}};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(UnownedBytes, Root / "unowned.bin"));
	std::vector<FCookSavePlan> Second{Keep};
	PublishResult = Store->Publish(Second, std::array{BuildCookedRegistryIndex(Second).value()}, StateFor(Second), Result);
	ASSERT_TRUE(PublishResult) << FormatCookPublishError(PublishResult);
	EXPECT_FALSE(std::filesystem::exists(Root / "Content/Game/Stale.dasset"));
	EXPECT_FALSE(std::filesystem::exists(Root / "Content/Game/Stale.dbulk"));
	EXPECT_TRUE(std::filesystem::exists(Root / "Content/Game/Keep.dasset"));
	EXPECT_TRUE(std::filesystem::exists(Root / "unowned.bin"));
}

TEST(FCookDependencyTests, AssetAdapterPreservesFailureClassification)
{
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreateProjectContent("/Game/Cause", Path));
	FCookBuildDependencyGraph Graph;
	std::vector<FCookPackageBuildInputs> Inputs{{Path, {
		{ECookBuildDependencyKind::SourcePackage, "source", {}},
		{ECookBuildDependencyKind::SourcePackage, "source", {}}}, {}}};
	auto Rejected = Graph.Initialize(Inputs);
	ASSERT_FALSE(Rejected);
	const auto AssetResult = Rejected.ToInputResult();
	Rejected = {};
	Inputs.clear();
	EXPECT_FALSE(AssetResult);
	EXPECT_EQ(AssetResult.Status, ECookInputStatus::InvalidDependency);
	EXPECT_FALSE(AssetResult.ToString().empty());

	const auto Success = FCookDependencyGraphResult{}.ToInputResult();
	EXPECT_TRUE(Success);

}

TEST(FCookDependencyTests, CodecFailuresRetainIdentityAndClearOutputs)
{
	std::vector<FCookBuildDependency> Records{{ECookBuildDependencyKind::ExternalFile, "source", {std::byte{1}}}};
	Records.push_back(Records.front());
	FByteBuffer Bytes{std::byte{7}};
	const auto Duplicate = EncodeCookBuildDependencies(Records, Bytes);
	Records.clear();
	EXPECT_FALSE(Duplicate);
	EXPECT_EQ(Duplicate.Error, ECookDependencyCodecError::Duplicate);
	EXPECT_EQ(Duplicate.Kind, ECookBuildDependencyKind::ExternalFile);
	EXPECT_EQ(Duplicate.LogicalName, "source");
	EXPECT_EQ(Duplicate.RecordIndex, 1u);
	EXPECT_TRUE(Bytes.empty());
	Records.push_back({ECookBuildDependencyKind::ExternalFile, "valid", {}});
	ASSERT_TRUE(EncodeCookBuildDependencies(Records, Bytes));
	Bytes.push_back(std::byte{0});
	const auto Trailing = DecodeCookBuildDependencies(Bytes, Records);
	EXPECT_FALSE(Trailing);
	EXPECT_EQ(Trailing.Error, ECookDependencyCodecError::TrailingBytes);
	EXPECT_EQ(Trailing.RemainingBytes, 1u);
	EXPECT_TRUE(Records.empty());
}

TEST(FCookDependencyTests, CanonicalFramingAndBoundedDecoding)
{
	using K = ECookBuildDependencyKind;
	std::vector<FCookBuildDependency> Records = {
		{K::ConfigurationValue, "bc", {std::byte{'a'}}},
		{K::ExternalFile, "source", {std::byte{1}, std::byte{2}}}};
	FByteBuffer First, Second;
	ASSERT_TRUE(EncodeCookBuildDependencies(Records, First));
	std::ranges::reverse(Records);
	ASSERT_TRUE(EncodeCookBuildDependencies(Records, Second));
	EXPECT_EQ(First, Second);
	std::vector<FCookBuildDependency> Decoded;
	ASSERT_TRUE(DecodeCookBuildDependencies(First, Decoded));
	ASSERT_EQ(Decoded.size(), 2u);
	EXPECT_EQ(Decoded, Records);
	FXxHash128 Before, After;
	ASSERT_TRUE(FingerprintCookBuildDependencies(Records, Before));
	Records.back().LogicalName = "b";
	Records.back().Value = {std::byte{'c'}, std::byte{'a'}};
	ASSERT_TRUE(FingerprintCookBuildDependencies(Records, After));
	EXPECT_NE(Before, After);
	Records.push_back(Records.front());
	EXPECT_FALSE(EncodeCookBuildDependencies(Records, Second));
	EXPECT_TRUE(Second.empty());
	for (size_t Size = 0; Size < First.size(); ++Size)
	{
		EXPECT_FALSE(DecodeCookBuildDependencies(FByteView(First).first(Size), Decoded));
		EXPECT_TRUE(Decoded.empty());
	}
	auto Bad = First;
	Bad.push_back(std::byte{0});
	EXPECT_FALSE(DecodeCookBuildDependencies(Bad, Decoded));
	Bad = First; Bad[8] = std::byte{255};
	EXPECT_FALSE(DecodeCookBuildDependencies(Bad, Decoded));
	Bad = First; Bad[4] = std::byte{255};
	EXPECT_FALSE(DecodeCookBuildDependencies(Bad, Decoded));
	Records = {{K::ExternalFile, std::string(4097, 'x'), {}}};
	EXPECT_FALSE(EncodeCookBuildDependencies(Records, Second));
	Records = {{K::ConfigurationValue, "oversized", FByteBuffer(MaximumCookDependencyValueBytes + 1)}};
	EXPECT_FALSE(EncodeCookBuildDependencies(Records, Second));
}

TEST(FCookDependencyTests, DirectTransitiveCyclesAndSharedInputValues)
{
	using K = ECookBuildDependencyKind;
	auto Path = [](std::string_view Name) {
		FPackagePath Result;
		EXPECT_TRUE(FPackagePath::TryCreateProjectContent(Name, Result));
		return Result;
	};
	const auto A = Path("/Game/A"), B = Path("/Game/B"), C = Path("/Game/C");
	std::vector<FCookPackageBuildInputs> Graph = {
		{A, {{K::SourcePackage, A.ToString(), {std::byte{1}}}}, {{B, false}}},
		{B, {{K::SourcePackage, B.ToString(), {std::byte{2}}}}, {{C, true}}},
		{C, {{K::SourcePackage, C.ToString(), {std::byte{3}}},
			{K::OwnedBulk, C.ToString(), {std::byte{4}}}}, {{A, true}}}};
	auto Hash = [&] {
		FCookExpandedDependencies Expanded;
		FCookBuildDependencyGraph Prepared;
		EXPECT_TRUE(Prepared.Initialize(Graph));
		EXPECT_TRUE(Prepared.Expand(A, Expanded));
		return Expanded.Fingerprint;
	};
	const auto Direct = Hash();
	Graph[2].Inputs.back().Value[0] = std::byte{5};
	EXPECT_EQ(Direct, Hash()); // A directly observes B source/bulk only.
	Graph[0].Packages[0].bTransitive = true;
	const auto Transitive = Hash();
	Graph[2].Inputs.back().Value[0] = std::byte{6};
	EXPECT_NE(Transitive, Hash()); // Cycle terminates; C bulk invalidates A.
	const auto Stable = Hash();
	std::ranges::reverse(Graph);
	EXPECT_EQ(Stable, Hash());
	FCookBuildDependencyGraph Prepared;
	ASSERT_TRUE(Prepared.Initialize(Graph));
	Graph.clear();
	FCookExpandedDependencies Expanded;
	ASSERT_TRUE(Prepared.Expand(A, Expanded));
	FXxHash128 Retained;
	ASSERT_TRUE(FingerprintCookBuildDependencies(Expanded.Records, Retained));
	EXPECT_EQ(Retained, Stable);
	Graph = {{A, {{K::SourcePackage, A.ToString(), {}}}, {{B, true}, {B, false}}}};
	const auto Declaration = Prepared.Initialize(Graph);
	EXPECT_FALSE(Declaration);
	EXPECT_EQ(Declaration.Error, ECookDependencyGraphError::Declaration);
	EXPECT_EQ(Declaration.Package, A);
	EXPECT_EQ(Declaration.Dependency, B);
	const auto Cleared = Prepared.Expand(A, Expanded);
	EXPECT_FALSE(Cleared);
	EXPECT_EQ(Cleared.Error, ECookDependencyGraphError::MissingPackage);
	EXPECT_TRUE(Expanded.Records.empty());
	Graph.front().Packages.pop_back();
	ASSERT_TRUE(Prepared.Initialize(Graph));
	const auto Missing = Prepared.Expand(A, Expanded);
	EXPECT_FALSE(Missing);
	EXPECT_EQ(Missing.Error, ECookDependencyGraphError::MissingSource);
	EXPECT_EQ(Missing.Dependency, B);
	EXPECT_TRUE(Expanded.Records.empty());
	Graph.front().Packages.clear();
	Graph.front().Inputs.push_back(Graph.front().Inputs.front());
	const auto Codec = Prepared.Initialize(Graph);
	EXPECT_FALSE(Codec);
	EXPECT_EQ(Codec.Error, ECookDependencyGraphError::Codec);
	ASSERT_TRUE(Codec.CodecCause);
	EXPECT_EQ(Codec.CodecCause->Error, ECookDependencyCodecError::Duplicate);
	EXPECT_EQ(Codec.CodecCause->LogicalName, A.ToString());
	FXxHash128 FailedFingerprint{1, 2};
	const auto Fingerprinted = FingerprintCookBuildDependencies(Graph.front().Inputs, FailedFingerprint);
	EXPECT_FALSE(Fingerprinted);
	EXPECT_EQ(Fingerprinted.Error, ECookDependencyCodecError::Duplicate);
	EXPECT_EQ(FailedFingerprint, FXxHash128{});
}

TEST(FCookedCatalogTests, RejectsDuplicateInvalidAndCollidingPackageIds)
{
	using namespace Durin;
	FPackagePath A, B;
	ASSERT_TRUE(FPackagePath::TryCreateProjectContent("/Game/A", A));
	ASSERT_TRUE(FPackagePath::TryCreateProjectContent("/Game/B", B));
	AssetPrivate::FCookedPackageIndex Index(2);
	const AssetPrivate::FCookedPackageIdentity Identity{{1, 2}, EPackageExtension::Asset};
	EXPECT_FALSE(Index.Add({}, A, Identity));
	ASSERT_TRUE(Index.Add(A.GetPackageId(), A, Identity));
	EXPECT_FALSE(Index.Add(A.GetPackageId(), A, Identity));
	EXPECT_FALSE(Index.Add(A.GetPackageId(), B, Identity));
	ASSERT_TRUE(Index.Find(A));
	EXPECT_EQ(Index.Find(A)->Digest, Identity.Digest);
	EXPECT_FALSE(Index.Find(B));
	AssetPrivate::FCookedPackageIndex Conflicting(1);
	ASSERT_TRUE(Conflicting.Add(A.GetPackageId(), B, Identity));
	EXPECT_FALSE(Conflicting.Find(A));
}
