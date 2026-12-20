#include "Scene.h"
#include "Engine/World.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialRenderTypes.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshVertexFactory.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "UniformBuffer.h"
#include "Resources/RendererResources.h"
#include "RendererModule.h"
#include "SceneRegistry.h"
#include "GPUScene.h"

#include "Components/LightComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "Engine/Actor.h"
#include "Rendering/SplineMeshSceneProxy.h"
#include "Rendering/InstancedStaticMeshSceneProxy.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "Materials/MaterialCompiledLayout.h"
#include "StaticMesh/StaticMeshResources.h"

#include "Math/Operations.h"
#include "RenderingThread.h"
#include "Profiling/Profiling.h"
#include "RHICommandList.h"
#include "RDG/RDG.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		std::atomic<size_t> GActiveSceneCount = 0;
		std::atomic<size_t> GAllocatedSceneCount = 0;

		auto TransformBounds(const FBox& Bounds, const FMatrix& Transform) -> FBox
		{
			FBox Result;
			if (!Bounds.bIsValid || !Math::IsFinite(Transform)) return Result;
			for (uint32 Corner = 0; Corner < 8; ++Corner)
			{
				const FVector3 Point(
					(Corner & 1u) != 0 ? Bounds.Max.x : Bounds.Min.x,
					(Corner & 2u) != 0 ? Bounds.Max.y : Bounds.Min.y,
					(Corner & 4u) != 0 ? Bounds.Max.z : Bounds.Min.z
				);
				const FVector4 Transformed = Transform * FVector4(Point, 1.0);
				Result.AddPoint(FVector3(Transformed));
			}
			return Result;
		}

		template<typename ComponentType>
		auto RequireComponentBoundary(ComponentType* Component, std::string_view Operation) -> void
		{
			requiref(IsInGameThread(), "{} must execute on the game thread.", Operation);
			requiref(Component != nullptr, "{} requires a component.", Operation);
			requiref(Component->IsRegistered(), "{} requires a registered component.", Operation);
		}
	} // namespace

	FScene::FScene(FRendererModule* InRenderer, ERHIFeatureLevel FeatureLevel)
		: FSceneInterface(FeatureLevel), Renderer(InRenderer), Lights(std::make_unique<FLightSceneRegistry>())
		, VolumetricClouds(std::make_unique<FVolumetricCloudSceneRegistry>())
	{
		GPUScene = CreateRenderResource<FGPUScene>();
		GActiveSceneCount.fetch_add(1, std::memory_order_relaxed);
		GAllocatedSceneCount.fetch_add(1, std::memory_order_relaxed);
	}

	auto FScene::GetRendererModule() const -> IRendererModule* { return Renderer; }

	auto FScene::GetRendererResources() const -> FRendererResources&
	{
		check(Renderer && Renderer->State);
		return Renderer->State->Resources;
	}

	FScene::~FScene()
	{
		requiref(IsInRenderingThread(), "Renderer scenes must be destroyed on the rendering thread.");
		requiref(LifecycleState.load(std::memory_order_acquire) == ELifecycleState::Released, "Renderer scenes must finish Release before destruction.");
		requiref(IsEmpty_RenderThread(), "Renderer scenes must have empty registries before destruction.");
		GAllocatedSceneCount.fetch_sub(1, std::memory_order_relaxed);
	}

    auto FScene::UpdateSkyLighting() -> void
    {
        require(IsInGameThread());
        if (auto* World = GetWorld()) World->SendAllEndOfFrameUpdates();
        if (Renderer && LifecycleState.load() == ELifecycleState::Active)
            EnqueueRenderCommand("UpdateSkyLighting", [this](FRHICommandListImmediate& Commands) {
                GetRendererResources().PendingSkyScenes.insert(this);
            });
    }

	auto FScene::AddPrimitive(DPrimitiveComponent* Primitive) -> void
	{
		RequireComponentBoundary(Primitive, "AddPrimitive");
		requiref(Primitive->GetRenderScene() == this, "AddPrimitive requires the component to target this scene.");
		requiref(Primitive->SceneProxy == nullptr, "AddPrimitive cannot publish a component twice.");
		if (!Primitive->IsPSOPrecacheReadyForProxyCreation()) return;
		std::unique_ptr<FPrimitiveSceneProxy> Proxy = Primitive->CreateSceneProxy();
		if (Proxy == nullptr) return;
		const FPrimitiveComponentId Id = Primitive->EnsurePrimitiveComponentId();
		const AActor* Owner = Primitive->GetOwner();
		const bool bVisible = Primitive->IsVisible() && (Owner == nullptr || !Owner->IsHidden());
		FPrimitiveSceneProxy* Token = Proxy.get();
		Proxy->SetCustomPrimitiveData(Primitive->GetCustomPrimitiveData());
		Proxy->SetRenderParticipation(Primitive->GetRenderParticipation());
		AddPrimitiveProxy(Id, std::move(Proxy), Primitive->GetRenderMatrix(), bVisible);
		Primitive->SceneProxy = Token;
	}

	auto FScene::RemovePrimitive(DPrimitiveComponent* Primitive) -> void
	{
		RequireComponentBoundary(Primitive, "RemovePrimitive");
		requiref(Primitive->GetRenderScene() == this, "RemovePrimitive requires the component to target this scene.");
		if (Primitive->SceneProxy == nullptr) return;
		RemovePrimitiveProxy(Primitive->GetPrimitiveComponentId());
		Primitive->SceneProxy = nullptr;
	}

	auto FScene::AddLight(DLightComponent* Light) -> void
	{
		RequireComponentBoundary(Light, "AddLight");
		requiref(Light->GetRenderScene() == this, "AddLight requires the component to target this scene.");
		requiref(Light->SceneProxy == nullptr, "AddLight cannot publish a component twice.");
		if (const AActor* Owner = Light->GetOwner(); Owner && Owner->IsHidden()) return;
		auto Proxy = Light->CreateSceneProxy(FLightSceneProxyDesc{Light->EnsureLightComponentId(), Light->ViewLightingChannelMask});
		if (Proxy == nullptr) return;
		FLightSceneProxy* Token = Proxy.get();
		const bool bAccepted = TryAddLightProxy(std::move(Proxy));
		requiref(bAccepted, "AddLight was rejected after its render state was constructed.");
		Light->SceneProxy = Token;
	}

	auto FScene::RemoveLight(DLightComponent* Light) -> void
	{
		RequireComponentBoundary(Light, "RemoveLight");
		requiref(Light->GetRenderScene() == this, "RemoveLight requires the component to target this scene.");
		if (Light->SceneProxy == nullptr) return;
		const bool bAccepted = TryRemoveLightProxy(Light->SceneProxy);
		requiref(bAccepted, "RemoveLight was rejected for a published render state.");
		Light->SceneProxy = nullptr;
	}

	auto FScene::AddSkyLight(DSkyLightComponent* SkyLight) -> void
	{
		RequireComponentBoundary(SkyLight, "AddSkyLight");
		RequireActive("AddSkyLight");
		require(SkyLight->GetRenderScene() == this && SkyLight->SceneProxy == nullptr);
		auto Proxy = SkyLight->CreateSceneProxy();
		const auto* Token = Proxy.get();
		EnqueueRenderCommand("AddSkyLight", [this, Proxy](FRHICommandListImmediate&) {
			SkyLights.emplace(Proxy.get(), Proxy);
			if (Renderer) GetRendererResources().PendingSkyScenes.insert(this);
		});
		SkyLight->SceneProxy = Token;
	}

	auto FScene::RemoveSkyLight(DSkyLightComponent* SkyLight) -> void
	{
		RequireComponentBoundary(SkyLight, "RemoveSkyLight");
		RequireActive("RemoveSkyLight");
		require(SkyLight->GetRenderScene() == this);
		const auto* Token = SkyLight->SceneProxy;
		if (!Token) return;
		EnqueueRenderCommand("RemoveSkyLight", [this, Token](FRHICommandListImmediate&) {
			SkyLights.erase(Token);
			if (Renderer) GetRendererResources().PendingSkyScenes.insert(this);
		});
		SkyLight->SceneProxy = nullptr;
	}

	auto FScene::GetSkyLight_RenderThread(bool bRequireSourceReady) const -> std::shared_ptr<const FSkyLightSceneProxy>
	{
		CheckRenderingThread();
		std::shared_ptr<const FSkyLightSceneProxy> Selected;
		for (const auto& [Token, Candidate] : SkyLights)
		{
			if (!Candidate->bEligible) continue;

			if (bRequireSourceReady && Candidate->SourceMode == ESkyLightSourceMode::SpecifiedCube)
			{
				const auto* Texture = Candidate->Texture ? Candidate->Texture->GetReferencedTexture_RenderThread() : nullptr;
				if (!Texture || Texture->GetDimension() != ETextureDimension::TextureCube
					|| Texture->GetFormat() != EPixelFormat::RGBA32_FLOAT || Texture->GetSizeX() > 512) continue;
			}
			if (!Selected || Candidate->Priority > Selected->Priority
				|| (Candidate->Priority == Selected->Priority
					&& std::pair(Candidate->PersistentId, Candidate->SelectionKey)
						< std::pair(Selected->PersistentId, Selected->SelectionKey))) Selected = Candidate;
		}
		return Selected;
	}

	auto FScene::AddVolumetricCloud(DVolumetricCloudComponent* Cloud) -> void
	{
		RequireComponentBoundary(Cloud, "AddVolumetricCloud");
		requiref(Cloud->GetRenderScene() == this, "AddVolumetricCloud requires the component to target this scene.");
		requiref(Cloud->SceneProxy == nullptr, "AddVolumetricCloud cannot publish a component twice.");
		auto Proxy = Cloud->CreateSceneProxy();
		if (Proxy == nullptr) return;
		FVolumetricCloudSceneProxy* Token = Proxy.get();
		const bool bAccepted = TryAddVolumetricCloudProxy(std::move(Proxy));
		requiref(bAccepted, "AddVolumetricCloud was rejected after its render state was constructed.");
		Cloud->SceneProxy = Token;
	}

	auto FScene::RemoveVolumetricCloud(DVolumetricCloudComponent* Cloud) -> void
	{
		RequireComponentBoundary(Cloud, "RemoveVolumetricCloud");
		requiref(Cloud->GetRenderScene() == this, "RemoveVolumetricCloud requires the component to target this scene.");
		if (Cloud->SceneProxy == nullptr) return;
		const bool bAccepted = TryRemoveVolumetricCloudProxy(Cloud->SceneProxy);
		requiref(bAccepted, "RemoveVolumetricCloud was rejected for a published render state.");
		Cloud->SceneProxy = nullptr;
	}

	auto FScene::UpdateMaterialParameterCollection(
		std::shared_ptr<const FMaterialParameterCollectionSnapshot> Snapshot) -> void
	{
		requiref(IsInGameThread(), "Collection publication must execute on the game thread.");
		RequireActive("UpdateMaterialParameterCollection");
		require(Snapshot && Snapshot->Layout.CollectionId.IsValid());
		EnqueueRenderCommand("PublishMaterialParameterCollection",
			[this, Snapshot = std::move(Snapshot)](FRHICommandListImmediate&) mutable {
				CheckRenderingThread();
				++HitProxyRevision;
				const auto Id = Snapshot->Layout.CollectionId;
				auto& Collection = MaterialParameterCollections[Id];
				if (!Collection.Snapshot || !Collection.Snapshot->Layout.HasCompatibleSchema(Snapshot->Layout)
					|| Collection.Snapshot->Payload.size() != Snapshot->Payload.size())
				{
					InvalidateCollectionBindings(Id);
					Collection.Uniform.reset();
				}
				Collection.Snapshot = std::move(Snapshot);
				Collection.bDirty = true;
				bCollectionsDirty = true;
			});
	}

	auto FScene::RemoveMaterialParameterCollection(FGuid CollectionId) -> void
	{
		requiref(IsInGameThread(), "Collection removal must execute on the game thread.");
		if (LifecycleState.load(std::memory_order_acquire) != ELifecycleState::Active) return;
		EnqueueRenderCommand("RemoveMaterialParameterCollection",
			[this, CollectionId](FRHICommandListImmediate&) {
				++HitProxyRevision;
				CheckRenderingThread();
				if (!MaterialParameterCollections.contains(CollectionId)) return;
				InvalidateCollectionBindings(CollectionId);
				MaterialParameterCollections.erase(CollectionId);
			});
	}

	auto FScene::GetParameterCollectionBuffer(const FMaterialParameterCollectionLayout& Required) const
		-> std::optional<FRHIUniformBufferRange>
	{
		CheckRenderingThread();
		const auto It = MaterialParameterCollections.find(Required.CollectionId);
		if (It == MaterialParameterCollections.end()) return std::nullopt;
		const auto& Collection = It->second;
		if (Collection.bDirty || !Collection.Snapshot->Layout.HasCompatibleSchema(Required)
			|| !Collection.Uniform || !Collection.Uniform->GetRHI()) return FRHIUniformBufferRange{};
		auto Range = Collection.Uniform->GetRange();
		Range.ResourceOwner = Collection.Uniform->GetRHI();
		return Range;
	}

	auto FScene::InvalidateCollectionBindings(FGuid CollectionId) -> void
	{
		FRDGBuilder::WaitForAsyncExecuteTask();
		// Advance the primitive revision even if the first build is still pending.
		for (auto* Primitive : Primitives)
		{
			const auto& List = Primitive->GetStaticMeshes();
			if (!Primitive->GetScene() || !List) continue;
			if (std::ranges::any_of(List->Meshes, [CollectionId](const FStaticMeshBatch& Mesh) {
				if (!Mesh.MaterialInputs || !Mesh.MaterialInputs->Material) return false;
				const auto& Map = Mesh.MaterialInputs->Material->GetRenderingThreadShaderMap();
				if (!Map) return false;
				const auto& Required = Map->GetUniformExpressionSet().CollectionLayouts;
				return std::ranges::find(Required, CollectionId, &FMaterialParameterCollectionLayout::CollectionId) != Required.end();
			}))
				Primitive->BeginDeferredUpdateStaticMeshes();
		}
	}

	auto FScene::RequireActive(std::string_view Operation) const -> void
	{
		requiref(LifecycleState.load(std::memory_order_acquire) == ELifecycleState::Active, "{} requires an active renderer scene.", Operation);
	}

	auto FScene::Release() -> void
	{
		requiref(IsInGameThread(), "FScene::Release must execute on the game thread.");
		ELifecycleState Expected = ELifecycleState::Active;
		requiref(LifecycleState.compare_exchange_strong(Expected, ELifecycleState::Releasing, std::memory_order_acq_rel), "FScene::Release is a single-use operation.");
		EnqueueRenderCommand("ReleaseScene", [this](FRHICommandListImmediate& Commands) {
			++HitProxyRevision;
			CheckRenderingThread();
			if (Renderer)
			{
				auto& Resources = GetRendererResources();
				Resources.EnvironmentLighting.ReleaseScene_RenderThread(Commands, *this);
			}
			Clear_RenderThread();
			LifecycleState.store(ELifecycleState::Released, std::memory_order_release);
		});
		GActiveSceneCount.fetch_sub(1, std::memory_order_relaxed);
	}

	auto FScene::DestroyScene(FSceneInterface* Scene) -> void
	{
		auto* RendererScene = dynamic_cast<FScene*>(Scene);
		requiref(RendererScene != nullptr, "The renderer scene deleter received an incompatible scene.");
		requiref(RendererScene->LifecycleState.load(std::memory_order_acquire) != ELifecycleState::Active, "FScenePtr owners must call Release before reset or destruction.");
		EnqueueRenderCommand("DestroyScene", [RendererScene](FRHICommandListImmediate&) {
			CheckRenderingThread();
			requiref(RendererScene->LifecycleState.load(std::memory_order_acquire) == ELifecycleState::Released, "Scene deletion must execute after its Release command.");
			delete RendererScene;
		});
	}

	auto FScene::GetActiveSceneCount() -> size_t
	{
		return GActiveSceneCount.load(std::memory_order_acquire);
	}

	auto FScene::GetAllocatedSceneCount() -> size_t
	{
		return GAllocatedSceneCount.load(std::memory_order_acquire);
	}

	FLightSceneInfo::FLightSceneInfo(std::shared_ptr<FLightSceneProxy> InProxy, uint32 InSceneIndex)
		: SceneIndex(InSceneIndex)
		, Proxy(std::move(InProxy))
		, Kind(Proxy->GetKind())
	{
		Proxy->AttachToSceneInfo(this);
		if (Kind == ELightSceneProxyKind::Point)
		{
			const auto& Data = GetPointProxy().GetData();
			BoundingSphere = FVector4(Data.Position, Data.Range);
		}
		else if (Kind == ELightSceneProxyKind::Spot)
		{
			const auto& Data = GetSpotProxy().GetData();
			const float Inner = std::cos(Math::DegreesToRadians(Data.InnerConeAngle));
			const float Outer = std::cos(Math::DegreesToRadians(Data.OuterConeAngle));
			const float Width = Inner - Outer;
			SpotCone = FVector4f(Inner, Outer, Width > 1.e-6f ? 1.f / Width : 0.f, Width > 1.e-6f ? 0.f : 1.f);
			const double Cos = std::clamp(double(Outer), 0.0, 1.0);
			const bool Wide = Cos * Cos < 0.5;
			const double Radius = Wide ? Data.Range * std::sqrt(1.0 - Cos * Cos) : Data.Range / (2.0 * Cos);
			BoundingSphere = FVector4(Data.Position + Data.Direction * (Wide ? Data.Range * Cos : Radius), Radius);
		}
	}

	FLightSceneInfo::~FLightSceneInfo()
	{
		Proxy->DetachFromSceneInfo(this);
	}

	FVolumetricCloudSceneInfo::FVolumetricCloudSceneInfo(
		std::shared_ptr<FVolumetricCloudSceneProxy> InProxy)
		: Proxy(std::move(InProxy))
	{
		Proxy->AttachToSceneInfo(this);
	}

	FVolumetricCloudSceneInfo::~FVolumetricCloudSceneInfo()
	{
		Proxy->DetachFromSceneInfo(this);
	}

	auto FLightSceneInfo::GetDirectionalProxy() const
		-> const FDirectionalLightSceneProxy&
	{
		check(Kind == ELightSceneProxyKind::Directional);
		return static_cast<const FDirectionalLightSceneProxy&>(*Proxy);
	}

	auto FLightSceneInfo::GetPointProxy() const -> const FPointLightSceneProxy&
	{
		check(Kind == ELightSceneProxyKind::Point);
		return static_cast<const FPointLightSceneProxy&>(*Proxy);
	}

	auto FLightSceneInfo::GetSpotProxy() const -> const FSpotLightSceneProxy&
	{
		check(Kind == ELightSceneProxyKind::Spot);
		return static_cast<const FSpotLightSceneProxy&>(*Proxy);
	}

	auto FStaticMeshBatch::CaptureMeshBatch(const FPrimitiveSceneInfo& SceneInfo, FStaticMeshBatchCaptureContext& Capture) const -> FMeshBatch
	{
		FMeshBatch Batch = *this;
		Batch.StaticInputs = CaptureMaterialInputs(Capture);
		Batch.PrimitiveId = SceneInfo.GetId();
		Batch.CustomPrimitiveData = SceneInfo.GetProxy().GetCustomPrimitiveData();
		Batch.CustomInstanceData = SceneInfo.GetProxy().GetDefaultInstanceCustomData();
		Batch.LocalToWorld = SceneInfo.GetProxy().GetLocalToWorld();
		Batch.WorldBounds = SceneInfo.GetWorldBounds();
		return Batch;
	}

	auto FStaticMeshBatch::CaptureMaterialInputs(FStaticMeshBatchCaptureContext& Context) const
		-> std::shared_ptr<const FStaticMeshBatchInputs>
	{
		CheckRenderingThread();
		const auto* Proxy = Context.ResolveMaterial(RequestedMaterial.GetReference());
		const auto* Material = Proxy ? Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel()) : nullptr;
		const auto* Parameters = Proxy ? &Proxy->GetUniformExpressionCache().Representation : nullptr;
		if (!MaterialInputs || MaterialInputs->Material.get() != Material
			|| MaterialInputs->MaterialRenderProxy.GetReference() != Proxy
			|| (Parameters && MaterialInputs->Parameters != *Parameters))
			MaterialInputs = std::make_shared<const FStaticMeshBatchInputs>(GeometryRecord, SegmentIndex,
				Material ? Material->shared_from_this() : nullptr, TRefCountPtr<const FMaterialRenderProxy>(Proxy),
				Parameters ? *Parameters : FMaterialRenderRepresentation{});
		return MaterialInputs;
	}

	static auto MakePrimitiveFlags(const FPrimitiveSceneInfo& Info) -> FPrimitiveFlagsCompact
	{
		const auto& Participation = Info.GetProxy().GetRenderParticipation();
		return {.bVisible = Info.IsVisible(),
			.bRenderInMainPass = Participation.bRenderInMainPass,
			.bCastShadow = Participation.bCastShadow,
			.bHasStaticMeshes = bool(Info.GetStaticMeshes())};
	}

	auto FPrimitiveSceneInfo::AddStaticMeshes() -> void
	{
		struct FBatchingSPDI final : FStaticPrimitiveDrawInterface
		{
			FStaticMeshBatchList List;
			bool bNeedsUniform = false;
			bool bGPUScene = false;
			bool bCacheCommands = false;
			auto DrawMesh(const FMeshBatch& Mesh, float ScreenSize, const FMaterialRenderProxy* Material) -> void override
			{
				require(Mesh.GeometryRecord && Mesh.SegmentIndex < Mesh.GeometryRecord->GetElements().size() && Mesh.SelectedLOD < Mesh.LODCount);
				if (List.Meshes.empty() || List.Meshes.back().FactoryKey != Mesh.FactoryKey)
				{
					const auto Factory = RendererPrivate::FindMeshVertexFactory(Mesh.FactoryKey);
					bGPUScene = Factory && Factory->SupportsGPUScene();
					bCacheCommands = Factory && Factory->SupportsCachingMeshDrawCommands();
					bNeedsUniform |= Factory && !bGPUScene;
				}
				if (List.LODs.size() < Mesh.LODCount) List.LODs.resize(Mesh.LODCount);
				List.LODs[Mesh.SelectedLOD].ScreenSize = ScreenSize;
				List.LODs[Mesh.SelectedLOD].bReadyForRendering = true;
				require(List.Meshes.size() < INDEX_NONE_U32);
				if (List.Sections.empty() || List.Sections.back().LOD != Mesh.SelectedLOD)
					List.Sections.push_back({Mesh.SelectedLOD, static_cast<uint32>(List.Meshes.size()), 0});
				++List.Sections.back().Count;
				auto& Static = List.Meshes.emplace_back(Mesh, Material);
				Static.bSupportsCachingMeshDrawCommands = bCacheCommands && Mesh.GetNumElements() == 1;
				if (bGPUScene)
					Static.GPUSceneInstanceCount = std::max(1u, Mesh.GeometryRecord->GetElements()[Mesh.SegmentIndex].Draw.InstanceCount);
			}
		} PDI;
		Proxy->DrawStaticElements(&PDI);
		if (StaticMeshes || !PDI.List.Meshes.empty()) RemoveCachedMeshDrawCommands();
		StaticMeshRelevances.resize(PDI.List.Meshes.size());
		// CaptureMeshBatch supplies the same proxy transform and custom data to every retained section.
		if (!PDI.bNeedsUniform) PrimitiveUniformBuffer.reset();
		else
		{
			if (!PrimitiveUniformBuffer) PrimitiveUniformBuffer = FUniformBuffer::Create();
			UpdateUniformBuffer(FRHICommandListImmediate::Get());
		}
		if (PDI.List.Meshes.empty()) StaticMeshes.reset();
		else
		{
			if (auto LODs = Proxy->CaptureLODSelection_RenderThread()) PDI.List.LODs = std::move(*LODs);
			StaticMeshes = std::make_shared<const FStaticMeshBatchList>(std::move(PDI.List));
		}
		if (Scene && IsIndexValid())
		{
			auto& Flags = Scene->PrimitiveFlagsCompact[PackedIndex];
			const auto Previous = Flags;
			Flags = MakePrimitiveFlags(*this);
			Flags.bCanBeOccluded = Previous.bCanBeOccluded;
			Flags.bHasStableDepth = Previous.bHasStableDepth;
		}
	}

	void FPrimitiveSceneInfo::UpdateUniformBuffer(FRHICommandListBase& Commands)
	{
		const auto& Transform = Proxy->GetPrimitiveSceneTransform();
		if (!PrimitiveUniformBuffer || !Transform.bValid) return;
		const auto Data = RendererPrivate::BuildFallbackPrimitiveUniform({
			.CustomPrimitiveData = Proxy->GetCustomPrimitiveData(), .CustomInstanceData = Proxy->GetDefaultInstanceCustomData(),
			.LocalToWorld = Proxy->GetLocalToWorld(), .NormalToWorld = Transform.NormalToWorld,
			.WorldToLocal = Transform.WorldToLocal, .BoundsCenter = WorldBounds.GetCenter()});
		PrimitiveUniformBuffer->Update(Commands, std::as_bytes(std::span(&Data, 1)));
	}

	auto FPrimitiveSceneInfo::GetPrimitiveUniformBuffer() const -> FRHIUniformBufferRange
	{
		if (!PrimitiveUniformBuffer) return {};
		auto Range = PrimitiveUniformBuffer->GetRange();
		Range.ResourceOwner = Range.Buffer;
		return Range;
	}

	FPrimitiveSceneInfo::FPrimitiveSceneInfo(FPrimitiveComponentId InId,
		std::shared_ptr<FPrimitiveSceneProxy> InProxy,
		const FMatrix& InTransform, FScene* InScene)
		: Scene(InScene), Id(InId)
		, Proxy(std::move(InProxy))
		, Kind(Proxy->GetKind())
		, LocalBounds(Proxy->GetLocalBounds())
		, WorldBounds(TransformBounds(LocalBounds, InTransform))
	{
		Proxy->SetTransform(InTransform);
		if (Scene)
		{
			for (const auto& Material : Proxy->GetUsedMaterials()) if (Material) Material->AddSceneReference(*Scene);
			if (const auto* Mesh = dynamic_cast<const FStaticMeshSceneProxy*>(Proxy.get()); Mesh && Mesh->GetRenderData())
				Mesh->GetRenderData()->AddSceneReference(*Scene);
		}
	}

	FPrimitiveSceneInfo::~FPrimitiveSceneInfo()
	{
		DetachFromScene();
	}
	auto FPrimitiveSceneInfo::GetSceneInfoRef() const -> FPrimitiveSceneInfoRef
	{ return Scene ? FPrimitiveSceneInfoRef{Scene->GPUScene, GPUSceneHandle} : FPrimitiveSceneInfoRef{}; }
	auto FPrimitiveSceneInfo::DetachFromScene() -> void
	{
		if (Scene) Scene->WaitForCacheMeshDrawCommandsTask();
		if (DrawLists) DrawLists->Detach(*this);
		if (Scene)
		{
			if (StaticMeshUpdateIndex != INDEX_NONE)
			{
				auto& Dirty = Scene->PrimitivesNeedingStaticMeshUpdate;
				check(Dirty[StaticMeshUpdateIndex] == this);
				Dirty[StaticMeshUpdateIndex] = Dirty.back();
				Dirty.back()->StaticMeshUpdateIndex = StaticMeshUpdateIndex;
				Dirty.pop_back();
				StaticMeshUpdateIndex = INDEX_NONE;
			}
			StaticMeshRelevances.clear();
			StaticMeshes.reset();
			for (const auto& Material : Proxy->GetUsedMaterials()) if (Material) Material->RemoveSceneReference(*Scene);
			if (const auto* Mesh = dynamic_cast<const FStaticMeshSceneProxy*>(Proxy.get()); Mesh && Mesh->GetRenderData())
				Mesh->GetRenderData()->RemoveSceneReference(*Scene);
			Scene = nullptr;
		}
	}
	auto FPrimitiveSceneInfo::RequestGPUSceneUpdate(EGPUSceneDirtyState Dirty) -> void
	{
		if (Scene && Scene->GPUScene->ResolvePrimitive(GPUSceneHandle) == this)
			Scene->GPUScene->AddPrimitiveToUpdate(GetPersistentIndex(), Dirty);
	}
	auto FScene::UpdateStaticDrawListsForMaterials(std::span<FMaterialRenderProxy* const> Materials) -> void
	{
		CheckRenderingThread();
		if (Materials.empty()) return;
		FRDGBuilder::WaitForAsyncExecuteTask();
		std::unordered_set<FMaterialRenderProxy*> Affected;
		if (Materials.size() > 1) Affected.insert(Materials.begin(), Materials.end());
		const bool DefaultChanged = DefaultMaterial && std::ranges::contains(Materials, DefaultMaterial.GetReference());
		bool Updated = false;
		for (auto* Primitive : Primitives)
			if (Primitive->GetScene() && (DefaultChanged || std::ranges::any_of(Primitive->GetProxy().GetUsedMaterials(), [&](const auto& Material) {
				return Materials.size() == 1 ? Material.GetReference() == Materials.front() : Affected.contains(Material.GetReference());
			})))
			{
				Primitive->bNeedsStaticMeshResubmission = true;
				Primitive->BeginDeferredUpdateStaticMeshes();
				Updated = true;
			}
		if (Updated) ++HitProxyRevision;
	}
	auto FPrimitiveSceneInfo::BeginDeferredUpdateStaticMeshes() -> void
	{
		if (Scene) Scene->InvalidateMeshPreparation();
		RemoveCachedMeshDrawCommands();
		RequestStaticMeshUpdate();
	}
	auto FPrimitiveSceneInfo::RequestStaticMeshUpdate() -> void
	{
		if (!Scene || StaticMeshUpdateIndex != INDEX_NONE || !StaticMeshes) return;
		StaticMeshUpdateIndex = static_cast<int32>(Scene->PrimitivesNeedingStaticMeshUpdate.size());
		Scene->PrimitivesNeedingStaticMeshUpdate.push_back(this);
	}
	void FScene::UpdateSceneUniformBuffers(FRHICommandListBase& Commands, uint64 Device)
	{
		CheckRenderingThread();
		if (UniformDevice != Device)
		{
			UniformDevice = Device;
			for (auto* Info : Primitives)
			{
				if (Info->GetKind() == EPrimitiveSceneProxyKind::SplineMesh)
					Info->GetSplineMeshProxy().CreateRenderThreadResources(Commands);
				Info->UpdateUniformBuffer(Commands);
			}
		}
		else if (!bCollectionsDirty) return;
		bCollectionsDirty = false;
		for (auto& [Id, Collection] : MaterialParameterCollections)
		{
			if (!Collection.bDirty && Collection.Uniform && Collection.Uniform->GetRHI()) continue;
			const auto& Snapshot = *Collection.Snapshot;
			if (Snapshot.Payload.empty() || Snapshot.Payload.size() != Snapshot.Layout.UniformLayout.UniformPayloadSize) continue;
			if (!Collection.Uniform) Collection.Uniform = FUniformBuffer::Create();
			Collection.Uniform->Update(Commands, Snapshot.Payload);
			Collection.bDirty = false;
		}
	}

	auto FScene::UpdateAllPrimitiveSceneInfos() -> void
	{
		CheckRenderingThread();
		DURIN_PROFILE_CPU_ZONE_NAMED("Scene.UpdateAllPrimitiveSceneInfos");
		WaitForCacheMeshDrawCommandsTask();
		if (!RemovedPrimitives.empty())
		{
			InvalidateMeshPreparation();
			for (auto& Info : RemovedPrimitives)
				if (Info->IsIndexValid()) DetachPrimitive(*Info);
		}
		for (const auto& [Info, Transform] : UpdatedTransforms)
		{
			Info->TransformUpdateIndex = INDEX_NONE;
			if (!Info->GetScene() || Info->GetProxy().GetLocalToWorld() == Transform) continue;
			Info->SetTransform(Transform);
			++HitProxyRevision;
		}
		UpdatedTransforms.clear();

		for (auto* Info : AddedPrimitives)
		{
			if (!Info->GetScene()) continue; // Removed before its first publication.
			Info->AddStaticMeshes();
			AttachPrimitive(*Info);
			GPUScene->AddPrimitive(*Info);
			Info->RequestStaticMeshUpdate();
		}
		if (!AddedPrimitives.empty() || !RemovedPrimitives.empty()) ++OcclusionRevision;
		AddedPrimitives.clear();
		RemovedPrimitives.clear();

		GPUScene->UpdateCPUData();
	}

	auto FScene::UpdateAllPrimitiveSceneInfos(FRDGBuilder& Graph, FRendererResources& Resources) -> Tasks::FTask
	{
		require(Graph.GetState() == ERDGBuilderState::Building);
		WaitForCacheMeshDrawCommandsTask();
		Resources.SurfaceMaterials.UpdateDeferredMaterials(FRHICommandListImmediate::Get());
		UpdateSceneUniformBuffers(FRHICommandListImmediate::Get(), Resources.Coordinator.GetGeneration_RenderThread().Device);
		UpdateAllPrimitiveSceneInfos();
		const auto Config = Resources.GetPreparationConfig_RenderThread(GetFeatureLevel());
		if (!Config.Version) return {};
		auto& Storage = GetCachedMeshDrawCommands(FRHICommandListImmediate::Get(), Resources.Coordinator.GetGeneration_RenderThread());
		return Storage.CacheMeshDrawCommands(Graph, *this, UpdateStaticMeshes(), Config);
	}

	auto FScene::UpdateStaticMeshes() -> std::vector<FPrimitiveSceneInfo*>
	{
		WaitForCacheMeshDrawCommandsTask();
		if (CachedDrawLists && CachedDrawLists->bNeedsStaticMeshElementUpdate)
		{
			CachedDrawLists->bNeedsStaticMeshElementUpdate = false;
			CachedDrawLists->Reset();
			for (auto* Primitive : Primitives) Primitive->RequestStaticMeshUpdate();
		}
		std::vector<FPrimitiveSceneInfo*> Dirty;
		Dirty.swap(PrimitivesNeedingStaticMeshUpdate);
		for (auto* Primitive : Dirty)
		{
			Primitive->StaticMeshUpdateIndex = INDEX_NONE;
			if (std::exchange(Primitive->bNeedsStaticMeshResubmission, false)) Primitive->AddStaticMeshes();
		}
		return Dirty;
	}
	auto FPrimitiveSceneInfo::GetSplineMeshProxy() const -> FSplineMeshSceneProxy&
	{
		check(Kind == EPrimitiveSceneProxyKind::SplineMesh);
		return static_cast<FSplineMeshSceneProxy&>(*Proxy);
	}

	auto FPrimitiveSceneInfo::UpdateWorldBounds() -> void
	{
		WorldBounds = TransformBounds(LocalBounds, Proxy->GetLocalToWorld());
		if (IsIndexValid())
			Scene->PrimitiveBounds[PackedIndex].BoxSphereBounds = FBoxSphereBounds(WorldBounds);
	}

	auto FPrimitiveSceneInfo::SetVisible(bool bInVisible) -> void
	{
		bVisible = bInVisible;
		if (IsIndexValid())
			Scene->PrimitiveFlagsCompact[PackedIndex].bVisible = bVisible;
	}

	auto FPrimitiveSceneInfo::SetTransform(const FMatrix& InTransform) -> void
	{
		if (Scene && Proxy->GetLocalToWorld() != InTransform) ++Scene->OcclusionRevision;
		const auto Previous = Proxy->GetPrimitiveSceneTransform();
		Proxy->SetTransform(InTransform);
		const auto& Current = Proxy->GetPrimitiveSceneTransform();
		if (Current.bValid != Previous.bValid || (Current.Determinant < 0) != (Previous.Determinant < 0))
			BeginDeferredUpdateStaticMeshes();
		UpdateWorldBounds();
		if (PrimitiveUniformBuffer) UpdateUniformBuffer(FRHICommandListImmediate::Get());
		RequestGPUSceneUpdate(EGPUSceneDirtyState::Transform);
	}

	auto FPrimitiveSceneInfo::UpdateMaterialBinding(const FMaterialRenderProxyBindingUpdate& Update) -> bool
	{
		BeginDeferredUpdateStaticMeshes();
		if (Scene) for (const auto& Material : Proxy->GetUsedMaterials()) if (Material) Material->RemoveSceneReference(*Scene);
		const bool Updated = Proxy->UpdateMaterialBinding_RenderThread(Update);
		if (Updated && IsIndexValid()) AddStaticMeshes();
		if (Scene) for (const auto& Material : Proxy->GetUsedMaterials()) if (Material) Material->AddSceneReference(*Scene);
		if (Updated && Scene) Scene->InvalidateOcclusionHistory_RenderThread();
		return Updated;
	}

	auto FPrimitiveSceneInfo::UpdateSplineMeshDynamicData(
		FSplineMeshRenderDynamicData DynamicData
	) -> bool
	{
		if (Kind != EPrimitiveSceneProxyKind::SplineMesh
			|| !GetSplineMeshProxy().UpdateDynamicData_RenderThread(FRHICommandListImmediate::Get(), std::move(DynamicData))) return false;
		LocalBounds = GetSplineMeshProxy().GetLocalBounds();
		UpdateWorldBounds();
		RequestGPUSceneUpdate(EGPUSceneDirtyState::Bounds);
		return true;
	}

	auto FScene::CheckPrimitiveArrays() const -> void
	{
		check(Primitives.size() == PrimitiveBounds.size());
		check(Primitives.size() == PrimitiveFlagsCompact.size());
		check(NumOcclusionFlagsReady <= Primitives.size());
	}

	auto FScene::AttachPrimitive(FPrimitiveSceneInfo& Info) -> void
	{
		check(!Info.IsIndexValid());
		require(Primitives.size() < std::numeric_limits<int32>::max());
		Info.PackedIndex = static_cast<int32>(Primitives.size());
		if (!DefaultMaterial)
		{
			DefaultMaterial = FMaterialRenderProxy::GetDefaultMaterial_RenderThread(GetFeatureLevel());
			if (DefaultMaterial) DefaultMaterial->AddSceneReference(*this);
		}
		Primitives.push_back(&Info);
		PrimitiveBounds.push_back({FBoxSphereBounds(Info.GetWorldBounds())});
		PrimitiveFlagsCompact.push_back(MakePrimitiveFlags(Info));
		CheckPrimitiveArrays();
	}

	auto FScene::DetachPrimitive(FPrimitiveSceneInfo& Info) -> void
	{
		GPUScene->RemovePrimitive(Info);
		const int32 Index = Info.GetIndex();
		check(Info.IsIndexValid() && Primitives[Index] == &Info);
		Info.PackedIndex = INDEX_NONE;
		if (static_cast<size_t>(Index) != Primitives.size() - 1)
		{
			Primitives[Index] = Primitives.back();
			Primitives[Index]->PackedIndex = Index;
			PrimitiveBounds[Index] = PrimitiveBounds.back();
			PrimitiveFlagsCompact[Index] = PrimitiveFlagsCompact.back();
		}
		// Moving an unprocessed tail entry into the ready prefix invalidates its suffix.
		if (NumOcclusionFlagsReady == Primitives.size()) --NumOcclusionFlagsReady;
		else NumOcclusionFlagsReady = std::min(NumOcclusionFlagsReady, static_cast<size_t>(Index));
		Primitives.pop_back();
		if (Primitives.empty() && DefaultMaterial)
		{
			DefaultMaterial->RemoveSceneReference(*this);
			DefaultMaterial = {};
		}
		PrimitiveBounds.pop_back();
		PrimitiveFlagsCompact.pop_back();
		CheckPrimitiveArrays();
	}

	auto FScene::FindMeshPreparation() -> FMeshDrawDescriptionCache*
	{
		// View collection writes only the description cache, disjoint from command slots.
		return CachedDrawLists ? &CachedDrawLists->MeshPreparation : nullptr;
	}
	auto FScene::WaitForCacheMeshDrawCommandsTask() -> void
	{
		if (CachedDrawLists) CachedDrawLists->WaitForCacheMeshDrawCommandsTask();
	}
	auto FScene::FindCachedMeshDrawCommands() -> RendererPrivate::FCachedMeshDrawCommandStorage*
	{
		WaitForCacheMeshDrawCommandsTask();
		return CachedDrawLists.get();
	}
	auto FScene::GetCachedMeshDrawCommands(FRHICommandListBase& Commands, const FRenderResourceGeneration& Generation)
		-> RendererPrivate::FCachedMeshDrawCommandStorage&
	{
		CheckRenderingThread();
		if (!CachedDrawLists) CachedDrawLists = std::make_shared<RendererPrivate::FCachedMeshDrawCommandStorage>();
		auto& Storage = *CachedDrawLists;
		Storage.WaitForCacheMeshDrawCommandsTask();
		if (Storage.Generation != Generation)
		{
			Storage.Reset();
			Storage.Generation = Generation;
			for (auto* Primitive : Primitives) Primitive->RequestStaticMeshUpdate();
		}
		if (!Storage.IsInitialized()) Storage.InitResource(Commands);
		return Storage;
	}

	auto FScene::InvalidateMeshPreparation() -> void
	{
		if (CachedDrawLists) CachedDrawLists->MeshPreparation.Reset();
	}

	auto FScene::OnStaticMeshGeometryChanged_RenderThread(const FStaticMeshRenderData& Mesh) -> void
	{
		CheckRenderingThread();
		for (auto* Primitive : Primitives)
		{
			if (!Primitive->GetScene()) continue;
			const auto* Proxy = dynamic_cast<const FStaticMeshSceneProxy*>(&Primitive->GetProxy());
			if (Proxy && Proxy->GetRenderData() == &Mesh)
			{
				Primitive->AddStaticMeshes();
				Primitive->BeginDeferredUpdateStaticMeshes();
			}
		}
		++HitProxyRevision;
		InvalidateOcclusionHistory_RenderThread();
	}

	auto FScene::InvalidateOcclusionHistory_RenderThread() -> void
	{
		CheckRenderingThread();
		++OcclusionRevision;
		NumOcclusionFlagsReady = 0;
	}

	auto FScene::UpdatePrimitiveOcclusion_RenderThread() -> void
	{
		CheckRenderingThread();
		for (size_t Index = NumOcclusionFlagsReady; Index < Primitives.size(); ++Index)
		{
			auto& Flags = PrimitiveFlagsCompact[Index];
			const auto& Proxy = Primitives[Index]->GetProxy();
			Flags.bCanBeOccluded = Flags.bRenderInMainPass && Proxy.CanBeOccluded();
			// A custom receiver opting into tests does not certify its depth writes.
			Flags.bHasStableDepth = Flags.bCanBeOccluded && (typeid(Proxy) == typeid(FStaticMeshSceneProxy)
				|| typeid(Proxy) == typeid(FInstancedStaticMeshSceneProxy));
		}
		NumOcclusionFlagsReady = Primitives.size();
	}

	auto FScene::AddPrimitiveProxy(FPrimitiveComponentId PrimitiveId, std::unique_ptr<FPrimitiveSceneProxy> Proxy, const FMatrix& Transform, bool bVisible) -> void
	{
		RequireActive("AddPrimitiveProxy");
		requiref(PrimitiveId != InvalidPrimitiveComponentId, "AddPrimitiveProxy requires a valid primitive ID.");
		requiref(Proxy != nullptr, "AddPrimitiveProxy requires a proxy.");
		requiref(Math::IsFinite(Transform), "AddPrimitiveProxy requires a finite transform.");
		Proxy->SetFeatureLevel(GetFeatureLevel());
		std::shared_ptr<FPrimitiveSceneProxy> SharedProxy(std::move(Proxy));
		EnqueueRenderCommand("AddPrimitive", [this, PrimitiveId, SharedProxy = std::move(SharedProxy), Transform, bVisible](FRHICommandListImmediate& Commands) {
			++HitProxyRevision;
			CheckRenderingThread();
			requiref(!PrimitiveInfosById.contains(PrimitiveId), "A primitive scene ID cannot be published twice.");
			auto Info = std::make_unique<FPrimitiveSceneInfo>(PrimitiveId, SharedProxy, Transform, this);
			if (Info->GetKind() == EPrimitiveSceneProxyKind::SplineMesh)
				Info->GetSplineMeshProxy().CreateRenderThreadResources(Commands);
			Info->SetVisible(bVisible);
			AddedPrimitives.push_back(Info.get());
			PrimitiveInfosById.emplace(PrimitiveId, std::move(Info));
		});
	}

	auto FScene::UpdatePrimitiveVisibility(
		FPrimitiveComponentId PrimitiveId,
		bool bVisible
	) -> void
	{
		RequireActive("UpdatePrimitiveVisibility");
		if (PrimitiveId == InvalidPrimitiveComponentId) return;
		EnqueueRenderCommand("UpdatePrimitiveVisibility", [this, PrimitiveId, bVisible](FRHICommandListImmediate&) {
			++HitProxyRevision;
			CheckRenderingThread();
			if (const auto Found = PrimitiveInfosById.find(PrimitiveId);
				Found != PrimitiveInfosById.end() && Found->second->IsVisible() != bVisible)
			{
				Found->second->SetVisible(bVisible);
				++OcclusionRevision;
			}
		});
	}

	auto FScene::RemovePrimitiveProxy(FPrimitiveComponentId PrimitiveId) -> void
	{
		RequireActive("RemovePrimitiveProxy");
		requiref(PrimitiveId != InvalidPrimitiveComponentId, "RemovePrimitiveProxy requires a valid primitive ID.");
		EnqueueRenderCommand("RemovePrimitive", [this, PrimitiveId](FRHICommandListImmediate&) {
			++HitProxyRevision;
			CheckRenderingThread();
			const auto Found = PrimitiveInfosById.find(PrimitiveId);
			if (Found == PrimitiveInfosById.end()) return;
			// Mesh data can be released by the next render command. Drop borrowed
			// resources now, keeping the packed slot alive until the scene update.
			auto& Info = *Found->second;
			Info.DetachFromScene();
			RemovedPrimitives.push_back(std::move(Found->second));
			PrimitiveInfosById.erase(Found);
		});
	}

	auto FScene::UpdatePrimitiveTransform(FPrimitiveComponentId PrimitiveId, const FMatrix& Transform) -> void
	{
		RequireActive("UpdatePrimitiveTransform");
		if (PrimitiveId == InvalidPrimitiveComponentId || !Math::IsFinite(Transform)) return;
		EnqueueRenderCommand("UpdatePrimitiveTransform", [this, PrimitiveId, Transform](FRHICommandListImmediate&) {
			CheckRenderingThread();
			const auto Found = PrimitiveInfosById.find(PrimitiveId);
			if (Found == PrimitiveInfosById.end()) return;
			auto& Info = *Found->second;
			if (Info.TransformUpdateIndex == INDEX_NONE)
			{
				Info.TransformUpdateIndex = static_cast<int32>(UpdatedTransforms.size());
				UpdatedTransforms.emplace_back(&Info, Transform);
			}
			else UpdatedTransforms[Info.TransformUpdateIndex].second = Transform;
		});
	}

	auto FScene::UpdatePrimitiveCustomData(FPrimitiveComponentId Id, FPrimitiveCustomData Data) -> void
	{
		require(IsInGameThread());
		RequireActive("UpdatePrimitiveCustomData");
		if (!Data.IsValid()) return;
		EnqueueRenderCommand("UpdatePrimitiveCustomData", [this, Id, Data](FRHICommandListImmediate& Commands) {
			++HitProxyRevision;
			if (const auto Found = PrimitiveInfosById.find(Id); Found != PrimitiveInfosById.end())
			{
				Found->second->GetProxy().SetCustomPrimitiveData(Data);
				Found->second->UpdateUniformBuffer(Commands);
				Found->second->RequestGPUSceneUpdate(EGPUSceneDirtyState::PrimitiveCustomData);
			}
		});
	}

	auto FScene::UpdatePrimitiveInstances(FPrimitiveComponentId Id, FInstanceUpdateChangeSet Changes) -> void
	{
		require(IsInGameThread());
		RequireActive("UpdatePrimitiveInstances");
		EnqueueRenderCommand("UpdatePrimitiveInstances", [this, Id, Changes = std::move(Changes)](FRHICommandListImmediate&) mutable {
			const auto Found = PrimitiveInfosById.find(Id);
			if (Found == PrimitiveInfosById.end()) return;
			auto& Primitive = *Found->second;
			auto* Proxy = dynamic_cast<FInstancedStaticMeshSceneProxy*>(&Primitive.GetProxy());
			if (!Proxy) return;
			if (const auto* Updates = std::get_if<std::vector<FInstanceCustomDataUpdate>>(&Changes))
			{
				bool Changed = false;
				for (const auto& Update : *Updates)
				{
					if (!Proxy->UpdateCustomData_RenderThread(Update)) continue;
					GPUScene->QueueInstancePayload(Primitive, Update.Id);
					Changed = true;
				}
				if (Changed) ++HitProxyRevision; // Masked materials may read instance channels during picking.
				return;
			}
			Proxy->UpdateInstances_RenderThread(std::get<FStaticMeshRenderInstances>(std::move(Changes)));

			++HitProxyRevision;
			++OcclusionRevision;
			// ISM collects dynamic batches. Instance changes leave static draw descriptions intact.
			Primitive.RefreshBounds();
			Primitive.RequestGPUSceneUpdate(EGPUSceneDirtyState::InstanceData);
		});
	}

	auto FScene::UpdatePrimitiveMaterialBinding(FPrimitiveComponentId PrimitiveId, const FMaterialRenderProxyBindingUpdate& Update) -> void
	{
		requiref(IsInGameThread(), "Material bindings must be submitted on the game thread.");
		RequireActive("UpdatePrimitiveMaterialBinding");
		// Add/remove and binding commands execute in submission order. A binding
		// targets the publication alive at this point in that ordered lifecycle.
		if (PrimitiveId == InvalidPrimitiveComponentId) return;
		EnqueueRenderCommand("UpdatePrimitiveMaterialBinding", [this, PrimitiveId, Update](FRHICommandListImmediate&) {
			++HitProxyRevision;
			CheckRenderingThread();
			if (const auto Found = PrimitiveInfosById.find(PrimitiveId); Found != PrimitiveInfosById.end()) Found->second->UpdateMaterialBinding(Update);
		});
	}

	auto FScene::UpdateSplineMeshDynamicData(
		FPrimitiveComponentId PrimitiveId,
		FSplineMeshRenderDynamicData DynamicData
	) -> void
	{
		requiref(IsInGameThread(), "Spline dynamic data must be submitted on the game thread.");
		RequireActive("UpdateSplineMeshDynamicData");
		if (PrimitiveId == InvalidPrimitiveComponentId || !DynamicData.LocalBounds.bIsValid) return;
		EnqueueRenderCommand("UpdateSplineMeshDynamicData", [this, PrimitiveId, DynamicData = std::move(DynamicData)](FRHICommandListImmediate&) mutable {
			++HitProxyRevision;
			CheckRenderingThread();
			if (const auto Found = PrimitiveInfosById.find(PrimitiveId);
				Found != PrimitiveInfosById.end() && Found->second->UpdateSplineMeshDynamicData(std::move(DynamicData)))
				++OcclusionRevision;
		});
	}

	auto FScene::IsEmpty_RenderThread() const -> bool
	{
		CheckRenderingThread();
		return PrimitiveInfosById.empty() && Primitives.empty() && PrimitiveBounds.empty() && PrimitiveFlagsCompact.empty()
			   && Lights->Num() == 0
			   && VolumetricClouds->Num() == 0 && SkyLights.empty()
			   && MaterialParameterCollections.empty();
	}

	auto FScene::Clear_RenderThread() -> void
	{
		CheckRenderingThread();
		WaitForCacheMeshDrawCommandsTask();
		UpdatedTransforms.clear();
		AddedPrimitives.clear();
		for (auto* Primitive : Primitives)
		{
			GPUScene->RemovePrimitive(*Primitive);
			Primitive->DetachFromScene();
		}
		if (DefaultMaterial) DefaultMaterial->RemoveSceneReference(*this);
		DefaultMaterial = {};
		Primitives.clear();
		PrimitiveBounds.clear();
		PrimitiveFlagsCompact.clear();
		NumOcclusionFlagsReady = 0;
		RemovedPrimitives.clear();
		PrimitiveInfosById.clear();
		check(PrimitivesNeedingStaticMeshUpdate.empty());
		CachedDrawLists.reset();
		GPUScene.reset();
		Lights->Clear();
		VolumetricClouds->Clear();
		SkyLights.clear();
		if (Renderer) GetRendererResources().PendingSkyScenes.erase(this);
		SkyLighting = {};
		MaterialParameterCollections.clear();
	}

	auto FLightSceneRegistry::Add(std::shared_ptr<FLightSceneProxy> Proxy) -> void
	{
		check(Proxy != nullptr && Proxy->GetDesc().IsValid());
		FLightSceneProxy* RawProxy = Proxy.get();
		check(!InfosByProxy.contains(RawProxy));
		check(Lights.size() < UINT32_MAX);
		auto Info = std::make_unique<FLightSceneInfo>(std::move(Proxy), static_cast<uint32>(Lights.size()));
		FLightSceneInfo* RawInfo = Info.get();
		const auto [It, bInserted] = InfosByProxy.emplace(RawProxy, std::move(Info));
		check(bInserted);
		Lights.push_back(RawInfo);
	}

	auto FLightSceneRegistry::Remove(FLightSceneProxy* Proxy) -> void
	{
		if (Proxy == nullptr) return;
		const auto Found = InfosByProxy.find(Proxy);
		checkf(Found != InfosByProxy.end(), "Attempted to remove an unknown light scene proxy.");
		if (Found == InfosByProxy.end()) return;
		const uint32 Index = Found->second->SceneIndex;
		check(Lights[Index] == Found->second.get());
		Lights[Index] = Lights.back();
		Lights[Index]->SceneIndex = Index;
		Lights.pop_back();
		InfosByProxy.erase(Found);
	}

	auto FLightSceneRegistry::Clear() -> void
	{
		Lights.clear();
		InfosByProxy.clear();
	}

	auto FScene::TryAddLightProxy(std::unique_ptr<FLightSceneProxy> Proxy) -> bool
	{
		if (LifecycleState.load(std::memory_order_acquire) != ELifecycleState::Active
			|| Proxy == nullptr || !Proxy->GetDesc().IsValid()) return false;
		std::shared_ptr<FLightSceneProxy> SharedProxy(std::move(Proxy));
		EnqueueRenderCommand("AddLight", [this, SharedProxy = std::move(SharedProxy)](FRHICommandListImmediate&) {
			CheckRenderingThread();
			Lights->Add(SharedProxy);
		});
		return true;
	}

	auto FScene::TryRemoveLightProxy(FLightSceneProxy* Proxy) -> bool
	{
		if (LifecycleState.load(std::memory_order_acquire) != ELifecycleState::Active
			|| Proxy == nullptr) return false;
		EnqueueRenderCommand("RemoveLight", [this, Proxy](FRHICommandListImmediate&) {
			CheckRenderingThread();
			Lights->Remove(Proxy);
		});
		return true;
	}

	auto FScene::GetLightSceneInfos() const -> std::span<FLightSceneInfo* const>
	{
		return Lights->GetLights();
	}

	auto FVolumetricCloudSceneRegistry::Add(
		std::shared_ptr<FVolumetricCloudSceneProxy> Proxy) -> void
	{
		check(Proxy != nullptr && Proxy->GetDesc().IsValid());
		FVolumetricCloudSceneProxy* RawProxy = Proxy.get();
		check(!InfosByProxy.contains(RawProxy));
		auto Info = std::make_unique<FVolumetricCloudSceneInfo>(std::move(Proxy));
		FVolumetricCloudSceneInfo* RawInfo = Info.get();
		const auto [It, bInserted] = InfosByProxy.emplace(RawProxy, std::move(Info));
		check(bInserted);
		SceneInfos.push_back(RawInfo);
	}

	auto FVolumetricCloudSceneRegistry::Remove(
		FVolumetricCloudSceneProxy* Proxy
	) -> void
	{
		if (Proxy == nullptr) return;
		const auto Found = InfosByProxy.find(Proxy);
		checkf(Found != InfosByProxy.end(), "Attempted to remove an unknown volumetric-cloud scene proxy.");
		if (Found == InfosByProxy.end()) return;
		std::erase(SceneInfos, Found->second.get());
		InfosByProxy.erase(Found);
	}

	auto FVolumetricCloudSceneRegistry::Clear() -> void
	{
		SceneInfos.clear();
		InfosByProxy.clear();
	}

	auto FVolumetricCloudSceneRegistry::GetActive() const
		-> const FVolumetricCloudSceneInfo*
	{
		FVolumetricCloudSceneInfo* Active = nullptr;
		for (FVolumetricCloudSceneInfo* Candidate : SceneInfos)
		{
			const FVolumetricCloudSceneData& Data = Candidate->GetProxy().GetData();
			if (!Data.bEligible
				|| (Data.BaseDensityTexture
					&& Data.BaseDensityTexture->IsDefaultTexture())
				|| (Data.DetailDensityTexture
					&& Data.DetailDensityTexture->IsDefaultTexture()))
				continue;
			if (Active == nullptr)
			{
				Active = Candidate;
				continue;
			}
			const FVolumetricCloudSceneData& ActiveData = Active->GetProxy().GetData();
			const FVolumetricCloudSceneProxyDesc& Desc =
				Candidate->GetProxy().GetDesc();
			const FVolumetricCloudSceneProxyDesc& ActiveDesc =
				Active->GetProxy().GetDesc();
			if (Data.Priority > ActiveData.Priority
				|| (Data.Priority == ActiveData.Priority
					&& std::pair(Desc.PersistentId, Desc.SelectionKey)
						   < std::pair(ActiveDesc.PersistentId, ActiveDesc.SelectionKey)))
				Active = Candidate;
		}
		return Active;
	}

	auto FScene::TryAddVolumetricCloudProxy(
		std::unique_ptr<FVolumetricCloudSceneProxy> Proxy
	) -> bool
	{
		if (LifecycleState.load(std::memory_order_acquire) != ELifecycleState::Active
			|| Proxy == nullptr || !Proxy->GetDesc().IsValid()) return false;
		std::shared_ptr<FVolumetricCloudSceneProxy> SharedProxy(std::move(Proxy));
		EnqueueRenderCommand("AddVolumetricCloud", [this, SharedProxy = std::move(SharedProxy)](FRHICommandListImmediate&) {
			CheckRenderingThread();
			VolumetricClouds->Add(SharedProxy);
		});
		return true;
	}

	auto FScene::TryRemoveVolumetricCloudProxy(
		FVolumetricCloudSceneProxy* Proxy
	) -> bool
	{
		if (LifecycleState.load(std::memory_order_acquire) != ELifecycleState::Active
			|| Proxy == nullptr) return false;
		EnqueueRenderCommand("RemoveVolumetricCloud", [this, Proxy](FRHICommandListImmediate&) {
			CheckRenderingThread();
			VolumetricClouds->Remove(Proxy);
		});
		return true;
	}

	auto FScene::GetActiveVolumetricCloudSceneInfo_RenderThread() const
		-> const FVolumetricCloudSceneInfo*
	{
		CheckRenderingThread();
		return VolumetricClouds->GetActive();
	}

	auto FScene::GetActiveVolumetricCloud_RenderThread(
		FVolumetricCloudSceneSnapshot& OutCloud
	) const -> bool
	{
		const FVolumetricCloudSceneInfo* Info =
			GetActiveVolumetricCloudSceneInfo_RenderThread();
		if (Info == nullptr) return false;
		OutCloud.Desc = Info->GetProxy().GetDesc();
		return true;
	}

	auto FScene::GetVolumetricCloudCount_RenderThread() const -> size_t
	{
		CheckRenderingThread();
		return VolumetricClouds->Num();
	}
} // namespace Durin
