#pragma once

#include "CoreMinimal.h"
#include "BuildCacheRecordPrivate.h"
#include "CacheDispatchPrivate.h"
#include "DerivedDataBuildDefinition.h"

namespace Durin::Testing
{
	// Correct envelope and schema, missing the family-specific product. A repair
	// replaces it so that the next request must hit a usable record.
	class FRejectedBuildCache final : public DerivedData::ICacheBackend
	{
	public:
		explicit FRejectedBuildCache(const DerivedData::FBuildFunctionDescriptor& Function)
			: Invalid(DerivedData::FBuildOutputBuilder(Function.OutputType, Function.OutputSchema).Build().value()) {}
		auto Get(const DerivedData::FCacheGetBackendRequest& Request) const -> DerivedData::FCacheGetResult override
		{
			++Reads;
			if (Repaired) return Repaired;
			return std::optional{DerivedData::Private::MakeBuildCacheRecord(Request.Key, Invalid).value()};
		}
		auto Put(const DerivedData::FCachePutBackendRequest& Request) const -> DerivedData::FCachePutResult override
		{
			++Writes;
			Repaired = Request.Record;
			return Request.Record;
		}
		mutable uint32 Reads = 0, Writes = 0;
	private:
		DerivedData::FBuildOutput Invalid;
		mutable std::optional<DerivedData::FCacheRecord> Repaired;
	};
}
