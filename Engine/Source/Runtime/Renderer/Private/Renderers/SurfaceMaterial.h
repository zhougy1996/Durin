#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialShaderMap.h"
#include "RDG/RDGParameters.h"
#include "Renderers/MaterialShaderInputs.h"
#include "GPUScene.h"
#include "Renderers/ViewUniformBuffer.h"
#include "Renderers/BasePassRendering.h"
#include "Renderers/SingleLayerWaterPass.h"

#include "Materials/MaterialRenderProxy.h"
#include "DefaultTextures.h"
#include "RHICommandList.h"
#include "RHIResources.h"
#include "Shader/MaterialShader.h"

#define DURIN_STATIC_MATERIAL_PARAMETER(Uniform, MemberName, SlangType, BindingType, Optional) \
	PRIVATE_MATERIAL_PARAMETER(MemberName, SlangType, BindingType, Optional, \
		Member.StaticUniform = ::Durin::MakeStaticUniformMember<Uniform, offsetof(Uniform, MemberName), ::Durin::ERHIBindingType::BindingType>();)

namespace Durin
{
	class FScene;
	class FDefaultTextureResources;

	namespace RendererPrivate
	{
		class FSurfaceFragmentShader final : public FMeshMaterialShader
		{
		public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::Forward,
				.GetRequiredProperties = MaterialShaderInputs::LitSurface, .GeometryUsage = 255, .PassUsage = 1}; }

			BEGIN_SHADER_PARAMETERS()
#define MATERIAL_PARAMETER(Name, Type, Binding, Optional) \
	DURIN_STATIC_MATERIAL_PARAMETER(::Durin::FBasePassUniformParameters, Name, Type, Binding, Optional)
#include "Material/SurfaceParameters.inl"
#undef MATERIAL_PARAMETER
#include "Renderers/MeshViewParameters.inl"
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_MESH_MATERIAL_SHADER(FSurfaceFragmentShader,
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

			BEGIN_SHADER_PARAMETERS()
#define MATERIAL_PARAMETER(Name, Type, Binding, Optional) \
	DURIN_STATIC_MATERIAL_PARAMETER(::Durin::FBasePassUniformParameters, Name, Type, Binding, Optional)
#include "Material/SurfaceParameters.inl"
#undef MATERIAL_PARAMETER
#include "Renderers/MeshViewParameters.inl"
#define MATERIAL_PARAMETER(Name, Type, Binding, Optional) \
	DURIN_STATIC_MATERIAL_PARAMETER(::Durin::FSingleLayerWaterPassUniformParameters, Name, Type, Binding, Optional)
#include "Material/SingleLayerWaterParameters.inl"
#undef MATERIAL_PARAMETER
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_MESH_MATERIAL_SHADER(FSingleLayerWaterFragmentShader,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment, "SingleLayerWaterFragmentMain");
		};

		class FSingleLayerWaterDepthFragmentShader final : public FMeshMaterialShader
		{
		public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::SingleLayerWaterDepth,
				.GetRequiredProperties = MaterialShaderInputs::OpacityMask, .GeometryUsage = 255, .PassUsage = 16, .BlendModes = 3,
				.PassSource = "Material/SingleLayerWaterDepthPass"}; }

			BEGIN_SHADER_PARAMETERS()
#include "Renderers/MeshViewParameters.inl"
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_MESH_MATERIAL_SHADER(FSingleLayerWaterDepthFragmentShader,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment, "SingleLayerWaterDepthFragmentMain");
		};

		class FSurfaceOpaqueShadowFragmentShader final : public FMeshMaterialShader
		{
		public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::Shadow,
				.GetRequiredProperties = MaterialShaderInputs::OpacityMask, .GeometryUsage = 255, .PassUsage = 4, .BlendModes = 5}; }

			DURIN_DECLARE_MESH_MATERIAL_SHADER(FSurfaceOpaqueShadowFragmentShader,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment,
				"ShadowFragmentMain");
		};

		class FSurfaceMaskedShadowFragmentShader final : public FMeshMaterialShader
		{
		public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::Shadow,
				.GetRequiredProperties = MaterialShaderInputs::OpacityMask, .GeometryUsage = 255, .PassUsage = 4, .BlendModes = 2}; }

			BEGIN_SHADER_PARAMETERS()
#include "Renderers/MeshViewParameters.inl"
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_MESH_MATERIAL_SHADER(FSurfaceMaskedShadowFragmentShader,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment,
				"ShadowFragmentMain");
		};

		auto PrepareCompiledSurfaceMaterial(
			const FMaterialShaderBindingLayout& Layout,
			const FRHIUniformBufferRange& MaterialBuffer,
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
