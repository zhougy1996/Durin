#include "NativePackageNotificationTestSupport.h"
#include "Texture/Texture2D.h"
#include "Tasks/TaskScheduler.h"
#include "NativePackageUnloadTestSupport.h"
#include "Asset/PackageSerialization.h"
#include "Import/TextureFileImport.h"
#include "FileHelpers.h"
#include "AssetForge/Builtins/Texture2DImport.h"
#include "Asset/AssetCompilingManager.h"
#include "Asset/AssetImportData.h"
#include "Asset/Load.h"
#include "Asset/PackageInventory.h"
#include "AssetRegistry/Publication.h"
#include "AssetRegistry/Scan.h"
#include "AssetTools/IAssetTools.h"
#include "AssetRegistry/Catalog.h"
#include "NativeDObjectTestSupport.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/PackagePersistence.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageWriter.h"
#include "Misc/Paths.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeTestSupport.h"
#include "Texture/TexturePlatformDataTestFixtures.h"
#include "Threading/RunnableThread.h"

#include <gtest/gtest.h>

namespace
{
	using namespace Durin;

	using namespace Durin::AssetForge::Builtins;

	auto MakeNormalPixels(bool bVaried) -> FByteBuffer
	{
		FByteBuffer Bytes(16 * 4);
		for (size_t Index = 0; Index < 16; ++Index)
		{
			Bytes[Index * 4] = std::byte(bVaried ? (Index % 2 ? 153 : 102) : 128);
			Bytes[Index * 4 + 1] = std::byte(128);
			Bytes[Index * 4 + 2] = std::byte(bVaried ? 252 : 255);
			Bytes[Index * 4 + 3] = std::byte(255);
		}
		return Bytes;
	}
}

TEST(FTextureFileImportTests, InfersSemanticFilenameTokensWithoutSubstringMatches)
{
	EXPECT_EQ(FPreparedTexture2DImport{.Filename = "/art/Brick_NORMAL.PNG"}.InferUsage(), ETextureUsage::Normal);
	EXPECT_EQ(FPreparedTexture2DImport{.Filename = "Brick_n.tga"}.InferUsage(), ETextureUsage::Normal);
	EXPECT_EQ(FPreparedTexture2DImport{.Filename = "Brick_ORM.png"}.InferUsage(), ETextureUsage::DataMask);
	EXPECT_EQ(FPreparedTexture2DImport{.Filename = "Brick_roughness.png"}.InferUsage(), ETextureUsage::DataMask);
	EXPECT_EQ(FPreparedTexture2DImport{.Filename = "/normal/abnormal.png"}.InferUsage(), ETextureUsage::Color);
	EXPECT_EQ(FPreparedTexture2DImport{.Filename = "Brick_basecolor.png"}.InferUsage(), ETextureUsage::Color);
}

TEST(FTextureFileImportTests, RecognizesNormalVectorsButRespectsExplicitColorAndMaskNames)
{
	Image::FImage Image;
	auto ImageResult1 = Image::FImage::TryCreate({.Width = 4, .Height = 4,
		.Format = Image::ERawImageFormat::RGBA8}, MakeNormalPixels(true));
	ASSERT_TRUE(ImageResult1);
	Image = std::move(*ImageResult1);
	FPreparedTexture2DImport Input;
	ASSERT_TRUE(Input.Source.Init2D(Image.GetView(), 3));
	Input.Filename = "unnamed.png";
	EXPECT_EQ(Input.InferUsage(), ETextureUsage::Normal);
	Input.Filename = "wall_albedo.png";
	EXPECT_EQ(Input.InferUsage(), ETextureUsage::Color);
	Input.Filename = "wall_orm.png";
	EXPECT_EQ(Input.InferUsage(), ETextureUsage::DataMask);
	auto ImageResult2 = Image::FImage::TryCreate({.Width = 4, .Height = 4,
		.Format = Image::ERawImageFormat::RGBA8}, MakeNormalPixels(false));
	ASSERT_TRUE(ImageResult2);
	Image = std::move(*ImageResult2);
	ASSERT_TRUE(Input.Source.Init2D(Image.GetView(), 3));
	Input.Filename = "purple.png";
	EXPECT_EQ(Input.InferUsage(), ETextureUsage::Color);
	Input.Filename = "flat_normal.png";
	EXPECT_EQ(Input.InferUsage(), ETextureUsage::Normal);
}

TEST(FTextureFileImportTests, GrayscalePngAndJpegPreserveSourceSamplesAcrossSaveAndLoad)
{
	Testing::FScopedMountRegistryFixture Mounts;
	const auto Root = Testing::GetTestWorkDirectory() / "GrayscaleImport";
	std::filesystem::create_directories(Root / "Content");
	Testing::RegisterMountPointForTests("/GrayscaleImport/", (Root / "Content").generic_string() + "/");
	FScopedDerivedDataCacheRoot Cache(Root / "Ddc");
	const auto Images = std::filesystem::path(FPaths::EngineDir()) / "Tests/Native/EngineTests/Data/Texture2DGrayscale";
	std::string Error;
	TextureEditor::FTextureFileImport Importer({.ReportError = [&](std::string Text) { Error = std::move(Text); }});
	for (std::string_view Name : {"Gray8.png", "Gray8.jpg", "Gray16.png", "ColorGray.png", "GrayTransparency.png"})
	{
		SCOPED_TRACE(Name);
		const bool Gray16 = Name == "Gray16.png";
		const bool Color = Name == "ColorGray.png";
		const bool Transparent = Name == "GrayTransparency.png";
		FByteBuffer Expected;
		for (uint32 I = 0; I < 256; ++I)
		{
			if (Gray16)
			{
				const uint16 Value = I == 0 ? 0 : I == 1 ? 1 : I == 2 ? 65535 : static_cast<uint16>(I * 4093);
				const auto Bytes = std::as_bytes(std::span{&Value, 1});
				Expected.insert(Expected.end(), Bytes.begin(), Bytes.end());
			}
			else
			{
				// The grayscale JPEG has four constant 8x8 blocks. The PNG ramp visits all 256 levels.
				constexpr std::array<uint8, 4> JpegBlocks{17, 89, 173, 242};
				const auto Value = std::byte(Name == "Gray8.jpg" ? JpegBlocks[(I / 128) * 2 + (I % 16) / 8]
					: static_cast<uint8>(I * 37 + 11));
				Expected.insert(Expected.end(), Color || Transparent ? 3 : 1, Value);
				if (Color || Transparent) Expected.push_back(Transparent && I == 0 ? std::byte{0} : std::byte{255});
			}
		}
		const auto Check = [&](const DTexture2D& Texture) {
			const auto& Source = Texture.GetSource();
			EXPECT_EQ(Source.GetFormat(), Gray16 ? ETextureSourceFormat::G16_UNORM
				: Color || Transparent ? ETextureSourceFormat::RGBA8 : ETextureSourceFormat::R8_UNORM);
			EXPECT_EQ(Source.GetSourceChannelCount(), Color ? 3 : Transparent ? 2 : 1);
			EXPECT_EQ(Source.HasTransparency(), Transparent);
			EXPECT_EQ(Source.GetWidth(), 16u);
			EXPECT_EQ(Source.GetHeight(), 16u);
			const auto Mips = Source.GetMipData();
			ASSERT_TRUE(Mips.IsValid());
			EXPECT_TRUE(std::ranges::equal(Mips.GetData().GetBytes(), Expected));
		};
		auto* Texture = Cast<DTexture2D>(Importer.ImportFile((Images / Name).generic_string(), "/GrayscaleImport/"));
		ASSERT_NE(Texture, nullptr) << Error;
		ASSERT_TRUE(Texture->HasPlatformData());
		Check(*Texture);
		const auto Identity = Texture->GetSource().GetIdentity();
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(Texture->GetPackage()->GetPackagePath(), Path));
		ASSERT_TRUE(SavePackage(Texture->GetPackage()));
		ASSERT_TRUE(UnloadPackage(Path));
		auto* Package = LoadPackage(Path);
		ASSERT_TRUE(Package);
		ASSERT_EQ(Package->GetTopLevelAssets().size(), 1u);
		Texture = Cast<DTexture2D>(Package->GetTopLevelAssets().front());
		ASSERT_NE(Texture, nullptr);
		Check(*Texture);
		EXPECT_EQ(Texture->GetSource().GetIdentity(), Identity);
		FAssetCompilingManager::Get().FinishCompilationForObject(*Texture);
		ASSERT_TRUE(UnloadPackage(Path));
	}
}

TEST(FTextureFileImportTests, ImportsNormalSavesAndChoosesAvailableNames)
{
	const auto Root = Testing::GetTestWorkDirectory() / "TextureFileImport";
	std::filesystem::create_directories(Root / "Content");
	Testing::RegisterMountPointForTests("/TextureFileImport/", (Root / "Content").generic_string() + "/");
	FScopedDerivedDataCacheRoot Cache(Root / "Ddc");
	const auto Source = Root / "unnamed.tga";
	FByteBuffer Tga(18);
	Tga[2] = std::byte(2); Tga[12] = std::byte(4); Tga[14] = std::byte(4);
	Tga[16] = std::byte(32); Tga[17] = std::byte(0x28);
	auto Pixels = MakeNormalPixels(true);
	for (size_t Index = 0; Index < Pixels.size(); Index += 4) std::swap(Pixels[Index], Pixels[Index + 2]);
	Tga.insert(Tga.end(), Pixels.begin(), Pixels.end());
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Tga, Source));
	// Occupied but uncataloged files must also reserve their names.
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Tga, Root / "Content" / "unnamed.dasset"));
	std::vector<std::string> Published;
	std::string Error;
	TextureEditor::FTextureFileImport Importer({
		.ReportError = [&](std::string Message) { Error = std::move(Message); },
		.AssetCreated = [&](std::string Path) { Published.push_back(std::move(Path)); }});
	for (int Index = 1; Index <= 2; ++Index)
	{
		const auto Result = Importer.ImportFile(Source.generic_string(), "/TextureFileImport/");
		ASSERT_TRUE(Result) << Error;
		ASSERT_NE(Result, nullptr);
		const auto* Texture = Cast<DTexture2D>(Result);
		ASSERT_NE(Texture, nullptr);
		EXPECT_EQ(Texture->GetUsage(), ETextureUsage::Normal);
		EXPECT_FALSE(Texture->IsSRGB());
		EXPECT_FALSE(Result->GetPackage()->IsDirty());
		EXPECT_EQ(Published.back(), std::format("/TextureFileImport/unnamed{}", Index));
		EXPECT_TRUE(UnloadPackage(Result->GetPackage()));
	}
	EXPECT_EQ(Published.size(), 2u);
	EXPECT_EQ(std::filesystem::file_size(Source), Tga.size());
	// Share numeric-suffix policy with AssetTools across resident and physical occupancy.
	auto* Occupied = IAssetTools::Get().CreateAsset("tile007", "/TextureFileImport", DObject::StaticClass(), nullptr);
	ASSERT_NE(Occupied, nullptr);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Tga, Root / "Content" / "tile008.dasset"));
	TextureEditor::FTextureFileImport NamingImporter({.ReportError = [&](std::string Message) { Error = std::move(Message); }});
	for (const auto& [Stem, ExpectedName] : std::array<std::pair<std::string_view, std::string_view>, 2>{
		std::pair{"tile007", "tile009"}, std::pair{"123", "123_2"}})
	{
		SCOPED_TRACE(Stem);
		const auto NamedSource = Root / (std::string(Stem) + ".tga");
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(Tga, NamedSource));
		std::string PackageName, AssetName;
		IAssetTools::Get().CreateUniqueAssetName("/TextureFileImport/" + std::string(Stem), {}, PackageName, AssetName);
		EXPECT_EQ(AssetName, ExpectedName);
		auto* Imported = NamingImporter.ImportFile(NamedSource.generic_string(), "/TextureFileImport/");
		ASSERT_NE(Imported, nullptr) << Error;
		EXPECT_EQ(Imported->GetName(), ExpectedName);
		EXPECT_EQ(Imported->GetPackage()->GetPackagePath(), PackageName);
		EXPECT_TRUE(UnloadPackage(Imported->GetPackage()));
	}
	EXPECT_TRUE(Testing::EnsurePackageNotResident(Occupied->GetPackage()->GetPackagePathIdentity(), EAssetPackageUnloadPolicy::DiscardUnsaved));
	const auto Invalid = Importer.ImportFile((Root / "missing.png").generic_string(), "/TextureFileImport/");
	EXPECT_FALSE(Invalid);
	EXPECT_EQ(Published.size(), 2u);

	TextureEditor::FTextureFileImport RetryImporter({
		.AssetCreated = [&](std::string Path) { Published.push_back(std::move(Path)); }});
	auto Access = FPackageFileAccess::TryReadPackage(Root / "Content/unnamed3.dasset");
	ASSERT_TRUE(Access);
	const auto Unsaved = RetryImporter.ImportFile(Source.generic_string(), "/TextureFileImport/");
	EXPECT_TRUE(Unsaved);
	ASSERT_NE(Unsaved, nullptr);
	EXPECT_TRUE(Unsaved->GetPackage()->IsDirty());
	EXPECT_EQ(Published.size(), 2u);
	ASSERT_TRUE(std::filesystem::remove(Source));
	auto* Package = Unsaved->GetPackage();
	Access.reset();
	ASSERT_TRUE(DEditorLoadingAndSavingUtils::SavePackages(std::span{&Package, 1}, true));
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_TRUE(std::filesystem::exists(Root / "Content/unnamed3.dasset"));
	EXPECT_EQ(Published.size(), 2u);
	// These naming fixtures contain TGA bytes and cannot participate in a later catalog scan.
	EXPECT_TRUE(std::filesystem::remove(Root / "Content" / "unnamed.dasset"));
	EXPECT_TRUE(std::filesystem::remove(Root / "Content" / "tile008.dasset"));
}

namespace
{
	class FTextureImportQueueTests : public testing::Test
	{
	protected:
		std::filesystem::path Root, Source;
		std::string Destination;
		std::unique_ptr<FScopedDerivedDataCacheRoot> Cache;
		auto MakeSaveTexture(std::string_view Name = "save") -> DTexture2D*
		{
			FPackagePath Path;
			if (!FPackagePath::TryCreate(Destination + std::string(Name), Path)) return nullptr;
			DTexture2D* Texture = nullptr;
			if (!CreatePackageLeafAssetForTesting(Path, Texture)) return nullptr;
			Image::FImage Image;
			auto ImageResult3 = Image::FImage::TryCreate({.Width = 512, .Height = 512,
				.Format = Image::ERawImageFormat::RGBA8}, FByteBuffer(512 * 512 * 4, std::byte{17}));
			if (!ImageResult3) return nullptr;
			Image = std::move(*ImageResult3);
			FTextureSource Source;
			if (!Source.Init2D(Image.GetView(), 4, 0, ETextureSourceCompression::Raw)) return nullptr;
			Texture->SetSource(Source);
			auto Platform = std::make_unique<FTexturePlatformData>();
			Platform->PixelFormat = EPixelFormat::RGBA8_UNORM;
			Platform->Mips.push_back({.Pixels = FSharedByteBuffer::Take(FByteBuffer(4, std::byte{17})), .Width = 1, .Height = 1, .RowPitch = 4});
			Texture->SetPlatformData(std::move(Platform));
			return Texture;
		}
		auto FinishSave(Tasks::TTask<FSavePackageResult>& Save) -> FSavePackageResult
		{
			EXPECT_TRUE(DPackage::DrainAsyncSaves());
			if (!Save.IsValid() || !Save.IsCompleted()) return {.Error = Durin::UnifiedError::FError{AssetWriteErrors::IoError, "Task execution failed."}};
			return Save.GetResult();
		}
		auto SetUp() -> void override
		{
			PackageSavePrivate::SetAsyncSaveAdmission(true);
			const std::string TestName = testing::UnitTest::GetInstance()->current_test_info()->name();
			Root = Testing::CreateTestFixtureDirectory(TestName);
			Destination = "/" + TestName + "/";
			std::filesystem::create_directories(Root / "Content");
			Testing::RegisterMountPointForTests(Destination, (Root / "Content").generic_string() + "/");
			Cache = std::make_unique<FScopedDerivedDataCacheRoot>(Root / "Ddc");
			Source = Root / "wall_normal.tga";
			FByteBuffer Tga(18);
			Tga[2] = std::byte(2); Tga[12] = std::byte(4); Tga[14] = std::byte(4);
			Tga[16] = std::byte(32); Tga[17] = std::byte(0x28);
			auto Pixels = MakeNormalPixels(true);
			for (size_t Index = 0; Index < Pixels.size(); Index += 4) std::swap(Pixels[Index], Pixels[Index + 2]);
			Tga.insert(Tga.end(), Pixels.begin(), Pixels.end());
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(Tga, Source));
		}
		auto Drain(TextureEditor::FTextureFileImport& Importer) -> bool
		{
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
			while (Importer.IsRunning() && std::chrono::steady_clock::now() < Deadline)
			{
				FAssetCompilingManager::Get().ProcessAsyncTasks();
				ProcessThreadUntilIdle();
				Importer.Tick();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			return !Importer.IsRunning();
		}
		auto TearDown() -> void override
		{
			EXPECT_TRUE(DPackage::DrainAsyncSaves());
			PackageSavePrivate::SetAsyncSaveAdmission(true);
		}
	};
}

TEST_F(FTextureImportQueueTests, AsyncSavePublishesVerifiedBulkOnlyOnCompletion)
{
	auto* Texture = MakeSaveTexture();
	ASSERT_NE(Texture, nullptr);
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate(Texture->GetPackage()->GetPackagePath(), Path));
	const auto Before = GetAssetCatalogRevision();
	auto Save = SavePackageAsync(Texture->GetPackage());
	ASSERT_TRUE(Save.IsValid());
	DPackage::WaitForAsyncFileWrites();
	EXPECT_FALSE(std::filesystem::exists(Root / "Content/save.dasset"));
	EXPECT_FALSE(std::filesystem::exists(Root / "Content/save.dbulk"));
	EXPECT_FALSE(Texture->GetPackage()->IsDirty());
	const auto Result = FinishSave(Save);
	ASSERT_TRUE(Result) << (Result.Error ? Result.Error->ToString() : std::string{});
	EXPECT_EQ(Result.State, EPackageWriteState::Committed);
	EXPECT_GT(GetAssetCatalogRevision(), Before);
	EXPECT_FALSE(Texture->GetPackage()->IsDirty());
	FByteBuffer PackageBytes, BulkBytes;
	auto PackageBytesRead = FFileHelper::LoadFileToArray(Root / "Content/save.dasset");
	ASSERT_TRUE(PackageBytesRead) << PackageBytesRead.error().GetMessage();
	PackageBytes = std::move(*PackageBytesRead);
	auto BulkBytesRead = FFileHelper::LoadFileToArray(Root / "Content/save.dbulk");
	ASSERT_TRUE(BulkBytesRead) << BulkBytesRead.error().GetMessage();
	BulkBytes = std::move(*BulkBytesRead);
	EXPECT_TRUE(ValidateAssetPackageBytes(PackageBytes, Path, BulkBytes));
}

TEST_F(FTextureImportQueueTests, CleanPackageAsyncSaveSharesContentArgsWithSynchronousSave)
{
	auto* Texture = MakeSaveTexture(); ASSERT_NE(Texture, nullptr);
	auto* Package = Texture->GetPackage();
	const FAssetPackageSaveArgs Args{.Mode = EPackageSaveMode::Complete};
	ASSERT_TRUE(SavePackage(Package, Args));
	ASSERT_FALSE(Package->IsDirty());
	const auto Before = FFileHelper::LoadFileToArray(Root / "Content/save.dasset");
	ASSERT_TRUE(Before);
	auto Save = SavePackageAsync(Package, Args);
	ASSERT_TRUE(Save.IsValid());
	DPackage::WaitForAsyncFileWrites();
	ASSERT_TRUE(FinishSave(Save));
	EXPECT_FALSE(Package->IsDirty());
	const auto After = FFileHelper::LoadFileToArray(Root / "Content/save.dasset");
	ASSERT_TRUE(After);
	EXPECT_EQ(*Before, *After);
}

TEST_F(FTextureImportQueueTests, SavingAnotherPackageInTheCommitCallbackPreservesBothRecords)
{
	for (const bool Async : {false, true})
	{
		SCOPED_TRACE(Async);
		auto* First = MakeSaveTexture(Async ? "AsyncFirst" : "SyncFirst");
		auto* Other = MakeSaveTexture(Async ? "AsyncOther" : "SyncOther");
		ASSERT_NE(First, nullptr);
		ASSERT_NE(Other, nullptr);
		auto* Package = First->GetPackage();
		const auto Path = Package->GetPackagePathIdentity();
		const auto OtherPath = Other->GetPackage()->GetPackagePathIdentity();
		bool Nested = false;
		const auto Handle = OnPackageSaved().AddLambda([&](DPackage& Saved) {
			if (&Saved == Package) Nested = SavePackage(Other->GetPackage());
		});
		FSavePackageResult Result;
		if (Async)
		{
			auto Save = SavePackageAsync(Package);
			Result = FinishSave(Save);
		}
		else Result = SavePackageDetailed(Package);
		OnPackageSaved().Remove(Handle);
		ASSERT_TRUE(Nested);
		ASSERT_TRUE(Result.Succeeded()) << Result.Error->ToString();
		EXPECT_TRUE(FindPackageExact(Path));
		EXPECT_TRUE(FindPackageExact(OtherPath));
		EXPECT_FALSE(IsAssetRegistryProjectionFenced(Path));
	}
}

TEST_F(FTextureImportQueueTests, AsyncCommitProtectsTheSamePackageDuringNotification)
{
	auto* Texture = MakeSaveTexture();
	ASSERT_NE(Texture, nullptr);
	auto* Package = Texture->GetPackage();
	const auto Path = Package->GetPackagePathIdentity();
	bool Attempted = false;
	FSavePackageResult Nested;
	const auto Handle = OnPackageSaved().AddLambda([&](DPackage& Saved) {
		if (&Saved != Package || std::exchange(Attempted, true)) return;
		NewObject<DObject>(Package, "LaterEdit", EObjectFlags::Public);
		Package->MarkDirty();
		Nested = SavePackageDetailed(Package);
	});
	auto Save = SavePackageAsync(Package);
	const auto Result = FinishSave(Save);
	OnPackageSaved().Remove(Handle);
	ASSERT_TRUE(Attempted);
	ASSERT_TRUE(Result.Succeeded()) << Result.Error->ToString();
	EXPECT_FALSE(Nested.Succeeded());
	EXPECT_TRUE(Package->IsDirty());
	const auto Entry = FindPackageExact(Path);
	ASSERT_TRUE(Entry);
	EXPECT_EQ(Entry->TopLevelAssets.size(), 1u);
	ASSERT_TRUE(SavePackage(Package));
	EXPECT_EQ(FindPackageExact(Path)->TopLevelAssets.size(), 2u);
}

TEST_F(FTextureImportQueueTests, SaveTransactionsIgnoreUnownedStagingAndBackups)
{
	for (int Mode = 0; Mode < 3; ++Mode)
	{
		SCOPED_TRACE(Mode);
		const auto Name = std::format("save{}", Mode);
		auto* Texture = MakeSaveTexture(Name); ASSERT_NE(Texture, nullptr);
		auto* Package = Texture->GetPackage();
		ASSERT_TRUE(SavePackage(Package));
		std::vector<std::filesystem::path> Leftovers;
		for (const auto& Extension : {".dasset", ".dbulk"})
			for (const auto& Suffix : {".bundle-stage", ".bundle-backup", ".durin-backup",
				".save-abandoned.stage", ".save-abandoned.backup",
				".save-abandoned.stage.tmp", ".save-abandoned.backup.tmp"})
				Leftovers.push_back(Root / "Content" / (Name + Extension + Suffix));
		const FByteBuffer UnownedBytes(3, std::byte{0x7f});
		for (const auto& File : Leftovers) ASSERT_TRUE(FFileHelper::SaveArrayToFile(UnownedBytes, File));
		Package->MarkDirty();
		FSavePackageResult Result;
		if (Mode == 0) Result = SavePackageDetailed(Package);
		else if (Mode == 1)
		{
			DPackage* Packages[] = {Package};
			Result = SavePackages(Packages).Outcomes.front().Result;
		}
		else
		{
			auto Save = SavePackageAsync((Package));
			ASSERT_TRUE(Save.IsValid()) << (Result.Error ? Result.Error->ToString() : std::string{});
			DPackage::WaitForAsyncFileWrites();
			Result = FinishSave(Save);
		}
		ASSERT_TRUE(Result) << (Result.Error ? Result.Error->ToString() : std::string{});
		EXPECT_FALSE(Package->IsDirty());
		for (const auto& File : Leftovers)
		{
			FByteBuffer Actual;
			auto ActualRead = FFileHelper::LoadFileToArray(File);
			ASSERT_TRUE(ActualRead) << ActualRead.error().GetMessage();
			Actual = std::move(*ActualRead);
			EXPECT_EQ(Actual, UnownedBytes);
			ASSERT_TRUE(std::filesystem::remove(File));
		}
		for (const auto& Entry : std::filesystem::directory_iterator(Root / "Content"))
			if (Entry.path().filename().generic_string().starts_with(Name + "."))
				EXPECT_TRUE(Entry.path().extension() == ".dasset" || Entry.path().extension() == ".dbulk");
	}
}

TEST_F(FTextureImportQueueTests, DuplicateAsyncSaveRejectsBeforeStaging)
{
	auto* Texture = MakeSaveTexture(); ASSERT_NE(Texture, nullptr);
	ASSERT_TRUE(SavePackage(Texture->GetPackage()));
	Texture->GetPackage()->MarkDirty();
	auto First = SavePackageAsync(Texture->GetPackage());
	ASSERT_TRUE(First.IsValid());
	auto Second = SavePackageAsync(Texture->GetPackage());
	ASSERT_TRUE(Second.IsCompleted());
	DPackage::WaitForAsyncFileWrites();
	EXPECT_TRUE(FinishSave(First));
	const auto Failed = FinishSave(Second);
	EXPECT_TRUE(Failed.Error && Failed.Error->Is(PackageSaveErrors::Busy));
	First = {}; Second = {};
	for (const auto& Entry : std::filesystem::directory_iterator(Root / "Content"))
		EXPECT_TRUE(Entry.path().extension() == ".dasset" || Entry.path().extension() == ".dbulk");
}

TEST_F(FTextureImportQueueTests, AsyncSavePublishesCapturedContentAfterPackageIsDirtiedAgain)
{
	auto* Texture = MakeSaveTexture();
	ASSERT_NE(Texture, nullptr);
	auto* Package = Texture->GetPackage();
	Package->MarkDirty();
	Testing::FScopedPackageNotificationCount Saved(OnPackageSaved(), Package);
	auto Save = SavePackageAsync(Package);
	ASSERT_TRUE(Save.IsValid());
	EXPECT_FALSE(Package->IsDirty());
	DPackage::WaitForAsyncFileWrites();
	ASSERT_FALSE(Save.IsCompleted());
	Package->MarkDirty();
	ASSERT_TRUE(FinishSave(Save));
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_EQ(Saved.Count, 1);
	EXPECT_TRUE(std::filesystem::exists(Root / "Content/save.dasset"));
}

TEST_F(FTextureImportQueueTests, IndependentAsyncSavesCanBothCommit)
{
	auto* First = MakeSaveTexture("first"); auto* Second = MakeSaveTexture("second");
	ASSERT_NE(First, nullptr); ASSERT_NE(Second, nullptr);
	auto FirstSave = SavePackageAsync((First->GetPackage()));
	auto SecondSave = SavePackageAsync((Second->GetPackage()));
	ASSERT_TRUE(FirstSave.IsValid()); ASSERT_TRUE(SecondSave.IsValid());
	DPackage::WaitForAsyncFileWrites();
	EXPECT_TRUE(FinishSave(FirstSave)); EXPECT_TRUE(FinishSave(SecondSave));
}

TEST_F(FTextureImportQueueTests, AsyncSaveRejectsRemappedDestination)
{
	auto* Texture = MakeSaveTexture();
	ASSERT_NE(Texture, nullptr);
	auto* Package = Texture->GetPackage();
	Package->MarkDirty();
	auto Save = SavePackageAsync(Package);
	DPackage::WaitForAsyncFileWrites();
	ASSERT_FALSE(Save.IsCompleted());

	const auto Other = Root / "Other";
	std::filesystem::create_directories(Other);
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests(Destination, Other.generic_string() + "/");
	const auto Result = FinishSave(Save);
	ASSERT_TRUE(Result.Error);
	EXPECT_TRUE(Result.Error->Is(AssetWriteErrors::StaleData));
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_TRUE(std::filesystem::is_empty(Root / "Content"));
	EXPECT_TRUE(std::filesystem::is_empty(Other));
}

TEST_F(FTextureImportQueueTests, AsyncSaveRejectsNewDestinationOccupant)
{
	auto* Texture = MakeSaveTexture(); ASSERT_NE(Texture, nullptr);
	auto Save = SavePackageAsync((Texture->GetPackage()));
	ASSERT_TRUE(Save.IsValid()); DPackage::WaitForAsyncFileWrites();
	const FByteBuffer OtherBytes(3, std::byte{99});
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(OtherBytes, Root / "Content/save.dasset"));
	EXPECT_FALSE(FinishSave(Save));
	FByteBuffer Actual;
	auto ActualRead = FFileHelper::LoadFileToArray(Root / "Content/save.dasset");
	ASSERT_TRUE(ActualRead) << ActualRead.error().GetMessage();
	Actual = std::move(*ActualRead);
	EXPECT_EQ(Actual, OtherBytes);
	EXPECT_FALSE(std::filesystem::exists(Root / "Content/save.dbulk"));
	EXPECT_TRUE(std::filesystem::remove(Root / "Content/save.dasset"));
}

TEST_F(FTextureImportQueueTests, AsyncSavePreservesPreviousFilesOnWriteFailure)
{
	auto* Texture = MakeSaveTexture(); ASSERT_NE(Texture, nullptr);
	ASSERT_TRUE(SavePackage(Texture->GetPackage()));
	FByteBuffer BeforePackage, BeforeBulk;
	auto BeforePackageRead = FFileHelper::LoadFileToArray(Root / "Content/save.dasset");
	ASSERT_TRUE(BeforePackageRead) << BeforePackageRead.error().GetMessage();
	BeforePackage = std::move(*BeforePackageRead);
	auto BeforeBulkRead = FFileHelper::LoadFileToArray(Root / "Content/save.dbulk");
	ASSERT_TRUE(BeforeBulkRead) << BeforeBulkRead.error().GetMessage();
	BeforeBulk = std::move(*BeforeBulkRead);
	auto ImageResult4 = Image::FImage::TryCreate({.Width = 512, .Height = 512,
		.Format = Image::ERawImageFormat::RGBA8}, FByteBuffer(512 * 512 * 4, std::byte{33}));
	ASSERT_TRUE(ImageResult4);
	auto ChangedImage = std::move(*ImageResult4);
	FTextureSource ChangedSource;
	ASSERT_TRUE(ChangedSource.Init2D(ChangedImage.GetView(), 4, 0, ETextureSourceCompression::Raw));
	Texture->SetSource(ChangedSource);
	Texture->GetPackage()->MarkDirty();
	auto Access = FPackageFileAccess::TryReadPackage(Root / "Content/save.dasset");
	ASSERT_TRUE(Access);
	auto Save = SavePackageAsync(Texture->GetPackage());
	ASSERT_TRUE(Save.IsValid()); DPackage::WaitForAsyncFileWrites();
	EXPECT_FALSE(FinishSave(Save));
	EXPECT_TRUE(Texture->GetPackage()->IsDirty());
	FByteBuffer AfterPackage, AfterBulk;
	auto AfterPackageRead = FFileHelper::LoadFileToArray(Root / "Content/save.dasset");
	ASSERT_TRUE(AfterPackageRead) << AfterPackageRead.error().GetMessage();
	AfterPackage = std::move(*AfterPackageRead);
	auto AfterBulkRead = FFileHelper::LoadFileToArray(Root / "Content/save.dbulk");
	ASSERT_TRUE(AfterBulkRead) << AfterBulkRead.error().GetMessage();
	AfterBulk = std::move(*AfterBulkRead);
	EXPECT_EQ(BeforePackage, AfterPackage);
	EXPECT_EQ(BeforeBulk, AfterBulk);
}

TEST_F(FTextureImportQueueTests, DroppedAsyncSaveHandleStillPublishes)
{
	auto* Texture = MakeSaveTexture(); ASSERT_NE(Texture, nullptr);
	auto Save = SavePackageAsync((Texture->GetPackage()));
	ASSERT_TRUE(Save.IsValid());
	Save = {};
	const auto Path = Texture->GetPackage()->GetPackagePathIdentity();
	Testing::FScopedPackageNotificationCount Saved(OnPackageSaved(), Texture->GetPackage());
	PackageSavePrivate::SetAsyncSaveAdmission(false);
	DPackage::WaitForAsyncFileWrites();
	EXPECT_EQ(Saved.Count, 0);
	EXPECT_FALSE(FindPackageExact(Path).Data);
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	EXPECT_EQ(Saved.Count, 1);
	EXPECT_TRUE(FindPackageExact(Path).Data);
	EXPECT_FALSE(Texture->GetPackage()->IsDirty());
	EXPECT_TRUE(std::filesystem::exists(Root / "Content/save.dasset"));
}

TEST_F(FTextureImportQueueTests, ShutdownDrainsRetryAfterWriteFailure)
{
	auto* Texture = MakeSaveTexture(); ASSERT_NE(Texture, nullptr);
	auto* Package = Texture->GetPackage();
	const auto Path = Package->GetPackagePathIdentity();
	auto Access = FPackageFileAccess::TryReadPackage(Root / "Content/save.dasset");
	ASSERT_TRUE(Access);
	auto Save = SavePackageAsync(Package);
	ASSERT_TRUE(Save.IsValid());
	DPackage::WaitForAsyncFileWrites();
	EXPECT_FALSE(FinishSave(Save));
	EXPECT_TRUE(Package->IsDirty());

	Access.reset();
	auto Retry = SavePackageAsync(Package);
	ASSERT_TRUE(Retry.IsValid());
	PackageSavePrivate::SetAsyncSaveAdmission(false);
	{
		auto Rejected = SavePackageAsync(Package);
		ASSERT_TRUE(Rejected.IsCompleted());
		ASSERT_TRUE(Rejected.GetResult().Error);
		EXPECT_TRUE(Rejected.GetResult().Error->Is(PackageSaveErrors::ShuttingDown));
	}
	ShutdownAssetRuntime();
	ASSERT_TRUE(Retry.IsCompleted());
	EXPECT_TRUE(Retry.GetResult()) << (Retry.GetResult().Error ? Retry.GetResult().Error->ToString() : std::string{});
	EXPECT_FALSE(IsAssetRegistryProjectionFenced(Path));
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_FALSE(DPackage::HasAsyncFileWrites());
	CollectGarbage(EObjectFlags::NoFlags);
	EXPECT_TRUE(InitializeAssetRuntime());
}

TEST_F(FTextureImportQueueTests, BatchContinuesAfterFailureAndPresentsOnce)
{
	const auto Second = Root / "other_normal.tga";
	std::filesystem::copy_file(Source, Second);
	int Assets = 0, Directories = 0;
	TextureEditor::FTextureFileImport Importer({
		.AssetCreated = [&](std::string) { ++Assets; },
		.ImportedDirectory = [&](std::string Directory) { EXPECT_EQ(Directory, Destination); ++Directories; }});
	ASSERT_TRUE(Importer.Begin({(Root / "missing.png").generic_string(), Source.generic_string(),
		Second.generic_string(), Source.generic_string()}, Destination));
	EXPECT_FALSE(Importer.Begin({Source.generic_string()}, Destination));
	EXPECT_EQ(Importer.GetTotalCount(), 3u);
	ProcessThreadUntilIdle();
	Importer.Tick(false);
	EXPECT_EQ(Importer.GetCompletedCount(), 0u);
	EXPECT_EQ(Assets + Directories, 0);
	ASSERT_TRUE(Drain(Importer));
	EXPECT_EQ(Importer.GetSavedCount(), 2u);
	EXPECT_EQ(Importer.GetFailedCount(), 1u);
	EXPECT_EQ(Importer.GetCanceledCount(), 0u);
	EXPECT_EQ(Assets, 0);
	EXPECT_EQ(Directories, 1);
	EXPECT_NE(Importer.GetTimingDetails().find("wall_normal.tga: prepare"), std::string::npos);
	EXPECT_NE(Importer.GetTimingDetails().find("compilation elapsed"), std::string::npos);
	EXPECT_NE(Importer.GetTimingDetails().find("save"), std::string::npos);
	EXPECT_TRUE(std::filesystem::exists(Root / "Content" / "wall_normal.dasset"));
	EXPECT_TRUE(std::filesystem::exists(Root / "Content" / "other_normal.dasset"));
}

TEST_F(FTextureImportQueueTests, CancelPausedBatchDoesNotNeedWritePermission)
{
	TextureEditor::FTextureFileImport Importer;
	ASSERT_TRUE(Importer.Begin({Source.generic_string()}, Destination));
	Importer.Tick(false);
	Importer.Cancel();
	Importer.Tick(false);
	EXPECT_FALSE(Importer.IsRunning());
	EXPECT_EQ(Importer.GetCanceledCount(), 1u);
	EXPECT_EQ(Importer.GetSavedCount(), 0u);
}

TEST_F(FTextureImportQueueTests, CancelBeforeCommitDiscardsPreparedSource)
{
	TextureEditor::FTextureFileImport Importer;
	ASSERT_TRUE(Importer.Begin({Source.generic_string()}, Destination));
	Importer.Cancel();
	ASSERT_TRUE(Drain(Importer));
	EXPECT_EQ(Importer.GetCanceledCount(), 1u);
	EXPECT_EQ(Importer.GetSavedCount(), 0u);
	ASSERT_TRUE(Importer.Begin({Source.generic_string(), (Root / "missing.png").generic_string()}, Destination));
	Importer.Tick(); // Starts the detached capture before cancellation.
	Importer.Cancel();
	ASSERT_TRUE(Drain(Importer));
	EXPECT_EQ(Importer.GetSavedCount(), 0u);
	EXPECT_EQ(Importer.GetCanceledCount(), 2u);
	EXPECT_EQ(Importer.GetFailedCount(), 0u);
	EXPECT_EQ(FindPackage(Destination + "wall_normal"), nullptr);
	ASSERT_TRUE(Importer.Begin({(Root / "missing.png").generic_string()}, Destination));
	Importer.Tick();
	Importer.Cancel();
	ASSERT_TRUE(Drain(Importer));
	EXPECT_EQ(Importer.GetCanceledCount(), 1u);
	EXPECT_EQ(Importer.GetFailedCount(), 0u);
}

TEST_F(FTextureImportQueueTests, FailedBatchSaveRetainsAssetForRetryWithoutSource)
{
	int Published = 0;
	TextureEditor::FTextureFileImport Importer({.AssetCreated = [&](std::string) { ++Published; }});
	auto Access = FPackageFileAccess::TryReadPackage(Root / "Content/wall_normal.dasset");
	ASSERT_TRUE(Access);
	ASSERT_TRUE(Importer.Begin({Source.generic_string()}, Destination));
	ASSERT_TRUE(Drain(Importer));
	EXPECT_EQ(Importer.GetFailedCount(), 1u);
	EXPECT_EQ(Published, 0);
	auto* Package = FindPackage(Destination + "wall_normal");
	ASSERT_NE(Package, nullptr);
	auto* Texture = Cast<DTexture2D>(Package->FindTopLevelAsset("wall_normal"));
	ASSERT_NE(Texture, nullptr);
	EXPECT_TRUE(Texture->IsAsyncCacheComplete());
	EXPECT_TRUE(Texture->HasPlatformData());
	ASSERT_TRUE(std::filesystem::remove(Source));
	ProcessThreadUntilIdle();
	EXPECT_TRUE(Package->IsDirty());
	Access.reset();
	ASSERT_TRUE(DEditorLoadingAndSavingUtils::SaveDirtyPackages(true, true));
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_EQ(Published, 0);
	EXPECT_TRUE(std::filesystem::exists(Root / "Content/wall_normal.dasset"));
}

TEST_F(FTextureImportQueueTests, TeardownJoinsCaptureWithoutPublishing)
{
	int Published = 0;
	{
		TextureEditor::FTextureFileImport Importer({.AssetCreated = [&](std::string) { ++Published; }});
		ASSERT_TRUE(Importer.Begin({Source.generic_string()}, Destination));
		Importer.Tick();
	}
	EXPECT_EQ(Published, 0);
	EXPECT_FALSE(std::filesystem::exists(Root / "Content" / "wall_normal.dasset"));
}

TEST_F(FTextureImportQueueTests, TeardownDrainsCompilationAndRetainsCommittedImport)
{
	int Published = 0;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate(Destination + "wall_normal", Path));
	{
		TextureEditor::FTextureFileImport Importer({.AssetCreated = [&](std::string) { ++Published; }});
		ASSERT_TRUE(Importer.Begin({Source.generic_string()}, Destination));
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (!FindResidentPackage(Path) && std::chrono::steady_clock::now() < Deadline)
		{
			Importer.Tick();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		ASSERT_NE(FindResidentPackage(Path), nullptr);
	}
	EXPECT_EQ(Published, 0);
	auto* Retained = FindResidentPackage(Path);
	ASSERT_NE(Retained, nullptr);
	auto* Texture = Cast<DTexture2D>(Retained->FindTopLevelAsset("wall_normal"));
	ASSERT_NE(Texture, nullptr);
	EXPECT_TRUE(Texture->GetSource().IsValid());
	EXPECT_NE(Texture->GetAssetImportData(), nullptr);
	EXPECT_FALSE(!Texture->IsAsyncCacheComplete());
	EXPECT_TRUE(UnloadPackage(Retained, EAssetPackageUnloadPolicy::DiscardUnsaved));
	EXPECT_FALSE(std::filesystem::exists(Root / "Content" / "wall_normal.dasset"));
}

TEST_F(FTextureImportQueueTests, ExternalCompilationCancellationRetainsResidentAsset)
{
	auto Access = FPackageFileAccess::TryReadPackage(Root / "Content/wall_normal.dasset");
	ASSERT_TRUE(Access);
	TextureEditor::FTextureFileImport Importer;
	ASSERT_TRUE(Importer.Begin({Source.generic_string()}, Destination));
	DPackage* Package = nullptr;
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (!Package && std::chrono::steady_clock::now() < Deadline)
	{
		Importer.Tick();
		Package = FindPackage(Destination + "wall_normal");
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_NE(Package, nullptr);
	auto* Texture = Cast<DTexture2D>(Package->FindTopLevelAsset("wall_normal"));
	ASSERT_NE(Texture, nullptr);
	const auto ImportedIdentity = Texture->GetSource().GetIdentity();
	const auto Metadata = Texture->GetAssetImportData()->GetState();
	FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Texture);
	ASSERT_TRUE(Drain(Importer));
	EXPECT_EQ(Importer.GetCanceledCount(), 0u);
	EXPECT_EQ(Importer.GetFailedCount(), 1u);
	EXPECT_EQ(Importer.GetSavedCount(), 0u);
	EXPECT_EQ(FindPackage(Destination + "wall_normal"), Package);
	EXPECT_EQ(Texture->GetSource().GetIdentity(), ImportedIdentity);
	EXPECT_EQ(Texture->GetAssetImportData()->GetState(), Metadata);
	EXPECT_FALSE(!Texture->IsAsyncCacheComplete());
	EXPECT_NE(Importer.GetErrors().front().find("save failed"), std::string::npos);
	ASSERT_TRUE(UnloadPackage(Package, EAssetPackageUnloadPolicy::DiscardUnsaved));

}

TEST_F(FTextureImportQueueTests, MutationCanceledImportDoesNotUnloadNewCompilation)
{
	auto Access = FPackageFileAccess::TryReadPackage(Root / "Content/wall_normal.dasset");
	ASSERT_TRUE(Access);
	TextureEditor::FTextureFileImport Importer;
	ASSERT_TRUE(Importer.Begin({Source.generic_string()}, Destination));
	DPackage* Package = nullptr;
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (!Package && std::chrono::steady_clock::now() < Deadline)
	{
		Importer.Tick();
		Package = FindPackage(Destination + "wall_normal");
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_NE(Package, nullptr);
	auto* Texture = Cast<DTexture2D>(Package->FindTopLevelAsset("wall_normal"));
	ASSERT_NE(Texture, nullptr);
	auto Prepared = PrepareTexture2DImport(Source.generic_string());
	ASSERT_TRUE(Prepared);
	std::optional<FTextureOperationResult> Replacement;
	ASSERT_TRUE(Texture->BeginCachePlatformData({.Build = MakeTexture2DBuildRequest(Prepared->Source).value(),
		 .ResultApplication = {.SourceReplacement = Prepared->Source}},
		[&](FTextureOperationResult Value) { Replacement = std::move(Value); }));
	ASSERT_TRUE(Drain(Importer));
	EXPECT_FALSE(Importer.IsRunning());
	EXPECT_EQ(Importer.GetCanceledCount(), 0u);
	EXPECT_EQ(Importer.GetFailedCount(), 1u);
	EXPECT_EQ(Importer.GetSavedCount(), 0u);
	EXPECT_EQ(FindPackage(Destination + "wall_normal"), Package);
	FAssetCompilingManager::Get().FinishAllCompilation();
	ASSERT_TRUE(Replacement);
	EXPECT_TRUE(Replacement->Succeeded());
	EXPECT_TRUE(Texture->HasPlatformData());
	EXPECT_TRUE(UnloadPackage(Package, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST_F(FTextureImportQueueTests, TeardownAfterMutationCancellationRetainsReplacement)
{
	auto Importer = std::make_unique<TextureEditor::FTextureFileImport>();
	ASSERT_TRUE(Importer->Begin({Source.generic_string()}, Destination));
	DPackage* Package = nullptr;
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (!Package && std::chrono::steady_clock::now() < Deadline)
	{
		Importer->Tick();
		Package = FindPackage(Destination + "wall_normal");
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_NE(Package, nullptr);
	auto* Texture = Cast<DTexture2D>(Package->FindTopLevelAsset("wall_normal"));
	ASSERT_NE(Texture, nullptr);
	auto Prepared = PrepareTexture2DImport(Source.generic_string());
	ASSERT_TRUE(Prepared);
	std::optional<FTextureOperationResult> Replacement;
	struct FDrainCompilation
	{
		~FDrainCompilation() { FAssetCompilingManager::Get().FinishAllCompilation(); }
	} DrainCompilation;
	ASSERT_TRUE(Texture->BeginCachePlatformData({.Build = MakeTexture2DBuildRequest(Prepared->Source).value(),
		 .ResultApplication = {.SourceReplacement = Prepared->Source}},
		[&](FTextureOperationResult Value) { Replacement = std::move(Value); }));
	// No importer tick occurs between external cancellation and destruction.
	Importer.reset();
	EXPECT_EQ(FindPackage(Destination + "wall_normal"), Package);
	FAssetCompilingManager::Get().FinishAllCompilation();
	ASSERT_TRUE(Replacement);
	EXPECT_TRUE(Replacement->Succeeded());
	EXPECT_TRUE(Texture->HasPlatformData());
	EXPECT_TRUE(UnloadPackage(Package, EAssetPackageUnloadPolicy::DiscardUnsaved));
}

TEST_F(FTextureImportQueueTests, TeardownDropsTaskObservationWithoutLatePresentation)
{
	int Presented = 0;
	auto Importer = std::make_unique<TextureEditor::FTextureFileImport>(
		FImportDialogCallbacks{.AssetCreated = [&](std::string) { ++Presented; }});
	ASSERT_TRUE(Importer->Begin({Source.generic_string()}, Destination));
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
	while (!Importer->GetActivity().starts_with("Saving") && std::chrono::steady_clock::now() < Deadline)
	{
		FAssetCompilingManager::Get().ProcessAsyncTasks();
		ProcessThreadUntilIdle();
		Importer->Tick();
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_TRUE(Importer->GetActivity().starts_with("Saving"));
	EXPECT_EQ(Presented, 0);
	Importer.reset();
	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	EXPECT_EQ(Presented, 0);
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate(Destination + "wall_normal", Path));
	EXPECT_TRUE(FindPackageExact(Path));
	EXPECT_TRUE(std::filesystem::is_regular_file(Root / "Content/wall_normal.dasset"));
	ASSERT_TRUE(UnloadPackage(Path));
}

TEST_F(FTextureImportQueueTests, AsyncCapacityRejectionPreservesBusyIdentityInCompletedTask)
{
	auto* Texture = MakeSaveTexture();
	ASSERT_NE(Texture, nullptr);
	// Fill the shared queue with small file-only saves. The texture is the first rejected asset.
	std::vector<Tasks::TTask<FSavePackageResult>> Pending;
	for (int Index = 0; Index < 64; ++Index)
	{
		const auto Name = std::format("Pending{}", Index);
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(Destination + Name, Path));
		auto* Package = CreatePackage(Path);
		ASSERT_NE(Package, nullptr);
		ASSERT_NE(NewObject<DObject>(Package, "Entry", EObjectFlags::Public), nullptr);
		FPackageSaveOptions Options;
		Options.Destination = Root / (Name + ".dasset");
		Pending.push_back(FSavePackageContext{Options}.SaveAsync(Package));
		ASSERT_TRUE(Pending.back().IsValid());
	}
	DPackage::WaitForAsyncFileWrites();
	auto Rejected = SavePackageAsync(Texture->GetPackage());
	ASSERT_TRUE(Rejected.IsValid());
	ASSERT_TRUE(Rejected.IsCompleted());
	const auto& Report = Rejected.GetResult();
	ASSERT_TRUE(Report.Error);
	EXPECT_TRUE(Report.Error->Is(PackageSaveErrors::Busy));
	EXPECT_FALSE(DPackage::HasAsyncFileWrites());
	EXPECT_FALSE(std::filesystem::exists(Root / "Content/save.dasset"));

	ASSERT_TRUE(DPackage::DrainAsyncSaves());
	for (const auto& Save : Pending) EXPECT_TRUE(Save.GetResult());
	auto Retry = SavePackageAsync(Texture->GetPackage());
	ASSERT_TRUE(FinishSave(Retry));
}
