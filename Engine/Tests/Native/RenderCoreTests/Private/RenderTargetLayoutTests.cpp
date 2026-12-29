#include <gtest/gtest.h>

#include "RHIResources.h"

namespace Durin
{
	namespace
	{
		auto MakeAttachment(EPixelFormat Format, uint8 NumSamples = 1) -> FRHIAttachmentLayout
		{
			FRHIAttachmentLayout Attachment;
			Attachment.Format = Format;
			Attachment.NumSamples = NumSamples;
			return Attachment;
		}

		auto MakeLayout() -> FRHIRenderTargetLayout
		{
			FRHIRenderTargetLayout Layout;
			Layout.NumColorRenderTargets = 2;
			Layout.ColorAttachments[0].RenderTarget = MakeAttachment(EPixelFormat::RGBA8_UNORM, 4);
			Layout.ColorAttachments[0].bHasResolveTarget = true;
			Layout.ColorAttachments[0].ResolveTarget = MakeAttachment(EPixelFormat::RGBA8_UNORM);
			Layout.ColorAttachments[1].RenderTarget = MakeAttachment(EPixelFormat::RGBA16_FLOAT, 4);
			Layout.bHasDepthStencil = true;
			Layout.DepthStencilAttachment = MakeAttachment(EPixelFormat::D32, 4);
			return Layout;
		}
	}

	TEST(FRenderTargetLayoutTests, PipelineTargetsIgnorePassActionsButKeepDepthAccessAndResolve)
	{
		auto Layout = MakeLayout();
		const FGraphicsPipelineRenderTargets Targets(Layout);
		Layout.DepthStencilAttachment.LoadAction = ERHIRenderTargetLoadAction::Load;
		Layout.ColorAttachments[1].RenderTarget.StoreAction = ERHIRenderTargetStoreAction::DontCare;
		ASSERT_TRUE(Layout.IsValid());
		EXPECT_EQ(FGraphicsPipelineRenderTargets(Layout), Targets);

		auto ReadOnly = Layout;
		ReadOnly.DepthStencilAccess = ERHIAccess::DepthStencilRead;
		ASSERT_TRUE(ReadOnly.IsValid());
		EXPECT_NE(FGraphicsPipelineRenderTargets(ReadOnly), Targets);

		Layout.ColorAttachments[0].bHasResolveTarget = false;
		ASSERT_TRUE(Layout.IsValid());
		EXPECT_NE(FGraphicsPipelineRenderTargets(Layout), Targets);
	}

	TEST(FRenderTargetLayoutTests, ValidatesMrtDepthAndResolveConstraints)
	{
		EXPECT_TRUE(MakeLayout().IsValid());

		auto Layout = MakeLayout();
		Layout.ColorAttachments[1].RenderTarget.NumSamples = 1;
		EXPECT_FALSE(Layout.IsValid());
		Layout = MakeLayout();
		Layout.DepthStencilAttachment.NumSamples = 1;
		EXPECT_FALSE(Layout.IsValid());
		Layout = MakeLayout();
		Layout.ColorAttachments[0].ResolveTarget.NumSamples = 4;
		EXPECT_FALSE(Layout.IsValid());
		Layout = MakeLayout();
		Layout.ColorAttachments[0].ResolveTarget.Format = EPixelFormat::BGRA8_UNORM;
		EXPECT_FALSE(Layout.IsValid());
		Layout = MakeLayout();
		Layout.ColorAttachments[0].RenderTarget.LoadAction = ERHIRenderTargetLoadAction::Load;
		EXPECT_TRUE(Layout.IsValid());
		Layout.DepthStencilAccess = ERHIAccess::DepthStencilRead;
		EXPECT_FALSE(Layout.IsValid());
		Layout.DepthStencilAttachment.LoadAction = ERHIRenderTargetLoadAction::Load;
		EXPECT_TRUE(Layout.IsValid());
		Layout.DepthStencilAccess = ERHIAccess::Present;
		EXPECT_FALSE(Layout.IsValid());
		Layout = {};
		EXPECT_FALSE(Layout.IsValid());
	}
} // namespace Durin
