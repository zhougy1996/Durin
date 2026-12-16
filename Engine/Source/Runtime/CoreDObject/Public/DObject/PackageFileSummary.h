#pragma once

#include "CoreMinimal.h"
#include "CoreDObjectAPI.h"
#include "Hash/XxHash.h"

namespace Durin::ObjectPackage
{
	struct FPackageReaderResult;

	struct FPackageFileSummary
	{
		static constexpr uint32 Version = 16;
		static constexpr uint32 SerializedSize = 108;

		uint32 FileSize = 0;
		uint32 AssetRegistryDataOffset = 0;
		uint32 ImportOffset = 0;
		uint32 ExportOffset = 0;
		uint32 ValuesOffset = 0;
		uint32 ThumbnailTableOffset = 0;
		uint32 ThumbnailImagesOffset = 0;
		uint32 BulkDataSize = 0;
		uint32 ExportCount = 0;
		FXxHash128 BulkDataHash;
		FXxHash128 PayloadHash;
		FXxHash128 ThumbnailTableHash;
		FXxHash128 HeaderHash;

		// Record absolute offsets while appending tables after SerializedSize reserved bytes.
		COREDOBJECT_API auto Finalize(FMutableByteView Main, FByteView Bulk) -> bool;

		// Read only the fixed prefix. Verify the discovery bytes before using their contents.
		COREDOBJECT_API auto Read(FByteView Prefix, uint64 PhysicalSize) -> FPackageReaderResult;
		COREDOBJECT_API auto VerifyHeader(FByteView Header) const -> bool;
		COREDOBJECT_API auto VerifyPayload(FByteView Main) const -> bool;
		COREDOBJECT_API auto VerifyThumbnailTable(FByteView Table) const -> bool;

		auto operator==(const FPackageFileSummary&) const -> bool = default;
	};
}
