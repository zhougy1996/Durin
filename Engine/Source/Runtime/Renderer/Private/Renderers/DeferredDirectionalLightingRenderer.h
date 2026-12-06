#pragma once

#include "CoreMinimal.h"

#include "Math/DurinMath.h"
#include "RendererAPI.h"
#include "Renderers/SceneViewPreparation.h"
#include "RHIResources.h"
#include "Shader/Shader.h"

namespace Durin
{
	class FFullscreenGeometryResources;
	class FRHICommandListImmediate;
	struct FSceneView;

	struct FAmbientOcclusionLightingTextures
	{
		const FRDGTextureParameter* Raw = nullptr;
		const FRDGTextureParameter* Filtered = nullptr;
		const FRDGTextureParameter* Resolved = nullptr;
		const FRDGTextureParameter* Selector = nullptr;
		bool bEnabled = false;
		bool bHalfResolution = false;
	};

	struct FDeferredLightingShaderParameters
	{
		BEGIN_PASS_SHADER_PARAMETERS(FDeferredLightingShaderParameters)
			PASS_SHADER_TEXTURE(BasePassColor);
			PASS_SHADER_TEXTURE(GBufferMaterial);
			PASS_SHADER_TEXTURE(GBufferNormals);
			PASS_SHADER_TEXTURE(GBufferSurface);
			PASS_SHADER_TEXTURE(GBufferModelData);
			PASS_SHADER_TEXTURE(SceneDepth);
			PASS_SHADER_TEXTURE(EnvironmentIrradiance);
			PASS_SHADER_TEXTURE(EnvironmentPrefiltered);
			PASS_SHADER_TEXTURE(EnvironmentBrdfLut);
			SHADER_PARAMETER_SAMPLER(EnvironmentSampler);
			PASS_SHADER_TEXTURE(DirectionalShadowTexture);
			SHADER_PARAMETER_SAMPLER(DirectionalShadowSampler);
			PASS_SHADER_TEXTURE(GroundTruthAmbientOcclusionRaw);
			PASS_SHADER_TEXTURE(GroundTruthAmbientOcclusionFiltered);
			PASS_SHADER_TEXTURE(GroundTruthAmbientOcclusionResolved);
			PASS_SHADER_TEXTURE(GroundTruthAmbientOcclusionSelector);
			PASS_SHADER_TEXTURE(ContactVisibility);
			PASS_SHADER_TEXTURE(VolumetricCloudVisibility);
			SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(View);
			SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(Lighting);
			PASS_SHADER_BUFFER_SRV(LocalLights);
		END_SHADER_PARAMETERS();
	};

	// Records isolated directional lighting into a caller-provided target and
	// owns the typed full-screen payload.
	class RENDERER_API FDeferredDirectionalLightingRenderer final
	{
	public:
		static constexpr uint64 BytesPerPixel = 8;
		static constexpr uint64 MaximumRetainedBytes =
			64ull * 1024ull * 1024ull;
		static constexpr auto CalculateTargetBytes(
			uint32 Width,
			uint32 Height
		) -> uint64
		{
			const uint64 Pixels = static_cast<uint64>(Width) * Height;
			return Pixels > std::numeric_limits<uint64>::max() / BytesPerPixel ? std::numeric_limits<uint64>::max() : Pixels * BytesPerPixel;
		}

		struct alignas(16) FViewUniform
		{
			std::array<FVector4f, 4> ProjectionRows{};
			std::array<float, 16> ViewToWorld{};
			FVector4f ClearColor{0.0f};
			FVector4f Params{0.0f};
			FVector4f ContactParams{0.0f};
			float DirectionalShadowEnabled = 0.0f;
		};

		struct FTargets
		{
			FTextureRHIRef Color;
		};

		struct FRenderParameters
		{
			FDeferredLightingShaderParameters::FParameters Shader;
			bool bAmbientOcclusionEnabled = false;
			bool bHalfResolution = false;
			const FSceneView* View = nullptr;
			uint32 DiagnosticMode = 0;
			uint32 GroundTruthAmbientOcclusionDebugMode = 0;
			bool bDirectionalShadowEnabled = false;
			bool bContactVisibilityEnabled = false;
			bool bContactVisibilityDebug = false;
			bool bVolumetricCloudVisibilityEnabled = false;
		};

		FDeferredDirectionalLightingRenderer(
			FFullscreenGeometryResources& InFullscreenGeometry
		);
		~FDeferredDirectionalLightingRenderer();

		FDeferredDirectionalLightingRenderer(
			const FDeferredDirectionalLightingRenderer&
		) = delete;
		auto operator=(const FDeferredDirectionalLightingRenderer&)
			-> FDeferredDirectionalLightingRenderer& = delete;

		// Returns readiness of the selected routes. The preparation batch owns precache coverage.
		auto EnsureResources_RenderThread(
			FRHICommandListImmediate& CommandList, FViewResourcePreparation::FBatch& Preparation,
			bool bProduction = true, bool bIsolated = true
		) -> bool;
		static auto DescribeTarget(uint32 Width, uint32 Height)
			-> FRHITextureCreateDesc;
		struct FPreparedDraw;
		auto PrepareIsolated_RenderThread(FRHICommandListImmediate& Commands, const FRenderParameters& Parameters)
			-> std::shared_ptr<const FPreparedDraw>;
		auto DrawIsolated_RenderThread(FRHICommandListImmediate& Commands, FRHITexture* Color,
			const FPreparedDraw& Draw) -> void;
		auto RenderProduction_RenderThread(
			FRHICommandListImmediate& CommandList,
			const FRHIRenderPassInfo& Pass,
			const FRenderParameters& Parameters
		) -> bool;
		auto ReleaseResources_RenderThread() -> void;

	private:
		auto EnsureCommonResources_RenderThread(FRHICommandListImmediate& CommandList) -> bool;
		auto PrepareDraw(FRHICommandListImmediate& Commands, const FRenderParameters& Parameters,
			bool bProduction, FPreparedDraw& Draw) -> bool;
		auto RecordDraw(FRHICommandListImmediate& Commands, const FPreparedDraw& Draw,
			const FRHIRenderPassInfo& PassInfo, bool bProduction) -> void;
		struct FState;

		FFullscreenGeometryResources& FullscreenGeometry;
		std::unique_ptr<FState> State;
	};

	static_assert(sizeof(FDeferredDirectionalLightingRenderer::FViewUniform) == 192);
	static_assert(alignof(FDeferredDirectionalLightingRenderer::FViewUniform) == 16);
} // namespace Durin
