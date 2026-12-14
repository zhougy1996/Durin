#pragma once

#include "CoreMinimal.h"

#include "Math/DurinMath.h"
#include "RendererAPI.h"
#include "Renderers/DirectionalLightParameters.h"
#include "Renderers/SceneViewPreparation.h"
#include "Shader/GlobalShader.h"
#include "Renderers/ViewUniformBuffer.h"
#include "RDG/RDGParameterStruct.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "RHIResources.h"
#include "Shader/Shader.h"

namespace Durin
{
	struct FDeferredLightingResources;
	struct FDeferredLightingFeatureInputs;
	class FFullscreenGeometryResources;
	class FRDGBuilder;
	class FRHICommandListImmediate;
	struct FViewInfo;
	struct FSortedLightSetSceneInfo;
	struct FSceneTextures;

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
			RDG_SHADER_CPU_FIELD(bool, bEnabled)
		END_RDG_SHADER_PARAMETER_STRUCT()
	};
	using FDeferredShadowParameters = FDeferredShadowShaderParameters::FParameters;

	struct FDeferredVisibilityShaderParameters
	{
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FDeferredVisibilityShaderParameters, "FDeferredVisibilityParameters", ERDGPassType::Graphics)
			RDG_SHADER_TEXTURE_SRV(ContactVisibility, "Texture2D<float>")
			RDG_SHADER_TEXTURE_SRV(VolumetricCloudVisibility, "Texture2D<float>")
			RDG_SHADER_CPU_FIELD(bool, bContactEnabled)
			RDG_SHADER_CPU_FIELD(bool, bCloudEnabled)
		END_RDG_SHADER_PARAMETER_STRUCT()
	};
	using FDeferredVisibilityParameters = FDeferredVisibilityShaderParameters::FParameters;

	struct FDeferredAOShaderParameters
	{
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FDeferredAOShaderParameters, "FDeferredAOParameters", ERDGPassType::Graphics)
			RDG_SHADER_TEXTURE_SRV(GroundTruthAmbientOcclusionRaw, "Texture2D<float>")
			RDG_SHADER_TEXTURE_SRV(GroundTruthAmbientOcclusionFiltered, "Texture2D<float>")
			RDG_SHADER_TEXTURE_SRV(GroundTruthAmbientOcclusionResolved, "Texture2D<float>")
			RDG_SHADER_TEXTURE_SRV(GroundTruthAmbientOcclusionSelector, "Texture2D<float>")
			RDG_SHADER_CPU_FIELD(bool, bEnabled)
			RDG_SHADER_CPU_FIELD(bool, bHalfResolution)
		END_RDG_SHADER_PARAMETER_STRUCT()
	};
	using FDeferredAOParameters = FDeferredAOShaderParameters::FParameters;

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

	struct FDeferredCompositionShaderParameters
	{
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FDeferredCompositionShaderParameters, "FDeferredCompositionInputs", ERDGPassType::Graphics)
			RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(Lighting)
			RDG_SHADER_STRUCT_INCLUDE(FDeferredLocalLightParameters, LocalLighting)
			RDG_SHADER_STRUCT_INCLUDE(FDeferredGBufferShaderParameters, GBuffer)
			RDG_SHADER_STRUCT_INCLUDE(FDeferredAOShaderParameters, AmbientOcclusion)
			RDG_SHADER_STRUCT_INCLUDE(FDeferredEnvironmentShaderParameters, Environment)
		END_RDG_SHADER_PARAMETER_STRUCT()
	};

	// Prepared once per view. Only the relevant subset is submitted to each raster pass.
	struct FDeferredLightingShaderParameters
	{
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FDeferredLightingShaderParameters, "FDeferredDirectionalLightingPassResources", ERDGPassType::Graphics)
			RDG_SHADER_STRUCT_INCLUDE(FDeferredCompositionShaderParameters, Composition)
			RDG_SHADER_STRUCT_INCLUDE(FDeferredShadowShaderParameters, Shadow)
			RDG_SHADER_STRUCT_INCLUDE(FDeferredVisibilityShaderParameters, Visibility)
		END_RDG_SHADER_PARAMETER_STRUCT()
	};
	using FDeferredDirectionalLightingPassResources = FDeferredLightingShaderParameters::FParameters;

	class FDeferredDirectionalLightPS final : public FGlobalShader
	{
	public:
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FDeferredDirectionalLightPS, "FDeferredDirectionalLightParameters", ERDGPassType::Graphics)
			RDG_SHADER_UNIFORM_BUFFER_REF(FViewUniformShaderParameters, View)
			RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(Directional)
			RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(Lighting)
			RDG_SHADER_STRUCT_INCLUDE(FDeferredGBufferShaderParameters, GBuffer)
			RDG_SHADER_STRUCT_INCLUDE(FDeferredShadowShaderParameters, Shadow)
			RDG_SHADER_STRUCT_INCLUDE(FDeferredVisibilityShaderParameters, Visibility)
			RENDER_TARGET_BINDING_SLOTS()
		END_RDG_SHADER_PARAMETER_STRUCT()
		DURIN_DECLARE_GLOBAL_SHADER(FDeferredDirectionalLightPS, FGlobalShader, "/Engine/DeferredDirectionalLighting",
			EShaderFrequency::Fragment, "DirectionalLightMain");
	};

	class FDeferredProductionFragmentShader final : public FGlobalShader
	{
	public:
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FDeferredProductionFragmentShader, "FProductionDeferredPassParameters", ERDGPassType::Graphics)
			RDG_SHADER_UNIFORM_BUFFER_REF(FViewUniformShaderParameters, View)
			RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(Deferred)
			RDG_SHADER_STRUCT_INCLUDE(FDeferredCompositionShaderParameters, Inputs)
			RENDER_TARGET_BINDING_SLOTS()
		END_RDG_SHADER_PARAMETER_STRUCT()
		DURIN_DECLARE_GLOBAL_SHADER(FDeferredProductionFragmentShader, FGlobalShader, "/Engine/DeferredProductionLighting",
			EShaderFrequency::Fragment, "ProductionFragmentMain");
	};
	using FProductionDeferredPassParameters = FDeferredProductionFragmentShader::FParameters;

	class FDeferredIsolatedCompositionPS final : public FGlobalShader
	{
	public:
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FDeferredIsolatedCompositionPS, "FDeferredIsolatedCompositionParameters", ERDGPassType::Graphics)
			RDG_SHADER_UNIFORM_BUFFER_REF(FViewUniformShaderParameters, View)
			RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(Deferred)
			RDG_SHADER_STRUCT_INCLUDE(FDeferredCompositionShaderParameters, Inputs)
			RDG_SHADER_STRUCT_INCLUDE(FDeferredBasePassColorParameters, BasePass)
			RENDER_TARGET_BINDING_SLOTS()
		END_RDG_SHADER_PARAMETER_STRUCT()
		DURIN_DECLARE_GLOBAL_SHADER(FDeferredIsolatedCompositionPS, FGlobalShader, "/Engine/DeferredComposition",
			EShaderFrequency::Fragment, "FragmentMain");
	};
	using FDeferredIsolatedCompositionParameters = FDeferredIsolatedCompositionPS::FParameters;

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

		struct alignas(16) FDeferredLightingUniform
		{
			uint32 DiagnosticMode = 0;
			uint32 AmbientOcclusionDebugMode = 0;
			uint32 StandardDeferredStart = UINT32_MAX;
			uint32 AmbientOcclusionDownsampleFactor = 0;
		};
		static_assert(sizeof(FDeferredLightingUniform) == 16);

		struct alignas(16) FDirectionalLightUniform
		{
			FDirectionalLightParameters Light;
			uint32 DirectionalShadowEnabled = 0;
			uint32 ContactVisibilityEnabled = 0;
			uint32 CloudVisibilityEnabled = 0;
			uint32 ContactVisibilityDebug = 0;
		};
		static_assert(offsetof(FDirectionalLightUniform, DirectionalShadowEnabled) == 32);
		static_assert(sizeof(FDirectionalLightUniform) == 48);

		RENDERER_API auto PrepareResources(FRHICommandListImmediate& Commands, FFullscreenGeometryResources& Geometry,
			FDeferredLightingResources& Resources, FViewResourcePreparation::FBatch& Preparation,
			bool bProduction, bool bIsolated, bool bLightVolumes) -> bool;

		auto AddIsolatedLightingPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
			const FDeferredLightingFeatureInputs& Inputs, const FDeferredDirectionalLightingPassResources& Lighting) -> FRDGTextureRef;
		auto HasValidLightingInputs(const FViewInfo& View, const FSceneTextures& SceneTextures) -> bool;
		void AddFullscreenLightingPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
			const FViewInfo& View, const FSceneTextures& SceneTextures, FFullscreenGeometryResources& Geometry,
			const FDeferredLightingResources& Resources);
		void AddLightVolumePass(FRDGBuilder& Graph, FRHICommandListImmediate& CommandList,
			const FViewInfo& View, const FSceneTextures& SceneTextures, const FSortedLightSetSceneInfo& SortedLightSet,
			const FDeferredLightingResources& Resources);
	} // namespace DeferredLighting
} // namespace Durin
