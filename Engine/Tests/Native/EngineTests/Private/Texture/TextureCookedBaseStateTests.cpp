#include "NativeCookFixture.h"
#include "NativeDObjectTestSupport.h"
#include "NativeTaskEnvironment.h"
#include "NativePackageTestSupport.h"
#include "Texture/Texture2D.h"
#include "Tasks/TaskScheduler.h"
#include "Tasks/Task.h"
#include "DObject/Package.h"
#include "Misc/UnifiedError.h"
#include "TextureTestSupport.h"
#include "NativePackageUnloadTestSupport.h"
#include "DObject/StrongObjectPtr.h"

#include "Asset/Load.h"
#include "Asset/RegistryOperations.h"
#include "NativeAssetTestSupport.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "Texture/TextureCube.h"
#include "Texture/TextureCubeData.h"
#include "Texture/VolumeTexture.h"
#include "Misc/MountPathTestSupport.h"

namespace
{
	constexpr std::string_view FixtureDirectory = "TextureCookedBaseState";

	auto CopyFixtureTree(std::string_view Name) -> std::filesystem::path
	{
		const std::filesystem::path Source =
			std::filesystem::path(DURIN_TEST_DATA_DIR) / FixtureDirectory / Name;
		const std::filesystem::path Destination =
			Durin::Testing::GetTestWorkDirectory() / std::string(Name);
		Durin::Testing::RemoveTestWorkDirectory(Destination);
		std::filesystem::create_directories(Destination);
		std::filesystem::copy(Source, Destination / "Content",
			std::filesystem::copy_options::recursive
				| std::filesystem::copy_options::overwrite_existing);
		EXPECT_TRUE(Durin::Testing::WriteCookFixtureManifest(Destination,
			{"Game/Texture2D.dasset", "Game/TextureCube.dasset", "Game/VolumeTexture.dasset"}));
		return Destination;
	}

	auto ExpectNoAuthoredState(const std::filesystem::path& Path,
		std::string_view PackageIdentity) -> void
	{
		Durin::FPackagePath PackagePath;
		ASSERT_TRUE(Durin::FPackagePath::TryCreate(PackageIdentity, PackagePath)
			|| Durin::FPackagePath::TryCreateProjectContent(PackageIdentity, PackagePath));
		Durin::ObjectPackage::FLinkerTables Linker;
		ASSERT_TRUE(Durin::Testing::ReadTestLinker(Path, PackagePath, Linker));
		EXPECT_EQ(Durin::Testing::FindTestTag(Linker, "Source"), nullptr);
		EXPECT_EQ(Durin::Testing::FindTestTag(Linker, "AssetImportData"), nullptr);
	}

	template<class T>
	auto ExpectLazyCookedInstall(T& Texture) -> void
	{
		const Durin::DTexture& BaseTexture = Texture;
		// PostLoad may read bulk data in the background. Observe getter purity
		// after that read settles, without pumping CPU-product publication.
		const auto ReadDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (BaseTexture.GetCookedPlatformData().GetState() == Durin::EBulkDataState::Loading
			&& std::chrono::steady_clock::now() < ReadDeadline) std::this_thread::yield();
		ASSERT_NE(BaseTexture.GetCookedPlatformData().GetState(), Durin::EBulkDataState::Loading);
		const Durin::EBulkDataState BulkState =
			BaseTexture.GetCookedPlatformData().GetState();
		const auto* Resource = BaseTexture.GetResource();
		const bool bCacheComplete = BaseTexture.IsAsyncCacheComplete();
		EXPECT_EQ(Texture.GetPlatformData(), nullptr);
		EXPECT_FALSE(BaseTexture.HasPlatformData());
		EXPECT_EQ(BaseTexture.GetCookedPlatformData().GetState(), BulkState);
		EXPECT_EQ(BaseTexture.GetResource(), Resource);
		EXPECT_EQ(BaseTexture.IsAsyncCacheComplete(), bCacheComplete);
		ASSERT_TRUE(Texture.FinishCachePlatformData());
		ASSERT_NE(Texture.GetPlatformData(), nullptr);
		const auto* Installed = Texture.GetPlatformData();
		const auto InstalledPlatformDataIdentity = Texture.GetPlatformDataShared();
		ASSERT_TRUE(Texture.FinishCachePlatformData());
		EXPECT_EQ(Texture.GetPlatformData(), Installed);
		EXPECT_EQ(Texture.GetPlatformDataShared(), InstalledPlatformDataIdentity);
		Durin::TStrongObjectPtr<T> Offline(Durin::NewObject<T>(Durin::GetTransientPackage(), Durin::FName{}));
		const_cast<Durin::FBulkData&>(Offline->GetCookedPlatformData()) = Texture.GetCookedPlatformData();
		Offline->PostLoad();
		EXPECT_FALSE(Offline->HasPlatformData());
		// Finish is completion-only; simple tools explicitly request synchronous caching.
		EXPECT_FALSE(Offline->FinishCachePlatformData(1e-12));
		EXPECT_FALSE(Offline->HasPlatformData());
		Offline->CachePlatformData();
		EXPECT_TRUE(Offline->HasPlatformData());
	}
}

// Opt-in authoring utility. See Data/TextureCookedBaseState for the publication steps.
TEST(TextureFixtureGeneration, DISABLED_CookBaseState)
{
	using namespace Durin;
	const auto Root = Testing::GetTestWorkDirectory() / FixtureDirectory;
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/Game/", (Root / "Source").generic_string());
	auto MakePackage = [](std::string_view Name) {
		FPackagePath Path;
		EXPECT_TRUE(FPackagePath::TryCreate(std::format("/Game/{}", Name), Path));
		return CreatePackage(Path);
	};

	auto Pixels = Image::FImage::TryCreate({.Width = 2, .Height = 1,
		.Format = Image::ERawImageFormat::RGBA8}, FByteBuffer(8, std::byte{0xff}));
	ASSERT_TRUE(Pixels);
	FTextureSource Source;
	ASSERT_TRUE(Source.Init2D(Pixels->GetView(), 4));
	auto* Texture = NewObject<DTexture2D>(MakePackage("Texture2D"), "Texture2D");
	Texture->SetSource(std::move(Source));

	auto Face = Image::FImage::TryCreate({.Width = 1, .Height = 1,
		.Format = Image::ERawImageFormat::RGBA8}, FByteBuffer(4, std::byte{0xff}));
	ASSERT_TRUE(Face);
	FTextureCubeFaceImages Faces;
	Faces.SourceChannelCount = 4;
	Faces.Faces.fill(*Face);
	FTextureSource CubeSource;
	ASSERT_TRUE(CubeSource.InitCube(Faces));
	auto* Cube = NewObject<DTextureCube>(MakePackage("TextureCube"), "TextureCube");
	Cube->SetSource(std::move(CubeSource));
	Cube->SetBuildSettings(ETextureCubeSourceLayout::SixFaces, 4, 0, 1, 1, true);

	FVolumeTextureSourceData Voxels;
	constexpr uint32 Side = 65;
	Voxels.Width = Voxels.Height = Voxels.Depth = Side;
	ASSERT_TRUE(Voxels.Voxels.UpdatePayload(FByteBuffer(Side * Side * Side, std::byte{0x7f})));
	auto VolumeSource = PrepareVolumeTextureSource(Voxels);
	ASSERT_TRUE(VolumeSource);
	auto* Volume = NewObject<DVolumeTexture>(MakePackage("VolumeTexture"), "VolumeTexture");
	Volume->SetSource(std::move(*VolumeSource));

	FCookContext Cook(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	for (auto* Package : {Texture->GetPackage(), Cube->GetPackage(), Volume->GetPackage()})
	{
		const auto Result = Cook.AddPackage(Package);
		ASSERT_TRUE(Result) << FormatCookPlanError(Result.Error);
	}
	ASSERT_TRUE(Testing::PublishCookFixture(Cook, Root / "Cooked"));
	const auto Game = Root / "Cooked/Content/Game";
	EXPECT_TRUE(std::filesystem::exists(Game / "VolumeTexture.dbulk"));
	EXPECT_FALSE(std::filesystem::exists(Game / "Texture2D.dbulk"));
	EXPECT_FALSE(std::filesystem::exists(Game / "TextureCube.dbulk"));
}

TEST_F(FTextureCookedBaseStateTests, CookedFixturesKeepNativePlatformDataIdentities)
{
	std::optional<Durin::UnifiedError::FError> Texture2DLoadError;
	std::optional<Durin::UnifiedError::FError> TextureCubeLoadError;
	std::optional<Durin::UnifiedError::FError> VolumeLoadError;
	const std::filesystem::path Root = CopyFixtureTree("CookedPackages");
	ASSERT_NO_FATAL_FAILURE(ExpectNoAuthoredState(
		Root / "Content/Game/Texture2D.dasset", "/Game/Texture2D"));
	ASSERT_NO_FATAL_FAILURE(ExpectNoAuthoredState(
		Root / "Content/Game/TextureCube.dasset", "/Game/TextureCube"));
	ASSERT_NO_FATAL_FAILURE(ExpectNoAuthoredState(
		Root / "Content/Game/VolumeTexture.dasset", "/Game/VolumeTexture"));
	for (const std::string Name : {"Texture2D", "TextureCube", "VolumeTexture"})
	{
		Durin::FPackagePath PackagePath;
		ASSERT_TRUE(Durin::FPackagePath::TryCreateProjectContent("/Game/" + Name, PackagePath));
		Durin::ObjectPackage::FLinkerTables Linker;
		ASSERT_TRUE(Durin::Testing::ReadTestLinker(Root / "Content/Game" / (Name + ".dasset"), PackagePath, Linker));
		const auto* Platform = Durin::Testing::FindTestTag(Linker, "PlatformData");
		ASSERT_NE(Platform, nullptr);
		EXPECT_EQ(Platform->DeclaringType, "Durin::D" + Name);
	}

	Durin::Testing::FScopedAssetRuntimeForTests AssetRuntime;
	ASSERT_TRUE(AssetRuntime.RestartCooked(Root, "Game"));
	std::optional<Durin::Testing::FScopedTaskEnvironment> Workers(std::in_place);
	ASSERT_FALSE(Durin::IsGameThreadAcceptingTasks());
	ASSERT_TRUE(Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation));

	Durin::FPackagePath Texture2DPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreateProjectContent(
		"/Game/Texture2D", Texture2DPath));
	ASSERT_TRUE(Durin::FindPackageExact(Texture2DPath));
	Durin::DTexture2D* Texture2D = nullptr;
	const auto Texture2DLoad = Durin::LoadObject<Durin::DTexture2D>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Texture2DPath), &Texture2DLoadError);
	Texture2D = Texture2DLoad;
	ASSERT_TRUE(Texture2DLoad) << (Texture2DLoadError ? Texture2DLoadError->ToString() : "");
	ASSERT_NE(Texture2D, nullptr);
	EXPECT_FALSE(Texture2D->HasAnyObjectFlags(Durin::EObjectFlags::Standalone));
	EXPECT_FALSE(Texture2D->GetSource().IsValid());
	EXPECT_EQ(Texture2D->GetAssetImportData(), nullptr);

	Durin::FPackagePath TextureCubePath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreateProjectContent(
		"/Game/TextureCube", TextureCubePath));
	ASSERT_TRUE(Durin::FindPackageExact(TextureCubePath));
	Durin::DTextureCube* TextureCube = nullptr;
	const auto TextureCubeLoad = Durin::LoadObject<Durin::DTextureCube>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(TextureCubePath), &TextureCubeLoadError);
	TextureCube = TextureCubeLoad;
	ASSERT_TRUE(TextureCubeLoad) << (TextureCubeLoadError ? TextureCubeLoadError->ToString() : "");
	ASSERT_NE(TextureCube, nullptr);
	EXPECT_FALSE(TextureCube->HasAnyObjectFlags(Durin::EObjectFlags::Standalone));
	EXPECT_FALSE(TextureCube->GetSource().IsValid());
	EXPECT_EQ(TextureCube->GetAssetImportData(), nullptr);

	Durin::FPackagePath VolumePath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreateProjectContent(
		"/Game/VolumeTexture", VolumePath));
	ASSERT_TRUE(Durin::FindPackageExact(VolumePath));
	Durin::DVolumeTexture* Volume = nullptr;
	const auto VolumeLoad = Durin::LoadObject<Durin::DVolumeTexture>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(VolumePath), &VolumeLoadError);
	Volume = VolumeLoad;
	ASSERT_TRUE(VolumeLoad) << (VolumeLoadError ? VolumeLoadError->ToString() : "");
	ASSERT_NE(Volume, nullptr);
	EXPECT_FALSE(Volume->HasAnyObjectFlags(Durin::EObjectFlags::Standalone));
	EXPECT_FALSE(Volume->GetSource().IsValid());
	EXPECT_EQ(Volume->GetAssetImportData(), nullptr);
	Workers.reset();
	ASSERT_FALSE(Durin::IsTaskSchedulerRunning());
	ASSERT_NO_FATAL_FAILURE(ExpectLazyCookedInstall(*Texture2D));
	ASSERT_TRUE(Texture2D->GetPlatformData()->IsValid());
	EXPECT_EQ(Texture2D->GetPlatformData()->Mips.front().Width, 2u);
	EXPECT_EQ(Texture2D->GetPlatformData()->Mips.front().Height, 1u);
	ASSERT_NO_FATAL_FAILURE(ExpectLazyCookedInstall(*TextureCube));
	ASSERT_TRUE(TextureCube->GetPlatformData()->IsValid());
	EXPECT_EQ(TextureCube->GetSizeX(), 1u);
	ASSERT_NO_FATAL_FAILURE(ExpectLazyCookedInstall(*Volume));
	ASSERT_TRUE(Volume->GetPlatformData()->IsValid());
	EXPECT_EQ(Volume->GetPlatformData()->Mips.front().Width, 65u);
	EXPECT_EQ(Volume->GetPlatformData()->Mips.front().Height, 65u);
	EXPECT_EQ(Volume->GetPlatformData()->Mips.front().Depth, 65u);
	EXPECT_EQ(Volume->GetPlatformData()->PixelFormat, Durin::EPixelFormat::R8_UNORM);
	ASSERT_TRUE(Durin::UnloadPackage(Texture2DPath));
	if (Durin::FindResidentPackage(TextureCubePath)) { ASSERT_TRUE(Durin::UnloadPackage(TextureCubePath)); }
	if (Durin::FindResidentPackage(VolumePath)) { ASSERT_TRUE(Durin::UnloadPackage(VolumePath)); }
	EXPECT_FALSE(Durin::IsTaskSchedulerRunning());
	EXPECT_FALSE(Durin::IsGameThreadAcceptingTasks());
	// Background work can also finish without installing a Game task executor.
	Workers.emplace();
	const auto AsyncReload = Durin::LoadObject<Durin::DTexture2D>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(Texture2DPath), Durin::EObjectLoadFlags::NoWarn);
	ASSERT_TRUE(AsyncReload);
	EXPECT_FALSE(AsyncReload->HasPlatformData());
	EXPECT_FALSE(AsyncReload->IsAsyncCacheComplete());
	ASSERT_TRUE(AsyncReload->FinishCachePlatformData(10.0));
	EXPECT_TRUE(AsyncReload->HasPlatformData());
	EXPECT_FALSE(Durin::IsGameThreadAcceptingTasks());
	ASSERT_TRUE(Durin::UnloadPackage(Texture2DPath));
}

TEST_F(FTextureCookedBaseStateTests, AssetShutdownRetiresDecodesAndPublicationsWithoutPumpingUnrelatedWork)
{
	using namespace Durin;
	Testing::FScopedTaskEnvironment Workers;
	Testing::FScopedAssetRuntimeForTests Runtime;
	ASSERT_TRUE(Runtime.RestartCooked(CopyFixtureTree("CookedPackages"), "Game"));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreateProjectContent("/Game/Texture2D", Path));
	ASSERT_TRUE(FindPackageExact(Path));
	auto* Loaded = LoadObject<DTexture2D>(Testing::MakePackageLeafAssetObjectPathForTests(Path), EObjectLoadFlags::NoWarn);
	ASSERT_TRUE(Loaded);
	TStrongObjectPtr<DTexture2D> Offline(NewObject<DTexture2D>(GetTransientPackage(), FName{}));
	const_cast<FBulkData&>(Offline->GetCookedPlatformData()) = Loaded->GetCookedPlatformData();
	Offline->PostLoad();
	ASSERT_FALSE(Offline->IsAsyncCacheComplete());

	ASSERT_TRUE(InitializeGameThreadTaskExecutor());
	TStrongObjectPtr<DTexture2D> Automatic(NewObject<DTexture2D>(GetTransientPackage(), FName{}));
	const_cast<FBulkData&>(Automatic->GetCookedPlatformData()) = Loaded->GetCookedPlatformData();
	Automatic->PostLoad();
	ASSERT_FALSE(Automatic->IsAsyncCacheComplete());
	auto Unrelated = Tasks::Launch("Unrelated game callback", [] {}, Tasks::ETaskPriority::Default,
		Tasks::EExtendedTaskPriority::GameThreadNormalPri);
	ShutdownAssetRuntime();
	EXPECT_FALSE(Unrelated.IsCompleted());
	EXPECT_TRUE(Offline->IsAsyncCacheComplete());
	EXPECT_TRUE(Automatic->IsAsyncCacheComplete());
	ProcessThreadUntilIdle();
	EXPECT_TRUE(Unrelated.IsCompleted());
	EXPECT_FALSE(Automatic->HasPlatformData());
	EXPECT_FALSE(Offline->HasPlatformData());
}
