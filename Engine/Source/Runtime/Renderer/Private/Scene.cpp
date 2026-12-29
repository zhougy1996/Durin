#include "Scene.h"
#include "DynamicRHI.h"
#include "Engine/World.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialRenderTypes.h"
#include "Renderers/MeshPassProcessor.h"
#include "UniformBuffer.h"
#include "Resources/RendererResources.h"
#include "RendererModule.h"
#include "SceneRegistry.h"
#include "LightSceneInfo.h"
#include "GPUScene.h"

#include "Components/LightComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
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
		// Render thread only. Only packed primitives can publish cached commands.
		std::unordered_set<FScene*> GScenesWithPrimitives;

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
		requiref(GDynamicRHI != nullptr, "Renderer scenes require an active RHI.");
		GPUScene = CreateRenderResource<FGPUScene>();
		GActiveSceneCount.fetch_add(1, std::memory_order_relaxed);
		GAllocatedSceneCount.fetch_add(1, std::memory_order_relaxed);
	}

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

    auto FScene::UpdateEnvironmentLighting() -> void
    {
        require(IsInGameThread());
        if (auto* World = GetWorld()) World->SendAllEndOfFrameUpdates();
        if (Renderer && LifecycleState.load() == ELifecycleState::Active)
            EnqueueRenderCommand("UpdateEnvironmentLighting", [this](FRHICommandListImmediate& Commands) {
                GetRendererResources().PendingEnvironmentScenes.insert(this);
            });
    }

	auto FScene::AddPrimitive(DPrimitiveComponent* Primitive) -> void
	{
		RequireComponentBoundary(Primitive, "AddPrimitive");
		requiref(Primitive->GetRenderScene() == this, "AddPrimitive requires the component to target this scene.");
		requiref(Primitive->SceneProxy == nullptr, "AddPrimitive cannot publish a component twice.");
		std::unique_ptr<FPrimitiveSceneProxy> Proxy = Primitive->CreateSceneProxy();
		if (Proxy == nullptr) return;
		const FPrimitiveComponentId Id = Primitive->EnsurePrimitiveComponentId();
		FPrimitiveSceneProxy* Token = Proxy.get();
		Proxy->CustomPrimitiveData = Primitive->GetCustomPrimitiveData();
		Proxy->SetRenderParticipation(Primitive->GetRenderParticipation());
		const auto* Owner = Primitive->GetOwner();
		const auto* Level = Owner ? Owner->GetLevel() : nullptr;
		RequireActive("AddPrimitive");
		const FMatrix Transform = Primitive->GetRenderMatrix();
		requiref(Math::IsFinite(Transform), "AddPrimitive requires a finite transform.");
		Proxy->SetFeatureLevel(GetFeatureLevel());
		auto Info = std::make_unique<FPrimitiveSceneInfo>(Id, std::move(Proxy), Primitive->ShouldRender(),
			Level ? Level->GetPrimitiveLevelVisibility() : FPrimitiveLevelVisibility{});
		EnqueueRenderCommand("AddPrimitive", [this, Info = std::move(Info), Transform](FRHICommandListImmediate& Commands) mutable {
			CheckRenderingThread();
			const auto PrimitiveId = Info->GetId();
			auto [Entry, bInserted] = PrimitiveInfosById.try_emplace(PrimitiveId, std::move(Info));
			requiref(bInserted, "A primitive scene ID cannot be published twice.");
			Entry->second->CreateRenderResources(*this, Commands, Transform);
			PrimitiveUpdates.EnqueueAdd(*Entry->second);
		});
		Primitive->SceneProxy = Token;
	}

	auto FScene::RemovePrimitive(DPrimitiveComponent* Primitive) -> void
	{
		RequireComponentBoundary(Primitive, "RemovePrimitive");
		requiref(Primitive->GetRenderScene() == this, "RemovePrimitive requires the component to target this scene.");
		if (Primitive->SceneProxy == nullptr) return;
		RequireActive("RemovePrimitive");
		EnqueueRenderCommand("RemovePrimitive", [this, Id = Primitive->GetPrimitiveComponentId()](FRHICommandListImmediate&) {
			CheckRenderingThread();
			if (auto Entry = PrimitiveInfosById.extract(Id))
				RemovePrimitiveSceneInfo_RenderThread(std::move(Entry.mapped()));
		});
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

	auto FScene::UpdateReflectionCapture(const FReflectionCaptureProxy* Previous,
		std::shared_ptr<const FReflectionCaptureProxy> Next) -> void
	{
		RequireActive("UpdateReflectionCapture");
		EnqueueRenderCommand("UpdateReflectionCapture", [this, Previous, Next = std::move(Next)](FRHICommandListImmediate&) {
			auto& Captures = EnvironmentLighting->Reflections.Registered;
			if (Previous) std::erase_if(Captures, [Previous](const auto& Entry) { return Entry.get() == Previous; });
			if (Next)
			{
				const auto At = std::ranges::lower_bound(Captures, Next, [](const auto& A, const auto& B) {
					return std::tie(A->Radius, A->SelectionKey) < std::tie(B->Radius, B->SelectionKey);
				});
				Captures.insert(At, Next);
			}
			if (Renderer) GetRendererResources().PendingEnvironmentScenes.insert(this);
		});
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
			if (Renderer) GetRendererResources().PendingEnvironmentScenes.insert(this);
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
			if (Renderer) GetRendererResources().PendingEnvironmentScenes.insert(this);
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
				if (!ResolveSpecifiedEnvironmentCube_RenderThread(Candidate->Texture)) continue;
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
				WaitForCacheMeshDrawCommandsTask();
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
				CheckRenderingThread();
				if (!MaterialParameterCollections.contains(CollectionId)) return;
				InvalidateCollectionBindings(CollectionId);
				MaterialParameterCollections.erase(CollectionId);
			});
	}

	auto FScene::GetParameterCollectionBuffer(const FMaterialParameterCollectionLayout& Required) const
		-> std::optional<FRHIUniformBufferRange>
	{
		check(IsInRenderingThread() || IsInWorkerThread());
		const auto It = MaterialParameterCollections.find(Required.CollectionId);
		if (It == MaterialParameterCollections.end()) return std::nullopt;
		const auto& Collection = It->second;
		if (Collection.bDirty || !Collection.Snapshot->Layout.HasCompatibleSchema(Required)
			|| !Collection.Uniform || !Collection.Uniform->GetRHI()) return FRHIUniformBufferRange{};
		auto Range = Collection.Uniform->GetRange();
		Range.ResourceOwner = Collection.Uniform->GetRHI();
		return Range;
	}

	auto FScene::InvalidateDefaultCollectionBindings(FGuid CollectionId) -> void
	{
		if (!MaterialParameterCollections.contains(CollectionId)) InvalidateCollectionBindings(CollectionId);
	}

	auto FScene::InvalidateCollectionBindings(FGuid CollectionId) -> void
	{
		WaitForCacheMeshDrawCommandsTask();
		const auto UsesCollection = [CollectionId](const FMaterial* Material) {
			if (!Material) return false;
			const auto& Map = Material->GetRenderingThreadShaderMap();
			if (!Map) return false;
			const auto& Required = Map->GetCompilationOutput().CollectionLayouts;
			return std::ranges::find(Required, CollectionId, &FMaterialParameterCollectionLayout::CollectionId) != Required.end();
		};
		// Pass selection can fall back after the batch captured its requested material.
		const bool DefaultAffected = DefaultMaterial && UsesCollection(DefaultMaterial->GetMaterialNoFallback(GetFeatureLevel()));
		for (auto* Primitive : Primitives)
		{
			if (PrimitiveUpdates.IsPendingDelete(*Primitive) || !Primitive->GetStaticMeshes()) continue;
			if (DefaultAffected || std::ranges::any_of(Primitive->GetStaticMeshes()->Meshes, [&](const auto& Mesh) {
				return Mesh.MaterialRenderBinding && UsesCollection(Mesh.MaterialRenderBinding->GetMaterialNoFallback(GetFeatureLevel()));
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

	auto FPrimitiveSceneInfo::GetMeshDeformation(const FMeshBatch& Mesh) const -> FMeshDeformationRasterState
	{
		return Kind == EPrimitiveSceneProxyKind::SplineMesh ? GetSplineMeshProxy().GetDeformationRaster() : Mesh.DeformationRaster;
	}

	auto FStaticMeshBatch::CaptureMeshBatch(const FPrimitiveSceneInfo& SceneInfo) const -> FMeshBatch
	{
		FMeshBatch Batch = *this;
		Batch.PrimitiveId = SceneInfo.GetId();
		Batch.Winding = SceneInfo.GetMeshWinding(*this);
		Batch.DeformationRaster = SceneInfo.GetMeshDeformation(*this);
		Batch.WorldBounds = SceneInfo.GetWorldBounds();
		return Batch;
	}

	static auto MakePrimitiveFlags(const FPrimitiveSceneInfo& Info) -> FPrimitiveFlagsCompact
	{
		const auto& Participation = Info.GetProxy().GetRenderParticipation();
		return {.bVisible = Info.IsVisible(),
			.bRenderInMainPass = Participation.bRenderInMainPass,
			.bCastShadow = Participation.bCastShadow};
	}

	FStaticMeshBatch::FStaticMeshBatch(const FMeshBatch& MeshBatch)
		: FMeshBatch(MeshBatch)
	{
		const auto& Element = GeometryRecord->GetElements()[SegmentIndex];
		if (bViewDependentArguments || bHasExternalBindings || InstanceSceneDataId.IsValid()
			|| !Binding->SupportsCachingMeshDrawCommands()) return;
		bCacheEligible = !bFetchInstanceCountFromScene || ((Winding == 1 || Winding == -1)
			&& Element.SupportsSceneInstanceRange(Binding->GetInput()));
	}

	auto FPrimitiveSceneInfo::AddStaticMeshes() -> void
	{
		struct FBatchingSPDI final : FStaticPrimitiveDrawInterface
		{
			FStaticMeshBatchList List;
			auto DrawMesh(const FMeshBatch& Mesh, float ScreenSize) -> void override
			{
				// Explicit runs belong to a frame. A retained range selects from the live scene.
				require(Mesh.PrimitiveIdMode == EPrimitiveIdMode::PrimID_FromPrimitiveSceneInfo && !Mesh.InstanceRuns);
				require(Mesh.GeometryRecord && Mesh.SegmentIndex < Mesh.GeometryRecord->GetElements().size());
				require(Mesh.Elements.empty() && Mesh.Binding == Mesh.GeometryRecord->GetBinding());
				require(Mesh.SelectedLOD < Mesh.LODCount && Mesh.RequestedLOD < Mesh.LODCount);
				if (List.LODs.size() < Mesh.LODCount) List.LODs.resize(Mesh.LODCount);
				List.LODs[Mesh.SelectedLOD].ScreenSize = ScreenSize;
				List.LODs[Mesh.SelectedLOD].bReadyForRendering = true;
				require(List.Meshes.size() < INDEX_NONE_U32);
				if (List.Sections.empty() || List.Sections.back().LOD != Mesh.SelectedLOD)
					List.Sections.push_back({Mesh.SelectedLOD, static_cast<uint32>(List.Meshes.size()), 0});
				++List.Sections.back().Count;
				List.Meshes.emplace_back(Mesh);
			}
		} PDI;
		Proxy->DrawStaticElements(&PDI);
		if (StaticMeshes || !PDI.List.Meshes.empty()) RemoveCachedMeshDrawCommands();
		StaticMeshRelevances.resize(PDI.List.Meshes.size());
		if (PDI.List.Meshes.empty()) StaticMeshes.reset();
		else
		{
			if (auto LODs = Proxy->CaptureLODSelection_RenderThread()) PDI.List.LODs = std::move(*LODs);
			StaticMeshes = std::make_shared<const FStaticMeshBatchList>(std::move(PDI.List));
		}
	}

	FPrimitiveSceneInfo::FPrimitiveSceneInfo(FPrimitiveComponentId InId,
		std::unique_ptr<FPrimitiveSceneProxy> InProxy, bool bInVisible, FPrimitiveLevelVisibility LevelVisibility)
		: LevelKey(LevelVisibility.LevelKey), Id(InId), Proxy(std::move(InProxy)), Kind(Proxy->GetKind()), bVisible(bInVisible)
	{
		Proxy->bForceHidden = LevelVisibility.bForceHidden;
	}

	auto FPrimitiveSceneInfo::CreateRenderResources(FScene& InScene, FRHICommandListBase& Commands, const FMatrix& Transform) -> void
	{
		Scene = &InScene;
		Proxy->SetTransform(Transform);
		RefreshBounds();
		for (const auto& Material : Proxy->GetUsedMaterials()) if (Material) Material->AddSceneReference(*Scene);
		if (const auto* Mesh = dynamic_cast<const FStaticMeshSceneProxy*>(Proxy.get()); Mesh && Mesh->GetRenderData())
			Mesh->GetRenderData()->AddSceneReference(*Scene);
		Proxy->CreateRenderThreadResources(Commands);
	}

	FPrimitiveSceneInfo::~FPrimitiveSceneInfo()
	{
		ReleaseRenderResources();
	}
	auto FPrimitiveSceneInfo::GetSceneInfoRef() const -> FPrimitiveSceneInfoRef
	{ return Scene ? FPrimitiveSceneInfoRef{Scene->GPUScene, GPUSceneHandle} : FPrimitiveSceneInfoRef{}; }

	auto FPrimitiveSceneInfo::ReleaseRenderResources() -> void
	{
		if (!Scene) return;
		RemoveCachedMeshDrawCommands();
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
		Proxy->DestroyRenderThreadResources();
		Scene = nullptr;
	}

	auto FPrimitiveSceneInfo::RequestGPUSceneUpdate(EGPUSceneDirtyState Dirty) -> void
	{
		if (Scene && Scene->GPUScene->ResolvePrimitive(GPUSceneHandle) == this)
			Scene->GPUScene->AddPrimitiveToUpdate(GetPersistentIndex(), Dirty);
	}
	auto FScene::UpdateStaticDrawListsForMaterials(std::span<FMaterialRenderBinding* const> Materials) -> void
	{
		CheckRenderingThread();
		if (Materials.empty()) return;
		std::unordered_set<FMaterialRenderBinding*> Affected;
		if (Materials.size() > 1) Affected.insert(Materials.begin(), Materials.end());
		const bool DefaultChanged = DefaultMaterial && std::ranges::contains(Materials, DefaultMaterial);
		for (auto* Primitive : Primitives)
			if (!PrimitiveUpdates.IsPendingDelete(*Primitive) && (DefaultChanged || std::ranges::any_of(Primitive->GetProxy().GetUsedMaterials(), [&](const auto& Material) {
				return Materials.size() == 1 ? Material == Materials.front() : Affected.contains(Material);
			})))
			{
				Primitive->bNeedsStaticMeshResubmission = true;
				Primitive->BeginDeferredUpdateStaticMeshes();
			}
	}
	auto FPrimitiveSceneInfo::BeginDeferredUpdateStaticMeshes() -> void
	{
		RemoveCachedMeshDrawCommands();
		RequestStaticMeshUpdate();
	}
	auto FPrimitiveSceneInfo::RequestStaticMeshUpdate() -> void
	{
		if (!Scene || !StaticMeshes || StaticMeshUpdateIndex != INDEX_NONE) return;
		StaticMeshUpdateIndex = static_cast<int32>(Scene->PrimitivesNeedingStaticMeshUpdate.size());
		Scene->PrimitivesNeedingStaticMeshUpdate.push_back(this);
	}
	void FScene::UpdateSceneUniformBuffers(FRHICommandListBase& Commands)
	{
		CheckRenderingThread();
		if (!bCollectionsDirty) return;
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

	auto FScenePrimitiveUpdates::GetOrAdd(FPrimitiveSceneInfo& Info) -> FCommand&
	{
		if (Info.UpdateIndex == INDEX_NONE)
		{
			Info.UpdateIndex = static_cast<int32>(Commands.size());
			Commands.push_back({.Info = &Info});
		}
		return Commands[Info.UpdateIndex];
	}

	auto FScenePrimitiveUpdates::EnqueueAdd(FPrimitiveSceneInfo& Info) -> void
	{
		GetOrAdd(Info).bAdded = true;
	}

	auto FScenePrimitiveUpdates::EnqueueDelete(std::unique_ptr<FPrimitiveSceneInfo> Info) -> void
	{
		auto& Command = GetOrAdd(*Info);
		Command.Deleted = std::move(Info);
	}

	auto FScenePrimitiveUpdates::IsPendingDelete(const FPrimitiveSceneInfo& Info) const -> bool
	{
		return Info.UpdateIndex != INDEX_NONE && Commands[Info.UpdateIndex].Deleted != nullptr;
	}

	auto FScenePrimitiveUpdates::EnqueueTransform(FPrimitiveSceneInfo& Info, const FMatrix& Transform) -> void
	{
		auto& Index = GetOrAdd(Info).TransformIndex;
		if (Index == INDEX_NONE)
		{
			Index = static_cast<int32>(Transforms.size());
			Transforms.push_back(Transform);
		}
		else Transforms[Index] = Transform;
	}

	auto FScenePrimitiveUpdates::Reset() -> void
	{
		for (const auto& Command : Commands) Command.Info->UpdateIndex = INDEX_NONE;
		Commands.clear();
		Transforms.clear();
	}

	auto FScene::RemovePrimitiveSceneInfo_RenderThread(std::unique_ptr<FPrimitiveSceneInfo> Info) -> void
	{
		// Asset release may follow this command before the next scene update.
		auto& Removed = *Info;
		PrimitiveUpdates.EnqueueDelete(std::move(Info));
		Removed.ReleaseRenderResources();
	}

	auto FScene::UpdateAllPrimitiveSceneInfos() -> void
	{
		CheckRenderingThread();
		WaitForCacheMeshDrawCommandsTask();
		ApplySceneUpdates();
	}

	auto FScene::ApplySceneUpdates() -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Scene.ApplySceneUpdates");
		const auto Changes = PrimitiveUpdates.GetCommands();
		bool bMembershipChanged = false;
		for (const auto& Change : Changes)
		{
			// A proxy added and deleted before publication never occupied a slot.
			if (!Change.Deleted || Change.bAdded) continue;
			RemovePrimitiveFromScene(*Change.Info);
			bMembershipChanged = true;
		}
		for (const auto& Change : Changes)
		{
			if (Change.Deleted || Change.TransformIndex == INDEX_NONE) continue;
			Change.Info->SetTransform(PrimitiveUpdates.GetTransform(Change.TransformIndex));
		}
		for (const auto& Change : Changes)
		{
			if (!Change.bAdded || Change.Deleted) continue;
			AddPrimitiveToScene(*Change.Info);
			bMembershipChanged = true;
		}
		// Resolve against final membership so replacements and surviving withdrawals agree.
		for (const auto& [LevelKey, Command] : LevelCommands)
		{
			const auto Entry = PrimitivesByLevel.find(LevelKey);
			if (Entry == PrimitivesByLevel.end()) continue;
			for (auto* Info : Entry->second)
			{
				Info->Proxy->bForceHidden = Command == ELevelCommand::Remove;
				Info->RefreshVisibility();
			}
		}
		if (bMembershipChanged) ++OcclusionRevision;
		GPUScene->UpdateCPUData();
		LevelCommands.clear();
		PrimitiveUpdates.Reset();
	}

	auto FScene::UpdateAllPrimitiveSceneInfos(FRDGBuilder& Graph, FRendererResources& Resources) -> Tasks::FTask
	{
		CheckRenderingThread();
		require(Graph.GetState() == ERDGBuilderState::Building);
		WaitForCacheMeshDrawCommandsTask();
		Resources.SurfaceMaterials.UpdateDeferredMaterials(FRHICommandListImmediate::Get());
		UpdateSceneUniformBuffers(FRHICommandListImmediate::Get());
		ApplySceneUpdates();
		const auto Config = Resources.GetPreparationConfig_RenderThread(GetFeatureLevel());
		if (!Config.Version) return {};
		return CacheMeshDrawCommands(Graph, UpdateStaticMeshes(), Config);
	}

	auto FScene::UpdateStaticMeshes() -> std::vector<FPrimitiveSceneInfo*>
	{
		if (bNeedsStaticMeshElementUpdate) ResetCachedMeshDrawCommands();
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
		RefreshVisibility();
	}

	auto FPrimitiveSceneInfo::RefreshVisibility() -> void
	{
		if (!IsIndexValid()) return;
		auto& Flags = Scene->PrimitiveFlagsCompact[PackedIndex];
		if (Flags.bVisible == IsVisible()) return;
		Flags.bVisible = IsVisible();
		++Scene->OcclusionRevision;
	}

	auto FPrimitiveSceneInfo::SetTransform(const FMatrix& InTransform) -> void
	{
		if (Proxy->GetLocalToWorld() == InTransform) return;
		if (Scene) ++Scene->OcclusionRevision;
		const auto Previous = Proxy->GetWinding();
		Proxy->SetTransform(InTransform);
		if (Proxy->GetWinding() != Previous && StaticMeshes && std::ranges::any_of(StaticMeshes->Meshes,
			[](const auto& Mesh) { return !Mesh.bFetchInstanceCountFromScene; }))
			BeginDeferredUpdateStaticMeshes();
		UpdateWorldBounds();
		RequestGPUSceneUpdate(EGPUSceneDirtyState::Transform);
	}

	auto FPrimitiveSceneInfo::UpdateSplineMeshDynamicData(
		FSplineMeshRenderDynamicData DynamicData
	) -> bool
	{
		if (Kind != EPrimitiveSceneProxyKind::SplineMesh) return false;
		if (Scene) Scene->WaitForCacheMeshDrawCommandsTask();
		const auto Update = GetSplineMeshProxy().UpdateDynamicData_RenderThread(FRHICommandListImmediate::Get(), std::move(DynamicData));
		if (Update == ESplineMeshUpdate::Rejected) return false;
		if (Update == ESplineMeshUpdate::Binding) bNeedsStaticMeshResubmission = true;
		if (Update != ESplineMeshUpdate::Parameters) BeginDeferredUpdateStaticMeshes();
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

	auto FScene::AddPrimitiveToScene(FPrimitiveSceneInfo& Info) -> void
	{
		check(!Info.IsIndexValid());
		Info.AddStaticMeshes();
		require(Primitives.size() < std::numeric_limits<int32>::max());
		Info.PackedIndex = static_cast<int32>(Primitives.size());
		auto* DefaultBinding = FMaterialRenderProxy::GetDefaultMaterial_RenderThread(GetFeatureLevel(), GetMaterialQuality());
		if (DefaultMaterial != DefaultBinding)
		{
			if (DefaultMaterial) DefaultMaterial->RemoveSceneReference(*this);
			DefaultMaterial = DefaultBinding;
			if (DefaultMaterial) DefaultMaterial->AddSceneReference(*this);
		}
		if (Primitives.empty())
		{
			GScenesWithPrimitives.insert(this);
			OnDefaultCollectionBindingChanged().AddRaw(this, &FScene::InvalidateDefaultCollectionBindings);
		}
		Primitives.push_back(&Info);
		if (!Info.LevelKey.IsNull())
		{
			auto& Members = PrimitivesByLevel[Info.LevelKey];
			Info.LevelMemberIndex = static_cast<int32>(Members.size());
			Members.push_back(&Info);
		}
		PrimitiveBounds.push_back({FBoxSphereBounds(Info.GetWorldBounds())});
		PrimitiveFlagsCompact.push_back(MakePrimitiveFlags(Info));
		CheckPrimitiveArrays();
		GPUScene->AddPrimitive(Info);
		Info.RequestStaticMeshUpdate();
	}

	auto FScene::UnregisterPrimitiveScene() -> void
	{
		OnDefaultCollectionBindingChanged().RemoveAll(this);
		GScenesWithPrimitives.erase(this);
	}

	auto FScene::RemovePrimitiveFromScene(FPrimitiveSceneInfo& Info) -> void
	{
		if (!Info.LevelKey.IsNull())
		{
			const auto Entry = PrimitivesByLevel.find(Info.LevelKey);
			check(Entry != PrimitivesByLevel.end());
			auto& Members = Entry->second;
			const int32 Slot = Info.LevelMemberIndex;
			check(Slot != INDEX_NONE && Members[Slot] == &Info);
			Members[Slot] = Members.back();
			Members[Slot]->LevelMemberIndex = Slot;
			Members.pop_back();
			Info.LevelMemberIndex = INDEX_NONE;
			if (Members.empty()) PrimitivesByLevel.erase(Entry);
		}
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
		if (Primitives.empty()) UnregisterPrimitiveScene();
		if (Primitives.empty() && DefaultMaterial)
		{
			DefaultMaterial->RemoveSceneReference(*this);
			DefaultMaterial = {};
		}
		PrimitiveBounds.pop_back();
		PrimitiveFlagsCompact.pop_back();
		CheckPrimitiveArrays();
	}

	auto FScene::WaitForCacheMeshDrawCommandsTask() -> void
	{
		if (!CacheMeshDrawCommandsTask.IsValid()) return;
		require(CacheMeshDrawCommandsTask.Wait());
		CacheMeshDrawCommandsTask = {};
	}

	auto FScene::ResetCachedMeshDrawCommands() -> void
	{
		bNeedsStaticMeshElementUpdate = false;
		for (auto* Primitive : Primitives) Primitive->BeginDeferredUpdateStaticMeshes();
		for (auto& List : CachedDrawLists)
		{
			require(List.Commands.size() == 0);
			List.Commands.Reset();
		}
		for (auto& Buckets : CachedMeshDrawCommandStateBuckets) Buckets.Reset();
	}

	auto FScene::InvalidateAllCachedMeshDrawCommands() -> void
	{
		CheckRenderingThread();
		for (auto* Scene : GScenesWithPrimitives)
		{
			Scene->WaitForCacheMeshDrawCommandsTask();
			Scene->bNeedsStaticMeshElementUpdate = true;
		}
	}

	auto FScene::OnStaticMeshGeometryChanged_RenderThread(const FStaticMeshRenderData& Mesh) -> void
	{
		CheckRenderingThread();
		for (auto* Primitive : Primitives)
		{
			if (PrimitiveUpdates.IsPendingDelete(*Primitive)) continue;
			const auto* Proxy = dynamic_cast<const FStaticMeshSceneProxy*>(&Primitive->GetProxy());
			if (Proxy && Proxy->GetRenderData() == &Mesh)
			{
				Primitive->AddStaticMeshes();
				Primitive->BeginDeferredUpdateStaticMeshes();
			}
		}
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

	auto FScene::UpdatePrimitiveVisibility(
		FPrimitiveComponentId PrimitiveId,
		bool bVisible
	) -> void
	{
		RequireActive("UpdatePrimitiveVisibility");
		if (PrimitiveId == InvalidPrimitiveComponentId) return;
		EnqueueRenderCommand("UpdatePrimitiveVisibility", [this, PrimitiveId, bVisible](FRHICommandListImmediate&) {
			CheckRenderingThread();
			if (const auto Found = PrimitiveInfosById.find(PrimitiveId); Found != PrimitiveInfosById.end())
				Found->second->SetVisible(bVisible);
		});
	}

	auto FScene::OnLevelAddedToWorld(FObjectKey LevelKey) -> void
	{
		EnqueueLevelCommand(LevelKey, ELevelCommand::Add);
	}

	auto FScene::OnLevelRemovedFromWorld(FObjectKey LevelKey) -> void
	{
		EnqueueLevelCommand(LevelKey, ELevelCommand::Remove);
	}

	auto FScene::EnqueueLevelCommand(FObjectKey LevelKey, ELevelCommand Command) -> void
	{
		RequireActive("EnqueueLevelCommand");
		EnqueueRenderCommand("LevelCommand", [this, LevelKey, Command](FRHICommandListImmediate&) {
			CheckRenderingThread();
			LevelCommands.insert_or_assign(LevelKey, Command);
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
			PrimitiveUpdates.EnqueueTransform(*Found->second, Transform);
		});
	}

	auto FScene::UpdatePrimitiveCustomData(FPrimitiveComponentId Id, FPrimitiveCustomData Data) -> void
	{
		require(IsInGameThread());
		RequireActive("UpdatePrimitiveCustomData");
		if (!Data.IsValid()) return;
		EnqueueRenderCommand("UpdatePrimitiveCustomData", [this, Id, Data](FRHICommandListImmediate&) {
			if (const auto Found = PrimitiveInfosById.find(Id); Found != PrimitiveInfosById.end())
			{
				Found->second->GetProxy().CustomPrimitiveData = Data;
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
			if (const auto* Delta = std::get_if<FInstanceDataDelta>(&Changes))
			{
				for (const auto& Update : Delta->CustomData)
				{
					if (!Proxy->UpdateCustomData_RenderThread(Update)) continue;
					GPUScene->QueueInstancePayload(Primitive, Update.Id);
				}
				if (Delta->Transforms.empty()) return;
				auto Rows = Proxy->UpdateTransforms_RenderThread(Delta->Transforms);
				if (Rows.empty()) return;
				GPUScene->QueueInstanceTransforms(Primitive, std::move(Rows));
			}
			else
			{
				Proxy->UpdateInstances_RenderThread(std::get<FStaticMeshRenderInstances>(std::move(Changes)));
				Primitive.RequestGPUSceneUpdate(EGPUSceneDirtyState::InstanceData);
			}

			++OcclusionRevision;
			// Live instance selection is independent of command publication.
			Primitive.RefreshBounds();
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
			   && PrimitivesByLevel.empty() && LevelCommands.empty() && Lights->Num() == 0
			   && VolumetricClouds->Num() == 0 && SkyLights.empty() && (!EnvironmentLighting || EnvironmentLighting->Reflections.Registered.empty())
			   && MaterialParameterCollections.empty();
	}

	auto FScene::Clear_RenderThread() -> void
	{
		CheckRenderingThread();
		for (auto& [Id, Info] : PrimitiveInfosById)
			RemovePrimitiveSceneInfo_RenderThread(std::move(Info));
		PrimitiveInfosById.clear();
		UpdateAllPrimitiveSceneInfos();
		check(PrimitivesNeedingStaticMeshUpdate.empty());
		GPUScene.reset();
		Lights->Clear();
		VolumetricClouds->Clear();
		SkyLights.clear();
		if (Renderer) GetRendererResources().PendingEnvironmentScenes.erase(this);
		EnvironmentLighting = {};
		MaterialParameterCollections.clear();
	}

	auto FLightSceneRegistry::Add(std::shared_ptr<FLightSceneProxy> Proxy) -> void
	{
		FLightSceneProxy* RawProxy = Proxy.get();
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

	auto FScene::GetLightSceneInfos() const -> const std::vector<FLightSceneInfo*>&
	{
		return Lights->GetLights();
	}

	auto FVolumetricCloudSceneRegistry::Add(
		std::shared_ptr<FVolumetricCloudSceneProxy> Proxy) -> void
	{
		FVolumetricCloudSceneProxy* RawProxy = Proxy.get();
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
} // namespace Durin
