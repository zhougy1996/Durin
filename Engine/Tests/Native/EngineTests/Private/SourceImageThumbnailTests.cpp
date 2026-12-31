#include <gtest/gtest.h>

#include "Assets/SourceImageThumbnailCache.h"
#include "Assets/SourceImageThumbnailDecoder.h"
#include "Assets/SourceImageThumbnailDiskCache.h"
#include "NativeTestSupport.h"
#include "Tasks/CancellationToken.h"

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
	}

	TEST(FSourceImageThumbnailTests, RecognizesOnlySupportedExtensionsCaseInsensitively)
	{
		EXPECT_TRUE(IsSupportedSourceImageExtension(".PNG"));
		EXPECT_FALSE(IsSupportedSourceImageExtension(".gif"));
		EXPECT_FALSE(IsSupportedSourceImageExtension(".dasset"));
	}

	TEST(FSourceImageThumbnailTests, FailedDecodesFreeCapacityForQueuedRequests)
	{
		const std::array<uint8, 4> CorruptPng{0, 1, 2, 3};
		std::vector<FSourceImageThumbnailRequest> Requests;
		for (int Index = 0; Index < 12; ++Index)
		{
			const auto Path = WriteBinaryFixture(std::format("Invalid{}.png", Index), std::as_bytes(std::span{CorruptPng}));
			Requests.emplace_back(Path.generic_string(), CorruptPng.size(), std::filesystem::last_write_time(Path));
		}

		FSourceImageThumbnailCache Cache;
		Cache.SetDemand(Requests);
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		do
		{
			Cache.Tick();
			if (std::ranges::all_of(Requests, [&](const auto& Request) {
				return Cache.Find(Request).State == EAssetThumbnailState::Failed;
			})) return;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		} while (std::chrono::steady_clock::now() < Deadline);
		FAIL() << "Queued decodes did not all finish after earlier failures";
	}

	TEST(FSourceImageThumbnailTests, DecodesTransparentPngAndPreservesAspectRatio)
	{
		// 2x1 RGBA PNG with one opaque red texel and one transparent texel.
		const auto Thumbnail = DecodeSourceImageThumbnail(TransparentPngBytes(), 256);
		ASSERT_TRUE(Thumbnail);
		EXPECT_EQ(Thumbnail->Width, 2u);
		EXPECT_EQ(Thumbnail->Height, 1u);
		ASSERT_EQ(Thumbnail->Pixels.size(), 8u);
		EXPECT_TRUE(Thumbnail->Pixels[3] != std::byte{255} || Thumbnail->Pixels[7] != std::byte{255});
	}

	TEST(FSourceImageThumbnailTests, DecodesJpeg)
	{
		constexpr uint8 JpegBytes[] = {
			255, 216, 255, 224, 0, 16, 74, 70, 73, 70, 0, 1, 1, 0, 0, 1, 0, 1, 0, 0, 255, 219, 0, 67, 0, 40, 28, 30, 35, 30, 25, 40,
			35, 33, 35, 45, 43, 40, 48, 60, 100, 65, 60, 55, 55, 60, 123, 88, 93, 73, 100, 145, 128, 153, 150, 143, 128, 140, 138, 160, 180, 230,
			195, 160, 170, 218, 173, 138, 140, 200, 255, 203, 218, 238, 245, 255, 255, 255, 155, 193, 255, 255, 255, 250, 255, 230, 253, 255, 248, 255,
			192, 0, 11, 8, 0, 1, 0, 1, 1, 1, 17, 0, 255, 196, 0, 20, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
			255, 196, 0, 20, 16, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 218, 0, 8, 1, 1, 0, 0, 63, 0, 63, 255, 217};
		const auto Thumbnail = DecodeSourceImageThumbnail(std::as_bytes(std::span{JpegBytes}), 256);
		ASSERT_TRUE(Thumbnail);
		EXPECT_EQ(Thumbnail->Width, 1u);
		EXPECT_EQ(Thumbnail->Height, 1u);
		ASSERT_EQ(Thumbnail->Pixels.size(), 4u);
		EXPECT_EQ(Thumbnail->Pixels[3], std::byte{255});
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
		const auto Thumbnail = DecodeSourceImageThumbnail(TgaBytes, 256);
		ASSERT_TRUE(Thumbnail);
		EXPECT_EQ(Thumbnail->Width, 256u);
		EXPECT_EQ(Thumbnail->Height, 128u);
		EXPECT_EQ(Thumbnail->Pixels.size(), 256u * 128u * 4u);
	}

	TEST(FSourceImageThumbnailTests, RejectsCorruptImage)
	{
		constexpr uint8 Bytes[] = {1, 2, 3, 4, 5};
		auto Result = DecodeSourceImageThumbnail(std::as_bytes(std::span{Bytes}), 256);
		ASSERT_FALSE(Result);
		EXPECT_FALSE(Result.error().empty());
	}

	TEST(FSourceImageThumbnailTests, RejectsOversizedImageBeforeFullResolutionDecode)
	{
		// The PNG IHDR advertises 8192 x 8192 pixels; the payload is intentionally left tiny because it must never be decoded.
		constexpr uint8 PngBytes[] = {
			137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 32, 0, 0, 0, 32, 0, 8, 6, 0, 0, 0, 244, 34, 127, 138,
			0, 0, 0, 17, 73, 68, 65, 84, 120, 156, 99, 248, 207, 192, 240, 159, 129, 129, 129, 1, 0, 12, 252, 1, 255, 253, 45, 119, 109,
			0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130};

		auto Result = DecodeSourceImageThumbnail(std::as_bytes(std::span{PngBytes}), 256);
		ASSERT_FALSE(Result);
		EXPECT_EQ(Result.error(), "The decoded image is too large.");
	}

	TEST(FSourceImageThumbnailTests, DiskBudgetCleanupStaysInsideThumbnailRoot)
	{
		const auto Root = Testing::GetTestWorkDirectory() / "DiskBudget";
		Durin::Testing::RemoveTestWorkDirectory(Root);
		std::filesystem::create_directories(Root);
		const auto CacheRoot = Root / "Cache";
		const std::filesystem::path Outside = Root / "outside.keep";
		{
			std::ofstream Stream(Outside);
			Stream << "authored";
		}
		const auto Source = WriteBinaryFixture("DiskBudget/Texture.png", TransparentPngBytes());
		for (uint32 Dimension = 1; Dimension <= 8; ++Dimension)
		{
			FSourceImageThumbnailDiskCache Cache({.CacheRoot = CacheRoot, .MaximumDimension = Dimension, .DiskBudgetBytes = 128});
			ASSERT_TRUE(Cache.LoadOrGenerate(Source.generic_string(), Tasks::FCancellationToken{}));
		}
		uint64 TotalObjectBytes = 0;
		for (const auto& Entry : std::filesystem::recursive_directory_iterator(CacheRoot))
			if (Entry.path().extension() == ".png") TotalObjectBytes += Entry.file_size();
		EXPECT_LE(TotalObjectBytes, 128u);
		EXPECT_TRUE(std::filesystem::exists(Outside));
	}
} // namespace Durin::ContentBrowser::Private
