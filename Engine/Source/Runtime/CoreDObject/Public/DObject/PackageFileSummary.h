#pragma once

#include "CoreMinimal.h"
#include "CoreDObjectAPI.h"
#include "DObject/PackageFlags.h"
#include "Hash/XxHash.h"

namespace Durin::ObjectPackage
{
	struct FPackageReaderResult;

	struct FPackageFileSummary
	{
		static constexpr uint32 Version = 19;
		static constexpr uint32 SerializedSize = 136;

		uint32 FileSize = 0;
		uint32 AssetRegistryDataOffset = 0;
		uint32 ImportOffset = 0;
		uint32 ExportOffset = 0;
		uint32 DependencyOffset = 0;
		bool bCooked = false;
		uint32 ValuesOffset = 0;
		uint32 ThumbnailTableOffset = 0;
		uint32 ThumbnailImagesOffset = 0;
		uint32 BulkDataSize = 0;
		uint32 ExportCount = 0;
		EPackageFlags PackageFlags = EPackageFlags::None;
		FXxHash128 BulkDataHash;
		FXxHash128 DirectoryHash;
		FXxHash128 ThumbnailTableHash;
		// All main-file bytes except SavedHash and HeaderHash, including the bulk digest.
		FXxHash128 SavedHash;
		FXxHash128 HeaderHash;

		// Record absolute offsets while appending tables after SerializedSize reserved bytes.
		COREDOBJECT_API auto Finalize(FMutableByteView Main, FByteView Bulk) -> bool;

		// Read only the fixed prefix. Verify the discovery bytes before using their contents.
		COREDOBJECT_API auto Read(FByteView Prefix, uint64 PhysicalSize) -> FPackageReaderResult;
		COREDOBJECT_API auto VerifyHeader(FByteView Header) const -> bool;
		COREDOBJECT_API auto VerifySavedHash(FByteView Main) const -> bool;
		COREDOBJECT_API auto VerifyDirectory(FByteView Main) const -> bool;
		COREDOBJECT_API auto VerifyThumbnailTable(FByteView Table) const -> bool;

		auto operator==(const FPackageFileSummary&) const -> bool = default;
	};
}
