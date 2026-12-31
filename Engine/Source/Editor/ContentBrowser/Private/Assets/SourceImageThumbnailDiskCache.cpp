#include "Assets/SourceImageThumbnailDiskCache.h"

#include "Hash/XxHash.h"
#include "Image/ImageDecoder.h"
#include "Image/ImageEncoder.h"
#include "Misc/FileHelper.h"
#include "Misc/FilePath.h"
#include "Thumbnail/ThumbnailStorage.h"

namespace Durin::ContentBrowser::Private
{
	namespace
	{
		constexpr uint64 MaximumEncodedObjectBytes = 16ull * 1024ull * 1024ull;

		auto MakeKey(FByteView Source, const FSourceImageThumbnailDiskCacheSettings& Settings) -> std::string
		{
			FXxHash128Builder Hash;
			Hash.Update("SourceImageThumbnail");
			Hash.UpdateValue(Settings.MaximumDimension);
			Hash.UpdateValue(Settings.GeneratorVersion);
			Hash.UpdateValue(Settings.ColorSpacePolicy);
			Hash.UpdateValue(Settings.OutputEncodingVersion);
			Hash.Update(Source);
			return Hash.Finalize().ToString();
		}

		auto DecodeCachedPng(FByteView Bytes, uint32 MaximumDimension,
			FDecodedSourceImageThumbnail& OutThumbnail) -> bool
		{
			auto DecodeResult = Image::DecodeImageFromMemory(Bytes, {MaximumEncodedObjectBytes, static_cast<uint64>(MaximumDimension) * MaximumDimension * 4});
			if (!DecodeResult)
				return false;
			auto Image = std::move(*DecodeResult);
			if (Image.Width == 0 || Image.Height == 0 || Image.Width > MaximumDimension || Image.Height > MaximumDimension)
			{
				return false;
			}
			OutThumbnail.Width = Image.Width;
			OutThumbnail.Height = Image.Height;
			OutThumbnail.Pixels = std::move(Image.Pixels);
			return true;
		}
	} // namespace

	// Owns source-specific key generation and delegates persistent storage and budget accounting.
	struct FSourceImageThumbnailDiskCache::FImpl
	{
		explicit FImpl(FSourceImageThumbnailDiskCacheSettings InSettings)
			: Settings(std::move(InSettings))
			, ObjectStore({
				.CacheRoot = Settings.CacheRoot,
				.FormatVersion = Settings.OutputEncodingVersion,
				.DiskBudgetBytes = Settings.DiskBudgetBytes,
				.MaximumObjectBytes = MaximumEncodedObjectBytes,
				.ObjectExtension = ".png"})
		{
		}

		FSourceImageThumbnailDiskCacheSettings Settings;
		FThumbnailObjectStore ObjectStore;
	};

	FSourceImageThumbnailDiskCache::FSourceImageThumbnailDiskCache(FSourceImageThumbnailDiskCacheSettings Settings)
		: Impl(std::make_unique<FImpl>(std::move(Settings)))
	{
	}

	FSourceImageThumbnailDiskCache::~FSourceImageThumbnailDiskCache() = default;

	auto FSourceImageThumbnailDiskCache::GetShared() -> std::shared_ptr<FSourceImageThumbnailDiskCache>
	{
		// Browser panels share one index for the default cache directory.
		static std::mutex Mutex;
		static std::weak_ptr<FSourceImageThumbnailDiskCache> Shared;
		std::lock_guard Lock(Mutex);
		if (auto Cache = Shared.lock()) return Cache;
		auto Cache = std::make_shared<FSourceImageThumbnailDiskCache>(FSourceImageThumbnailDiskCacheSettings{});
		Shared = Cache;
		return Cache;
	}

	auto FSourceImageThumbnailDiskCache::LoadOrGenerate(std::string_view PhysicalPath,
		const Tasks::FCancellationToken& Cancellation)
		-> std::expected<FDecodedSourceImageThumbnail, std::string>
	{
		if (Cancellation.IsCanceled()) return std::unexpected("Thumbnail request canceled.");

		// Hash and decode the same bounded snapshot. An older worker can only write its own content key.
		auto Source = FFileHelper::LoadFileToArray(FFilePath(PhysicalPath), {.MaximumBytes = MaximumSourceImageBytes});
		if (!Source) return std::unexpected(Source.error().GetMessage());
		const auto& Settings = Impl->Settings;
		const auto Key = MakeKey(*Source, Settings);
		FByteBuffer Encoded;
		if (Impl->ObjectStore.Load(Key, Encoded) == EThumbnailObjectLoadResult::Hit)
		{
			FDecodedSourceImageThumbnail Cached;
			if (DecodeCachedPng(Encoded, Settings.MaximumDimension, Cached)) return Cached;
		}

		if (Cancellation.IsCanceled()) return std::unexpected("Thumbnail request canceled.");
		auto Decoded = DecodeSourceImageThumbnail(*Source, Settings.MaximumDimension);
		if (!Decoded) return Decoded;
		if (Cancellation.IsCanceled()) return std::unexpected("Thumbnail request canceled.");

		// A successful store also replaces a corrupt object without deleting a concurrent repair.
		Encoded.clear();
		if (Image::EncodeRgba8Png(Decoded->Pixels, Decoded->Width, Decoded->Height, Encoded)
			&& !Cancellation.IsCanceled())
			Impl->ObjectStore.Store(Key, Encoded);
		return Decoded;
	}
} // namespace Durin::ContentBrowser::Private
