#pragma once

#include "Renderers/RendererProfilingSamples.h"

#include "CoreMinimal.h"
#include "Renderers/CloudShadowProjection.h"

#include "RDG/RDGDefinitions.h"

#include "Renderers/VolumetricCloudSpatialRenderer.h"
#include "RHIResources.h"

namespace Durin
{
	class FFullscreenGeometryResources;
	class FRHICommandListImmediate;
	struct FPSOPrecacheData;
	struct FSceneView;
	struct FCloudShadowFeatureInputs;
	struct FCloudShadowGraphOutput;

	class RENDERER_API FVolumetricCloudShadowRenderer final
	{
	public:
		enum class ERoute : uint8 { FactorOne, Compute, Fragment };
		enum class ERouteReason : uint8
		{
			DisabledOrUnneeded,
			InvalidInputs,
			InvalidExtent,
			Compute,
			ComputePayloadUnavailable,
			ComputeTargetUnavailable,
			ComputeExtentUnsupported,
			FragmentUnavailable,
			Count
		};
		struct FRenderInput
		{
			bool bRequested = false;
			FRHISampler* DensitySampler = nullptr;
			FVolumetricCloudSpatialRenderer::FParameters Parameters;
			const FSceneView* View = nullptr;
			FVolumetricCloudSpatialRenderer::EQualityTier QualityTier =
				FVolumetricCloudSpatialRenderer::DefaultQualityTier;
			uint32 Width = 0;
			uint32 Height = 0;
		};
		struct FRouteDecision
		{
			ERoute Route = ERoute::FactorOne;
			ERouteReason Reason = ERouteReason::DisabledOrUnneeded;
		};
		struct FRouteInputs
		{
			bool bRequested = false;
			bool bInputsValid = false;
			bool bComputePayloadReady = false;
			bool bComputeTargetReady = false;
			bool bFragmentReady = false;
			bool bComputeExtentSupported = false;
		};
		using FTimingQuerySink = void (*)(const FGPUTimingQueryRHIRef&, ERoute);
		static TRendererSampleChannel<FTimingQuerySink> TimingSamples;

		static constexpr uint32 MapResolution = 512;
		static constexpr uint64 BytesPerPixel = 8;
		static constexpr uint64 MaximumRetainedBytesPerRoute = 16ull * 1024ull * 1024ull;
		static constexpr uint32 ThreadGroupSize = 8;
		static constexpr auto CalculateTargetBytes(uint32 Width, uint32 Height) -> uint64
		{
			return static_cast<uint64>(Width) * Height * BytesPerPixel;
		}
		static constexpr auto CalculateGroupCount(uint32 Extent) -> uint32
		{
			return Extent == 0 ? 0 : (Extent + ThreadGroupSize - 1) / ThreadGroupSize;
		}
		static constexpr auto ResolveSampleCount(
			FVolumetricCloudSpatialRenderer::EQualityTier Tier) -> uint32
		{
			switch (Tier)
			{
			case FVolumetricCloudSpatialRenderer::EQualityTier::Performance: return 4;
			case FVolumetricCloudSpatialRenderer::EQualityTier::High: return 6;
			case FVolumetricCloudSpatialRenderer::EQualityTier::Epic:
			case FVolumetricCloudSpatialRenderer::EQualityTier::Reference: return 8;
			case FVolumetricCloudSpatialRenderer::EQualityTier::Count: return 6;
			}
			return 6;
		}

		FVolumetricCloudShadowRenderer(FFullscreenGeometryResources& InFullscreenGeometry);
		~FVolumetricCloudShadowRenderer();
		FVolumetricCloudShadowRenderer(const FVolumetricCloudShadowRenderer&) = delete;
		auto operator=(const FVolumetricCloudShadowRenderer&)
			-> FVolumetricCloudShadowRenderer& = delete;

		static auto DescribeFragmentTarget(uint32 Width, uint32 Height)
			-> FRHITextureCreateDesc;
		static auto DescribeComputeTarget(uint32 Width, uint32 Height)
			-> FRHITextureCreateDesc;
		static auto SelectRoute(const FRouteInputs& Inputs) -> FRouteDecision;
		auto PrepareRoute_RenderThread(
			FRHICommandListImmediate& CommandList,
			const FRenderInput& Input,
			bool bFragmentTargetExpected,
			bool bComputeTargetExpected,
			std::vector<FPSOPrecacheData>* Initializers = nullptr) -> FRouteDecision;
		auto ReleaseResources_RenderThread() -> void;

	private:
		friend RENDERER_API auto AddVolumetricCloudShadowPasses(FRDGBuilder&, FRHICommandListImmediate&, const FCloudShadowFeatureInputs&)
			-> FCloudShadowGraphOutput;
		struct FPassInputs;
		auto AddShadowPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FPassInputs& Inputs)
			-> FRDGTextureRef;

		auto EnsureComputeResources_RenderThread() -> bool;
		auto EnsureFragmentResources_RenderThread(
			FRHICommandListImmediate& CommandList) -> bool;
		struct FState;
		FFullscreenGeometryResources& FullscreenGeometry;
		std::unique_ptr<FState> State;
	};
}
