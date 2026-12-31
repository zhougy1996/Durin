#pragma once

#include "CoreMinimal.h"

#include "PixelFormat.h"
#include "RHIAPI.h"

namespace Durin
{
	// Describes the backend-neutral image layout expected at a pass boundary.
	enum class ERHITextureLayout : uint8
	{
		Undefined,
		ColorAttachment,
		DepthStencilAttachment,
		ShaderReadOnly,
		TransferSource,
		TransferDestination,
		General,
		Present,
		DepthStencilReadOnly,
	};

	// Describes backend-neutral resource access intent for transitions and pass boundaries.
	enum class ERHIAccess : uint32
	{
		None = 0,
		VertexBufferRead = 1u << 0,
		IndexBufferRead = 1u << 1,
		GraphicsUniformRead = 1u << 2,
		ComputeUniformRead = 1u << 3,
		GraphicsShaderRead = 1u << 4,
		ComputeShaderRead = 1u << 5,
		TransferRead = 1u << 6,
		HostRead = 1u << 7,
		ColorAttachmentReadWrite = 1u << 8,
		DepthStencilReadWrite = 1u << 9,
		GraphicsShaderReadWrite = 1u << 10,
		ComputeShaderReadWrite = 1u << 11,
		TransferWrite = 1u << 12,
		HostWrite = 1u << 13,
		Present = 1u << 14,
		IndirectArgumentRead = 1u << 15,
		DepthStencilRead = 1u << 16,
		// Resolve the resource access published at ordered replay.
		Tracked = 1u << 30,
		// Discard contents while ordering prior memory uses.
		Discard = 1u << 31,
	};
	ENUM_CLASS_FLAGS(ERHIAccess);

	constexpr bool IsWritableAccess(ERHIAccess Access)
	{
		constexpr auto Writes = ERHIAccess::ColorAttachmentReadWrite | ERHIAccess::DepthStencilReadWrite
			| ERHIAccess::GraphicsShaderReadWrite | ERHIAccess::ComputeShaderReadWrite
			| ERHIAccess::TransferWrite | ERHIAccess::HostWrite;
		return EnumHasAnyFlags(Access, Writes);
	}

	inline constexpr ERHIAccess SampledDepthRead = ERHIAccess::DepthStencilRead | ERHIAccess::GraphicsShaderRead;
	constexpr bool IsReadOnlyDepthAccess(ERHIAccess Access)
	{
		return Access == ERHIAccess::DepthStencilRead || Access == SampledDepthRead;
	}

	// Selects independently tracked planes of a texture subresource range.
	enum class ERHITextureAspect : uint8
	{
		None = 0,
		Color = 1u << 0,
		Depth = 1u << 1,
		Stencil = 1u << 2,
	};
	ENUM_CLASS_FLAGS(ERHITextureAspect);

	// Names an exact, nonempty texture subresource range.
	struct FRHITextureSubresourceRange
	{
		ERHITextureAspect Aspects = ERHITextureAspect::None;
		uint32 FirstMip = 0;
		uint32 NumMips = 0;
		uint32 FirstArrayLayer = 0;
		uint32 NumArrayLayers = 0;

		auto operator==(const FRHITextureSubresourceRange&) const -> bool = default;
	};

	RHI_API auto GetTextureAspects(EPixelFormat Format) -> ERHITextureAspect;
	RHI_API auto GetTextureLayoutForAccess(ERHIAccess Access, ERHITextureLayout& OutLayout) -> bool;
}
