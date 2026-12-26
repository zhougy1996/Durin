#include "Threading/RunnableThread.h"
#include "Renderers/SurfaceMaterial.h"
#include "Materials/MaterialShaderMap.h"
#include "Scene.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialRenderProxy.h"
#include "UniformBuffer.h"
#include "Renderers/BasePassRendering.h"
#include "RHITextureReference.h"
#include "GPUScene.h"
#include "Renderers/SingleLayerWaterPass.h"
#include "Renderers/ViewUniformBuffer.h"
#include "Profiling/Profiling.h"

#include "Renderers/MeshRenderPreparationCommon.h"
#include "RenderingThread.h"
#include "RenderResource.h"
#include "Resources/DefaultTextureResources.h"

namespace Durin::RendererPrivate
{
	DURIN_IMPLEMENT_MESH_MATERIAL_SHADER(FSurfaceFragmentShader);
	DURIN_IMPLEMENT_MESH_MATERIAL_SHADER(FSingleLayerWaterFragmentShader);
	DURIN_IMPLEMENT_MESH_MATERIAL_SHADER(FSingleLayerWaterDepthFragmentShader);
	DURIN_IMPLEMENT_MESH_MATERIAL_SHADER(FSurfaceMaskedShadowFragmentShader);
	DURIN_IMPLEMENT_MESH_MATERIAL_SHADER(FSurfaceOpaqueShadowFragmentShader);

	FSurfaceMaterialResources::FSurfaceMaterialResources(FDefaultTextureResources& InDefaultTextures)
		: DefaultTextures(InDefaultTextures)
	{
	}

	auto FSurfaceMaterialResources::Publish(FRHICommandListImmediate& Commands, const std::shared_ptr<const FMaterialShaderMap>& Map, FUniformExpressionCache& Cache) -> void
	{
		const auto Textures = Cache.Representation.GetResources();
		std::array<FRHIResource*, 2 * MaterialRenderMaxResourceCount> Resources;
		require(Textures.size() <= MaterialRenderMaxResourceCount);
		for (size_t Index = 0; Index < Textures.size(); ++Index)
		{
			const auto& Binding = Textures[Index];
			const auto& Reference = Binding.Reference;
			const bool Cube = Binding.Dimension == EMaterialTextureDimension::TextureCube;
			const auto Dimension = Cube ? ETextureDimension::TextureCube : ETextureDimension::Texture2D;
			auto* Actual = Reference ? Reference->GetReferencedTexture_RenderThread() : nullptr;
			FRHITexture* Texture = Reference.GetReference();
			if (!Actual || Reference->IsDefaultTexture() || Actual->GetDimension() != Dimension)
			{
				EDefaultTexture Fallback;
				switch (Binding.Fallback)
				{
				case EMaterialTextureFallback::White: Fallback = EDefaultTexture::White; break;
				case EMaterialTextureFallback::Black: Fallback = EDefaultTexture::Black; break;
				case EMaterialTextureFallback::FlatRGNormal: Fallback = EDefaultTexture::FlatNormal; break;
				default: require(false); continue;
				}
				Texture = Cube ? DefaultTextures.GetCube_RenderThread(Fallback) : DefaultTextures.Get_RenderThread(Fallback);
				require(Texture);
			}

			Resources[2 * Index] = Texture;
			Resources[2 * Index + 1] = Binding.Sampler ? Binding.Sampler.GetReference() : GetFallbackSampler_RenderThread();
		}
		Cache.UpdateUniformBuffer(Commands, Map, std::span(Resources).first(2 * Textures.size()));
	}

	auto FSurfaceMaterialResources::GetFallbackSampler_RenderThread() -> FRHISampler*
	{
		check(IsInRenderingThread());
		return FTextureResource::GetOrCreateSamplerState(FRHISamplerDesc::LinearRepeat());
	}

    auto ResolveSurfaceStaticUniform(FShaderParameterField& B) -> bool
    {
        if (B.OwnerName == "InstanceCulling") {
            if (B.Scope != EShaderParameterBindingScope::Pass || B.ArraySize != 1) return false;
            B.StaticUniform = FRHIShaderStaticSlotLayout::GetInstanceCullingMember(B.ShaderName, B.Type);
            return B.StaticUniform.Slot == ERHIUniformBufferStaticSlot::InstanceCulling;
        }
        // Fullscreen materials bind the view constants directly as a non-dynamic uniform buffer.
        const bool bStaticView = B.OwnerName == "View" && B.RuntimeType != ERHIBindingType::UniformBuffer;
        if (B.OwnerName == "Scene" || bStaticView || B.OwnerName == "WaterScene" || B.OwnerName == "Pass") {
            const auto* Uniform = B.OwnerName == "Scene" ? FGPUSceneResourceParameters::GetRDGParametersMetadata()
                : bStaticView ? FViewUniformShaderParameters::GetRDGParametersMetadata()
                : B.OwnerName == "WaterScene" ? FSingleLayerWaterPassUniformParameters::GetRDGParametersMetadata() : FBasePassUniformParameters::GetRDGParametersMetadata();
            uint32 ResourceIndex = 0;
            for (const auto& Member : Uniform->Members) {
                if (!Member.bShaderBinding) continue;
                if (B.ShaderName == Member.ShaderBindingName) {
                    if (B.RuntimeType != Member.ShaderBindingType || B.ArraySize != Member.ArraySize) return false;
                    B.StaticUniform.Slot = Uniform->StaticSlot;
                    if (Member.ShaderBindingType != ERHIBindingType::UniformBufferDynamic) B.StaticUniform.ResourceIndex = ResourceIndex;
                    break;
                }
                if (Member.ShaderBindingType != ERHIBindingType::UniformBufferDynamic) ++ResourceIndex;
            }
            if (B.StaticUniform.Slot == ERHIUniformBufferStaticSlot::Count || B.ArraySize != 1 || B.Scope != EShaderParameterBindingScope::Pass) return false;
        }
        return true;
    }

    auto PrepareCompiledSurfaceMaterial(const FMaterialShaderBindingLayout& Layout,
        const FRHIUniformBufferRange& MaterialBuffer,
        const FRHIUniformBufferRange& View,
        std::span<const FRHIUniformBufferRange> Collections,
        std::vector<FRHIShaderParameterResource>& Resources) -> bool
    {
        if (!Layout.IsValid()) return false;
        const auto* Uniform = MaterialBuffer.Buffer && MaterialBuffer.Buffer->GetResourceType() == ERHIResourceType::UniformBuffer
            ? static_cast<const FRHIUniformBuffer*>(MaterialBuffer.Buffer) : nullptr;
        auto Member = [&](FRHIShaderParameterResource& Resource, uint32 Index) {
            if (!Uniform || Index >= Uniform->GetLayout().Resources.size()) return false;
            Resource.Resource = MaterialBuffer.Buffer; Resource.ResourceIndex = Index; return true;
        };
        auto ValidUniformRange = [](FRHIResource* Resource, uint32 Offset, uint32 Size, uint32 Minimum) {
            if (!Resource || !Size || Size < Minimum) return false;
            const uint64 Capacity = Resource->GetResourceType() == ERHIResourceType::UniformBuffer
                ? static_cast<const FRHIUniformBuffer*>(Resource)->GetSize() : IsBufferResource(Resource)
                    ? static_cast<const FRHIBuffer*>(Resource)->GetSize() : 0;
            return Offset <= Capacity && Size <= Capacity - Offset;
        };
        for (const auto& E : Layout.GetEntries())
        {
            FRHIShaderParameterResource R;
            R.SetIndex = E.SetIndex; R.BindingIndex = E.BindingIndex; R.Type = E.RuntimeType;
            using EStorage = FMaterialShaderBindingLayout::EStorage;
            if (E.ArraySize != 1) return false;
            const uint32 I = E.ResourceIndex;
            if (E.Storage == EStorage::Texture || E.Storage == EStorage::Sampler) {
                if (!Member(R, I * 2 + (E.Storage == EStorage::Sampler))) return false;
            } else {
                if (E.Storage == EStorage::Collection && I >= Collections.size()) return false;
                const auto& Range = E.Storage == EStorage::Collection ? Collections[I]
                    : E.Storage == EStorage::View ? View : MaterialBuffer;
                if (!ValidUniformRange(Range.Buffer, Range.Offset, Range.Size, E.ConstantBufferSize)) return false;
                R.Resource = Range.Buffer; R.Offset = Range.Offset; R.Size = Range.Size;
            }
            Resources.push_back(R);
        }
        return true;
    }

	auto FSurfaceMaterialResources::ResolveCollectionUniforms(const FScene* Scene,
		const FMaterialShaderMap& Map, std::vector<FRHIUniformBufferRange>& Ranges) -> bool
	{
		check(IsInRenderingThread() || IsInWorkerThread());
		for (const auto& Required : Map.GetUniformExpressionSet().CollectionLayouts)
		{
			auto Override = Scene ? Scene->GetParameterCollectionBuffer(Required) : std::nullopt;
			auto Range = Override ? std::move(*Override) : DMaterialParameterCollection::FindDefaultResource(Required);
			if (!Range.Buffer) return false;
			Ranges.push_back(std::move(Range));
		}
		return true;
	}

	void FSurfaceMaterialResources::UpdateDeferredMaterials(FRHICommandListImmediate& Commands)
	{
		FMaterialRenderProxy::UpdateDeferredCachedUniformExpressions(Commands, [&](const std::shared_ptr<const FMaterialShaderMap>& Map, FUniformExpressionCache& Cache) {
			Publish(Commands, Map, Cache);
		});
	}

}
