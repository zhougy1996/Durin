#include <gtest/gtest.h>

#include "Resources/RenderTargetLayouts.h"
#include "Renderers/PostProcessPasses.h"
#include "Renderers/GroundTruthAmbientOcclusion.h"
#include "Renderers/ScreenPassTexture.h"
#include "Renderers/ContactShadowVisibilityRendering.h"
#include "Renderers/VolumetricCloudSpatialRenderer.h"
#include "Renderers/VolumetricCloudRenderer.h"


namespace Durin
{
	using namespace RenderTargetLayouts;

	TEST(FRendererRenderTargetLayoutTests, RasterLayoutsPreserveStoredAttachments)
	{
		for (const auto& Layout : {MakeSceneTargets(), MakeGBufferTargets(),
			MakeGraphHybridSceneBootstrap(), MakeGraphHybridDeferredOutput(),
			MakeGraphSceneColorDepthLoad()})
		{
			ASSERT_TRUE(Layout.IsValid());
			for (uint32 Index = 0; Index < Layout.NumColorRenderTargets; ++Index)
			{
				const auto& Color = Layout.ColorAttachments[Index].RenderTarget;
				EXPECT_EQ(Color.StoreAction, ERHIRenderTargetStoreAction::Store);
			}
			if (Layout.bHasDepthStencil)
			{
				const auto& Depth = Layout.DepthStencilAttachment;
				EXPECT_EQ(Layout.DepthStencilAccess, ERHIAccess::DepthStencilReadWrite);
				EXPECT_EQ(Depth.StoreAction, ERHIRenderTargetStoreAction::Store);
			}
		}
		EXPECT_EQ(MakeGraphHybridDeferredOutput(true).DepthStencilAccess, SampledDepthRead);
	}

	TEST(FRendererRenderTargetLayoutTests, SceneTargetsPreserveDepthForEditorAssistance)
	{
		const FRHIRenderTargetLayout Layout = MakeSceneTargets();

		ASSERT_TRUE(Layout.IsValid());
		ASSERT_EQ(Layout.NumColorRenderTargets, 1u);
		EXPECT_EQ(Layout.ColorAttachments[0].RenderTarget.Format, EPixelFormat::RGBA16_FLOAT);
		ASSERT_TRUE(Layout.bHasDepthStencil);
		EXPECT_EQ(Layout.DepthStencilAttachment.Format, EPixelFormat::D32);
		EXPECT_EQ(Layout.DepthStencilAttachment.LoadAction, ERHIRenderTargetLoadAction::Clear);
	}

	TEST(FRendererRenderTargetLayoutTests, ContactVisibilityRouteTableIsPureAndBounded)
	{
		auto MakeEligible = [] {
			return ContactShadow::FRouteInputs{
				.bRequested = true,
				.bInputsValid = true,
				.bComputePayloadReady = true,
				.bComputeTargetReady = true,
				.bFragmentReady = true,
				.Width = 1921,
				.Height = 1081,
				.MaxGroupCountX = 65'535,
				.MaxGroupCountY = 65'535
			};
		};
		auto Inputs = MakeEligible();
		auto Decision = ContactShadow::SelectRoute(Inputs);
		EXPECT_EQ(Decision.Route, ContactShadow::ERoute::Compute);
		EXPECT_EQ(Decision.Reason, ContactShadow::ERouteReason::Compute);
		EXPECT_EQ(ContactShadow::CalculateGroupCount(1921), 241u);
		EXPECT_EQ(ContactShadow::CalculateGroupCount(1081), 136u);

		Inputs = MakeEligible();
		Inputs.bRequested = false;
		Decision = ContactShadow::SelectRoute(Inputs);
		EXPECT_EQ(Decision.Route, ContactShadow::ERoute::FactorOne);
		EXPECT_EQ(Decision.Reason, ContactShadow::ERouteReason::DisabledOrUnneeded);

		Inputs = MakeEligible();
		Inputs.bInputsValid = false;
		Decision = ContactShadow::SelectRoute(Inputs);
		EXPECT_EQ(Decision.Route, ContactShadow::ERoute::FactorOne);
		EXPECT_EQ(Decision.Reason, ContactShadow::ERouteReason::InvalidInputs);

		Inputs = MakeEligible();
		Inputs.Width = 0;
		Decision = ContactShadow::SelectRoute(Inputs);
		EXPECT_EQ(Decision.Route, ContactShadow::ERoute::FactorOne);
		EXPECT_EQ(Decision.Reason, ContactShadow::ERouteReason::InvalidExtent);

		Inputs = MakeEligible();
		Inputs.bComputePayloadReady = false;
		Decision = ContactShadow::SelectRoute(Inputs);
		EXPECT_EQ(Decision.Route, ContactShadow::ERoute::Fragment);
		EXPECT_EQ(Decision.Reason, ContactShadow::ERouteReason::ComputePayloadUnavailable);

		Inputs = MakeEligible();
		Inputs.bComputeTargetReady = false;
		Inputs.bComputePayloadReady = false;
		Decision = ContactShadow::SelectRoute(Inputs);
		EXPECT_EQ(Decision.Route, ContactShadow::ERoute::Fragment);
		EXPECT_EQ(Decision.Reason, ContactShadow::ERouteReason::ComputeTargetUnavailable);

		Inputs = MakeEligible();
		Inputs.MaxGroupCountX = 240;
		Decision = ContactShadow::SelectRoute(Inputs);
		EXPECT_EQ(Decision.Route, ContactShadow::ERoute::Fragment);
		EXPECT_EQ(Decision.Reason, ContactShadow::ERouteReason::ComputeExtentUnsupported);

		Inputs.bFragmentReady = false;
		Decision = ContactShadow::SelectRoute(Inputs);
		EXPECT_EQ(Decision.Route, ContactShadow::ERoute::FactorOne);
		EXPECT_EQ(Decision.Reason, ContactShadow::ERouteReason::FragmentUnavailable);
	}

	TEST(FRendererRenderTargetLayoutTests, VolumetricCloudSpatialContractFreezesRouteAndBudget)
	{
		using FRenderer = FVolumetricCloudSpatialRenderer;
		auto MakeEligible = [] {
			return FRenderer::FRouteInputs{
				.bRequested = true,
				.bRequiredInputsValid = true,
				.bComputePayloadReady = true,
				.bComputeTargetReady = true,
				.bFragmentPayloadReady = true,
				.bFragmentTargetReady = true,
				.Width = 1'921,
				.Height = 1'081,
				.MaxGroupCountX = 65'535,
				.MaxGroupCountY = 65'535
			};
		};
		auto Inputs = MakeEligible();
		auto Decision = FRenderer::SelectRoute(Inputs);
		EXPECT_EQ(Decision.Route, FRenderer::ERoute::Compute);
		EXPECT_EQ(Decision.Reason, FRenderer::ERouteReason::Compute);
		EXPECT_EQ(FRenderer::CalculateGroupCount(1'921), 241u);
		EXPECT_EQ(FRenderer::CalculateGroupCount(std::numeric_limits<uint32>::max()), 536'870'912u);
		EXPECT_EQ(FRenderer::CalculateTargetBytes(1'920, 1'080), 16'588'800u);
		EXPECT_EQ(FRenderer::CalculateTargetBytes(3'840, 2'160), 66'355'200u);
		EXPECT_LE(FRenderer::CalculateTargetBytes(3'840, 2'160), FRenderer::MaximumRetainedTargetBytesPerFamily);
		EXPECT_GT(FRenderer::CalculateTargetBytes(4'096, 2'160), FRenderer::MaximumRetainedTargetBytesPerFamily);
		EXPECT_EQ(FRenderer::CalculateTargetBytes(std::numeric_limits<uint32>::max(),
			std::numeric_limits<uint32>::max()), std::numeric_limits<uint64>::max());

		Inputs.bComputePayloadReady = false;
		Decision = FRenderer::SelectRoute(Inputs);
		EXPECT_EQ(Decision.Route, FRenderer::ERoute::Fragment);
		EXPECT_EQ(Decision.Reason, FRenderer::ERouteReason::ComputePayloadUnavailable);

		// A rejected target skips shader preparation, even on a cold cache.
		Inputs.bComputeTargetReady = false;
		Decision = FRenderer::SelectRoute(Inputs);
		EXPECT_EQ(Decision.Route, FRenderer::ERoute::Fragment);
		EXPECT_EQ(Decision.Reason, FRenderer::ERouteReason::ComputeTargetUnavailable);
		Inputs.bFragmentTargetReady = Inputs.bFragmentPayloadReady = false;
		Decision = FRenderer::SelectRoute(Inputs);
		EXPECT_EQ(Decision.Route, FRenderer::ERoute::Disabled);
		EXPECT_EQ(Decision.Reason, FRenderer::ERouteReason::FragmentTargetUnavailable);

		Inputs = MakeEligible();
		Inputs.MaxGroupCountX = 240;
		Decision = FRenderer::SelectRoute(Inputs);
		EXPECT_EQ(Decision.Route, FRenderer::ERoute::Fragment);
		EXPECT_EQ(Decision.Reason, FRenderer::ERouteReason::ComputeExtentUnsupported);

		Inputs.bFragmentTargetReady = false;
		Decision = FRenderer::SelectRoute(Inputs);
		EXPECT_EQ(Decision.Route, FRenderer::ERoute::Disabled);
		EXPECT_EQ(Decision.Reason, FRenderer::ERouteReason::FragmentTargetUnavailable);

		Inputs = MakeEligible();
		Inputs.bRequiredInputsValid = false;
		Decision = FRenderer::SelectRoute(Inputs);
		EXPECT_EQ(Decision.Route, FRenderer::ERoute::Disabled);
		EXPECT_EQ(Decision.Reason, FRenderer::ERouteReason::InvalidInputs);
	}

	TEST(FRendererRenderTargetLayoutTests, VolumetricCloudOutputAndCompositeFreezeSceneLinearAlgebra)
	{
		const FRHIRenderTargetLayout Output = MakeScreenPassOutput(FVolumetricCloudRenderer::DescribeFragmentTarget(16, 8).Format);
		const FRHIRenderTargetLayout Composite = MakeScreenPassOutput(FVolumetricCloudRenderer::DescribeCompositeTarget(16, 8).Format);
		ASSERT_TRUE(Output.IsValid());
		ASSERT_TRUE(Composite.IsValid());
		EXPECT_EQ(Output.NumColorRenderTargets, 1u);
		EXPECT_EQ(Output.ColorAttachments[0].RenderTarget.Format, EPixelFormat::RGBA16_FLOAT);
		EXPECT_EQ(Output.ColorAttachments[0].RenderTarget.LoadAction, ERHIRenderTargetLoadAction::Clear);
		EXPECT_EQ(Composite.ColorAttachments[0].RenderTarget.LoadAction, ERHIRenderTargetLoadAction::Clear);
	}

	TEST(FRendererRenderTargetLayoutTests, VolumetricCloudScalingAndJitterRespectViewportAndTier)
	{
		using FRenderer = FVolumetricCloudSpatialRenderer;
		using ETier = FRenderer::EQualityTier;
		const auto High = FRenderer::ResolveQualityPolicy(ETier::High);
		const auto Reference = FRenderer::ResolveQualityPolicy(ETier::Reference);

		EXPECT_EQ(FRenderer::CalculateScaledExtent(3840, 2160, High), (FRenderer::FExtent{1920, 1080}));
		EXPECT_EQ(FRenderer::CalculateScaledExtent(1919, 1079, High), (FRenderer::FExtent{960, 540}));
		EXPECT_EQ(FRenderer::CalculateScaledExtent(1, 1, High), (FRenderer::FExtent{1, 1}));
		EXPECT_EQ(FRenderer::CalculateScaledExtent(3840, 2160, Reference), (FRenderer::FExtent{3840, 2160}));
		EXPECT_EQ(FRenderer::CalculateScaledExtent(0, 2160, High), (FRenderer::FExtent{}));
		EXPECT_EQ(FRenderer::CalculateScaledViewport({137, 89, 1601, 901}, {1919, 1079}, {960, 540}), (FRenderer::FViewportRect{68, 44, 802, 452}));
		EXPECT_EQ(FRenderer::CalculateScaledViewport({0, 0, 3840, 2160}, {3840, 2160}, {1920, 1080}), (FRenderer::FViewportRect{0, 0, 1920, 1080}));
		EXPECT_EQ(FRenderer::CalculateScaledViewport({0, 0, 1920, 1081}, {1920, 1080}, {960, 540}), (FRenderer::FViewportRect{}));

		EXPECT_NE(FRenderer::CalculatePolicyKey(ETier::Performance), FRenderer::CalculatePolicyKey(ETier::High));
		EXPECT_NE(FRenderer::CalculatePolicyKey(ETier::High), FRenderer::CalculatePolicyKey(ETier::Epic));
		EXPECT_NE(FRenderer::CalculatePolicyKey(ETier::Epic), FRenderer::CalculatePolicyKey(ETier::Reference));
		EXPECT_EQ(FRenderer::CalculateJitter(42, Reference), FVector2f(0.0f));
		for (uint64 Sequence = 0; Sequence < High.TemporalPatternLength; ++Sequence)
		{
			const FVector2f Jitter = FRenderer::CalculateJitter(Sequence, High);
			EXPECT_GE(Jitter.x, -0.5f);
			EXPECT_LT(Jitter.x, 0.5f);
			EXPECT_GE(Jitter.y, -0.5f);
			EXPECT_LT(Jitter.y, 0.5f);
		}
		EXPECT_EQ(FRenderer::CalculateJitter(0, High), FRenderer::CalculateJitter(High.TemporalPatternLength, High));
	}

	TEST(FRendererRenderTargetLayoutTests, ValidatesVolumetricCloudParameters)
	{
		using FRenderer = FVolumetricCloudSpatialRenderer;
		FRenderer::FParameters Parameters;
		EXPECT_TRUE(Parameters.IsValid());
		Parameters.PrimarySampleCount = FRenderer::MaximumPrimarySamples + 1;
		EXPECT_FALSE(Parameters.IsValid());
		Parameters.PrimarySampleCount = FRenderer::MaximumPrimarySamples;
		Parameters.LightDirection = FVector3f(0.0f);
		EXPECT_FALSE(Parameters.IsValid());
	}

	TEST(FRendererRenderTargetLayoutTests, GBufferTargetFormatsAndStates)
	{
		const FRHIRenderTargetLayout Layout = MakeGBufferTargets();
		ASSERT_TRUE(Layout.IsValid());
		ASSERT_EQ(Layout.NumColorRenderTargets, 5u);
		for (uint32 Index = 0; Index < 3; ++Index)
		{
			EXPECT_EQ(Layout.ColorAttachments[Index].RenderTarget.Format, EPixelFormat::RGBA8_UNORM);
			EXPECT_EQ(Layout.ColorAttachments[Index].RenderTarget.LoadAction, ERHIRenderTargetLoadAction::Clear);
		}
		EXPECT_EQ(Layout.ColorAttachments[3].RenderTarget.Format, EPixelFormat::RGBA16_FLOAT);
		ASSERT_TRUE(Layout.bHasDepthStencil);
		EXPECT_EQ(Layout.DepthStencilAttachment.Format, EPixelFormat::D32);

		EXPECT_EQ(Layout.ColorAttachments[4].RenderTarget.Format, EPixelFormat::RGBA8_UNORM);
	}

	TEST(FRendererRenderTargetLayoutTests, SceneTargetByteBudgetIsFormatAware)
	{
		EXPECT_EQ(
			PostProcess::CalculateSceneTargetBytes(1920, 1080),
			24'883'200u
		);
		EXPECT_EQ(
			PostProcess::CalculateSceneTargetBytes(
				std::numeric_limits<uint32>::max(),
				std::numeric_limits<uint32>::max()
			),
			std::numeric_limits<uint64>::max()
		);
	}

	TEST(FRendererRenderTargetLayoutTests, HybridProductionLayoutsPreserveGBufferDepthAndLoadSceneColor)
	{
		const FRHIRenderTargetLayout Bootstrap = MakeGraphHybridSceneBootstrap();
		const FRHIRenderTargetLayout Deferred = MakeGraphHybridDeferredOutput();
		const FRHIRenderTargetLayout Translucency = MakeGraphSceneColorDepthLoad();
		ASSERT_TRUE(Bootstrap.IsValid());
		ASSERT_TRUE(Deferred.IsValid());
		ASSERT_TRUE(Translucency.IsValid());
		EXPECT_EQ(Bootstrap.NumColorRenderTargets, 1u);
		EXPECT_EQ(Bootstrap.ColorAttachments[0].RenderTarget.LoadAction, ERHIRenderTargetLoadAction::Clear);
		EXPECT_TRUE(Bootstrap.bHasDepthStencil);
		EXPECT_EQ(Bootstrap.DepthStencilAttachment.LoadAction, ERHIRenderTargetLoadAction::Load);
		EXPECT_EQ(Deferred.NumColorRenderTargets, 1u);
		EXPECT_FALSE(Deferred.bHasDepthStencil);
		EXPECT_EQ(Deferred.ColorAttachments[0].RenderTarget.LoadAction, ERHIRenderTargetLoadAction::Load);
		EXPECT_TRUE(Translucency.bHasDepthStencil);
		EXPECT_EQ(Translucency.DepthStencilAttachment.LoadAction, ERHIRenderTargetLoadAction::Load);
		EXPECT_EQ(Translucency.DepthStencilAccess, ERHIAccess::DepthStencilReadWrite);
	}

	TEST(FRendererRenderTargetLayoutTests, DirectionalShadowDepthStoresD32)
	{
		const FRHIRenderTargetLayout Layout = MakeDirectionalShadowDepth();
		EXPECT_EQ(Layout.NumColorRenderTargets, 0u);
		ASSERT_TRUE(Layout.bHasDepthStencil);
		const FRHIAttachmentLayout& Depth = Layout.DepthStencilAttachment;
		EXPECT_EQ(Depth.Format, EPixelFormat::D32);
		EXPECT_EQ(Depth.LoadAction, ERHIRenderTargetLoadAction::Clear);
		EXPECT_EQ(Depth.StoreAction, ERHIRenderTargetStoreAction::Store);
	}

	TEST(FRendererRenderTargetLayoutTests, ViewportOutputLayoutsUseTheActualBackBufferFormat)
	{
		const FRHIRenderTargetLayout PostProcess =
			MakeScreenPassOutput(EPixelFormat::SBGRA8_UNORM, ERHIRenderTargetLoadAction::Load);
		const FRHIRenderTargetLayout EditorAssistance =
			MakeEditorAssistanceOutput(EPixelFormat::SBGRA8_UNORM);

		EXPECT_EQ(PostProcess.ColorAttachments[0].RenderTarget.LoadAction, ERHIRenderTargetLoadAction::Load);
		EXPECT_EQ(PostProcess.ColorAttachments[0].RenderTarget.Format,
			EPixelFormat::SBGRA8_UNORM);
		EXPECT_EQ(EditorAssistance.ColorAttachments[0].RenderTarget.Format,
			EPixelFormat::SBGRA8_UNORM);
	}

	TEST(FRendererRenderTargetLayoutTests, EditorAssistanceOutputLoadsPreservedColorAndDepth)
	{
		const FRHIRenderTargetLayout Layout = MakeEditorAssistanceOutput();

		ASSERT_TRUE(Layout.IsValid());
		ASSERT_EQ(Layout.NumColorRenderTargets, 1);
		ASSERT_TRUE(Layout.bHasDepthStencil);
		EXPECT_EQ(Layout.ColorAttachments[0].RenderTarget.LoadAction, ERHIRenderTargetLoadAction::Load);
		EXPECT_EQ(Layout.ColorAttachments[0].RenderTarget.StoreAction, ERHIRenderTargetStoreAction::Store);
		EXPECT_EQ(Layout.DepthStencilAttachment.Format, EPixelFormat::D32);
		EXPECT_EQ(Layout.DepthStencilAttachment.LoadAction, ERHIRenderTargetLoadAction::Load);
		EXPECT_EQ(Layout.DepthStencilAttachment.StoreAction, ERHIRenderTargetStoreAction::Store);
		EXPECT_EQ(Layout.DepthStencilAccess, ERHIAccess::DepthStencilRead);
	}

	TEST(FRendererRenderTargetLayoutTests, ScreenPassMapsIndependentViewports)
	{
		const FScreenPassTextureViewport Input{{64, 32}, {3, 5, 17, 13}};
		const FScreenPassTextureViewport Output{{32, 16}, {9, 1, 8, 7}};
		EXPECT_TRUE(Input.IsValid());
		EXPECT_TRUE(Output.IsValid());
		EXPECT_EQ(Input.GetUVRect(), FVector4f(3.f / 64, 5.f / 32, 17.f / 64, 13.f / 32));
		EXPECT_EQ(Input.GetSampleUV({-1, 2}), FVector2f(3.5f / 64, 17.5f / 32));
		EXPECT_EQ(Input.GetSampleUV({.5f, .5f}), FVector2f(11.5f / 64, 11.5f / 32));
		EXPECT_EQ(Output.GetPixelRect(), FVector4f(9, 1, 8, 7));
		EXPECT_FALSE((FScreenPassTextureViewport{{32, 16}, {31, 0, 2, 1}}.IsValid()));
	}

	TEST(FRendererRenderTargetLayoutTests, GroundTruthAmbientOcclusionHalfMappingIsExact)
	{
		EXPECT_EQ(GTAO::CalculateHalfExtent(0), 0u);
		EXPECT_EQ(GTAO::CalculateHalfExtent(1), 1u);
		EXPECT_EQ(GTAO::CalculateHalfExtent(4), 2u);
		EXPECT_EQ(GTAO::CalculateHalfExtent(5), 3u);
		EXPECT_EQ(FScreenPassTextureViewport::DownsampleRect({0, 0, 4, 6}, 2), (FSceneViewRect{0, 0, 2, 3}));
		EXPECT_EQ(FScreenPassTextureViewport::DownsampleRect({1, 3, 5, 7}, 2), (FSceneViewRect{0, 1, 3, 4}));
		EXPECT_EQ(FScreenPassTextureViewport::DownsampleRect({7, 9, 1, 1}, 2), (FSceneViewRect{3, 4, 1, 1}));
	}

} // namespace Durin
