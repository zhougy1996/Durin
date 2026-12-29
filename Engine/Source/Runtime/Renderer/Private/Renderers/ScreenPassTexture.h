#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGParameters.h"
#include "SceneView.h"

namespace Durin
{
	struct FScreenPassTextureViewport
	{
		FIntPoint Extent;
		FSceneViewRect Rect;

		auto IsValid() const -> bool
		{
			return Extent.x > 0 && Extent.y > 0 && Rect.Width && Rect.Height
				&& uint64(Rect.X) + Rect.Width <= uint32(Extent.x)
				&& uint64(Rect.Y) + Rect.Height <= uint32(Extent.y);
		}

		auto GetInvExtent() const -> FVector2f { return {1.f / Extent.x, 1.f / Extent.y}; }
		auto GetPixelRect() const -> FVector4f
		{
			return {float(Rect.X), float(Rect.Y), float(Rect.Width), float(Rect.Height)};
		}
		auto GetUVRect() const -> FVector4f
		{
			const auto Inv = GetInvExtent();
			return {Rect.X * Inv.x, Rect.Y * Inv.y, Rect.Width * Inv.x, Rect.Height * Inv.y};
		}

		auto GetSampleUV(FVector2f ViewportUV) const -> FVector2f
		{
			const FVector2f Min(Rect.X, Rect.Y), Size(Rect.Width, Rect.Height);
			return glm::clamp(Min + ViewportUV * Size, Min + .5f, Min + Size - .5f) * GetInvExtent();
		}

		// Round both edges outwards so odd origins and trailing pixels survive reduction.
		static constexpr auto DownsampleRect(FSceneViewRect Source, uint32 Divisor) -> FSceneViewRect
		{
			if (!Source.Width || !Source.Height) return {};
			const auto X = Source.X / Divisor, Y = Source.Y / Divisor;
			return {X, Y, uint32((uint64(Source.X) + Source.Width + Divisor - 1) / Divisor - X),
				uint32((uint64(Source.Y) + Source.Height + Divisor - 1) / Divisor - Y)};
		}
	};

	struct FScreenPassTexture
	{
		FRDGTextureRef Texture = nullptr;
		FIntPoint ViewMin{0, 0};
		FIntPoint ViewSize{0, 0};

		auto GetViewport() const -> FScreenPassTextureViewport
		{
			return {Texture->Desc.Extent, {uint32(ViewMin.x), uint32(ViewMin.y), uint32(ViewSize.x), uint32(ViewSize.y)}};
		}
	};

	struct FScreenPassRenderTarget : FScreenPassTexture
	{
		ERHIRenderTargetLoadAction LoadAction = ERHIRenderTargetLoadAction::Load;
		uint32 Mip = 0;
		uint32 Slice = 0;
		std::optional<FClearValueBinding> ClearValue;

		static auto FromRect(FRDGTextureRef Texture, FSceneViewRect Rect,
			ERHIRenderTargetLoadAction Load = ERHIRenderTargetLoadAction::Load) -> FScreenPassRenderTarget
		{
			return {{Texture, {int32(Rect.X), int32(Rect.Y)}, {int32(Rect.Width), int32(Rect.Height)}}, Load};
		}

		auto GetViewport() const -> FScreenPassTextureViewport
		{
			auto Result = FScreenPassTexture::GetViewport();
			require(Mip < Texture->Desc.NumMips);
			const auto Shift = std::min(Mip, 31u);
			Result.Extent = {std::max(1, Result.Extent.x >> Shift), std::max(1, Result.Extent.y >> Shift)};
			return Result;
		}

		auto GetRenderTargetBinding() const -> FRDGColorAttachmentBinding
		{
			return {.Texture = Texture, .Range = {ERHITextureAspect::Color, Mip, 1, Slice, 1},
				.LoadAction = LoadAction, .ClearValue = ClearValue.value_or(Texture->Desc.ClearValue)};
		}
	};
}
