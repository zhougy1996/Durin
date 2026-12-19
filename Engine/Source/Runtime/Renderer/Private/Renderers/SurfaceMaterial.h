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
		class FSurfaceParameterProviders
		{
		public:
			BEGIN_SHADER_PARAMETERS(FSurfaceParameterProviders)
                MATERIAL_PARAMETER(Material, Material, ConstantBuffer<MaterialUniform>, UniformBuffer, UniformBufferDynamic, true, Draw);
#include "Material/SurfaceParameters.inl"
#include "Material/ViewParameters.inl"
#include "Material/PrimitiveParameters.inl"
#include "Material/SplineParameters.inl"
#include "Material/HitProxyParameters.inl"
#include "Material/SceneTexturesParameters.inl"
#include "Material/SingleLayerWaterParameters.inl"
			END_SHADER_PARAMETERS();
            static auto GetParametersMetadata() -> const FShaderParametersMetadata*
            { return GetShaderParametersMetadataOrNull<FSurfaceParameterProviders>(); }
		};

		RENDERER_API auto ResolveSurfaceBinding(FMaterialShaderBindingLayout::FEntry& Entry) -> bool;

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
#include "Material/PrimitiveParameters.inl"
#include "Material/GPUSceneParameters.inl"
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_MESH_MATERIAL_SHADER(FSurfaceFragmentShader, ResolveSurfaceBinding,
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
#include "Material/PrimitiveParameters.inl"
#include "Material/GPUSceneParameters.inl"
#include "Material/SingleLayerWaterParameters.inl"
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_MESH_MATERIAL_SHADER(FSingleLayerWaterFragmentShader, ResolveSurfaceBinding,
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
#include "Material/PrimitiveParameters.inl"
#include "Material/GPUSceneParameters.inl"
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_MESH_MATERIAL_SHADER(FSingleLayerWaterDepthFragmentShader, ResolveSurfaceBinding,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment, "SingleLayerWaterDepthFragmentMain");
		};

		class FSurfaceOpaqueShadowFragmentShader final : public FMeshMaterialShader
		{
		public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::Shadow,
				.GetRequiredProperties = MaterialShaderInputs::OpacityMask, .GeometryUsage = 255, .PassUsage = 4, .BlendModes = 5}; }

			DURIN_DECLARE_MESH_MATERIAL_SHADER(FSurfaceOpaqueShadowFragmentShader, ResolveSurfaceBinding,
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
#include "Material/PrimitiveParameters.inl"
#include "Material/GPUSceneParameters.inl"
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_MESH_MATERIAL_SHADER(FSurfaceMaskedShadowFragmentShader, ResolveSurfaceBinding,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment,
				"ShadowFragmentMain");
		};

		enum class ESurfaceBindingMode : uint8 { Direct, MeshDrawCommand };

		// Non-owning shader bindings. Sources outlive recording; RHI commands copy their payload.
		struct FMeshDrawShaderBindings
		{
			FRHIShader* Shader = nullptr;
			std::vector<FRHIShaderParameterResource> Parameters;
			struct FStaticBinding
			{
				ERHIUniformBufferStaticSlot Slot;
				uint32 SetIndex, BindingIndex;
				ERHIBindingType Type = ERHIBindingType::UniformBufferDynamic;
				uint32 ResourceIndex = INDEX_NONE_U32;
				auto operator==(const FStaticBinding&) const -> bool = default;
			};
			std::vector<FStaticBinding> StaticBindings;
			FMeshDrawShaderBindings() = default;
			auto GetShader() const -> FRHIShader* { return Shader; }
			auto GetResources() const -> std::span<const FRHIShaderParameterResource> { return Parameters; }
			RENDERER_API auto SetOnCommandList(FRHICommandList& Commands, FShaderBindingState& State) const -> bool;
			RENDERER_API auto operator==(const FMeshDrawShaderBindings& Other) const -> bool;
			explicit operator bool() const { return Shader != nullptr; }
		};

		RENDERER_API auto PrepareCompiledSurfaceMaterial(
			FRHIShader* Shader, const FMaterialShaderBindingLayout& Layout,
			const FRHIUniformBufferRange& MaterialBuffer,
			const FRHIUniformBufferRange& Lighting,
			const FRHIUniformBufferRange& HitProxy,
			const FRHIUniformBufferRange& View,
			const FRHIUniformBufferRange& Primitive,
			std::span<const FRHIUniformBufferRange> Collections,
			FMeshDrawShaderBindings& OutBindings, ESurfaceBindingMode Mode = ESurfaceBindingMode::Direct) -> bool;
		RENDERER_API auto PrepareCompiledSurfaceMaterial(
			FRHIShader* Shader, const FMaterialShaderBindingLayout& Layout,
			const FRHIUniformBufferRange& MaterialBuffer,
			const FRHIUniformBufferRange& Lighting,
			const FRHIUniformBufferRange& HitProxy,
			const FRHIUniformBufferRange& View,
			const FRHIUniformBufferRange& Primitive,
			FMeshDrawShaderBindings& OutBindings) -> bool;

		class FSurfaceMaterialResources final
		{
		public:
			explicit FSurfaceMaterialResources(FDefaultTextureResources& InDefaultTextures);
			~FSurfaceMaterialResources();

			FSurfaceMaterialResources(const FSurfaceMaterialResources&) = delete;
			auto operator=(const FSurfaceMaterialResources&)
				-> FSurfaceMaterialResources& = delete;

			void UpdateDeferredMaterials(FRHICommandListImmediate& Commands);
			static auto ResolveCollectionUniforms_RenderThread(const FScene* Scene, const FMaterialShaderMap& Map,
				std::vector<FRHIUniformBufferRange>& Ranges) -> bool;
			auto ReleaseResources_RenderThread() -> void;
			auto GetFallbackSampler_RenderThread() -> FRHISampler*;

		private:
			auto Publish(FRHICommandListImmediate& Commands, const FMaterial& Material, FUniformExpressionCache& Cache) -> void;
			struct FState;
			FDefaultTextureResources& DefaultTextures;
			std::unique_ptr<FState> State;
		};

	} // namespace RendererPrivate
} // namespace Durin
