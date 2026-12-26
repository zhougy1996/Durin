#pragma once

#include "CoreMinimal.h"

#include "RHIDefinitions.h"
#include "RHIFeatureLevel.h"

namespace Durin
{
	// Immutable backend-neutral rendering choices published after successful RHI startup.
	struct FRHICapabilities
	{
		ERHIFeatureLevel FeatureLevel = ERHIFeatureLevel::ES3_1;
		ERHITextureDimensionFlags SupportedTextureDimensions = ERHITextureDimensionFlags::None;
		uint32 MaxTextureDimension2D = 0;
		uint32 MaxTextureDimension3D = 0;
		uint32 MaxTextureDimensionCube = 0;
		uint32 MaxTextureArrayLayers = 0;
		ERHISampleCountFlags ColorSampleCounts = ERHISampleCountFlags::None;
		ERHISampleCountFlags DepthSampleCounts = ERHISampleCountFlags::None;
		uint32 MaxColorAttachments = 0;
		uint32 MinStorageBufferOffsetAlignment = 0;
		uint32 MaxStorageBufferRange = 0;
		uint32 MaxFragmentSampledImages = 0;
		uint32 MaxFragmentSamplers = 0;
		uint32 MaxFragmentUniformBuffers = 0;
		uint32 MaxFragmentResources = 0;
		uint32 MaxUniformBufferRange = 0;
		uint32 MinUniformBufferOffsetAlignment = 0;
		std::array<uint32, 3> MaxComputeWorkGroupCount = {};
		bool bSupportsIndirectDraw = false;
		bool bSupportsIndirectDispatch = false;
		bool bSupportsNativeMultiDrawIndirect = false;
		uint32 MaxNativeMultiDrawIndirectCount = 0;
		// RGBA32F linear sampling, RGBA16F linear sampling/storage and 8x8 compute.
		bool bSupportsSkyLighting = false;
		bool bSupportsNonSolidFill = false;
		bool bSupportsDepthClamp = false;
		bool bSupportsWideLines = false;
		bool bSupportsSynchronization2 = false;
		bool bSupportsGPUTimestamps = false;
		// Allocation policy for optional transient chains. Zero permits every size.
		uint32 MinTransientBufferAliasingBytes = 0;
		double GPUTimestampNanosecondsPerTick = 0.0;
	};
}
