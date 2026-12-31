#pragma once

#include "CoreMinimal.h"
#include "Renderers/CloudShadowProjection.h"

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
	struct FReflectionCaptureBinding;
	class FDirectionalLightSceneProxy;
	namespace RendererPrivate { struct FScreenPassViewInfo; }
	class FRDGBuilder;
	class FRHICommandListImmediate;
	struct FViewInfo;
	struct FSortedLightSetSceneInfo;
	struct FSceneTextures;

	struct FDeferredGBufferShaderParameters
	{
		BEGIN_NAMED_SHADER_PARAMETERS("FDeferredGBufferParameters")
			RDG_SHADER_TEXTURE_SRV(GBufferMaterial, "Texture2D<float4>")
			RDG_SHADER_TEXTURE_SRV(GBufferNormals, "Texture2D<float4>")
			RDG_SHADER_TEXTURE_SRV(GBufferSurface, "Texture2D<float4>")
			RDG_SHADER_TEXTURE_SRV(GBufferModelData, "Texture2D<float4>")
			RDG_SHADER_TEXTURE_SRV(SceneDepth, "Texture2D<float>")
			auto IsComplete() const -> bool
			{
				return GBufferMaterial && GBufferNormals && GBufferSurface && GBufferModelData && SceneDepth;
			}
		END_SHADER_PARAMETERS()
	};
	using FDeferredGBufferParameters = FDeferredGBufferShaderParameters::FParameters;

	struct FDeferredEnvironmentShaderParameters
	{
		BEGIN_NAMED_SHADER_PARAMETERS("FDeferredEnvironmentParameters")
			RDG_SHADER_STORAGE_BUFFER_SRV(SkyIrradianceSH)
			RDG_SHADER_TEXTURE_SRV(EnvironmentPrefiltered, "TextureCube<float4>")
			RDG_SHADER_TEXTURE_SRV(EnvironmentBrdfLut, "Texture2D<float4>")
			SHADER_PARAMETER_SAMPLER(EnvironmentSampler)
		END_SHADER_PARAMETERS()
	};
	using FDeferredEnvironmentParameters = FDeferredEnvironmentShaderParameters::FParameters;

	struct FDeferredShadowShaderParameters
	{
		BEGIN_NAMED_SHADER_PARAMETERS("FDeferredShadowParameters")
			RDG_SHADER_TEXTURE_SRV(DirectionalShadowTexture, "Texture2D<float>")
			SHADER_PARAMETER_SAMPLER(DirectionalShadowSampler)
		END_SHADER_PARAMETERS()
	};
	using FDeferredShadowParameters = FDeferredShadowShaderParameters::FParameters;

	struct FDeferredVisibilityShaderParameters
	{
		BEGIN_NAMED_SHADER_PARAMETERS("FDeferredVisibilityParameters")
			RDG_SHADER_TEXTURE_SRV(ContactVisibility, "Texture2D<float>")
			RDG_SHADER_TEXTURE_SRV(VolumetricCloudVisibility, "Texture2D<float4>")
		END_SHADER_PARAMETERS()
	};

	struct FDeferredLocalLightParameters
	{
		BEGIN_NAMED_SHADER_PARAMETERS("DeferredLocalLights")
			RDG_SHADER_STORAGE_BUFFER_SRV(LocalLights)
		END_SHADER_PARAMETERS()
	};

	struct FDeferredCompositionShaderParameters
	{
		BEGIN_NAMED_SHADER_PARAMETERS("FDeferredCompositionInputs")
			SHADER_PARAMETER_UNIFORM_BUFFER(Lighting)
			SHADER_PARAMETER_STRUCT_INCLUDE(FDeferredLocalLightParameters, LocalLighting)
			SHADER_PARAMETER_STRUCT_INCLUDE(FDeferredGBufferShaderParameters, GBuffer)
			RDG_SHADER_TEXTURE_SRV(GroundTruthAmbientOcclusionResolved, "Texture2D<float>")
			bool bAmbientOcclusionEnabled = false;
			SHADER_PARAMETER_STRUCT_INCLUDE(FDeferredEnvironmentShaderParameters, Environment)
		END_SHADER_PARAMETERS()
	};

	// View-wide inputs shared by composition and the per-light draws.
	struct FDeferredDirectionalLightingPassResources
	{
		FDeferredCompositionShaderParameters::FParameters Composition{};
		FDeferredShadowParameters FallbackShadow{};
		FRDGTextureSRVRef White = nullptr;
		const std::vector<FReflectionCaptureBinding>* Reflections = nullptr;

		struct FDirectionalVisibility
		{
			FDeferredShadowParameters Shadow{};
			FRHIUniformBufferRange Lighting;
			FRDGTextureSRVRef Contact = nullptr;
			FRDGTextureSRVRef Cloud = nullptr;
			FCloudShadowProjection CloudProjection{};

			bool HasShadow() const { return Shadow.DirectionalShadowTexture && Shadow.DirectionalShadowSampler; }
		};
		std::unordered_map<const FDirectionalLightSceneProxy*, FDirectionalVisibility> DirectionalVisibility;
		auto GetDirectionalVisibility(const FDirectionalLightSceneProxy* Light) const -> const FDirectionalVisibility&
		{
			static const FDirectionalVisibility Empty{};
			const auto It = DirectionalVisibility.find(Light);
			return It != DirectionalVisibility.end() ? It->second : Empty;
		}
	};

	class FDeferredDirectionalLightPS final : public FGlobalShader
	{
	public:
		BEGIN_NAMED_SHADER_PARAMETERS("FDeferredDirectionalLightParameters")
			RDG_SHADER_UNIFORM_BUFFER_REF(FViewUniformShaderParameters, View)
			SHADER_PARAMETER_UNIFORM_BUFFER(Directional)
			SHADER_PARAMETER_UNIFORM_BUFFER(Lighting)
			SHADER_PARAMETER_STRUCT_INCLUDE(FDeferredGBufferShaderParameters, GBuffer)
			SHADER_PARAMETER_STRUCT_INCLUDE(FDeferredShadowShaderParameters, Shadow)
			SHADER_PARAMETER_STRUCT_INCLUDE(FDeferredVisibilityShaderParameters, Visibility)
			RENDER_TARGET_BINDING_SLOTS()
		END_SHADER_PARAMETERS()
		DURIN_DECLARE_GLOBAL_SHADER(FDeferredDirectionalLightPS, FGlobalShader, "/Engine/DeferredDirectionalLighting",
			EShaderFrequency::Fragment, "DirectionalLightMain");
	};

	class FDeferredProductionFragmentShader final : public FGlobalShader
	{
	public:
		BEGIN_NAMED_SHADER_PARAMETERS("FProductionDeferredPassParameters")
			RDG_SHADER_UNIFORM_BUFFER_REF(FViewUniformShaderParameters, View)
			SHADER_PARAMETER_UNIFORM_BUFFER(Deferred)
			SHADER_PARAMETER_STRUCT_INCLUDE(FDeferredCompositionShaderParameters, Inputs)
			RENDER_TARGET_BINDING_SLOTS()
		END_SHADER_PARAMETERS()
		DURIN_DECLARE_GLOBAL_SHADER(FDeferredProductionFragmentShader, FGlobalShader, "/Engine/DeferredProductionLighting",
			EShaderFrequency::Fragment, "ProductionFragmentMain");
	};
	using FProductionDeferredPassParameters = FDeferredProductionFragmentShader::FParameters;

	namespace DeferredLighting
	{
		struct alignas(16) FDeferredLightingUniform
		{
			uint32 StandardDeferredStart = 0;
			uint32 AmbientOcclusionEnabled = 0;
		};
		static_assert(sizeof(FDeferredLightingUniform) == 16);

		struct alignas(16) FDirectionalLightUniform
		{
			FDirectionalLightParameters Light;
			uint32 DirectionalShadowEnabled = 0;
			uint32 ContactVisibilityEnabled = 0;
			float CloudShadowStrength = 0;
			uint32 ContactVisibilityDebug = 0;
			FCloudShadowProjection CloudProjection{};
		};
		static_assert(offsetof(FDirectionalLightUniform, DirectionalShadowEnabled) == 32);
		static_assert(sizeof(FDirectionalLightUniform) == 96);

		RENDERER_API auto PrepareResources(FRHICommandListImmediate& Commands, const RendererPrivate::FScreenPassViewInfo& Screen,
			FDeferredLightingResources& Resources,
			bool bLightVolumes, bool bReflections) -> bool;

		auto HasValidLightingInputs(const FViewInfo& View, const FSceneTextures& SceneTextures,
			const FDeferredDirectionalLightingPassResources& Lighting) -> bool;
		void AddFullscreenLightingPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
			const FViewInfo& View, const FSceneTextures& SceneTextures, const RendererPrivate::FScreenPassViewInfo& Screen,
			const FDeferredLightingResources& Resources, const FDeferredDirectionalLightingPassResources& Lighting);
		void AddLightVolumePass(FRDGBuilder& Graph, FRHICommandListImmediate& CommandList,
			const FViewInfo& View, const FSceneTextures& SceneTextures, const FSortedLightSetSceneInfo& SortedLightSet,
			const FDeferredLightingResources& Resources, const FDeferredGBufferParameters& GBuffer);
	} // namespace DeferredLighting
} // namespace Durin
