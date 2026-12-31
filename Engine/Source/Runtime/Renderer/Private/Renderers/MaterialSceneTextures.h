#pragma once

#include "CoreMinimal.h"
#include "RHIResources.h"
#include "RendererAPI.h"
#include "Renderers/ScreenPassTexture.h"
#include "RDG/RDG.h"
#include "RDG/RDGShaderParameterStruct.h"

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

	struct FPostProcessMaterialParameters
	{
		BEGIN_SHADER_PARAMETERS()
			DURIN_MATERIAL_PARAMETER(MaterialView, ConstantBuffer<MaterialViewUniform>, UniformBuffer, true)
#define SCENE_PARAMETER_Texture(Name, SlangType, Binding, Optional) \
			FRDGTextureSRVRef Name = nullptr; \
			PRIVATE_RDG_FIELD() \
			{ \
				auto Member = RDG_MEMBER(FParameters, Name); \
				Member.ShaderType = #SlangType; \
				Member.bOptional = Optional; \
				return Member; \
			}
#define SCENE_PARAMETER_UniformBuffer DURIN_MATERIAL_PARAMETER
#define SCENE_PARAMETER_Sampler DURIN_MATERIAL_PARAMETER
#define MATERIAL_PARAMETER(Name, SlangType, Binding, Optional) \
			SCENE_PARAMETER_##Binding(Name, SlangType, Binding, Optional)
#include "Material/SceneTexturesParameters.inl"
#undef MATERIAL_PARAMETER
#undef SCENE_PARAMETER_Sampler
#undef SCENE_PARAMETER_UniformBuffer
#undef SCENE_PARAMETER_Texture
			RENDER_TARGET_BINDING_SLOTS()
		END_SHADER_PARAMETERS()
	};

	auto TryFillMaterialSceneTextureParameters(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FShaderParameterBindings& Bindings, const FMaterialSceneTextureInputs& Inputs,
		FRDGTextureRef Target, FPostProcessMaterialParameters::FParameters& Parameters) -> bool;
}
