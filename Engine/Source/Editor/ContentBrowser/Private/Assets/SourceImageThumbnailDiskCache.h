#pragma once

#include "CoreMinimal.h"
#include "Tasks/CancellationToken.h"

#include "Assets/SourceImageThumbnailDecoder.h"

namespace Durin::ContentBrowser::Private
{
	// Configures disk budget and image dimensions for source thumbnails.
	struct FSourceImageThumbnailDiskCacheSettings
	{
		std::filesystem::path CacheRoot;
		uint32 MaximumDimension = 256;
		uint32 GeneratorVersion = 1;
		uint32 ColorSpacePolicy = 1;
		uint32 OutputEncodingVersion = 1;
		uint64 DiskBudgetBytes = 256ull * 1024ull * 1024ull;
	};

	// Owns the versioned on-disk cache for decoded source-image thumbnails.
	class FSourceImageThumbnailDiskCache
	{
	public:
		explicit FSourceImageThumbnailDiskCache(FSourceImageThumbnailDiskCacheSettings Settings);
		~FSourceImageThumbnailDiskCache();

		FSourceImageThumbnailDiskCache(const FSourceImageThumbnailDiskCache&) = delete;
		FSourceImageThumbnailDiskCache& operator=(const FSourceImageThumbnailDiskCache&) = delete;

		static auto GetShared() -> std::shared_ptr<FSourceImageThumbnailDiskCache>;
		auto LoadOrGenerate(std::string_view PhysicalPath, const Tasks::FCancellationToken& Cancellation)
			-> std::expected<FDecodedSourceImageThumbnail, std::string>;

	private:
		struct FImpl;
		std::unique_ptr<FImpl> Impl;
	};
} // namespace Durin::ContentBrowser::Private
