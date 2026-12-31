#include "DerivedDataBuildCache.h"
#include "CacheBackend.h"

namespace Durin::DerivedData
{
	auto QueryBuildCacheRecord(const FBuildCacheQuery& Query)
		-> std::expected<std::optional<FBuildOutput>, FBuildCacheQueryError>
	{
		using ECode = FBuildCacheQueryError::ECode;
		FCacheRecordPolicyBuilder Policy(ECachePolicy::None);
		for (const auto Id : Query.RequiredValues) Policy.AddValuePolicy(Id, ECachePolicy::Default);
		auto Cached = GetCacheBackend().Get({.Key = Query.Key,
			.Policy = Policy.Build(), .ShouldCancel = Query.ShouldCancel});
		if (!Cached)
		{
			auto Code = ECode::CacheFailure;
			if (Cached.error().Code == ECacheError::MissingValue) Code = ECode::MissingValue;
			else if (Cached.error().Code == ECacheError::Canceled) Code = ECode::Canceled;
			return std::unexpected(FBuildCacheQueryError{Code, std::move(Cached.error().Diagnostic)});
		}
		if (!*Cached) return std::nullopt;
		for (const auto Id : Query.RequiredValues)
		{
			const auto* Value = (**Cached).FindValue(Id);
			if (!Value || !Value->HasData())
				return std::unexpected(FBuildCacheQueryError{ECode::MissingValue, "Selected build value is unavailable."});
		}
		auto Output = FBuildOutput::Load(**Cached);
		if (!Output) return std::unexpected(FBuildCacheQueryError{ECode::InvalidOutput, std::move(Output.error().Diagnostic)});
		return std::move(*Output);
	}
} // namespace Durin::DerivedData
