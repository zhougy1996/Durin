#pragma once

#include "CoreMinimal.h"
#include "DerivedDataBuildOutput.h"
#include "DerivedDataCache/DerivedDataCache.h"

namespace Durin::DerivedData
{
	// Partial reads retain descriptors for unrequested values without loading their data.
	struct FBuildCacheRecordView
	{
		FCacheRecord Record;
		std::string Schema;
		uint32 SchemaVersion = 0;
		std::vector<FBuildOutputMeta> Metadata;
		std::vector<FBuildOutputMessage> Messages;
		auto GetSchema() const -> std::string_view { return Schema; }
		auto GetSchemaVersion() const -> uint32 { return SchemaVersion; }
		auto GetMetadata() const -> const std::vector<FBuildOutputMeta>& { return Metadata; }
		auto GetMessages() const -> const std::vector<FBuildOutputMessage>& { return Messages; }
		auto GetValues() const -> std::span<const FValueWithId> { return Record.GetValues(); }
		auto FindValue(FValueId Id) const -> const FValue* { return Record.FindValue(Id); }
		auto FindMeta(FValueId Id) const -> FCbObjectView
		{
			const auto It = std::ranges::lower_bound(Metadata, Id, {}, &FBuildOutputMeta::Id);
			return It != Metadata.end() && It->Id == Id ? It->Object.GetView() : FCbObjectView{};
		}
	};

	struct FBuildCacheQuery
	{
		FCacheKey Key;
		std::span<const FValueId> RequiredValues;
		uint64 MaximumEncodedBytes = FCacheResourceLimits{}.MaximumEncodedBytes;
		uint64 MaximumWorkingSetBytes = FCacheResourceLimits{}.MaximumWorkingSetBytes;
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
		-> std::expected<std::optional<FBuildCacheRecordView>, FBuildCacheQueryError>;
}
