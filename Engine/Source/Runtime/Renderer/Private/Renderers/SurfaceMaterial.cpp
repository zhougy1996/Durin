#include "Renderers/SurfaceMaterial.h"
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
#include "Shader/ShaderCookedLibrary.h"

#include "Renderers/MeshRenderingCommon.h"
#include "RenderingThread.h"
#include "Resources/DefaultTextureResources.h"

namespace Durin::RendererPrivate
{
	DURIN_IMPLEMENT_MATERIAL_SHADER(FSurfaceFragmentShader);
	DURIN_IMPLEMENT_MATERIAL_SHADER(FSingleLayerWaterFragmentShader);
	DURIN_IMPLEMENT_MATERIAL_SHADER(FSingleLayerWaterDepthFragmentShader);
	DURIN_IMPLEMENT_MATERIAL_SHADER(FSurfaceMaskedShadowFragmentShader);
	DURIN_IMPLEMENT_MATERIAL_SHADER(FSurfaceOpaqueShadowFragmentShader);
	const auto GOpaqueShadowRequest = [] {
		const FShaderType* Type = &FSurfaceOpaqueShadowFragmentShader::StaticType();
		FShaderRequestRegistration Registration;
		(void)RegisterShaderRuntimeRequest({.Category = EShaderRuntimeRequestCategory::FeatureProgram,
			.Owner = "SurfaceMaterial", .Name = "Surface.OpaqueShadow"},
			EShaderRequestEligibility::GameAndEditor, Registration, std::span(&Type, 1));
		return Registration;
	}();

	struct FSurfaceMaterialResources::FState
	{
		struct FSamplerKeyHash
		{
			auto operator()(const FMaterialSamplerState& Key) const -> size_t
			{
				return static_cast<size_t>(Key.MinFilter)
					| (static_cast<size_t>(Key.MagFilter) << 8)
					| (static_cast<size_t>(Key.AddressU) << 16)
					| (static_cast<size_t>(Key.AddressV) << 24)
					| (static_cast<size_t>(Key.AddressW) << 32);
			}
		};
		// Samplers remain valid for the device lifetime, including across shader reloads.
		std::unordered_map<FMaterialSamplerState, FSamplerRHIRef, FSamplerKeyHash> Samplers;

		void EnsureSampler(const FMaterialSamplerState& Key)
		{
			auto [Entry, Inserted] = Samplers.try_emplace(Key);
			if (Inserted) Entry->second = RHICreateSampler(MakeMaterialSamplerDesc(Key));
		}

		auto FindSampler(const FMaterialSamplerState& Key) const -> FRHISampler*
		{
			const auto Entry = Samplers.find(Key);
			return Entry == Samplers.end() ? nullptr : Entry->second.GetReference();
		}
	};

	FSurfaceMaterialResources::FSurfaceMaterialResources(FDefaultTextureResources& InDefaultTextures)
		: DefaultTextures(InDefaultTextures)
		, State(std::make_unique<FState>())
	{
	}

	FSurfaceMaterialResources::~FSurfaceMaterialResources() = default;

	auto FSurfaceMaterialResources::Publish(FRHICommandListImmediate& Commands, const FMaterialRenderData& Material) -> bool
	{
		const auto& Representation = Material.Representation;
		std::vector<FRHIResource*> Resources;
		std::vector<FRHIUniformBufferResource> Members;
		const auto Textures = Representation.GetResources();
		const auto Samplers = Representation.GetSamplers();
		const auto Fallbacks = Representation.GetTextureFallbacks();
		const auto& Fields = Representation.GetLayout().Fields;
		for (size_t Index = 0; Index < Textures.size(); ++Index)
		{
			FRHITexture* Texture = Textures[Index];
			EDefaultTexture Fallback;
			switch (Fallbacks[Index])
			{
			case EMaterialTextureFallback::White: Fallback = EDefaultTexture::White; break;
			case EMaterialTextureFallback::Black: Fallback = EDefaultTexture::Black; break;
			case EMaterialTextureFallback::FlatRGNormal: Fallback = EDefaultTexture::FlatNormal; break;
			default: return false;
			}
			const auto Field = std::ranges::find_if(Fields, [&](const auto& V) {
				return V.Storage == EMaterialRenderFieldStorage::Resource && V.CompactIndex == Index;
			});
			if (Field == Fields.end()) return false;
			const bool Cube = Field->Type == EMaterialRenderValueType::TextureCube;
			const auto* Actual = Texture ? Textures[Index]->GetReferencedTexture_RenderThread() : nullptr;
			if (Actual && Actual->GetDimension() != (Cube ? ETextureDimension::TextureCube : ETextureDimension::Texture2D)) return false;
			FRHITexture* FallbackTexture = Cube ? DefaultTextures.GetCube_RenderThread(Fallback) : DefaultTextures.Get_RenderThread(Fallback);
			if (!Texture) Texture = FallbackTexture;
			State->EnsureSampler(Samplers[Index]);
			auto* Sampler = State->FindSampler(Samplers[Index]);
			if (!Texture || !Sampler || !FallbackTexture) return false;
			const uint32 FallbackIndex = static_cast<uint32>(Resources.size()) + 2;
			Resources.insert(Resources.end(), {Texture, Sampler, FallbackTexture});
			Members.insert(Members.end(), {{ERHIBindingType::Texture, FallbackIndex}, {ERHIBindingType::Sampler}, {ERHIBindingType::Texture}});
		}
		return Material.UniformExpressionCache->UpdateUniformBuffer(Commands, Representation, Resources, Members);
	}

	auto FSurfaceMaterialResources::GetFallbackSampler_RenderThread() -> FRHISampler*
	{
		check(IsInRenderingThread());
		State->EnsureSampler({});
		return State->FindSampler({});
	}

	auto FSurfaceMaterialResources::ReleaseResources_RenderThread() -> void
	{
		check(IsInRenderingThread());
		State->Samplers.clear();

	}

    FCompiledSurfaceBindingLayout::FCompiledSurfaceBindingLayout(std::span<const FMaterialShaderBinding> Bindings)
    {
        std::set<std::pair<uint32, uint32>> Seen;
        std::set<std::string> Names;
        const auto* Metadata = FSurfaceParameterProviders::GetParametersMetadata();
        for (const auto& B : Bindings)
        {
            if (B.Name.empty() || B.OwnerName.empty() || !B.ArraySize || B.ArraySize > 1024
                || B.Type > ERHIBindingType::StorageImage || B.RuntimeType > ERHIBindingType::StorageImage
                || (B.Type != B.RuntimeType && !(B.Type == ERHIBindingType::UniformBuffer && B.RuntimeType == ERHIBindingType::UniformBufferDynamic))
                || !Seen.emplace(B.SetIndex, B.BindingIndex).second || !Names.insert(B.Name).second) return;
            FEntry E; static_cast<FMaterialShaderBinding&>(E) = B;
            if (B.OwnerName == "InstanceCulling") {
                if (B.Scope != EShaderParameterBindingScope::Pass || B.ArraySize != 1) return;
                struct FStaticField { std::string_view Name; ERHIBindingType Type; EStorage Storage; };
                static constexpr FStaticField Fields[] = {
#define INSTANCE_CULLING_DRAW_OFFSET(Name) {#Name, ERHIBindingType::UniformBuffer, EStorage::StaticOffset},
#define INSTANCE_CULLING_ID_SRV(Name) {#Name, ERHIBindingType::StorageBuffer, EStorage::StaticStorage},
#include "Material/InstanceCullingStaticSlot.inl"
#undef INSTANCE_CULLING_ID_SRV
#undef INSTANCE_CULLING_DRAW_OFFSET
                };
                const auto Field = std::ranges::find(Fields, B.Name, &FStaticField::Name);
                if (Field == std::end(Fields) || Field->Type != B.RuntimeType) return;
                E.Storage = Field->Storage;
            } else if (B.QualifiedName.starts_with("Material.Texture.")) E.Storage = EStorage::Texture;
            else if (B.QualifiedName.starts_with("Material.Sampler.")) E.Storage = EStorage::Sampler;
            else if (B.QualifiedName.starts_with("Material.Collection.")) E.Storage = EStorage::Collection;
            else {
                const auto M = std::ranges::find_if(Metadata->Members, [&](const auto& V) { return V.Name && B.Name == V.Name; });
                if (M != Metadata->Members.end()) E.StructureBinding = FShaderParameterBinding{
                    B.Name, M->Offset, B.SetIndex, B.BindingIndex, B.RuntimeType, B.ArraySize, false, B.OwnerName, B.Scope};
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
                    if (B.Name == Member.ShaderBindingName) {
                        if (B.RuntimeType != Member.ShaderBindingType || B.ArraySize != Member.ArraySize) return;
                        E.StaticSlot = Uniform->StaticSlot;
                        if (Member.ShaderBindingType != ERHIBindingType::UniformBufferDynamic) E.StaticResourceIndex = ResourceIndex;
                        break;
                    }
                    if (Member.ShaderBindingType != ERHIBindingType::UniformBufferDynamic) ++ResourceIndex;
                }
                if (B.OwnerName != "Scene" && (E.StaticSlot == ERHIUniformBufferStaticSlot::Count
                    || B.Scope != EShaderParameterBindingScope::Pass)) return;
            }
            Entries.push_back(std::move(E));
        }
        bValid = true;
    }

    auto PrepareCompiledSurfaceMaterial(FRHIShader* Shader, const FCompiledSurfaceBindingLayout& Layout,
        const FRHIUniformBufferRange& MaterialBuffer,
        const FRHIUniformBufferRange& Lighting, const FRHIUniformBufferRange& HitProxy,
        const FRHIUniformBufferRange& View, const FRHIUniformBufferRange& Primitive,
        std::span<const FRHIUniformBufferRange> Collections,
        FMeshDrawShaderBindings& OutBindings, ESurfaceBindingMode Mode) -> bool
    {
        OutBindings = {};
        if (!Shader || !Layout.IsValid()) return false;
        FSurfaceParameterProviders::FParameters Values;
        Values.Material = MaterialBuffer; Values.MaterialView = View; Values.MaterialPrimitive = Primitive;
        Values.Lighting = Lighting; Values.HitProxy = HitProxy;
        const auto* Uniform = MaterialBuffer.Buffer && MaterialBuffer.Buffer->GetResourceType() == ERHIResourceType::UniformBuffer
            ? static_cast<const FRHIUniformBuffer*>(MaterialBuffer.Buffer) : nullptr;
        std::vector<FRHIShaderParameterResource> Resources;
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
            if (Mode == ESurfaceBindingMode::MeshDrawCommand && E.Scope == EShaderParameterBindingScope::Pass) {
                if (E.OwnerName == "InstanceCulling") continue;
                if (E.ArraySize != 1 || E.StaticSlot == ERHIUniformBufferStaticSlot::Count) return false;
                OutBindings.StaticBindings.push_back({E.StaticSlot, E.SetIndex, E.BindingIndex, E.RuntimeType, E.StaticResourceIndex});
                continue;
            }
            if (E.Storage == FCompiledSurfaceBindingLayout::EStorage::Structure) {
                if (!E.StructureBinding) return false;
                auto Resolved = ResolveShaderParameterResources(*FSurfaceParameterProviders::GetParametersMetadata(),
                    std::span(&*E.StructureBinding, 1), &Values);
                for (const auto& V : Resolved) {
                    if (!V.Resource) return false;
                    if ((V.Type == ERHIBindingType::UniformBuffer || V.Type == ERHIBindingType::UniformBufferDynamic)
                        && !ValidUniformRange(V.Resource, V.Offset, V.Size, E.ConstantBufferSize)) return false;
                    Resources.push_back(V);
                }
            } else {
                const uint32 I = E.ResourceIndex;
                if (E.ArraySize != 1) return false;
                if (E.Storage == FCompiledSurfaceBindingLayout::EStorage::Collection) {
                    if (I >= Collections.size()) return false;
                    const auto& Range = Collections[I];
                    if (!ValidUniformRange(Range.Buffer, Range.Offset, Range.Size, E.ConstantBufferSize)) return false;
                    R.Resource = Range.Buffer; R.Offset = Range.Offset; R.Size = Range.Size;
                } else if (E.Storage == FCompiledSurfaceBindingLayout::EStorage::Texture) {
                    if (!Member(R, I * 3)) return false;
                } else if (!Member(R, I * 3 + 1)) return false;
                if (!R.Resource) return false;
                Resources.push_back(R);
            }
        }
        OutBindings.Shader = Shader; OutBindings.Parameters = std::move(Resources);
        return true;
    }

	auto PrepareCompiledSurfaceMaterial(FRHIShader* Shader,
		const FCompiledSurfaceBindingLayout& Layout,
		const FRHIUniformBufferRange& MaterialBuffer,
		const FRHIUniformBufferRange& Lighting,
		const FRHIUniformBufferRange& HitProxy,
		const FRHIUniformBufferRange& View,
		const FRHIUniformBufferRange& Primitive,
		FMeshDrawShaderBindings& OutBindings) -> bool
	{
		return PrepareCompiledSurfaceMaterial(Shader, Layout,
			MaterialBuffer, Lighting, HitProxy, View, Primitive, {}, OutBindings);
	}

	auto FSurfaceMaterialResources::ResolveCollectionUniforms_RenderThread(const FScene* Scene,
		const FMaterialRenderData& Material, std::vector<FRHIUniformBufferRange>& Ranges) -> bool
	{
		CheckRenderingThread();
		for (const auto& Required : Material.GetActiveCollections())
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
		FMaterialRenderProxy::UpdateDeferredCachedUniformExpressions(Commands, [&](const FMaterialRenderData& Material) {
			return Publish(Commands, Material);
		});
	}

}
