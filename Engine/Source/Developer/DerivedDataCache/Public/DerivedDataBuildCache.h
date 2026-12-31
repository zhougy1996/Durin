#pragma once

#include "CoreMinimal.h"
#include "DerivedDataBuildOutput.h"

namespace Durin::DerivedData
{
	struct FBuildCacheQuery
	{
		FCacheKey Key;
		std::span<const FValueId> RequiredValues;
		std::function<bool()> ShouldCancel;
	};

	struct FBuildCacheQueryError
	{
		enum class ECode : uint8 { CacheFailure, MissingValue, InvalidOutput, Canceled };
		ECode Code;
		std::string Diagnostic;
	};

	// Synchronous, cache-only. A missing record is a miss. Every selected value must be resident.
	DERIVEDDATACACHE_API auto QueryBuildCacheRecord(const FBuildCacheQuery& Query)
		-> std::expected<std::optional<FBuildOutput>, FBuildCacheQueryError>;
}
