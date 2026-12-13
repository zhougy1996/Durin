#pragma once

#include "CoreMinimal.h"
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
	struct FGPUSceneBufferSet;
	class FDefaultTextureResources;

	namespace RendererPrivate
	{
		enum class ESurfaceMaterialPass : uint8
		{
			OpaqueShadow,
			MaskedShadow,
			Forward,
			GBuffer,
			PostProcess,
			Background,
		};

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
#include "Material/SkyParameters.inl"
#include "Material/SingleLayerWaterParameters.inl"
			END_SHADER_PARAMETERS();
            static auto GetParametersMetadata() -> const FShaderParametersMetadata*
            { return GetShaderParametersMetadataOrNull<FSurfaceParameterProviders>(); }
		};

        // Storage dispatch is local to this adapter; field identity comes from owner metadata.
        class FCompiledSurfaceBindingLayout
        {
        public:
            enum class EStorage : uint8 { Structure, Texture, Sampler, Collection, StaticStorage, StaticOffset };
            struct FEntry : FMaterialShaderBinding
            {
                EStorage Storage = EStorage::Structure;
                std::optional<FShaderParameterBinding> StructureBinding;
                ERHIUniformBufferStaticSlot StaticSlot = ERHIUniformBufferStaticSlot::Count;
                uint32 StaticResourceIndex = INDEX_NONE_U32;
            };
            FCompiledSurfaceBindingLayout() = default;
            RENDERER_API explicit FCompiledSurfaceBindingLayout(std::span<const FMaterialShaderBinding> Bindings);
            auto WithoutSceneInputs() const -> FCompiledSurfaceBindingLayout
            { auto R = *this; std::erase_if(R.Entries, [](const auto& E) { return E.OwnerName == "SceneTextures"; }); return R; }
            auto IsValid() const -> bool { return bValid; }
            auto GetEntries() const -> std::span<const FEntry> { return Entries; }
        private:
            bool bValid = false;
            std::vector<FEntry> Entries;
        };

        class FCompiledSurfaceMaterialShader : public FMaterialShader
        {
        public:
            using FMaterialShader::FMaterialShader;
            auto GetSurfaceLayout() const -> const FCompiledSurfaceBindingLayout& { return SurfaceLayout; }
        protected:
            auto OnAcceptedParameterBindings() -> void override
            { SurfaceLayout = FCompiledSurfaceBindingLayout(GetAcceptedParameterBindings()); }
        private:
            FCompiledSurfaceBindingLayout SurfaceLayout;
        };

		class FSurfaceFragmentShader final : public FCompiledSurfaceMaterialShader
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

			DURIN_DECLARE_MATERIAL_SHADER(FSurfaceFragmentShader, FCompiledSurfaceMaterialShader,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment,
				"FragmentMain");
		};

		class FSkydomeMaterialShader final : public FCompiledSurfaceMaterialShader
		{
		public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::SkyBackground,
				.GetRequiredProperties = MaterialShaderInputs::Emissive, .GeometryUsage = 255, .PassUsage = 1, .BlendModes = 1}; }
			static auto ShouldCompileMaterialPermutation(const FMaterialShaderPermutationParameters& P) -> bool
			{ return P.Properties.ShadingModel == EMaterialShadingModel::Unlit; }

			BEGIN_SHADER_PARAMETERS(FSkydomeMaterialShader)
				MATERIAL_PARAMETER(Material, Material, ConstantBuffer<MaterialUniform>, UniformBuffer, UniformBufferDynamic, true, Draw);
#include "Material/ViewParameters.inl"
#include "Material/PrimitiveParameters.inl"
#include "Material/SkyParameters.inl"
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_MATERIAL_SHADER(FSkydomeMaterialShader, FCompiledSurfaceMaterialShader,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment, "SkydomeMain");
		};

		class FSingleLayerWaterFragmentShader final : public FCompiledSurfaceMaterialShader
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

			DURIN_DECLARE_MATERIAL_SHADER(FSingleLayerWaterFragmentShader, FCompiledSurfaceMaterialShader,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment, "SingleLayerWaterFragmentMain");
		};

		class FSingleLayerWaterDepthFragmentShader final : public FCompiledSurfaceMaterialShader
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

			DURIN_DECLARE_MATERIAL_SHADER(FSingleLayerWaterDepthFragmentShader, FCompiledSurfaceMaterialShader,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment, "SingleLayerWaterDepthFragmentMain");
		};

		class FSurfaceOpaqueShadowFragmentShader final : public FMaterialShader
		{
		public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::Shadow,
				.GetRequiredProperties = MaterialShaderInputs::OpacityMask, .GeometryUsage = 255, .PassUsage = 4, .BlendModes = 5}; }

			DURIN_DECLARE_MATERIAL_SHADER(FSurfaceOpaqueShadowFragmentShader, FMaterialShader,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment,
				"ShadowFragmentMain");
		};

		class FSurfaceMaskedShadowFragmentShader final : public FCompiledSurfaceMaterialShader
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

			DURIN_DECLARE_MATERIAL_SHADER(FSurfaceMaskedShadowFragmentShader, FCompiledSurfaceMaterialShader,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment,
				"ShadowFragmentMain");
		};

		struct FResolvedSurfaceMaterial
		{
			bool bCompiledLayout = false;
			bool bError = false;
			std::vector<FRHITexture*> CompiledTextures;
			std::vector<FRHITexture*> CompiledTextureFallbacks;
			std::vector<FRHISampler*> CompiledSamplers;
		};

		// Resolved material state and the immutable uniform shared by compatible draws.
		struct FPreparedSurfaceMaterial
		{
			FResolvedSurfaceMaterial Surface;
			FRHIUniformBufferRange Uniform;
		};

		enum class ESurfaceBindingMode : uint8 { Direct, MeshDrawCommand };

		struct FMeshDrawCommandSceneArgs;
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
			RENDERER_API auto SetOnCommandList(FRHICommandList& Commands, FShaderBindingState& State, const FMeshDrawCommandSceneArgs* Scene = nullptr) const -> bool;
			RENDERER_API auto operator==(const FMeshDrawShaderBindings& Other) const -> bool;
			explicit operator bool() const { return Shader != nullptr; }
		};

		RENDERER_API auto PrepareCompiledSurfaceMaterial(
			FRHIShader* Shader, const FCompiledSurfaceBindingLayout& Layout,
			const FResolvedSurfaceMaterial& Material,
			const FRHIUniformBufferRange& MaterialBuffer,
			const FRHIUniformBufferRange& Lighting,
			const FRHIUniformBufferRange& HitProxy,
			const FRHIUniformBufferRange& View,
			const FRHIUniformBufferRange& Primitive,
			std::span<const FRHIUniformBufferRange> Collections,
			FMeshDrawShaderBindings& OutBindings, ESurfaceBindingMode Mode = ESurfaceBindingMode::Direct,
			const FRHIUniformBufferRange& Sky = {}) -> bool;
		RENDERER_API auto PrepareCompiledSurfaceMaterial(
			FRHIShader* Shader, const FCompiledSurfaceBindingLayout& Layout,
			const FResolvedSurfaceMaterial& Material,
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

			auto Ensure_RenderThread(const FMaterialRenderData& Material) -> bool;
			auto Resolve_RenderThread(const FMaterialRenderData& Material, FResolvedSurfaceMaterial& OutMaterial) const -> bool;
			RENDERER_API auto UpdateUniformExpressionCache_RenderThread(FRHICommandListImmediate& Commands,
				const FMaterialRenderData& Material, std::span<const FRHIUniformBufferRange> Collections) const -> bool;
			auto Prepare_RenderThread(FRHICommandListImmediate& Commands, const FMaterialRenderData& Material,
				FPreparedSurfaceMaterial& OutMaterial, const FRHIUniformBufferRange& SharedUniform = {}) const -> bool;
			auto ReleaseResources_RenderThread() -> void;
			auto GetFallbackSampler_RenderThread() -> FRHISampler*;

		private:
			struct FState;
			FDefaultTextureResources& DefaultTextures;
			std::unique_ptr<FState> State;
		};

	} // namespace RendererPrivate
} // namespace Durin
