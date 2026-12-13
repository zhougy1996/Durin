#pragma once
#include "CoreMinimal.h"
#include "DerivedDataBuildCache.h"
namespace Durin::DerivedData::Private
{
	DERIVEDDATACACHE_API auto ReadBuildCacheRecord(const FCacheRecord& Record) -> std::expected<FBuildCacheRecordView, FCacheError>;
	DERIVEDDATACACHE_API auto MakeBuildCacheRecord(const FCacheKey& Key, const FBuildOutput& Output, FBuildOutputLimits Limits = {}) -> std::expected<FCacheRecord, FCacheError>;
	DERIVEDDATACACHE_API auto ReadBuildOutput(const FCacheKey& Key, const FCacheRecord& Record, FBuildOutputLimits Limits = {}) -> std::expected<FBuildOutput, FCacheError>;
	struct FBuildCacheRecordAccess
	{
		static auto Restore(FBuildCacheRecordView View, FBuildOutputLimits Limits) -> std::expected<FBuildOutput, FCacheError>;
	};
} // namespace Durin::DerivedData::Private

namespace Durin::DerivedData
{
	DERIVEDDATACACHE_API auto GetBuildMetadataPayload(const FCacheRecord& Record, FValueId Id = FValueId::FromName("Metadata")) -> FSharedByteBuffer;
}
