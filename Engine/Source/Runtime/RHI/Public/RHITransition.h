#pragma once

#include "CoreMinimal.h"

#include "RHIAccess.h"
#include "RHIAPI.h"
#include "RHIFwd.h"
#include "RHIDefinitions.h"

namespace Durin
{
	class FRHIViewableResource;
	namespace RHIValidation { enum class EAccessCheck : uint8 { Exact, Binding, Publication, GraphicsStorage }; }
	// One physical resource and an exact byte or image range.
	struct FRHIResourceRange
	{
		FRHIBuffer* Buffer = nullptr;
		FRHITexture* Texture = nullptr;
		uint64 Offset = 0;
		uint64 Size = 0;
		FRHITextureSubresourceRange Range{};

		FRHIResourceRange(FRHIBuffer* InBuffer, uint64 InOffset, uint64 InSize)
			: Buffer(InBuffer), Offset(InOffset), Size(InSize) {}
		FRHIResourceRange(FRHITexture* InTexture, FRHITextureSubresourceRange InRange)
			: Texture(InTexture), Range(InRange) {}

		RHI_API auto GetResource() const -> FRHIViewableResource*;
		RHI_API bool IsWholeResource() const;
		RHI_API bool Overlaps(const FRHIResourceRange& Other) const;
		auto operator==(const FRHIResourceRange&) const -> bool = default;
	};

	struct FRHITrackedAccess
	{
		ERHIAccess Access = ERHIAccess::None;
		ERHIPipeline Pipelines = ERHIPipeline::None;
	};

	struct FRHITrackedAccessInfo : FRHITrackedAccess
	{
		FRHIViewableResource* Resource;
		FRHITrackedAccessInfo(FRHIViewableResource* InResource, ERHIAccess InAccess, ERHIPipeline InPipelines)
			: FRHITrackedAccess{InAccess, InPipelines}, Resource(InResource) {}
		auto GetResource() const -> FRHIViewableResource* { return Resource; }
	};

	struct FRHITransitionInfo : FRHIResourceRange
	{
		ERHIAccess ExpectedBefore;
		ERHIAccess RequiredAfter;
		bool bDiscardContents;

		FRHITransitionInfo(FRHIBuffer* InBuffer, uint64 InOffset, uint64 InSize,
			ERHIAccess Before, ERHIAccess After, bool Discard = false)
			: FRHIResourceRange(InBuffer, InOffset, InSize), ExpectedBefore(Before), RequiredAfter(After), bDiscardContents(Discard) {}
		FRHITransitionInfo(FRHITexture* InTexture, FRHITextureSubresourceRange InRange,
			ERHIAccess Before, ERHIAccess After, bool Discard = false)
			: FRHIResourceRange(InTexture, InRange), ExpectedBefore(Before), RequiredAfter(After), bDiscardContents(Discard) {}

		RHI_API static auto Whole(FRHIBuffer* Buffer, ERHIAccess Before, ERHIAccess After) -> FRHITransitionInfo;
		RHI_API static auto Whole(FRHITexture* Texture, ERHIAccess Before, ERHIAccess After) -> FRHITransitionInfo;
		auto operator==(const FRHITransitionInfo&) const -> bool = default;
	};
}
