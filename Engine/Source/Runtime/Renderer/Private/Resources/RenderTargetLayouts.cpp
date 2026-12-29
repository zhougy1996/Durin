#include "Resources/RenderTargetLayouts.h"
#include "RDG/RDGParameters.h"
#include "GBufferContract.h"

namespace Durin::RenderTargetLayouts
{
	auto MakeDirectionalShadowDepth() -> FRHIRenderTargetLayout
	{
		FRHIRenderTargetLayout Layout;
		Layout.bHasDepthStencil = true;
		Layout.DepthStencilAttachment.Format = EPixelFormat::D32;
		return Layout;
	}

	auto MakeSceneTargets() -> FRHIRenderTargetLayout
	{
		auto Layout = MakeDirectionalShadowDepth();
		Layout.NumColorRenderTargets = 1;
		Layout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::RGBA16_FLOAT;
		return Layout;
	}

	auto MakeGBufferTargets() -> FRHIRenderTargetLayout
	{
		auto Layout = MakeDirectionalShadowDepth();
		Layout.NumColorRenderTargets = GBufferContract::ColorTargetCount;
		for (uint32 Index = 0; Index < Layout.NumColorRenderTargets; ++Index)
			Layout.ColorAttachments[Index].RenderTarget.Format = Index == 3 ? EPixelFormat::RGBA16_FLOAT : EPixelFormat::RGBA8_UNORM;
		return Layout;
	}

	auto MakeGraphHybridDeferredOutput(bool bSampleDepthAttachment) -> FRHIRenderTargetLayout
	{
		FRHIRenderTargetLayout Layout;
		Layout.NumColorRenderTargets = 1;
		Layout.ColorAttachments[0].RenderTarget = MakeRDGAttachmentLayout(
			EPixelFormat::RGBA16_FLOAT, ERHIAccess::ColorAttachmentReadWrite, ERHIRenderTargetLoadAction::Load);
		if (bSampleDepthAttachment)
		{
			Layout.bHasDepthStencil = true;
			Layout.DepthStencilAccess = SampledDepthRead;
			Layout.DepthStencilAttachment = MakeRDGAttachmentLayout(EPixelFormat::D32, Layout.DepthStencilAccess, ERHIRenderTargetLoadAction::Load);
		}
		return Layout;
	}

	auto MakeGraphSceneColorDepthLoad() -> FRHIRenderTargetLayout
	{
		auto Layout = MakeGraphHybridDeferredOutput();
		Layout.bHasDepthStencil = true;
		Layout.DepthStencilAttachment = MakeRDGAttachmentLayout(
			EPixelFormat::D32, ERHIAccess::DepthStencilReadWrite, ERHIRenderTargetLoadAction::Load);
		return Layout;
	}

	auto MakeGraphHybridSceneBootstrap() -> FRHIRenderTargetLayout
	{
		auto Layout = MakeGraphSceneColorDepthLoad();
		Layout.ColorAttachments[0].RenderTarget = MakeRDGAttachmentLayout(
			EPixelFormat::RGBA16_FLOAT, ERHIAccess::ColorAttachmentReadWrite, ERHIRenderTargetLoadAction::Clear);
		return Layout;
	}

	auto MakeGraphSingleLayerWater() -> FRHIRenderTargetLayout
	{
		auto Layout = MakeGraphSceneColorDepthLoad();
		Layout.NumColorRenderTargets = 3;
		for (uint32 Index = 1; Index < Layout.NumColorRenderTargets; ++Index)
			Layout.ColorAttachments[Index].RenderTarget = MakeRDGAttachmentLayout(
				EPixelFormat::RGBA16_FLOAT, ERHIAccess::ColorAttachmentReadWrite, ERHIRenderTargetLoadAction::Clear);
		return Layout;
	}

	auto MakeGraphSingleLayerWaterDepth() -> FRHIRenderTargetLayout
	{
		auto Layout = MakeGraphSceneColorDepthLoad();
		Layout.ColorAttachments[0].RenderTarget = MakeRDGAttachmentLayout(
			EPixelFormat::R8_UNORM, ERHIAccess::ColorAttachmentReadWrite, ERHIRenderTargetLoadAction::Clear);
		return Layout;
	}

	auto MakeScreenPassOutput(EPixelFormat OutputFormat, ERHIRenderTargetLoadAction LoadAction, uint8 Samples)
		-> FRHIRenderTargetLayout
	{
		FRHIRenderTargetLayout Layout;
		Layout.NumColorRenderTargets = 1;
		Layout.ColorAttachments[0].RenderTarget = MakeRDGAttachmentLayout(
			OutputFormat, ERHIAccess::ColorAttachmentReadWrite, LoadAction, ERHIRenderTargetStoreAction::Store, Samples);
		return Layout;
	}

	auto MakeEditorAssistanceOutput(EPixelFormat OutputFormat) -> FRHIRenderTargetLayout
	{
		FRHIRenderTargetLayout Layout;
		Layout.NumColorRenderTargets = 1;
		Layout.ColorAttachments[0].RenderTarget = MakeRDGAttachmentLayout(
			OutputFormat, ERHIAccess::ColorAttachmentReadWrite, ERHIRenderTargetLoadAction::Load);
		Layout.bHasDepthStencil = true;
		Layout.DepthStencilAccess = ERHIAccess::DepthStencilRead;
		Layout.DepthStencilAttachment = MakeRDGAttachmentLayout(
			EPixelFormat::D32, Layout.DepthStencilAccess, ERHIRenderTargetLoadAction::Load);
		return Layout;
	}
} // namespace Durin::RenderTargetLayouts
