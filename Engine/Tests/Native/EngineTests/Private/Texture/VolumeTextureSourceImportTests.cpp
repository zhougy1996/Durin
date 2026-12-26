#include "NativeCookFixture.h"
#include "Asset/Cook.h"
#include "DObject/Package.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "EncodedSourceSnapshot.h"
#include "TextureTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "Texture/VolumeTextureFactoryTestSupport.h"
#include "Import/EditorReimportHandler.h"

#include "AssetForge/Builtins/VolumeTextureImport.h"
#include "AssetForge/Builtins/VolumeTextureImportData.h"
#include "Components/VolumetricCloudComponent.h"
#include "Modules/ModuleManager.h"
#include "Texture/TextureDerivedData.h"
#include "Texture/VolumeTextureData.h"
#include "Asset/AssetCook.h"
#include "Asset/Load.h"
#include "Asset/PackageInventory.h"
#include "Asset/PackageSerialization.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopedSlowTask.h"

using namespace Durin;
using namespace Durin::AssetForge::Builtins;

namespace
{
	auto RunVolumeReimport(DVolumeTexture& Texture) -> Durin::FReimportResult
	{
		Durin::FReimportResult Result;
		Durin::FReimportManager::Reimport(Texture, {},
			[&](Durin::FReimportResult Completed) { Result = std::move(Completed); });
		return Result;
	}

	void AppendBigEndian32(Durin::FByteBuffer& Bytes, uint32 Value)
	{
		for (int Shift : {24, 16, 8, 0})
			Bytes.push_back(static_cast<std::byte>(Value >> Shift));
	}

	uint32 PngCrc32(Durin::FByteView Bytes)
	{
		uint32 Crc = 0xffffffffu;
		for (std::byte Byte : Bytes)
		{
			Crc ^= std::to_integer<uint8>(Byte);
			for (int Bit = 0; Bit < 8; ++Bit)
				Crc = (Crc >> 1) ^ (0xedb88320u & (0u - (Crc & 1u)));
		}
		return ~Crc;
	}

	void AppendPngChunk(Durin::FByteBuffer& Bytes, std::string_view Type,
		Durin::FByteView Payload)
	{
		AppendBigEndian32(Bytes, static_cast<uint32>(Payload.size()));
		const size_t CrcStart = Bytes.size();
		const Durin::FByteView TypeBytes =
			std::as_bytes(std::span{Type.data(), Type.size()});
		Bytes.insert(Bytes.end(), TypeBytes.begin(), TypeBytes.end());
		Bytes.insert(Bytes.end(), Payload.begin(), Payload.end());
		AppendBigEndian32(Bytes, PngCrc32(std::span(Bytes).subspan(CrcStart)));
	}

	Durin::FByteBuffer MakeHorizontal128CubedAtlasPng()
	{
		constexpr uint32 Width = 16384;
		constexpr uint32 Height = 128;
		Durin::FByteBuffer Scanlines;
		Scanlines.reserve(static_cast<size_t>(Height) * (1 + Width * 4));
		for (uint32 Y = 0; Y < Height; ++Y)
		{
			Scanlines.push_back(std::byte{0});
			for (uint32 X = 0; X < Width; ++X)
			{
				Scanlines.push_back(static_cast<std::byte>(X / 128));
				Scanlines.insert(Scanlines.end(), {
					std::byte{0}, std::byte{0}, std::byte{255}});
			}
		}

		Durin::FByteBuffer Deflate{std::byte{0x78}, std::byte{0x01}};
		size_t Offset = 0;
		while (Offset < Scanlines.size())
		{
			const uint16 BlockSize = static_cast<uint16>(
				std::min<size_t>(65535, Scanlines.size() - Offset));
			Deflate.push_back(Offset + BlockSize == Scanlines.size()
				? std::byte{1} : std::byte{0});
			Deflate.push_back(static_cast<std::byte>(BlockSize));
			Deflate.push_back(static_cast<std::byte>(BlockSize >> 8));
			const uint16 Complement = static_cast<uint16>(~BlockSize);
			Deflate.push_back(static_cast<std::byte>(Complement));
			Deflate.push_back(static_cast<std::byte>(Complement >> 8));
			Deflate.insert(Deflate.end(), Scanlines.begin() + Offset,
				Scanlines.begin() + Offset + BlockSize);
			Offset += BlockSize;
		}
		uint32 AdlerA = 1;
		uint32 AdlerB = 0;
		for (std::byte Byte : Scanlines)
		{
			AdlerA = (AdlerA + std::to_integer<uint8>(Byte)) % 65521;
			AdlerB = (AdlerB + AdlerA) % 65521;
		}
		AppendBigEndian32(Deflate, (AdlerB << 16) | AdlerA);

		Durin::FByteBuffer Png{
			std::byte{137}, std::byte{80}, std::byte{78}, std::byte{71},
			std::byte{13}, std::byte{10}, std::byte{26}, std::byte{10}};
		std::array<uint8, 13> Header{};
		Header[0] = static_cast<uint8>(Width >> 24);
		Header[1] = static_cast<uint8>(Width >> 16);
		Header[2] = static_cast<uint8>(Width >> 8);
		Header[3] = static_cast<uint8>(Width);
		Header[4] = static_cast<uint8>(Height >> 24);
		Header[5] = static_cast<uint8>(Height >> 16);
		Header[6] = static_cast<uint8>(Height >> 8);
		Header[7] = static_cast<uint8>(Height);
		Header[8] = 8;
		Header[9] = 6;
		AppendPngChunk(Png, "IHDR", std::as_bytes(std::span{Header}));
		AppendPngChunk(Png, "IDAT", Deflate);
		AppendPngChunk(Png, "IEND", {});
		return Png;
	}

	Durin::FByteBuffer MakeGrayscaleRgbaPng(uint32 Width, uint32 Height)
	{
		Durin::FByteBuffer Scanlines;
		Scanlines.reserve(static_cast<size_t>(Height) * (1 + Width * 4));
		for (uint32 Y = 0; Y < Height; ++Y)
		{
			Scanlines.push_back(std::byte{0});
			for (uint32 X = 0; X < Width; ++X)
			{
				const uint8 Value = static_cast<uint8>((X + Y) & 0xff);
				const std::array Pixel{Value, Value, Value, uint8{255}};
				const auto PixelBytes = std::as_bytes(std::span{Pixel});
				Scanlines.insert(Scanlines.end(), PixelBytes.begin(), PixelBytes.end());
			}
		}

		Durin::FByteBuffer Deflate{std::byte{0x78}, std::byte{0x01}};
		size_t Offset = 0;
		while (Offset < Scanlines.size())
		{
			const uint16 BlockSize = static_cast<uint16>(
				std::min<size_t>(65535, Scanlines.size() - Offset));
			Deflate.push_back(Offset + BlockSize == Scanlines.size()
				? std::byte{1} : std::byte{0});
			Deflate.push_back(static_cast<std::byte>(BlockSize));
			Deflate.push_back(static_cast<std::byte>(BlockSize >> 8));
			const uint16 Complement = static_cast<uint16>(~BlockSize);
			Deflate.push_back(static_cast<std::byte>(Complement));
			Deflate.push_back(static_cast<std::byte>(Complement >> 8));
			Deflate.insert(Deflate.end(), Scanlines.begin() + Offset,
				Scanlines.begin() + Offset + BlockSize);
			Offset += BlockSize;
		}
		uint32 AdlerA = 1;
		uint32 AdlerB = 0;
		for (std::byte Byte : Scanlines)
		{
			AdlerA = (AdlerA + std::to_integer<uint8>(Byte)) % 65521;
			AdlerB = (AdlerB + AdlerA) % 65521;
		}
		AppendBigEndian32(Deflate, (AdlerB << 16) | AdlerA);

		Durin::FByteBuffer Png{
			std::byte{137}, std::byte{80}, std::byte{78}, std::byte{71},
			std::byte{13}, std::byte{10}, std::byte{26}, std::byte{10}};
		std::array<uint8, 13> Header{};
		Header[0] = static_cast<uint8>(Width >> 24);
		Header[1] = static_cast<uint8>(Width >> 16);
		Header[2] = static_cast<uint8>(Width >> 8);
		Header[3] = static_cast<uint8>(Width);
		Header[4] = static_cast<uint8>(Height >> 24);
		Header[5] = static_cast<uint8>(Height >> 16);
		Header[6] = static_cast<uint8>(Height >> 8);
		Header[7] = static_cast<uint8>(Height);
		Header[8] = 8;
		Header[9] = 6;
		AppendPngChunk(Png, "IHDR", std::as_bytes(std::span{Header}));
		AppendPngChunk(Png, "IDAT", Deflate);
		AppendPngChunk(Png, "IEND", {});
		return Png;
	}
}

TEST(FVolumeTextureSourceImportTests, InvalidFormatCannotValidateAnEmptyVolumeMip)
{
	FVolumeTextureMipData Mip;
	Mip.Width = Mip.Height = Mip.Depth = 1;
	EXPECT_FALSE(Mip.IsValid(EPixelFormat::Unknown));
	EXPECT_FALSE(Mip.IsValid(EPixelFormat::R8_UNORM));
}

TEST(FVolumeTextureSourceImportTests, InfersCubicLayoutAndScalarChannelFromPngContent)
{
	const std::filesystem::path Directory =
		Testing::GetTestWorkDirectory() / "VolumeTextureInspection";
	std::filesystem::create_directories(Directory);
	const std::filesystem::path AtlasPath = Directory / "Atlas.png";
	const Durin::FByteBuffer Png = MakeGrayscaleRgbaPng(512, 512);
	{
		std::ofstream Stream(AtlasPath, std::ios::binary | std::ios::trunc);
		ASSERT_TRUE(Stream.is_open());
		Stream.write(reinterpret_cast<const char*>(Png.data()),
			static_cast<std::streamsize>(Png.size()));
	}

	const auto Inspection =
		InspectVolumeTextureAtlasSource(AtlasPath.generic_string());
	ASSERT_TRUE(Inspection) << FormatVolumeTextureAtlasInspection(Inspection);
	EXPECT_EQ(Inspection->AtlasWidth, 512u);
	EXPECT_EQ(Inspection->AtlasHeight, 512u);
	EXPECT_EQ(Inspection->SuggestedChannels, EVolumeTextureSourceChannels::Red);
	ASSERT_TRUE(Inspection->bHasConfidentLayout) << FormatVolumeTextureAtlasInspection(Inspection);
	ASSERT_FALSE(Inspection->SuggestedLayouts.empty());
	const FVolumeTextureImportSettings& Suggested =
		Inspection->SuggestedLayouts.front();
	EXPECT_EQ(Suggested.SliceWidth, 64u);
	EXPECT_EQ(Suggested.SliceHeight, 64u);
	EXPECT_EQ(Suggested.Depth, 64u);
	EXPECT_EQ(Suggested.TilesX, 8u);
	EXPECT_EQ(Suggested.TilesY, 8u);
}

TEST(FVolumeTextureSourceImportTests, AmbiguousValidInspectionReturnsDimensionsAndSuggestions)
{
	const auto Path = Testing::GetTestWorkDirectory() / "AmbiguousVolumeAtlas.png";
	const auto Png = MakeGrayscaleRgbaPng(3, 5);
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Png, Path));
	const auto Inspection = InspectVolumeTextureAtlasSource(Path.generic_string());
	ASSERT_TRUE(Inspection) << FormatVolumeTextureAtlasInspection(Inspection);
	EXPECT_EQ(Inspection->AtlasWidth, 3u);
	EXPECT_EQ(Inspection->AtlasHeight, 5u);
	EXPECT_FALSE(Inspection->bHasConfidentLayout);
	ASSERT_FALSE(Inspection->SuggestedLayouts.empty());
	EXPECT_TRUE(Inspection->SuggestedLayouts.front().Validate());
}

TEST(FVolumeTextureSourceImportTests, ValidatesDirectPngAtlasSettings)
{
	FVolumeTextureImportSettings Settings;
	EXPECT_TRUE(Settings.Validate());
	EXPECT_EQ(Settings.GetOutputFormat(), EVolumeTextureFormat::R8_UNORM);
	Settings.Channels = EVolumeTextureSourceChannels::RGBA;
	EXPECT_EQ(Settings.GetOutputFormat(), EVolumeTextureFormat::RGBA8_UNORM);
	const std::array Cases{
		std::pair{FVolumeTextureImportSettings{.SliceWidth = 0}, EVolumeTextureImportSettingsError::Dimensions},
		std::pair{FVolumeTextureImportSettings{.SliceWidth = 1, .SliceHeight = 1,
			.Depth = 3, .TilesX = 1, .TilesY = 2}, EVolumeTextureImportSettingsError::CellCount},
		std::pair{FVolumeTextureImportSettings{.SliceWidth = MaximumVolumeTextureDimension + 1}, EVolumeTextureImportSettingsError::Dimensions},
		std::pair{FVolumeTextureImportSettings{.ImportFormat = static_cast<EVolumeTextureImportFormat>(255)}, EVolumeTextureImportSettingsError::ImportFormat},
		std::pair{FVolumeTextureImportSettings{.TilesX = std::numeric_limits<uint32>::max()}, EVolumeTextureImportSettingsError::AtlasBudget}};
	for (const auto& [Invalid, Expected] : Cases)
	{
		auto Input = Invalid;
		const auto Result = Input.Validate();
		Input = {};
		ASSERT_FALSE(Result);
		EXPECT_EQ(Result.error().Code, Expected);
		EXPECT_EQ(Result.error().Settings.ImportFormat, Invalid.ImportFormat);
		EXPECT_EQ(Result.error().Settings.SliceWidth, Invalid.SliceWidth);
		EXPECT_EQ(Result.error().Settings.Depth, Invalid.Depth);
		EXPECT_EQ(Result.error().Settings.TilesX, Invalid.TilesX);
		EXPECT_EQ(Result.error().Settings.TilesY, Invalid.TilesY);
	}
}

TEST(FVolumeTextureSourceImportTests, UnpacksRowMajorAtlasAndChannels)
{
	const Durin::FByteView TransparentPngData =
		std::as_bytes(std::span{TransparentPngBytes});
	FVolumeTextureImportSettings Settings{
		.Channels = EVolumeTextureSourceChannels::Red,
		.SliceWidth = 1, .SliceHeight = 1, .Depth = 2, .TilesX = 2, .TilesY = 1};
	auto Scalar = TranslateVolumeTextureAtlasSource(TransparentPngData, Settings);
	ASSERT_TRUE(Scalar);
	EXPECT_EQ(Scalar->GetWidth(), 1u);
	EXPECT_EQ(Scalar->GetHeight(), 1u);
	EXPECT_EQ(Scalar->GetDepth(), 2u);
	EXPECT_EQ(Scalar->GetFormat(), ETextureSourceFormat::R8_UNORM);
	const auto Red = Scalar->GetMipData().GetData();
	ASSERT_EQ(Red.size(), 2u);
	EXPECT_EQ(Red[0], std::byte{255});
	EXPECT_EQ(Red[1], std::byte{0});
	FVolumeTextureSourceData Legacy{.Width = 1, .Height = 1, .Depth = 2, .Format = EVolumeTextureFormat::R8_UNORM};
	ASSERT_TRUE(Legacy.SetVoxelBytes(Red.GetBytes()));
	EXPECT_EQ(Scalar->GetIdentity(), Legacy.CanonicalSourceIdentity);

	Settings.Channels = EVolumeTextureSourceChannels::RGBA;
	auto Color = TranslateVolumeTextureAtlasSource(TransparentPngData, Settings);
	ASSERT_TRUE(Color);
	EXPECT_EQ(Color->GetFormat(), ETextureSourceFormat::RGBA8);
	const auto RGBA = Color->GetMipData().GetData();
	ASSERT_EQ(RGBA.size(), 8u);
	EXPECT_EQ(RGBA[0], std::byte{255});
	EXPECT_EQ(RGBA[3], std::byte{255});
	Legacy.Format = EVolumeTextureFormat::RGBA8_UNORM;
	ASSERT_TRUE(Legacy.SetVoxelBytes(RGBA.GetBytes()));
	EXPECT_EQ(Color->GetIdentity(), Legacy.CanonicalSourceIdentity);
}

TEST(FVolumeTextureSourceImportTests, RejectsCorruptAndMismatchedAtlas)
{
	FVolumeTextureImportSettings Settings{
		.SliceWidth = 1, .SliceHeight = 1, .Depth = 2, .TilesX = 1, .TilesY = 2};
	const std::array<uint8, 4> Corrupt = {1, 2, 3, 4};
	const auto Invalid = TranslateVolumeTextureAtlasSource(std::as_bytes(std::span{Corrupt}), Settings);
	ASSERT_FALSE(Invalid);
	EXPECT_EQ(Invalid.error().Code, EVolumeTextureTranslationError::Signature);
	const auto Mismatch = TranslateVolumeTextureAtlasSource(std::as_bytes(std::span{TransparentPngBytes}), Settings, "Atlas.png");
	ASSERT_FALSE(Mismatch);
	EXPECT_EQ(Mismatch.error().Code, EVolumeTextureTranslationError::Dimensions);
	EXPECT_EQ(Mismatch.error().ExpectedWidth, 1u);
	EXPECT_EQ(Mismatch.error().ExpectedHeight, 2u);
	EXPECT_EQ(Mismatch.error().ActualWidth, 2u);
	EXPECT_EQ(Mismatch.error().ActualHeight, 1u);
	EXPECT_EQ(Mismatch.error().Filename, "Atlas.png");
	const auto Truncated = TranslateVolumeTextureAtlasSource(std::as_bytes(std::span{TransparentPngBytes}).first(8), Settings);
	ASSERT_FALSE(Truncated);
	EXPECT_EQ(Truncated.error().Code, EVolumeTextureTranslationError::Decode);
	ASSERT_TRUE(Truncated.error().DecodeCause);
	EXPECT_EQ(Truncated.error().DecodeCause->Code, Image::EImageDecodeError::InvalidImage);
	EXPECT_EQ(Truncated.error().DecodeCause->EncodedBytes, 8u);
	Settings.SliceWidth = 0;
	const auto BadSettings = TranslateVolumeTextureAtlasSource({}, Settings);
	Settings.SliceWidth = 1;
	ASSERT_FALSE(BadSettings);
	EXPECT_EQ(BadSettings.error().Code, EVolumeTextureTranslationError::Settings);
	ASSERT_TRUE(BadSettings.error().SettingsCause);
	EXPECT_EQ(BadSettings.error().SettingsCause->Code, EVolumeTextureImportSettingsError::Dimensions);
	EXPECT_EQ(BadSettings.error().SettingsCause->Settings.SliceWidth, 0u);
}

TEST(FVolumeTextureSourceImportTests, ImportsReimportsRepairsAndDisplaysDirectSource)
{
	InitializeTextureImportMount();
	const std::filesystem::path SourceDirectory =
		Testing::GetTestWorkDirectory() / "TextureImports/Content/VolumeSource";
	std::filesystem::create_directories(SourceDirectory);
	const std::filesystem::path AtlasPath = SourceDirectory / "Noise.png";
	WriteTextureFixture(AtlasPath);
	const FVolumeTextureImportSettings Settings{
		.Channels = EVolumeTextureSourceChannels::Red,
		.SliceWidth = 1, .SliceHeight = 1, .Depth = 2, .TilesX = 2, .TilesY = 1};

	const Durin::Testing::TFactoryImportResult<Durin::DVolumeTexture> Imported = ImportVolumeTextureForTest(
		AtlasPath.generic_string(), "/TextureImportTests/ImportedVolume", Settings);
	ASSERT_TRUE(Imported) << Imported.Message;
	ASSERT_NE(Imported.Asset, nullptr);
	const auto* ImportData = dynamic_cast<const DVolumeTextureImportData*>(
		Imported.Asset->GetAssetImportData());
	ASSERT_NE(ImportData, nullptr);
	EXPECT_EQ(Imported.Asset->GetSource().GetDepth(), 2u);
	const FVolumeTextureImportDataState ImportState = ImportData->GetVolumeTextureState();
	const FSourceFile* ImportedSource =
		ImportData->GetSourceData().FindByRole("source");
	ASSERT_NE(ImportedSource, nullptr);
	EXPECT_TRUE(ImportedSource->Hint.ends_with("VolumeSource/Noise.png"));
	EXPECT_EQ(ImportState.SliceWidth, 1u);
	EXPECT_EQ(ImportState.TilesX, 2u);

	FProperty* ImportProperty = Imported.Asset->GetClass()->FindPropertyByName("AssetImportData");
	ASSERT_NE(ImportProperty, nullptr);
	EXPECT_TRUE(ImportProperty->HasAnyPropertyFlags(EPropertyFlags::EditorOnly));
	EXPECT_NE(DVolumeTextureImportData::StaticClass()->FindPropertyByName("SliceWidth"), nullptr);
	EXPECT_EQ(Imported.Asset->GetClass()->FindPropertyByName("SourceImportData"), nullptr);

	auto Executed = RunVolumeReimport(*Imported.Asset);
	ASSERT_TRUE(Executed) << Executed.Message;
	const auto Platform = Imported.Asset->GetPlatformDataShared();
	ASSERT_FALSE(Imported.Asset->GetPackage()->IsDirty());
	const Durin::FXxHash128 LastKnownGoodSourceId =
		Imported.Asset->GetSource().GetBulkData().GetPayloadId();

	{
		std::ofstream Corrupt(AtlasPath, std::ios::binary | std::ios::trunc);
		Corrupt << "not a png";
	}
	Executed = RunVolumeReimport(*Imported.Asset);
	EXPECT_FALSE(Executed);
	const auto* FactoryFailure = dynamic_cast<const FVolumeTextureFactoryError*>(Executed.FactoryCause.get());
	ASSERT_NE(FactoryFailure, nullptr);
	EXPECT_EQ(FactoryFailure->Diagnostic, "Volume texture atlas is not PNG data.");
	EXPECT_EQ(Executed.Message, FactoryFailure->Diagnostic);
	EXPECT_FALSE(Executed.SaveResult);
	EXPECT_EQ(Imported.Asset->GetSource().GetBulkData().GetPayloadId(), LastKnownGoodSourceId);
	EXPECT_TRUE(Imported.Asset->HasPlatformData());

	EXPECT_EQ(Imported.Asset->GetPlatformDataShared(), Platform);
	EXPECT_EQ(ImportData->GetVolumeTextureState(), ImportState);
	EXPECT_FALSE(Imported.Asset->GetPackage()->IsDirty());
	WriteTextureFixture(AtlasPath);
	const std::filesystem::path MovedDirectory =
		Testing::GetTestWorkDirectory() / "TextureImports/Content/MovedVolume";
	std::filesystem::create_directories(MovedDirectory);
	const std::filesystem::path MovedAtlas = MovedDirectory / "Noise.png";
	std::filesystem::copy_file(AtlasPath, MovedAtlas,
		std::filesystem::copy_options::overwrite_existing);
	const std::array ReplacementFiles{MovedAtlas.generic_string()};
	FReimportResult Repair;
	{
		FScopedSlowTask Parent(1, "Replace atlas");
		Parent.MakeDialog(true);
		const auto Snapshot = Parent.GetSnapshot();
		ASSERT_TRUE(Snapshot);
		ASSERT_TRUE(FFeedbackContext::Get().RequestCancel(Snapshot->Id));
		FReimportManager::ReimportFromFiles(*Imported.Asset, ReplacementFiles, {},
			[&](FReimportResult Completed) { Repair = std::move(Completed); });
		EXPECT_TRUE(Repair.Interrupted());
		EXPECT_FALSE(Repair.SaveResult);
		EXPECT_EQ(ImportData->GetVolumeTextureState(), ImportState);
		EXPECT_EQ(Imported.Asset->GetPlatformDataShared(), Platform);
		EXPECT_FALSE(Imported.Asset->GetPackage()->IsDirty());
	}
	int DirtyNotifications = 0;
	const auto Handle = OnAssetPackagesChanged().AddLambda([&](const FPackagePath* Path) {
		if (!Path || *Path != Imported.Asset->GetPackage()->GetPackagePathIdentity()
			|| !Imported.Asset->GetPackage()->IsDirty()) return;
		++DirtyNotifications;
		const auto* Current = ImportData->GetSourceData().FindByRole("source");
		ASSERT_NE(Current, nullptr);
		EXPECT_TRUE(Current->Hint.ends_with("MovedVolume/Noise.png"));
	});
	FReimportManager::ReimportFromFiles(*Imported.Asset, ReplacementFiles, {},
		[&](FReimportResult Completed) { Repair = std::move(Completed); });
	OnAssetPackagesChanged().Remove(Handle);
	EXPECT_EQ(DirtyNotifications, 1);
	ASSERT_TRUE(Repair) << Repair.Message;
	ASSERT_TRUE(Repair.SaveResult);
	EXPECT_TRUE(*Repair.SaveResult);
	ASSERT_NE(Imported.Asset->GetAssetImportData(), nullptr);
	ImportedSource = Imported.Asset->GetAssetImportData()->GetSourceData().FindByRole("source");
	ASSERT_NE(ImportedSource, nullptr);
	EXPECT_TRUE(ImportedSource->Hint.ends_with(
		"MovedVolume/Noise.png"));

	const Durin::Testing::TFactoryImportResult<Durin::DVolumeTexture> Detail = ImportVolumeTextureForTest(
		MovedAtlas.generic_string(), "/TextureImportTests/ImportedDetailVolume", Settings);
	ASSERT_TRUE(Detail) << Detail.Message;
	FPackagePath BaseAssetPath;
	FPackagePath DetailAssetPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TextureImportTests/ImportedVolume", BaseAssetPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/TextureImportTests/ImportedDetailVolume", DetailAssetPath));
	ASSERT_EQ(FindPackageExact(BaseAssetPath)->FormatVersion,
		ObjectPackage::DastFormatVersion);
	const FPackageCatalogEntry InlineEntry = FindPackageExact(DetailAssetPath);
	ASSERT_TRUE(InlineEntry);
	ASSERT_EQ(InlineEntry->FormatVersion, ObjectPackage::DastFormatVersion);
	std::vector<FPackageBulkStoragePayload> InlineStorage;
	const auto InlineHeader = ReadValidatedAssetPackageHeader(InlineEntry->PhysicalPath, InlineEntry->PackagePath, &InlineStorage);
	ASSERT_TRUE(InlineHeader);
	EXPECT_EQ(InlineHeader->BulkSegmentExtent, 0u);
	ASSERT_EQ(InlineStorage.size(), 1u);
	EXPECT_EQ(InlineStorage.front().Descriptor.StorageKind, EPackageBulkStorageKind::Inline);
	ASSERT_TRUE(UnloadPackage(BaseAssetPath));
	if (FindResidentPackage(DetailAssetPath)) { ASSERT_TRUE(UnloadPackage(DetailAssetPath)); }
	DVolumeTexture* ReloadedBase = nullptr;
	DVolumeTexture* ReloadedDetail = nullptr;
	{
		auto LoadedValue = LoadObject<DVolumeTexture>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(BaseAssetPath), Durin::EObjectLoadFlags::NoWarn);
		ReloadedBase = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	{
		auto LoadedValue = LoadObject<DVolumeTexture>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(DetailAssetPath), Durin::EObjectLoadFlags::NoWarn);
		ReloadedDetail = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(ReloadedBase, nullptr);
	ASSERT_NE(ReloadedDetail, nullptr);
	ASSERT_NE(ReloadedBase->GetAssetImportData(), nullptr);
	const FSourceFile* ReloadedSource =
		ReloadedBase->GetAssetImportData()->GetSourceData().FindByRole("source");
	ASSERT_NE(ReloadedSource, nullptr);
	EXPECT_TRUE(ReloadedSource->Hint.ends_with(
		"MovedVolume/Noise.png"));
	ASSERT_TRUE(ReloadedBase->FinishCachePlatformData());
	ASSERT_TRUE(ReloadedDetail->FinishCachePlatformData());
	auto* Component = NewObject<DVolumetricCloudComponent>();
	Component->SetBaseDensityTexture(ReloadedBase);
	Component->SetDetailDensityTexture(ReloadedDetail);
	Component->RefreshEligibilityDiagnostic();
	EXPECT_EQ(Component->GetEligibilityStatus(),
		"Ready: eligible for volumetric cloud rendering.");
	MarkAsGarbage(Component);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	UnloadPackage(BaseAssetPath);
	UnloadPackage(DetailAssetPath);
}

TEST(FVolumeTextureSourceImportTests, ImportsSavesReloadsReimportsAndCooksHorizontal128CubedAtlas)
{
	std::optional<Durin::UnifiedError::FError> LoadedError;
	InitializeTextureImportMount();
	std::string Error;
	FScopedDerivedDataCacheRoot CacheRoot(
		Testing::GetTestWorkDirectory() / "VolumeTextureProductionAtlasDdc");
	const std::filesystem::path SourceDirectory =
		Testing::GetTestWorkDirectory() / "TextureImports/Content/ProductionVolume";
	std::filesystem::create_directories(SourceDirectory);
	const std::filesystem::path AtlasPath = SourceDirectory / "Noise128.png";
	const Durin::FByteBuffer Png = MakeHorizontal128CubedAtlasPng();
	{
		std::ofstream Stream(AtlasPath, std::ios::binary | std::ios::trunc);
		ASSERT_TRUE(Stream.is_open());
		Stream.write(reinterpret_cast<const char*>(Png.data()),
			static_cast<std::streamsize>(Png.size()));
	}
	const FVolumeTextureImportSettings Settings{
		.Channels = EVolumeTextureSourceChannels::Red,
		.SliceWidth = 128, .SliceHeight = 128, .Depth = 128,
		.TilesX = 128, .TilesY = 1};
	const Durin::Testing::TFactoryImportResult<Durin::DVolumeTexture> Imported = ImportVolumeTextureForTest(
		AtlasPath.generic_string(), "/TextureImportTests/ProductionVolume", Settings);
	ASSERT_TRUE(Imported) << Imported.Message;
	ASSERT_NE(Imported.Asset, nullptr);
	const auto& ImportedSource = Imported.Asset->GetSource();
	const FSharedByteBuffer ImportedVoxels = ImportedSource.GetMipData().GetData();
	ASSERT_EQ(ImportedVoxels.size(), 128ull * 128 * 128);
	for (uint32 Slice : {0u, 1u, 63u, 127u})
		EXPECT_EQ(ImportedVoxels[Slice * 128ull * 128],
			static_cast<std::byte>(Slice));

	const FXxHash128 SourceContentId = Imported.Asset->GetSource().GetBulkData().GetPayloadId();
	const Durin::FByteBuffer OriginalSourceBytes(
		ImportedVoxels.begin(), ImportedVoxels.end());
	FPackagePath AssetPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TextureImportTests/ProductionVolume", AssetPath));
	const FPackageCatalogEntry PackageEntry = FindPackageExact(AssetPath);
	ASSERT_TRUE(PackageEntry);
	ASSERT_EQ(PackageEntry->FormatVersion, ObjectPackage::DastFormatVersion);
	std::vector<FPackageBulkStoragePayload> SavedStorage;
	const auto SavedHeader = ReadValidatedAssetPackageHeader(PackageEntry->PhysicalPath, PackageEntry->PackagePath, &SavedStorage);
	ASSERT_TRUE(SavedHeader);
	EXPECT_EQ(SavedHeader->BulkSegmentExtent, 0u);
	ASSERT_EQ(SavedStorage.size(), 1u);
	EXPECT_EQ(SavedStorage.front().Descriptor.StorageKind, EPackageBulkStorageKind::Inline);
	const std::filesystem::path SourceStoragePath = PackageEntry->PhysicalPath;

	const auto Reimported = RunVolumeReimport(*Imported.Asset);
	ASSERT_TRUE(Reimported) << Reimported.Message;
	EXPECT_EQ(Imported.Asset->GetSource().GetBulkData().GetPayloadId(), SourceContentId);

	const std::filesystem::path CookRoot = std::filesystem::absolute(
		Testing::GetTestWorkDirectory() / "VolumeTextureProductionAtlasCook");
	Testing::RemoveTestWorkDirectory(CookRoot);
	FCookContext Cook(ECookTargetPlatform::Win64,
		ECookTargetProfile::Game);
	ASSERT_TRUE(Cook.AddPackage(Imported.Asset->GetPackage())) << Error;
	ASSERT_TRUE(Durin::Testing::PublishCookFixture(Cook, CookRoot)) << Error;
	EXPECT_TRUE(std::filesystem::exists(CookRoot / "Content/TextureImportTests/ProductionVolume.dasset"));
	EXPECT_TRUE(std::filesystem::exists(CookRoot / "Content/TextureImportTests/ProductionVolume.dbulk"));
	Durin::FByteBuffer FirstCookedPackage;
	Durin::FByteBuffer FirstCookedBulk;
	auto FirstCookedPackageRead = FFileHelper::LoadFileToArray(CookRoot / "Content/TextureImportTests/ProductionVolume.dasset");
	ASSERT_TRUE(FirstCookedPackageRead) << FirstCookedPackageRead.error().GetMessage();
	FirstCookedPackage = std::move(*FirstCookedPackageRead);
	auto FirstCookedBulkRead = FFileHelper::LoadFileToArray(CookRoot / "Content/TextureImportTests/ProductionVolume.dbulk");
	ASSERT_TRUE(FirstCookedBulkRead) << FirstCookedBulkRead.error().GetMessage();
	FirstCookedBulk = std::move(*FirstCookedBulkRead);

	ASSERT_TRUE(UnloadPackage(AssetPath));
	Durin::FByteBuffer CompanionBytes;
	auto CompanionBytesRead = FFileHelper::LoadFileToArray(SourceStoragePath);
	ASSERT_TRUE(CompanionBytesRead) << CompanionBytesRead.error().GetMessage();
	CompanionBytes = std::move(*CompanionBytesRead);
	ASSERT_FALSE(CompanionBytes.empty());
	CompanionBytes.back() ^= std::byte{1};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(CompanionBytes, SourceStoragePath));
	DVolumeTexture* CorruptLoad = nullptr;
	{
		auto LoadedValue = LoadObject<DVolumeTexture>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(AssetPath), Durin::EObjectLoadFlags::NoWarn);
		CorruptLoad = LoadedValue;
		EXPECT_FALSE(LoadedValue);
	}
	CompanionBytes.back() ^= std::byte{1};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(CompanionBytes, SourceStoragePath));
	DVolumeTexture* Reloaded = nullptr;
	const auto Loaded = LoadObject<DVolumeTexture>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(AssetPath), nullptr, &LoadedError);
	Reloaded = Loaded;
	ASSERT_TRUE(Loaded) << (LoadedError ? LoadedError->ToString() : "");
	ASSERT_NE(Reloaded, nullptr);
	const auto& ReloadedSource = Reloaded->GetSource();
	const FSharedByteBuffer ReloadedVoxels = ReloadedSource.GetMipData().GetData();
	EXPECT_EQ(ReloadedVoxels.size(), 128ull * 128 * 128);
	EXPECT_TRUE(std::ranges::equal(
		ReloadedVoxels, OriginalSourceBytes));
	EXPECT_EQ(Reloaded->GetSource().GetBulkData().GetPayloadId(), SourceContentId);
	ASSERT_TRUE(SavePackage(Reloaded->GetPackage()));
	ASSERT_EQ(FindPackageExact(AssetPath)->FormatVersion,
		ObjectPackage::DastFormatVersion);
	EXPECT_TRUE(std::filesystem::is_regular_file(SourceStoragePath));

	const std::filesystem::path RollbackCookRoot = std::filesystem::absolute(
		Testing::GetTestWorkDirectory() / "VolumeTextureProductionAtlasRollbackCook");
	Testing::RemoveTestWorkDirectory(RollbackCookRoot);
	FCookContext RollbackCook(
		ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	ASSERT_TRUE(RollbackCook.AddPackage(Reloaded->GetPackage())) << Error;
	ASSERT_TRUE(Durin::Testing::PublishCookFixture(RollbackCook, RollbackCookRoot)) << Error;
	Durin::FByteBuffer RepeatedCookedPackage;
	Durin::FByteBuffer RepeatedCookedBulk;
	auto RepeatedCookedPackageRead = FFileHelper::LoadFileToArray(RollbackCookRoot / "Content/TextureImportTests/ProductionVolume.dasset");
	ASSERT_TRUE(RepeatedCookedPackageRead) << RepeatedCookedPackageRead.error().GetMessage();
	RepeatedCookedPackage = std::move(*RepeatedCookedPackageRead);
	auto RepeatedCookedBulkRead = FFileHelper::LoadFileToArray(RollbackCookRoot / "Content/TextureImportTests/ProductionVolume.dbulk");
	ASSERT_TRUE(RepeatedCookedBulkRead) << RepeatedCookedBulkRead.error().GetMessage();
	RepeatedCookedBulk = std::move(*RepeatedCookedBulkRead);
	EXPECT_EQ(RepeatedCookedPackage, FirstCookedPackage);
	EXPECT_EQ(RepeatedCookedBulk, FirstCookedBulk);
	ASSERT_TRUE(UnloadPackage(AssetPath));
	ASSERT_TRUE(Testing::RemoveAssetPackageForTests(AssetPath));
	EXPECT_FALSE(std::filesystem::exists(SourceStoragePath));
}

TEST(FVolumeTextureSourceImportTests, InspectionRetainsDecodeCauseAndFilename)
{
	std::string Filename = (Testing::GetTestWorkDirectory() / "MissingVolumeAtlas.png").generic_string();
	const std::string ExpectedFilename = Filename;
	const auto Inspection = InspectVolumeTextureAtlasSource(Filename);
	Filename.clear();
	ASSERT_FALSE(Inspection);
	EXPECT_EQ(Inspection.error().Code, Image::EImageDecodeError::FileStat);
	EXPECT_EQ(Inspection.error().Filename, ExpectedFilename);
	ASSERT_TRUE(Inspection.error().FileError);
	EXPECT_EQ(Inspection.error().FileError->NativeError, std::errc::no_such_file_or_directory);
}

TEST(FVolumeTextureSourceImportTests, SourceCaptureRetainsTypedFailuresAndClearsOutput)
{
	const auto Path = Testing::GetTestWorkDirectory() / "CaptureSource.bin";
	const std::array<std::byte, 3> Bytes{std::byte{1}, std::byte{2}, std::byte{3}};
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(Bytes, Path));
	const auto Snapshot = CaptureEncodedSource("source.bin", Path);
	ASSERT_TRUE(Snapshot);
	EXPECT_EQ(Snapshot->FileSize, Bytes.size());
	EXPECT_EQ(Snapshot->ContentHash, FXxHash128::HashBuffer(Bytes));
	std::string Filename = "source.bin";
	const auto TooLarge = CaptureEncodedSource(Filename, Path, 2);
	Filename.clear();
	ASSERT_FALSE(TooLarge);
	EXPECT_EQ(TooLarge.error().Code, EEncodedSourceError::Limit);
	EXPECT_EQ(TooLarge.error().Filename, "source.bin");
	EXPECT_EQ(TooLarge.error().PhysicalPath, Path);
	EXPECT_EQ(TooLarge.error().SizeBefore, 3u);
	EXPECT_EQ(TooLarge.error().MaximumEncodedBytes, 2u);
	const auto Missing = CaptureEncodedSource("missing.bin", Path.string() + ".missing");
	ASSERT_FALSE(Missing);
	EXPECT_EQ(Missing.error().Code, EEncodedSourceError::FileSize);
	ASSERT_TRUE(Missing.error().FileError);
	EXPECT_EQ(Missing.error().FileError->NativeError, std::errc::no_such_file_or_directory);
	EXPECT_EQ(Missing.error().Filename, "missing.bin");
}
