#pragma once

#include "CoreMinimal.h"

#include "Hash/XxHash.h"
#include "Serialization/SharedByteBuffer.h"
#include "Misc/Guid.h"

namespace Durin
{
	inline constexpr uint64 EditorBulkDataExternalThreshold = 256ull * 1024ull;
	inline constexpr uint32 EditorBulkDataExternalAlignment = 16;

	// Selects whether authored payload bytes accompany their descriptor in DAST or a local companion.
	enum class EPackageBulkStorageKind : uint8 { Inline, External };

	// Describes one authored payload inside a package publication transaction.
	struct FPackageBulkStorageDescriptor
	{
		FGuid PayloadId;
		uint64 LogicalByteCount = 0;
		uint64 StoredByteCount = 0;
		FXxHash128 ContentHash;
		EPackageBulkStorageKind StorageKind = EPackageBulkStorageKind::Inline;
		uint64 SegmentOffset = 0;
		uint32 Alignment = 1;

		auto operator==(const FPackageBulkStorageDescriptor&) const -> bool = default;
	};

	// Inventory shares the validated external slice. Inline entries need no buffer.
	struct FPackageBulkStoragePayload
	{
		FPackageBulkStorageDescriptor Descriptor;
		FSharedByteBuffer Buffer;
	};
}
