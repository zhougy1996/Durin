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
	struct FDeferredLightingResources;
	class FFullscreenGeometryResources;
	class FRHICommandListImmediate;
	struct FSceneView;
	struct FViewInfo;
	struct FSortedLightSetSceneInfo;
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

	namespace DeferredLighting
	{
		inline constexpr uint64 BytesPerPixel = 8;
		inline constexpr auto CalculateTargetBytes(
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
			uint32 StandardDeferredStart = UINT32_MAX;
			FVector2f ViewOrigin{};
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
		};

		static_assert(sizeof(FViewUniform) == 192);
		static_assert(alignof(FViewUniform) == 16);

		RENDERER_API auto PrepareResources(FRHICommandListImmediate& Commands, FFullscreenGeometryResources& Geometry,
			FDeferredLightingResources& Resources, FViewResourcePreparation::FBatch& Preparation,
			bool bProduction, bool bIsolated, bool bLightVolumes) -> bool;

		struct FPreparedDraw;
		auto PrepareIsolated(FRHICommandListImmediate& Commands, FFullscreenGeometryResources& Geometry,
			const FDeferredLightingResources& Resources, const FRenderParameters& Parameters) -> std::shared_ptr<const FPreparedDraw>;
		auto PrepareProduction(FRHICommandListImmediate& Commands, FFullscreenGeometryResources& Geometry,
			const FDeferredLightingResources& Resources, const FRenderParameters& Parameters, const FViewInfo& View,
			const FSortedLightSetSceneInfo& SortedLightSet)
			-> std::shared_ptr<const FPreparedDraw>;
		auto DrawIsolated(FRHICommandListImmediate& Commands,
			const FDeferredDirectionalLightingPassParameters& PassParameters, const FPreparedDraw& Draw) -> void;
		void DrawProduction(FRHICommandListImmediate& Commands,
			const FProductionDeferredPassParameters& Parameters, const FPreparedDraw& Draw);
	} // namespace DeferredLighting
} // namespace Durin
