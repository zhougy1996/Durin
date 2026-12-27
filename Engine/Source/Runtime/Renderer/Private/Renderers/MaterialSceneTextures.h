#pragma once

#include "CoreMinimal.h"
#include "RHIResources.h"
#include "RendererAPI.h"
#include "Renderers/ScreenPassTexture.h"
#include "RDG/RDG.h"
#include "RHIShaderParameters.h"
#include "Shader/MaterialShader.h"

namespace Durin
{

	struct alignas(16) FMaterialSceneTextureUniform
	{
		FVector4f Input0Viewport{0};
		FVector4f Input0TextureSize{0};
		FVector4f Input2Viewport{0};
		FVector4f Input2TextureSize{0};
		FVector4f Input3Viewport{0};
		FVector4f Input3TextureSize{0};
		FVector4f DepthViewport{0};
		FVector4f DepthTextureSize{0};
		FVector4f GBufferViewport{0};
		FVector4f GBufferTextureSize{0};
		FVector4f AOViewport{0};
		FVector4f AOTextureSize{0};
		std::array<FVector4f, 4> ProjectionRows{};
	};
	static_assert(sizeof(FMaterialSceneTextureUniform) == 256);
	struct FMaterialSceneTextureInputs
	{
		std::optional<FScreenPassTexture> PostProcessInput0;
		std::optional<FScreenPassTexture> PostProcessInput2;
		std::optional<FScreenPassTexture> PostProcessInput3;
		std::optional<FScreenPassTexture> SceneDepth;
		std::optional<FScreenPassTexture> GBufferMaterial;
		std::optional<FScreenPassTexture> GBufferNormals;
		std::optional<FScreenPassTexture> GBufferSurface;
		std::optional<FScreenPassTexture> AmbientOcclusion;
		std::array<FVector4f, 4> ProjectionRows{};
	};
	struct FMaterialSceneTexturePassParameters
	{
		static auto ResolveProvider(const FShaderParameterField& Field) -> FMaterialPassProvider;
		FRDGTextureSRVRef PostProcessInput0 = nullptr;
		FRDGTextureSRVRef PostProcessInput2 = nullptr;
		FRDGTextureSRVRef PostProcessInput3 = nullptr;
		FRDGTextureSRVRef MaterialSceneDepth = nullptr;
		FRDGTextureSRVRef MaterialGBufferMaterial = nullptr;
		FRDGTextureSRVRef MaterialGBufferNormals = nullptr;
		FRDGTextureSRVRef MaterialGBufferSurface = nullptr;
		FRDGTextureSRVRef MaterialAmbientOcclusion = nullptr;
		FMaterialSceneTextureUniform Uniform;
		static RENDERER_API auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*;
	};
	// Validates the declared scene reads and prepares their shader parameters.
	RENDERER_API auto TryFillMaterialSceneTextureParameters(FRDGBuilder& Graph,
		const FMaterialShaderBindingLayout& Layout, const FMaterialSceneTextureInputs& Inputs,
		FMaterialSceneTexturePassParameters& OutParameters) -> bool;
	RENDERER_API auto MaterialSceneTextureUV(FVector2f ViewportUV, FIntPoint TextureExtent,
		FIntPoint ViewMin, FIntPoint ViewSize) -> FVector2f;
	struct FMaterialSceneTextureBindings
	{
		struct FTextureBinding
		{
			uint32 SetIndex;
			uint32 BindingIndex;
			FRDGTextureSRVRef View;
		};
		std::vector<FTextureBinding> Textures;
		std::array<FSamplerRHIRef, 2> Samplers;
		FRHIUniformBufferRange Uniform;
		std::vector<FRHIShaderParameterResource> Parameters;
	};
	RENDERER_API auto PrepareMaterialSceneTextureBindings(FRHICommandListImmediate& Commands,
		const FMaterialShaderBindingLayout& Layout, const FMaterialSceneTexturePassParameters& Scene)
		-> std::expected<FMaterialSceneTextureBindings, std::string>;
	RENDERER_API auto ResolveMaterialSceneTextureViews(const FMaterialSceneTextureBindings& Bindings,
		std::vector<FRHIShaderParameterResource>& Parameters) -> void;
}
