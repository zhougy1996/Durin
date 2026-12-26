#pragma once

#include "RHIResources.h"
#include "RHITransition.h"

namespace Durin
{
	enum class ERHIAttachmentRole : uint8 { Color, Resolve, DepthStencil };

	struct FRHIResolvedAttachment
	{
		FRHITexture* Texture = nullptr;
		FRHITextureSubresourceRange Range{};
		ERHIAccess Access = ERHIAccess::None;
		ERHIAttachmentRole Role = ERHIAttachmentRole::Color;
		uint32 Index = 0;
	};

	// Borrowed for encoder setup only. Resolve each selection before changing backend state.
	struct FRHIResolvedRenderPass
	{
		FIntPoint Extent{};
		std::array<FRHIResolvedAttachment, 2 * MaxSimultaneousRenderTargets + 1> Attachments{};
		uint32 Count = 0;

		auto Views() const -> std::span<const FRHIResolvedAttachment>
		{
			return std::span(Attachments).first(Count);
		}
	};

	RHI_API auto ResolveRenderPassAttachments(const FRHIRenderPassInfo& Info)
		-> std::expected<FRHIResolvedRenderPass, std::string_view>;
}
