#include "Texture/Texture2DCache.h"

#if DURIN_WITH_EDITOR
	#include "DerivedDataBuildCache.h"
	#include "Texture2DSharedOutput.h"

namespace Durin
{
	auto ReadTexture2DCachedMips(const FTexture2DCacheRequest& Request)
		-> std::expected<std::optional<FTexture2DCachedMips>, FTexture2DCacheError>
	{
		if (!Request.Key.IsValid() || Request.MipIndices.empty() || Request.MipIndices.size() > MaximumTextureMipCount)
			return std::unexpected(FTexture2DCacheError{ETexture2DCacheError::InvalidRequest, "Texture query requires a key and selected mip indices."});
		std::vector<uint32> Indices(Request.MipIndices.begin(), Request.MipIndices.end());
		std::ranges::sort(Indices);
		if (Indices.back() >= MaximumTextureMipCount || std::adjacent_find(Indices.begin(), Indices.end()) != Indices.end())
			return std::unexpected(FTexture2DCacheError{ETexture2DCacheError::InvalidRequest, "Texture mip indices must be unique and bounded."});
		std::vector<DerivedData::FValueId> Values;
		const auto MipId = DerivedData::FValueId::FromName("Durin.Texture2D.Mip");
		for (uint32 Index : Indices) Values.push_back(MipId.MakeIndexed(Index));
		auto Cached = DerivedData::QueryBuildCacheRecord({.Key = *Request.Key.AsCacheKey(), .RequiredValues = Values,
			.MaximumEncodedBytes = Request.MaximumEncodedBytes, .MaximumWorkingSetBytes = Request.MaximumWorkingSetBytes,
			.ShouldCancel = Request.ShouldCancel});
		if (!Cached)
		{
			using ECode = DerivedData::FBuildCacheQueryError::ECode;
			auto Code = ETexture2DCacheError::CacheFailure;
			if (Cached.error().Code == ECode::MissingValue) Code = ETexture2DCacheError::MissingValue;
			else if (Cached.error().Code == ECode::Canceled) Code = ETexture2DCacheError::Canceled;
			else if (Cached.error().Code == ECode::InvalidOutput) Code = ETexture2DCacheError::InvalidOutput;
			return std::unexpected(FTexture2DCacheError{Code, std::move(Cached.error().Diagnostic)});
		}
		if (!*Cached) return std::optional<FTexture2DCachedMips>{};
		const auto& Record = **Cached;
		if (std::ranges::any_of(Record.GetMessages(), [](const auto& Message) { return Message.Severity == DerivedData::EBuildMessageSeverity::Error; }))
			return std::unexpected(FTexture2DCacheError{ETexture2DCacheError::InvalidOutput, "Texture cache contains a failed build output."});
		TexturePrivate::FTexture2DOutputLayout Layout;
		if (auto Error = TexturePrivate::ReadTexture2DOutputLayout(Record, Request.TargetPlatform, Request.TargetProfile, Layout); !Error.empty())
			return std::unexpected(FTexture2DCacheError{ETexture2DCacheError::InvalidOutput, std::move(Error)});
		FTexture2DCachedMips Result;
		Result.PixelFormat = Layout.Format; Result.OriginalMipCount = Layout.Count;
		for (uint32 Index : Indices)
		{
			if (Index >= Layout.Count || !Layout.Mips[Index].Value->HasData())
				return std::unexpected(FTexture2DCacheError{ETexture2DCacheError::MissingValue, "Selected texture mip is unavailable."});
			const auto& Mip = Layout.Mips[Index];
			Result.Mips.push_back({Index, {.Pixels = Mip.Value->GetData(), .Width = Mip.Width, .Height = Mip.Height, .RowPitch = Mip.RowPitch}});
		}
		return std::optional<FTexture2DCachedMips>{std::move(Result)};
	}
}
#endif
