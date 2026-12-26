#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialShaderMap.h"
#include "RDG/RDGParameters.h"
#include "Renderers/MaterialShaderInputs.h"
#include "GPUSceneParameters.h"
#include "Renderers/InstanceCullingDrawParams.h"

#include "Materials/MaterialRenderProxy.h"
#include "DefaultTextures.h"
#include "RHICommandList.h"
#include "RHIResources.h"
#include "Shader/MaterialShader.h"

namespace Durin
{
	struct FShaderBindingState;
	class FScene;
	class FDefaultTextureResources;

	namespace RendererPrivate
	{
		RENDERER_API auto ResolveSurfaceStaticUniform(FShaderParameterField& Field) -> bool;

		class FSurfaceFragmentShader final : public FMeshMaterialShader
		{
		public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::Forward,
				.GetRequiredProperties = MaterialShaderInputs::LitSurface, .GeometryUsage = 255, .PassUsage = 1}; }

			BEGIN_SHADER_PARAMETERS(FSurfaceFragmentShader)
				MATERIAL_PARAMETER(Material, Material, ConstantBuffer<MaterialUniform>, UniformBuffer, UniformBufferDynamic, true, Draw);
#include "Material/SurfaceParameters.inl"
#include "Material/ViewParameters.inl"
#include "Material/GPUSceneParameters.inl"
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_MESH_MATERIAL_SHADER(FSurfaceFragmentShader, ResolveSurfaceStaticUniform,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment,
				"FragmentMain");
		};

		class FSingleLayerWaterFragmentShader final : public FMeshMaterialShader
		{
		public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::SingleLayerWater,
				.GetRequiredProperties = MaterialShaderInputs::SurfacePixel, .GeometryUsage = 255, .PassUsage = 16, .BlendModes = 3,
				.PassSource = "Material/SingleLayerWaterPass"}; }

			BEGIN_SHADER_PARAMETERS(FSingleLayerWaterFragmentShader)
				MATERIAL_PARAMETER(Material, Material, ConstantBuffer<MaterialUniform>, UniformBuffer, UniformBufferDynamic, true, Draw);
#include "Material/SurfaceParameters.inl"
#include "Material/ViewParameters.inl"
#include "Material/GPUSceneParameters.inl"
#include "Material/SingleLayerWaterParameters.inl"
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_MESH_MATERIAL_SHADER(FSingleLayerWaterFragmentShader, ResolveSurfaceStaticUniform,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment, "SingleLayerWaterFragmentMain");
		};

		class FSingleLayerWaterDepthFragmentShader final : public FMeshMaterialShader
		{
		public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::SingleLayerWaterDepth,
				.GetRequiredProperties = MaterialShaderInputs::OpacityMask, .GeometryUsage = 255, .PassUsage = 16, .BlendModes = 3,
				.PassSource = "Material/SingleLayerWaterDepthPass"}; }

			BEGIN_SHADER_PARAMETERS(FSingleLayerWaterDepthFragmentShader)
				MATERIAL_PARAMETER(Material, Material, ConstantBuffer<MaterialUniform>, UniformBuffer, UniformBufferDynamic, true, Draw);
#include "Material/ViewParameters.inl"
#include "Material/GPUSceneParameters.inl"
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_MESH_MATERIAL_SHADER(FSingleLayerWaterDepthFragmentShader, ResolveSurfaceStaticUniform,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment, "SingleLayerWaterDepthFragmentMain");
		};

		class FSurfaceOpaqueShadowFragmentShader final : public FMeshMaterialShader
		{
		public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::Shadow,
				.GetRequiredProperties = MaterialShaderInputs::OpacityMask, .GeometryUsage = 255, .PassUsage = 4, .BlendModes = 5}; }

			DURIN_DECLARE_MESH_MATERIAL_SHADER(FSurfaceOpaqueShadowFragmentShader, ResolveSurfaceStaticUniform,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment,
				"ShadowFragmentMain");
		};

		class FSurfaceMaskedShadowFragmentShader final : public FMeshMaterialShader
		{
		public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::Shadow,
				.GetRequiredProperties = MaterialShaderInputs::OpacityMask, .GeometryUsage = 255, .PassUsage = 4, .BlendModes = 2}; }

			BEGIN_SHADER_PARAMETERS(FSurfaceMaskedShadowFragmentShader)
				MATERIAL_PARAMETER(Material, Material, ConstantBuffer<MaterialUniform>, UniformBuffer, UniformBufferDynamic, true, Draw);
#include "Material/ViewParameters.inl"
#include "Material/GPUSceneParameters.inl"
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_MESH_MATERIAL_SHADER(FSurfaceMaskedShadowFragmentShader, ResolveSurfaceStaticUniform,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment,
				"ShadowFragmentMain");
		};

		// Non-owning shader bindings. Sources outlive recording; RHI commands copy their payload.
		struct FMeshDrawShaderBindings
		{
			std::vector<FRHIShaderParameterResource> Parameters;
			auto SetOnCommandList(FRHICommandList& Commands, FShaderBindingState& State) const -> void;
			auto operator==(const FMeshDrawShaderBindings&) const -> bool = default;
		};

		auto PrepareCompiledSurfaceMaterial(
			const FMaterialShaderBindingLayout& Layout,
			const FRHIUniformBufferRange& MaterialBuffer,
			const FRHIUniformBufferRange& View,
			std::span<const FRHIUniformBufferRange> Collections,
			std::vector<FRHIShaderParameterResource>& Resources) -> bool;

		class FSurfaceMaterialResources final
		{
		public:
			explicit FSurfaceMaterialResources(FDefaultTextureResources& InDefaultTextures);

			FSurfaceMaterialResources(const FSurfaceMaterialResources&) = delete;
			auto operator=(const FSurfaceMaterialResources&)
				-> FSurfaceMaterialResources& = delete;

			void UpdateDeferredMaterials(FRHICommandListImmediate& Commands);
			static auto ResolveCollectionUniforms(const FScene* Scene, const FMaterialShaderMap& Map,
				std::vector<FRHIUniformBufferRange>& Ranges) -> bool;
			auto GetFallbackSampler_RenderThread() -> FRHISampler*;

		private:
			auto Publish(FRHICommandListImmediate& Commands, const std::shared_ptr<const FMaterialShaderMap>& Map, FUniformExpressionCache& Cache) -> void;
			FDefaultTextureResources& DefaultTextures;
		};

	} // namespace RendererPrivate
} // namespace Durin
