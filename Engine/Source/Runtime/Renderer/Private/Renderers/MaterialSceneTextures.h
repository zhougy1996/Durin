#pragma once

#include "CoreMinimal.h"
#include "RHIResources.h"
#include "RendererAPI.h"
#include "Renderers/ScreenPassTexture.h"
#include "RDG/RDG.h"
#include "RHIShaderParameters.h"
#include "Shader/Shader.h"

namespace Durin
{
	struct FMaterialShaderEntryRequest;
	struct FMaterialShaderBinding;

	class FMaterialSceneTextureParameterOwner
	{
	public:
		BEGIN_SHADER_PARAMETERS(FMaterialSceneTextureParameterOwner)
#include "Material/SceneTexturesParameters.inl"
		END_SHADER_PARAMETERS();
		static auto GetParametersMetadata() -> const FShaderParametersMetadata*
		{ return GetShaderParametersMetadataOrNull<FMaterialSceneTextureParameterOwner>(); }
	};
	struct alignas(16) FMaterialSceneTextureUniform
	{
		FVector4f Input0Viewport{0};
		FVector4f Input0TextureSize{0};
		FVector4f DepthViewport{0};
		FVector4f DepthTextureSize{0};
		std::array<FVector4f, 4> ProjectionRows{};
		FVector4f DepthParameters{0};
	};
	static_assert(sizeof(FMaterialSceneTextureUniform) == 144);
	struct FMaterialSceneTextureInputs
	{
		std::optional<FScreenPassTexture> PostProcessInput0;
		std::optional<FScreenPassTexture> SceneDepth;
		std::array<FVector4f, 4> ProjectionRows{};
		float ClearDepth = 1.f;
	};
	struct FMaterialSceneTexturePassParameters
	{
		FRDGTextureSRVRef PostProcessInput0 = nullptr;
		FRDGTextureSRVRef SceneDepth = nullptr;
		FMaterialSceneTextureUniform Uniform;
		static RENDERER_API auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*;
	};
	// Validates the declared scene reads and prepares their shader parameters.
	RENDERER_API auto TryFillMaterialSceneTextureParameters(FRDGBuilder& Graph,
		const FMaterialShaderEntryRequest& Entry, const FMaterialSceneTextureInputs& Inputs,
		FMaterialSceneTexturePassParameters& OutParameters) -> bool;
	RENDERER_API auto MaterialSceneTextureUV(FVector2f ViewportUV, FIntPoint TextureExtent,
		FIntPoint ViewMin, FIntPoint ViewSize) -> FVector2f;
	struct FMaterialSceneTextureBindings
	{
		std::array<std::optional<size_t>, 2> TextureIndices;
		std::array<FSamplerRHIRef, 2> Samplers;
		FRHIUniformBufferRange Uniform;
		std::vector<FRHIShaderParameterResource> Parameters;
	};
	RENDERER_API auto PrepareMaterialSceneTextureBindings(FRHICommandListImmediate& Commands,
		std::span<const FMaterialShaderBinding> Bindings, const FMaterialSceneTexturePassParameters& Scene)
		-> std::expected<FMaterialSceneTextureBindings, std::string>;
	RENDERER_API auto ResolveMaterialSceneTextureViews(const FMaterialSceneTextureBindings& Bindings,
		const FMaterialSceneTexturePassParameters& Scene,
		std::vector<FRHIShaderParameterResource>& Parameters) -> bool;
}
