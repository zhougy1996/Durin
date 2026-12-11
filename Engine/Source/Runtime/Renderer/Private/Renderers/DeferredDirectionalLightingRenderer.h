#pragma once

#include "CoreMinimal.h"

#include "Math/DurinMath.h"
#include "RendererAPI.h"
#include "Renderers/SceneViewPreparation.h"
#include "RDG/RDGParameterStruct.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "RHIResources.h"
#include "Shader/Shader.h"

namespace Durin
{
	class FFullscreenGeometryResources;
	class FRHICommandListImmediate;
	struct FSceneView;
	struct FForwardLocalLightUniform;
	struct FProductionDeferredPassParameters;
	struct FDeferredDirectionalLightingPassParameters;

	struct FDeferredGBufferShaderParameters
	{
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FDeferredGBufferShaderParameters, "FDeferredGBufferParameters", ERDGPassType::Graphics)
			RDG_SHADER_TEXTURE_SRV(GBufferMaterial, "Texture2D<float4>")
			RDG_SHADER_TEXTURE_SRV(GBufferNormals, "Texture2D<float4>")
			RDG_SHADER_TEXTURE_SRV(GBufferSurface, "Texture2D<float4>")
			RDG_SHADER_TEXTURE_SRV(GBufferModelData, "Texture2D<float4>")
			RDG_SHADER_TEXTURE_SRV(SceneDepth, "Texture2D<float>")
			auto IsComplete() const -> bool
			{
				return GBufferMaterial && GBufferNormals && GBufferSurface && GBufferModelData && SceneDepth;
			}
		END_RDG_SHADER_PARAMETER_STRUCT()
	};
	using FDeferredGBufferParameters = FDeferredGBufferShaderParameters::FParameters;

	struct FDeferredEnvironmentShaderParameters
	{
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FDeferredEnvironmentShaderParameters, "FDeferredEnvironmentParameters", ERDGPassType::Graphics)
			RDG_SHADER_TEXTURE_SRV(EnvironmentIrradiance, "TextureCube<float4>")
			RDG_SHADER_TEXTURE_SRV(EnvironmentPrefiltered, "TextureCube<float4>")
			RDG_SHADER_TEXTURE_SRV(EnvironmentBrdfLut, "Texture2D<float4>")
			RDG_SHADER_SAMPLER(EnvironmentSampler)
		END_RDG_SHADER_PARAMETER_STRUCT()
	};
	using FDeferredEnvironmentParameters = FDeferredEnvironmentShaderParameters::FParameters;

	struct FDeferredShadowShaderParameters
	{
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FDeferredShadowShaderParameters, "FDeferredShadowParameters", ERDGPassType::Graphics)
			RDG_SHADER_TEXTURE_SRV(DirectionalShadowTexture, "Texture2DArray<float>")
			RDG_SHADER_SAMPLER(DirectionalShadowSampler)
		END_RDG_SHADER_PARAMETER_STRUCT()
	};
	BEGIN_RDG_PARAMETERS(FDeferredShadowParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(Bindings, (FDeferredShadowShaderParameters::FParameters), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(bEnabled, (bool), MakeRDGOpaqueMemberMetadata)
	END_RDG_PARAMETERS();

	struct FDeferredVisibilityShaderParameters
	{
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FDeferredVisibilityShaderParameters, "FDeferredVisibilityParameters", ERDGPassType::Graphics)
			RDG_SHADER_TEXTURE_SRV(ContactVisibility, "Texture2D<float>")
			RDG_SHADER_TEXTURE_SRV(VolumetricCloudVisibility, "Texture2D<float>")
		END_RDG_SHADER_PARAMETER_STRUCT()
	};
	BEGIN_RDG_PARAMETERS(FDeferredVisibilityParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(Bindings, (FDeferredVisibilityShaderParameters::FParameters), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(bContactEnabled, (bool), MakeRDGOpaqueMemberMetadata)
		RDG_PARAMETER_FIELD(bCloudEnabled, (bool), MakeRDGOpaqueMemberMetadata)
	END_RDG_PARAMETERS();

	struct FDeferredAOShaderParameters
	{
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FDeferredAOShaderParameters, "FDeferredAOParameters", ERDGPassType::Graphics)
			RDG_SHADER_TEXTURE_SRV(GroundTruthAmbientOcclusionRaw, "Texture2D<float>")
			RDG_SHADER_TEXTURE_SRV(GroundTruthAmbientOcclusionFiltered, "Texture2D<float>")
			RDG_SHADER_TEXTURE_SRV(GroundTruthAmbientOcclusionResolved, "Texture2D<float>")
			RDG_SHADER_TEXTURE_SRV(GroundTruthAmbientOcclusionSelector, "Texture2D<float>")
		END_RDG_SHADER_PARAMETER_STRUCT()
	};
	BEGIN_RDG_PARAMETERS(FDeferredAOParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(Bindings, (FDeferredAOShaderParameters::FParameters), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(bEnabled, (bool), MakeRDGOpaqueMemberMetadata)
		RDG_PARAMETER_FIELD(bHalfResolution, (bool), MakeRDGOpaqueMemberMetadata)
	END_RDG_PARAMETERS();

	struct FDeferredBasePassColorParameters
	{
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FDeferredBasePassColorParameters, "DeferredBasePassColor", ERDGPassType::Graphics)
			RDG_SHADER_TEXTURE_SRV(BasePassColor, "Texture2D<float4>")
		END_RDG_SHADER_PARAMETER_STRUCT()
	};

	struct FDeferredLocalLightParameters
	{
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FDeferredLocalLightParameters, "DeferredLocalLights", ERDGPassType::Graphics)
			RDG_SHADER_STORAGE_BUFFER(LocalLights, ERDGUse::Read)
		END_RDG_SHADER_PARAMETER_STRUCT()
	};

	struct FDeferredLightingShaderParameters
	{
		BEGIN_SHADER_PARAMETERS(FDeferredLightingShaderParameters)
			SHADER_PARAMETER_STRUCT_INCLUDE(FDeferredGBufferShaderParameters, GBuffer);
			SHADER_PARAMETER_STRUCT_INCLUDE(FDeferredLocalLightParameters, LocalLighting);
			SHADER_PARAMETER_STRUCT_INCLUDE(FDeferredEnvironmentShaderParameters, Environment);
			SHADER_PARAMETER_STRUCT_INCLUDE(FDeferredShadowShaderParameters, Shadow);
			SHADER_PARAMETER_STRUCT_INCLUDE(FDeferredVisibilityShaderParameters, Visibility);
			SHADER_PARAMETER_STRUCT_INCLUDE(FDeferredAOShaderParameters, AmbientOcclusion);
			SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(View);
			SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(Lighting);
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
			uint32 bUseLightVolumes = 0;
			FVector2f ViewOrigin{};
		};

		struct FTargets
		{
			FTextureRHIRef Color;
		};

		struct FRenderParameters
		{
			FDeferredLightingShaderParameters::FParameters Shader;
			FDeferredGBufferParameters GBuffer{};
			FDeferredAOParameters AmbientOcclusion{};
			FDeferredVisibilityParameters Visibility{};
			const FSceneView* View = nullptr;
			uint32 DiagnosticMode = 0;
			uint32 GroundTruthAmbientOcclusionDebugMode = 0;
			FDeferredEnvironmentParameters Environment{};
			FDeferredShadowParameters Shadow{};
			bool bContactVisibilityDebug = false;
			bool bDisableLightVolumeDepthTest = false;
			bool bUseAttenuationSphereForSpotVolumes = false;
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
			bool bProduction = true, bool bIsolated = true, bool bLightVolumes = false
		) -> bool;
		auto GetFallbackShadowSampler_RenderThread() const -> FRHISampler*;
		static auto DescribeTarget(uint32 Width, uint32 Height)
			-> FRHITextureCreateDesc;
		struct FPreparedDraw;
		auto PrepareIsolated_RenderThread(FRHICommandListImmediate& Commands, const FRenderParameters& Parameters)
			-> std::shared_ptr<const FPreparedDraw>;
		auto DrawIsolated_RenderThread(FRHICommandListImmediate& Commands,
			const FDeferredDirectionalLightingPassParameters& PassParameters, const FPreparedDraw& Draw) -> void;
		auto PrepareProduction_RenderThread(FRHICommandListImmediate& Commands, const FRenderParameters& Parameters,
			std::span<const FForwardLocalLightUniform> Lights)
			-> std::shared_ptr<const FPreparedDraw>;
		void DrawProduction_RenderThread(FRHICommandListImmediate& Commands,
			const FProductionDeferredPassParameters& Parameters, const FPreparedDraw& Draw);
		auto ReleaseResources_RenderThread() -> void;

	private:
		auto EnsureCommonResources_RenderThread(FRHICommandListImmediate& CommandList) -> bool;
		auto PrepareDraw(FRHICommandListImmediate& Commands, const FRenderParameters& Parameters,
			bool bProduction, FPreparedDraw& Draw, std::span<const FForwardLocalLightUniform> Lights) -> bool;
		template<typename PassType>
		auto RecordDraw(FRHICommandListImmediate& Commands, const FPreparedDraw& Draw,
			const PassType& PassParameters) -> void;
		struct FState;

		FFullscreenGeometryResources& FullscreenGeometry;
		std::unique_ptr<FState> State;
	};

	static_assert(sizeof(FDeferredDirectionalLightingRenderer::FViewUniform) == 192);
	static_assert(alignof(FDeferredDirectionalLightingRenderer::FViewUniform) == 16);
} // namespace Durin
