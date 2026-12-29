#include "Tasks/TaskScheduler.h"
#include <gtest/gtest.h>

#include "Assets/SourceImageThumbnailCache.h"
#include "Assets/SourceImageThumbnailDecoder.h"
#include "Assets/SourceImageThumbnailDiskCache.h"
#include "NativeTestSupport.h"

namespace Durin::ContentBrowser::Private
{
	namespace
	{
		auto WriteBinaryFixture(std::string_view Name, Durin::FByteView Bytes) -> std::filesystem::path
		{
			const std::filesystem::path Path = Testing::GetTestWorkDirectory() / Name;
			std::ofstream Stream(Path, std::ios::binary | std::ios::trunc);
			Stream.write(reinterpret_cast<const char*>(Bytes.data()), static_cast<std::streamsize>(Bytes.size()));
			return Path;
		}

		auto TransparentPngBytes() -> Durin::FByteView
		{
			static constexpr uint8 Bytes[] = {
				137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 2, 0, 0, 0, 1, 8, 6, 0, 0, 0, 244, 34, 127, 138,
				0, 0, 0, 17, 73, 68, 65, 84, 120, 156, 99, 248, 207, 192, 240, 159, 129, 129, 129, 1, 0, 12, 252, 1, 255, 253, 45, 119, 109,
				0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130};
			return std::as_bytes(std::span{Bytes});
		}

		auto PrepareDiskCacheTest(std::string_view Name) -> std::pair<std::filesystem::path, std::filesystem::path>
		{
			const std::filesystem::path Root = Testing::GetTestWorkDirectory() / Name;
			Durin::Testing::RemoveTestWorkDirectory(Root);
			const std::filesystem::path SourceRoot = Root / "Content";
			std::filesystem::create_directories(SourceRoot);
			return {Root / "Cache", SourceRoot};
		}

		auto CountPngObjects(const std::filesystem::path& CacheRoot) -> size_t
		{
			size_t Count = 0;
			std::error_code Error;
			if (!std::filesystem::exists(CacheRoot, Error)) return 0;
			for (std::filesystem::recursive_directory_iterator It(CacheRoot, Error), End; It != End && !Error; It.increment(Error))
				if (It->is_regular_file() && It->path().extension() == ".png") ++Count;
			return Count;
		}

	}

	TEST(FSourceImageThumbnailTests, RecognizesOnlySupportedExtensionsCaseInsensitively)
	{
		EXPECT_TRUE(IsSupportedSourceImageExtension(".PNG"));
		EXPECT_TRUE(IsSupportedSourceImageExtension(".jpg"));
		EXPECT_TRUE(IsSupportedSourceImageExtension(".jpeg"));
		EXPECT_TRUE(IsSupportedSourceImageExtension(".bmp"));
		EXPECT_TRUE(IsSupportedSourceImageExtension(".tga"));
		EXPECT_FALSE(IsSupportedSourceImageExtension(".gif"));
		EXPECT_FALSE(IsSupportedSourceImageExtension(".dasset"));
	}

	TEST(FSourceImageThumbnailTests, PublicRequestsAndViewsUseItemIdentity)
	{
		FSourceImageThumbnailCache Cache;
		Cache.BeginFrame();
		const auto LastWriteTime = std::filesystem::file_time_type::clock::now();
		Cache.Request({
			.Identity = "/Game/Textures/Example",
			.PhysicalPath = "C:/Project/Content/Textures/Example.png",
			.FileSize = 128,
			.LastWriteTime = LastWriteTime,
			.Priority = EAssetThumbnailPriority::Visible});

		const FAssetThumbnailView AssetView = Cache.Find("/Game/Textures/Example");
		EXPECT_EQ(AssetView.State, EAssetThumbnailState::Pending);
		EXPECT_EQ(Cache.Find("C:/Project/Content/Textures/Example.png").State,
			EAssetThumbnailState::None);

		Cache.CancelPendingRequests();
		const FAssetThumbnailView CancelledView = Cache.Find("/Game/Textures/Example");
		EXPECT_EQ(CancelledView.State, EAssetThumbnailState::None);
	}

	TEST(FSourceImageThumbnailTests, MultipleItemIdentitiesCoalesceOneSourceEntry)
	{
		FSourceImageThumbnailCache Cache;
		Cache.BeginFrame();
		const FSourceImageThumbnailRequest AssetRequest{
			.Identity = "/Game/Textures/Shared",
			.PhysicalPath = "C:/Project/Content/Textures/Shared.png",
			.FileSize = 256,
			.LastWriteTime = std::filesystem::file_time_type::clock::now()};
		Cache.Request(AssetRequest);
		FSourceImageThumbnailRequest SourceRequest = AssetRequest;
		SourceRequest.Identity = "C:/Project/Content/Textures/Shared.png";
		SourceRequest.Priority = EAssetThumbnailPriority::Visible;
		Cache.Request(SourceRequest);

		const FAssetThumbnailView AssetView = Cache.Find(AssetRequest.Identity);
		const FAssetThumbnailView SourceView = Cache.Find(SourceRequest.Identity);
		EXPECT_EQ(AssetView.State, EAssetThumbnailState::Pending);
		EXPECT_EQ(SourceView.State, EAssetThumbnailState::Pending);
		Cache.Invalidate(AssetRequest.Identity);
		EXPECT_EQ(Cache.Find(AssetRequest.Identity).State, EAssetThumbnailState::None);
		EXPECT_EQ(Cache.Find(SourceRequest.Identity).State, EAssetThumbnailState::None);
	}

	TEST(FSourceImageThumbnailTests, ShutdownRejectsRequestsAndIsIdempotent)
	{
		const auto Path = WriteBinaryFixture("PendingThumbnail.png", TransparentPngBytes());
		FSourceImageThumbnailCache Cache;
		Cache.BeginFrame();
		Cache.Request({
			.Identity = "/Game/Textures/Pending",
			.PhysicalPath = Path.generic_string(),
			.FileSize = std::filesystem::file_size(Path),
			.LastWriteTime = std::filesystem::last_write_time(Path),
			.Priority = EAssetThumbnailPriority::Visible});
		EXPECT_EQ(Cache.Find("/Game/Textures/Pending").State, EAssetThumbnailState::Pending);
		Cache.EndFrame();

		Cache.Shutdown();
		Cache.Shutdown();
		EXPECT_TRUE(Cache.IsShuttingDown());
		EXPECT_EQ(
			Cache.Find("/Game/Textures/Pending").State,
			EAssetThumbnailState::None);

		Cache.Request({
			.Identity = "/Game/Textures/Late",
			.PhysicalPath = "C:/Project/Content/Textures/Late.png",
			.FileSize = 128,
			.LastWriteTime = std::filesystem::file_time_type::clock::now()});
		Cache.BeginFrame();
		Cache.EndFrame();
		EXPECT_EQ(
			Cache.Find("/Game/Textures/Late").State,
			EAssetThumbnailState::None);
	}

	TEST(FSourceImageThumbnailTests, SameStampReimportInvalidatesAllAliasesAndKeepsUnrelatedRequests)
	{
		FSourceImageThumbnailCache Cache;
		Cache.BeginFrame();
		const auto Source = (Testing::GetTestWorkDirectory() / "a.png").generic_string();
		const FSourceImageThumbnailRequest Request{.Identity = "first", .PhysicalPath = Source, .FileSize = 42};
		Cache.Request(Request);
		Cache.Request({.Identity = "alias", .PhysicalPath = Request.PhysicalPath, .FileSize = 42});
		Cache.Request({.Identity = "other", .PhysicalPath = (Testing::GetTestWorkDirectory() / "b.png").generic_string()});
		Cache.ApplyContentChanges({.Changes = {{EContentChangeKind::Modified, {}, std::string(Request.PhysicalPath)}}});
		EXPECT_EQ(Cache.Find("first").State, EAssetThumbnailState::None);
		EXPECT_EQ(Cache.Find("alias").State, EAssetThumbnailState::None);
		EXPECT_EQ(Cache.Find("other").State, EAssetThumbnailState::Pending);
		Cache.Request(Request);
		EXPECT_EQ(Cache.Find("first").State, EAssetThumbnailState::Pending);
		Cache.ApplyContentChanges({.bFullRefresh = true});
		EXPECT_EQ(Cache.Find("first").State, EAssetThumbnailState::None);
		EXPECT_EQ(Cache.Find("other").State, EAssetThumbnailState::None);
	}

	TEST(FSourceImageThumbnailTests, ScrollAndReopenRejectObsoleteDecodeGenerations)
	{
		FSourceImageThumbnailCache Cache;
		const std::array<uint8, 4> Corrupt{0, 1, 2, 3};
		const auto Path = WriteBinaryFixture("Superseded.png", std::as_bytes(std::span{Corrupt})).generic_string();
		const FSourceImageThumbnailRequest Request{.Identity = Path, .PhysicalPath = Path};
		for (int Pass = 0; Pass < 8; ++Pass)
		{
			Cache.BeginFrame();
			Cache.Request(Request);
			EXPECT_EQ(Cache.Find(Path).State, EAssetThumbnailState::Pending);
			Cache.EndFrame();
			if (Pass % 2) Cache.Clear();
			else
			{
				Cache.BeginFrame();
				Cache.EndFrame();
			}
			EXPECT_EQ(Cache.Find(Path).State, EAssetThumbnailState::None);
		}
		Cache.BeginFrame();
		Cache.Request(Request);
		Cache.EndFrame();
		Cache.CancelPendingRequests();
		Cache.BeginFrame();
		EXPECT_EQ(Cache.Find(Path).State, EAssetThumbnailState::None);
		Cache.Shutdown();
	}

	TEST(FSourceImageThumbnailTests, FailedDecodesFreeCapacityForQueuedRequests)
	{
		const std::array<uint8, 4> CorruptPng{0, 1, 2, 3};
		std::vector<std::string> Paths;
		for (int Index = 0; Index < 12; ++Index)
			Paths.push_back(WriteBinaryFixture(std::format("Invalid{}.png", Index),
				std::as_bytes(std::span{CorruptPng})).generic_string());

		FSourceImageThumbnailCache Cache;
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		do
		{
			Cache.BeginFrame();
			for (const auto& Path : Paths)
				Cache.Request({.Identity = Path, .PhysicalPath = Path, .Priority = EAssetThumbnailPriority::Visible});
			Cache.EndFrame();
			if (std::ranges::all_of(Paths, [&](const auto& Path) {
				return Cache.Find(Path).State == EAssetThumbnailState::Failed;
			})) return;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		} while (std::chrono::steady_clock::now() < Deadline);
		FAIL() << "Queued decodes did not all finish after earlier failures";
	}

	TEST(FSourceImageThumbnailTests, DecodesTransparentPngAndPreservesAspectRatio)
	{
		// 2x1 RGBA PNG with one opaque red texel and one transparent texel.
		const auto Path = WriteBinaryFixture("ThumbnailTransparent.png", TransparentPngBytes());
		FDecodedSourceImageThumbnail Thumbnail;

		auto ThumbnailResult1 = DecodeSourceImageThumbnail(Path.generic_string(), 256);
		ASSERT_TRUE(ThumbnailResult1);
		Thumbnail = std::move(*ThumbnailResult1);
		EXPECT_EQ(Thumbnail.Width, 2u);
		EXPECT_EQ(Thumbnail.Height, 1u);
		ASSERT_EQ(Thumbnail.Pixels.size(), 8u);
		EXPECT_TRUE(Thumbnail.Pixels[3] != std::byte{255} || Thumbnail.Pixels[7] != std::byte{255});
	}

	TEST(FSourceImageThumbnailTests, DecodesJpeg)
	{
		constexpr uint8 JpegBytes[] = {
			255, 216, 255, 224, 0, 16, 74, 70, 73, 70, 0, 1, 1, 0, 0, 1, 0, 1, 0, 0, 255, 219, 0, 67, 0, 40, 28, 30, 35, 30, 25, 40,
			35, 33, 35, 45, 43, 40, 48, 60, 100, 65, 60, 55, 55, 60, 123, 88, 93, 73, 100, 145, 128, 153, 150, 143, 128, 140, 138, 160, 180, 230,
			195, 160, 170, 218, 173, 138, 140, 200, 255, 203, 218, 238, 245, 255, 255, 255, 155, 193, 255, 255, 255, 250, 255, 230, 253, 255, 248, 255,
			192, 0, 11, 8, 0, 1, 0, 1, 1, 1, 17, 0, 255, 196, 0, 20, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
			255, 196, 0, 20, 16, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 218, 0, 8, 1, 1, 0, 0, 63, 0, 63, 255, 217};
		const std::filesystem::path Path = WriteBinaryFixture(
			"Thumbnail.jpg", std::as_bytes(std::span{JpegBytes}));
		FDecodedSourceImageThumbnail Thumbnail;

		auto ThumbnailResult2 = DecodeSourceImageThumbnail(Path.generic_string(), 256);
		ASSERT_TRUE(ThumbnailResult2);
		Thumbnail = std::move(*ThumbnailResult2);
		EXPECT_EQ(Thumbnail.Width, 1u);
		EXPECT_EQ(Thumbnail.Height, 1u);
		ASSERT_EQ(Thumbnail.Pixels.size(), 4u);
		EXPECT_EQ(Thumbnail.Pixels[3], std::byte{255});
	}

	TEST(FSourceImageThumbnailTests, ShrinksLargeTgaToMaximumDimension)
	{
		constexpr uint32 Width = 512;
		constexpr uint32 Height = 256;
		Durin::FByteBuffer TgaBytes(
			18 + static_cast<size_t>(Width) * Height * 3, std::byte{0});
		TgaBytes[2] = std::byte{2};
		TgaBytes[12] = static_cast<std::byte>(Width & 0xff);
		TgaBytes[13] = static_cast<std::byte>(Width >> 8);
		TgaBytes[14] = static_cast<std::byte>(Height & 0xff);
		TgaBytes[15] = static_cast<std::byte>(Height >> 8);
		TgaBytes[16] = std::byte{24};
		TgaBytes[17] = std::byte{0x20};
		const std::filesystem::path Path = WriteBinaryFixture("ThumbnailLarge.tga", TgaBytes);
		FDecodedSourceImageThumbnail Thumbnail;

		auto ThumbnailResult3 = DecodeSourceImageThumbnail(Path.generic_string(), 256);
		ASSERT_TRUE(ThumbnailResult3);
		Thumbnail = std::move(*ThumbnailResult3);
		EXPECT_EQ(Thumbnail.Width, 256u);
		EXPECT_EQ(Thumbnail.Height, 128u);
		EXPECT_EQ(Thumbnail.Pixels.size(), 256u * 128u * 4u);
	}

	TEST(FSourceImageThumbnailTests, RejectsCorruptImage)
	{
		constexpr uint8 Bytes[] = {1, 2, 3, 4, 5};
		const std::filesystem::path Path = WriteBinaryFixture(
			"ThumbnailCorrupt.png", std::as_bytes(std::span{Bytes}));
		FDecodedSourceImageThumbnail Thumbnail;

		auto ThumbnailResult4 = DecodeSourceImageThumbnail(Path.generic_string(), 256);
		ASSERT_FALSE(ThumbnailResult4);
		EXPECT_FALSE(ThumbnailResult4.error().empty());
	}

	TEST(FSourceImageThumbnailTests, RejectsOversizedImageBeforeFullResolutionDecode)
	{
		// The PNG IHDR advertises 8192 x 8192 pixels; the payload is intentionally left tiny because it must never be decoded.
		constexpr uint8 PngBytes[] = {
			137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 32, 0, 0, 0, 32, 0, 8, 6, 0, 0, 0, 244, 34, 127, 138,
			0, 0, 0, 17, 73, 68, 65, 84, 120, 156, 99, 248, 207, 192, 240, 159, 129, 129, 129, 1, 0, 12, 252, 1, 255, 253, 45, 119, 109,
			0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130};
		const std::filesystem::path Path = WriteBinaryFixture(
			"ThumbnailOversized.png", std::as_bytes(std::span{PngBytes}));

		auto ThumbnailResult5 = DecodeSourceImageThumbnail(Path.generic_string(), 256);
		ASSERT_FALSE(ThumbnailResult5);
		EXPECT_EQ(ThumbnailResult5.error(), "The decoded image is too large.");
	}

	TEST(FSourceImageThumbnailTests, WarmHitSkipsDecodeAndRespectsSourceAndSettings)
	{
		const auto [CacheRoot, SourceRoot] = PrepareDiskCacheTest("WarmDiskHit");
		const auto Source = SourceRoot / "Texture.png";
		WriteBinaryFixture(Source.generic_string(), TransparentPngBytes());
		const auto Size = std::filesystem::file_size(Source);
		const auto Time = std::filesystem::last_write_time(Source);
		FSourceImageThumbnailDiskCacheSettings Settings{.CacheRoot = CacheRoot, .SourceIdentityRoot = SourceRoot};
		const auto Load = [&] {
			return FSourceImageThumbnailDiskCache(Settings).LoadOrGenerate(Source.generic_string(), Size, Time);
		};
		const auto First = Load();
		ASSERT_TRUE(First);

		// Only a cache hit can return pixels for this source with the original fingerprint.
		std::ofstream(Source, std::ios::binary) << std::string(Size, 'X');
		std::filesystem::last_write_time(Source, Time);
		ASSERT_EQ(std::filesystem::file_size(Source), Size);
		ASSERT_EQ(std::filesystem::last_write_time(Source), Time);
		ASSERT_FALSE(DecodeSourceImageThumbnail(Source.generic_string(), Settings.MaximumDimension));
		const auto Warm = Load();
		ASSERT_TRUE(Warm);
		EXPECT_EQ(Warm->Pixels, First->Pixels);

		++Settings.GeneratorVersion;
		EXPECT_FALSE(Load());
		--Settings.GeneratorVersion;
		Settings.MaximumDimension = 128;
		EXPECT_FALSE(Load());
		Settings.MaximumDimension = 256;
		ASSERT_TRUE(Load());
		std::ofstream(Source, std::ios::binary | std::ios::app).put('X');
		EXPECT_FALSE(Load());
		std::filesystem::remove(Source);
		EXPECT_FALSE(Load());
	}

	TEST(FSourceImageThumbnailTests, RepairsUnreadableObjectsAndIndices)
	{
		const auto [CacheRoot, SourceRoot] = PrepareDiskCacheTest("DiskRepair");
		const auto Source = SourceRoot / "Texture.png";
		const auto Bytes = TransparentPngBytes();
		WriteBinaryFixture(Source.generic_string(), Bytes);
		const auto Time = std::filesystem::last_write_time(Source);
		FSourceImageThumbnailDiskCacheSettings Settings{.CacheRoot = CacheRoot, .SourceIdentityRoot = SourceRoot};
		const auto Load = [&] {
			return FSourceImageThumbnailDiskCache(Settings).LoadOrGenerate(Source.generic_string(), Bytes.size(), Time);
		};
		const auto First = Load();
		ASSERT_TRUE(First);
		const auto CheckRepair = [&] {
			std::ofstream(Source, std::ios::binary) << std::string(Bytes.size(), 'X');
			std::filesystem::last_write_time(Source, Time);
			EXPECT_FALSE(Load());
			WriteBinaryFixture(Source.generic_string(), Bytes);
			std::filesystem::last_write_time(Source, Time);
			const auto Restored = Load();
			ASSERT_TRUE(Restored);
			EXPECT_EQ(Restored->Pixels, First->Pixels);
		};
		ASSERT_EQ(CountPngObjects(CacheRoot), 1u);
		for (const auto& Entry : std::filesystem::recursive_directory_iterator(CacheRoot))
			if (Entry.path().extension() == ".png") std::ofstream(Entry.path(), std::ios::binary) << "corrupt";
		CheckRepair();
		for (const auto& Entry : std::filesystem::recursive_directory_iterator(CacheRoot))
			if (Entry.path().extension() == ".png") std::filesystem::remove(Entry.path());
		CheckRepair();
		std::ofstream(CacheRoot / "Index.bin", std::ios::binary) << "invalid index";
		CheckRepair();
		++Settings.OutputEncodingVersion;
		CheckRepair();
	}

	TEST(FSourceImageThumbnailTests, DiskBudgetCleanupStaysInsideThumbnailRoot)
	{
		const auto [CacheRoot, SourceRoot] = PrepareDiskCacheTest("DiskBudget");
		const std::filesystem::path Outside = CacheRoot.parent_path() / "outside.keep";
		{
			std::ofstream Stream(Outside);
			Stream << "authored";
		}
		for (uint32 Index = 0; Index < 8; ++Index)
		{
			const std::filesystem::path Source = SourceRoot / std::format("Texture{}.png", Index);
			{
				std::ofstream Stream(Source, std::ios::binary);
				const auto Bytes = TransparentPngBytes();
				Stream.write(reinterpret_cast<const char*>(Bytes.data()), static_cast<std::streamsize>(Bytes.size()));
			}
			FSourceImageThumbnailDiskCache Cache({.CacheRoot = CacheRoot, .SourceIdentityRoot = SourceRoot, .DiskBudgetBytes = 128});
			FDecodedSourceImageThumbnail Thumbnail;

			auto ThumbnailResult18 = Cache.LoadOrGenerate(Source.generic_string(), std::filesystem::file_size(Source),
				std::filesystem::last_write_time(Source));
			ASSERT_TRUE(ThumbnailResult18);
			Thumbnail = std::move(*ThumbnailResult18);
		}
		uint64 TotalObjectBytes = 0;
		for (const auto& Entry : std::filesystem::recursive_directory_iterator(CacheRoot))
			if (Entry.path().extension() == ".png") TotalObjectBytes += Entry.file_size();
		EXPECT_LE(TotalObjectBytes, 128u);
		EXPECT_TRUE(std::filesystem::exists(Outside));
	}
} // namespace Durin::ContentBrowser::Private

namespace Durin::ContentBrowser::Private
{
	TEST(FSourceImageThumbnailTests, InvalidatingOneIdentityPreservesOtherQueuedRequests)
	{
		FSourceImageThumbnailCache Cache;
		Cache.BeginFrame();
		Cache.Request({.Identity = "A", .PhysicalPath = "/source/A.png"});
		Cache.Request({.Identity = "B", .PhysicalPath = "/source/B.png"});
		const auto Before = Cache.Find("B");
		EXPECT_EQ(Before.State, EAssetThumbnailState::Pending);
		Cache.Invalidate("A");
		EXPECT_EQ(Cache.Find("A").State, EAssetThumbnailState::None);
		EXPECT_EQ(Cache.Find("B").State, Before.State);
		Cache.Request({.Identity = "A", .PhysicalPath = "/source/A.png"});
		EXPECT_EQ(Cache.Find("A").State, EAssetThumbnailState::Pending);
		Cache.CancelPendingRequests();
	}
}
