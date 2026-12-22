#pragma once

#include "DynamicRHI.h"
#include "RHICapabilities.h"
#include "RHIResources.h"

namespace Durin::Testing
{
	class FStubDynamicRHI : public FDynamicRHI
	{
	public:
		explicit FStubDynamicRHI(uint32 MaxColorAttachments = 0, bool bSupported = true)
		{
			FRHICapabilities Capabilities;
			Capabilities.SupportedTextureDimensions =
				ERHITextureDimensionFlags::Texture2D
				| ERHITextureDimensionFlags::TextureCube;
			Capabilities.MaxTextureDimension2D = 4096;
			Capabilities.MaxTextureDimensionCube = 4096;
			Capabilities.MaxTextureArrayLayers = 256;
			Capabilities.MaxColorAttachments = MaxColorAttachments;
			Capabilities.ColorSampleCounts = ERHISampleCountFlags::Samples1;
			Capabilities.DepthSampleCounts = ERHISampleCountFlags::Samples1;
			Capabilities.bSupportsIndirectDraw = bSupported;
			Capabilities.bSupportsIndirectDispatch = bSupported;
			Capabilities.MaxComputeWorkGroupCount = {65535, 65535, 65535};
			PublishCapabilities(Capabilities);
		}
		~FStubDynamicRHI() override { ClearCapabilities(); }
		auto Init(ERHIInitializationMode) -> void override {}
		auto Shutdown() -> void override {}
		auto RHIBeginFrame(const FRHIBeginFrameArgs&) -> void override {}
		auto RHIEndFrame() -> void override {}
		auto RHICreateViewport(const FRHIViewportCreateInfo&) -> FViewportRHIRef override { return {}; }
		auto RHIResizeViewport(FRHIViewport*, uint32, uint32, bool) -> void override {}
		auto RHICreateGraphicsPipelineState(FName, const FGraphicsPipelineStateInitializer&) noexcept -> FGraphicsPipelineStateRHIRef override { return {}; }
		auto RHIGetDefaultContextImpl() -> IRHICommandContext* override { return nullptr; }
		auto RHIGetViewportBackBuffer(FRHIViewport*) -> FTextureRHIRef override { return {}; }
		auto RHICreateVertexDeclaration(const FVertexDeclarationElementList&) noexcept -> FVertexDeclarationRHIRef override { return {}; }
		auto RHIIsTextureSupported(const FRHITextureCreateDesc&) const -> bool override { return false; }
		auto RHICreateTexture(FRHICommandListBase&, const FRHITextureCreateDesc&) noexcept -> FTextureRHIRef override
		{ return {}; }
		auto RHICreateSampler(const FRHISamplerDesc&) noexcept -> FSamplerRHIRef override { return {}; }
		auto RHICreateShader(const FRHIShaderCreateDesc&) noexcept -> FShaderRHIRef override { return {}; }
		auto RHICreateBuffer(FRHICommandListImmediate&, const FRHIBufferCreateDesc&) noexcept -> FBufferRHIRef override
		{ return {}; }
	};
}
