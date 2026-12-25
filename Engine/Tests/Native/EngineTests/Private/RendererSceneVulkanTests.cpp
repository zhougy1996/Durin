#include "NativeAssetEnvironment.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"

#include "VulkanRenderingTest.h"
#include "Materials/MaterialInterface.h"
#include "RHIResources.h"
#include "Tasks/TaskScheduler.h"
#include "HitProxy.h"
#include "Threading/ThreadEvent.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Rendering/SplineMeshSceneProxy.h"
#include "Rendering/MeshBatch.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "Rendering/LightSceneProxy.h"
#include "Actors/DirectionalLightActor.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "LightSceneTestSupport.h"
#include "CoreGlobals.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "HAL/PlatformLTS.h"
#include "NativeTestSupport.h"
#include "Math/Operations.h"
#include "RenderingThread.h"
#include "Renderers/SceneVisibility.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "Renderers/MeshRendererShared.h"
#include "SceneRendererTestAccess.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/SceneViewPreparation.h"
#include "Resources/RendererResources.h"
#include "Renderers/SceneRenderGraphTypes.h"
#include "Renderers/DirectionalShadowRendering.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "SceneInfo.h"
#include "Rendering/ParallelMeshBatchProvider.h"
#include "Renderers/ForwardLighting.h"
#include "Renderers/ViewPreparationMath.h"
#include "Renderers/SceneViewState.h"
#include "Renderers/DirectionalShadowView.h"
#include "RendererModule.h"
#include "SceneTestAccess.h"
#include "RHICommandList.h"
#include "StaticMesh/StaticMeshResources.h"
#include "ViewRenderStatistics.h"

namespace Durin::Testing
{
#if DURIN_WITH_EDITOR
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
#else
	static TTestEnvironments<FTaskEnvironment, FAssetEnvironment> Environments;
#endif
}

using FRendererSceneVulkanTests = Durin::Testing::FVulkanRenderingTest;

namespace
{
	struct FObservedLight
	{
		bool bPresent = false;
		Durin::FDirectionalLightSceneData Data;
	};

	auto ObserveLight(Durin::FScene& Scene) -> FObservedLight
	{
		auto Result = std::make_shared<FObservedLight>();
		Durin::EnqueueRenderCommand("ObserveLight",
			[&Scene, Result](Durin::FRHICommandListImmediate&) {
				const auto Lights = Scene.GetLightSceneInfos();
				const auto It = std::ranges::find(Lights, Durin::ELightSceneProxyKind::Directional, &Durin::FLightSceneInfo::GetKind);
				Result->bPresent = It != Lights.end();
				if (Result->bPresent)
					Result->Data = (*It)->GetDirectionalProxy().GetData();
			}
		);
		Durin::FlushRenderingCommands();
		return *Result;
	}


	class FTrackedStaticMeshSceneProxy final
		: public Durin::FStaticMeshSceneProxy
	{
	public:
		FTrackedStaticMeshSceneProxy(
			const Durin::FStaticMeshRenderData* RenderData,
			std::shared_ptr<std::atomic<bool>> InDestroyed,
			std::shared_ptr<std::atomic<bool>> InDestroyedOnRenderingThread
		)
			: FStaticMeshSceneProxy(RenderData, {})
			, Destroyed(std::move(InDestroyed))
			, DestroyedOnRenderingThread(
				  std::move(InDestroyedOnRenderingThread)
			  )
		{
		}

		~FTrackedStaticMeshSceneProxy() override
		{
			DestroyedOnRenderingThread->store(
				Durin::IsInRenderingThread(), std::memory_order_release
			);
			Destroyed->store(true, std::memory_order_release);
		}

	private:
		std::shared_ptr<std::atomic<bool>> Destroyed;
		std::shared_ptr<std::atomic<bool>> DestroyedOnRenderingThread;
	};

	auto MakePerspectiveProjection() -> Durin::FMatrix
	{
		Durin::FMatrix Projection(0.0);
		Projection[1][0] = 0.5;
		Projection[2][1] = -1.0;
		Projection[0][2] = -1.0 / 10.0;
		Projection[3][2] = 11.0 / 10.0;
		Projection[0][3] = 1.0;
		return Projection;
	}
}

namespace
{
	// Scene release and proxy destruction are queued. Both must finish before
	// the borrowed mesh data goes out of scope, including on assertion failure.
	struct FMeshTestScene
	{
		Durin::FStaticMeshRenderData RenderData;
		Durin::FSceneTestOwner Owner;

		~FMeshTestScene()
		{
			Owner.Reset();
			Durin::FlushRenderingCommands();
		}
	};
}

static auto PrepareLightsForContract(Durin::FScene& Scene, const Durin::FSceneView& View) -> Durin::FSortedLightSetSceneInfo
{
	using namespace Durin;
	FSceneViewFamily Family(&Scene, FSceneViewInitOptions{});
	Family.GetViews().front() = View;
	FRendererResources SharedResources;
	auto Output = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("LightContract", 32, 32, EPixelFormat::RGBA16_FLOAT));
	FSceneRenderer Renderer(SharedResources, Family, *Output);
	return FSceneRendererTestAccess::GatherLights(Renderer);
}

TEST_F(FRendererSceneVulkanTests, WorldCleanupDefersSceneDeletionBehindQueuedCommands)
{
	Durin::FRendererModule RendererModule;
	auto Standalone = RendererModule.CreateScene();
	EXPECT_EQ(Standalone->GetWorld(), nullptr);
	auto* World = Durin::NewObject<Durin::DWorld>();
	ASSERT_TRUE(World->InitWorld({.Renderer = &RendererModule}));
	auto* ConcreteScene = static_cast<Durin::FScene*>(World->GetRenderScene());
	EXPECT_EQ(ConcreteScene->GetWorld(), World);
	Durin::FSceneInterfaceTestAccess::ReleaseScene(Standalone);
	struct FBlockedRenderCommandState
	{
		std::mutex Mutex;
		std::condition_variable CV;
		bool bStarted = false;
		bool bContinue = false;
	};
	auto BlockedRenderCommand =
		std::make_shared<FBlockedRenderCommandState>();
	Durin::EnqueueRenderCommand("BlockRenderThread",
		[BlockedRenderCommand](Durin::FRHICommandListImmediate&) {
			std::unique_lock Lock(BlockedRenderCommand->Mutex);
			BlockedRenderCommand->bStarted = true;
			BlockedRenderCommand->CV.notify_all();
			BlockedRenderCommand->CV.wait(Lock, [&] {
				return BlockedRenderCommand->bContinue;
			});
		}
	);
	{
		std::unique_lock Lock(BlockedRenderCommand->Mutex);
		BlockedRenderCommand->CV.wait(Lock, [&] {
			return BlockedRenderCommand->bStarted;
		});
	}

	Durin::FStaticMeshRenderData RenderData;
	RenderData.LocalBounds = Durin::FBox(
		Durin::FVector3(-1.0), Durin::FVector3(1.0)
	);
	auto Destroyed = std::make_shared<std::atomic<bool>>(false);
	auto DestroyedOnRenderingThread =
		std::make_shared<std::atomic<bool>>(false);
	auto ObservedQueuedMutation = std::make_shared<std::atomic<bool>>(false);

	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*ConcreteScene, Durin::FPrimitiveComponentId(1), std::make_unique<FTrackedStaticMeshSceneProxy>(&RenderData, Destroyed, DestroyedOnRenderingThread), Durin::FMatrix(1.0));
	Durin::EnqueueRenderCommand("ObserveQueuedSceneMutation",
		[ConcreteScene, ObservedQueuedMutation](
			Durin::FRHICommandListImmediate&
		) {
			ConcreteScene->UpdateAllPrimitiveSceneInfos();
			ObservedQueuedMutation->store(
				ConcreteScene->GetPrimitiveSceneInfos().size() == 1,
				std::memory_order_release
			);
		}
	);

	World->CleanupWorld();
	EXPECT_EQ(World->GetRenderScene(), nullptr);
	EXPECT_EQ(ConcreteScene->GetWorld(), nullptr);
	EXPECT_FALSE(Destroyed->load());
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::FRenderCommandFence Fence;
	Fence.BeginFence();
	{
		std::lock_guard Lock(BlockedRenderCommand->Mutex);
		BlockedRenderCommand->bContinue = true;
	}
	BlockedRenderCommand->CV.notify_all();
	Fence.Wait();

	EXPECT_TRUE(ObservedQueuedMutation->load(std::memory_order_acquire));
	EXPECT_TRUE(Destroyed->load(std::memory_order_acquire));
	EXPECT_TRUE(
		DestroyedOnRenderingThread->load(std::memory_order_acquire)
	);
}

TEST_F(FRendererSceneVulkanTests, SceneReleaseRejectsMutationAndSecondRelease)
{
	EXPECT_DEATH_IF_SUPPORTED({
		auto Scene = Durin::FSceneInterfaceTestAccess::CreateScene();
		Scene->Release();
		Scene->UpdatePrimitiveVisibility(Durin::FPrimitiveComponentId(1), true); }, "");
	EXPECT_DEATH_IF_SUPPORTED({
		auto Scene = Durin::FSceneInterfaceTestAccess::CreateScene();
		Scene->Release();
		Scene->Release(); }, "");
}

TEST_F(FRendererSceneVulkanTests, SceneOwnerRequiresExplicitRelease)
{
	EXPECT_DEATH_IF_SUPPORTED({
		auto Scene = Durin::FSceneInterfaceTestAccess::CreateScene();
		Scene.reset(); }, "");
}

TEST_F(FRendererSceneVulkanTests, RendererShutdownRejectsAnActiveScene)
{
	Durin::FRendererModule Renderer;
	auto Scene = Renderer.CreateScene();
	EXPECT_DEATH_IF_SUPPORTED(Renderer.ShutdownModule(), "");
	Durin::FSceneInterfaceTestAccess::ReleaseScene(Scene);
}

// Bounds-only fixtures expose caster membership through explicit dynamic requests.
struct FBoundsCasterProxy final : Durin::FStaticMeshSceneProxy
{
	explicit FBoundsCasterProxy(const Durin::FStaticMeshRenderData* Data) : FStaticMeshSceneProxy(Data, {}) {}
	auto GetViewRelevance(const Durin::FSceneView& View) const -> Durin::FPrimitiveViewRelevance override
	{ return FPrimitiveSceneProxy::GetViewRelevance(View); }
	void DrawStaticElements(Durin::FStaticPrimitiveDrawInterface*) const override {}
};

static auto ShadowBuilds(const Durin::FViewInfo& View, size_t Cascade, size_t Light = 0)
	-> std::vector<const Durin::FPrimitiveSceneInfo*>
{
	std::vector<const Durin::FPrimitiveSceneInfo*> Result;
	for (const auto& Packet : View.Resolved.Scene.DirectionalShadows.at(Light).Cascades.at(Cascade).Casters)
		for (const auto& [Info, Item] : Packet.Builds) Result.push_back(Info);
	return Result;
}

TEST_F(FRendererSceneVulkanTests, DirectionalShadowCandidatesStartFromSceneAndKeepRelevantOffCameraCasters)
{
	FMeshTestScene Mesh;
	auto& RenderData = Mesh.RenderData;
	auto& Scene = *Mesh.Owner;
	RenderData.LocalBounds = Durin::FBox(
		Durin::FVector3(-0.25), Durin::FVector3(0.25)
	);
	auto Add = [&](uint64 Id, const Durin::FVector3& Position) {
		Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(Id), std::make_unique<FBoundsCasterProxy>(&RenderData), Durin::Math::TranslationMatrix(Position));
	};
	Add(1, {3.0, 0.0, 0.0});
	Add(2, {3.0, 10.0, 0.0});
	Add(3, {3.0, 1000.0, 0.0});
	Add(4, {3.0, 0.0, 2048.0});  // Upstream, beyond the fitted depth range.
	Add(5, {3.0, 0.0, -2048.0}); // Downstream of every receiver.
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	Durin::FSceneView View;
	View.ProjectionMatrix = MakePerspectiveProjection();
	View.ViewProjectionMatrix = View.ProjectionMatrix;
	View.Settings.DirectionalShadow.MaxCascadeCount = 1u;
	View.ViewRect.Width = 1920;
	View.ViewRect.Height = 1080;
	const Durin::FSceneVisibilityResult Camera =
		Durin::PrepareSceneVisibility(Scene, View);
	ASSERT_EQ(Camera.SceneInfos.size(), 1u);
	EXPECT_EQ(Camera.SceneInfos.front()->GetId().Value, 1u);

	Durin::FDirectionalLightSceneData Light;
	Light.Direction = {0.0, 0.0, -1.0};
	Light.Intensity = 1.0f;
	Durin::FPreparedDirectionalShadowView Shadow;
	View.FeatureLevel = Durin::ERHIFeatureLevel::ES3_1;
	ASSERT_TRUE(Durin::TryPrepareDirectionalShadowView(
		View, Durin::FLightComponentId(8), Light, Shadow
	));
	EXPECT_EQ(Shadow.Cascades[0].CasterView.GetFeatureLevel(), View.GetFeatureLevel());
	Durin::FViewInfo Main, Comparison;
	Main.Logical.PreparedView.emplace().DirectionalShadows.emplace_back().View = Shadow;
	Comparison.Logical.PreparedView.emplace().DirectionalShadows.emplace_back().View = Shadow;
	ASSERT_TRUE(Durin::GatherShadowPrimitives(Scene.GetPrimitiveSceneInfos(), Scene.GetPrimitiveBounds(),
		Scene.GetPrimitiveFlagsCompact(), Main).GetResult());
	ASSERT_TRUE(Durin::GatherShadowPrimitives(Scene.GetPrimitiveSceneInfos(), Scene.GetPrimitiveBounds(),
		Scene.GetPrimitiveFlagsCompact(), Comparison, {}, true).GetResult());
	const auto Casters = ShadowBuilds(Main, 0);
	ASSERT_EQ(Casters.size(), 3u);
	EXPECT_EQ(Casters[0]->GetId().Value, 1u);
	EXPECT_EQ(Casters[1]->GetId().Value, 2u);
	EXPECT_EQ(Casters[2]->GetId().Value, 4u);
	EXPECT_EQ(ShadowBuilds(Comparison, 0).size(), 5u);
	const auto& Stats = Main.Observation.Telemetry.View.DirectionalShadow;
	EXPECT_EQ(Stats.ShadowCulledCasters, 2u);
	EXPECT_EQ(Stats.ShadowSceneTraversals, 1u);
	EXPECT_EQ(Stats.ShadowUniqueSubmittedCasters, 5u);
	EXPECT_EQ(Stats.ShadowCascadeClassificationTests, 5u);
	EXPECT_EQ(Stats.ShadowMembershipPopcount, 3u);
}

TEST_F(FRendererSceneVulkanTests, ShadowRangesKeepSceneOrderAndDeferOnlyThreadBoundProviders)
{
	using namespace Durin;
	ASSERT_TRUE(IsTaskSchedulerRunning());
	struct FOwnerOnly final : FPrimitiveSceneProxy
	{
		auto GetLocalBounds() const -> FBox override { return FBox(FVector3(-0.1), FVector3(0.1)); }
		void CollectMeshBatches(const FMeshCollectionContext&, FMeshBatchCollector&) const override {}
	};
	struct FImmutable final : FParallelMeshBatchProvider
	{
		auto GetLocalBounds() const -> FBox override { return FBox(FVector3(-0.1), FVector3(0.1)); }
		void CollectMeshBatches(const FMeshCollectionContext&, FMeshBatchCollector&) const override {}
	};
	FMeshTestScene Mesh;
	auto& Scene = *Mesh.Owner;
	constexpr size_t Count = 2 * ShadowPrimitivesPerPacket + 1;
	for (uint32 Id = 1; Id <= Count; ++Id)
	{
		std::unique_ptr<FPrimitiveSceneProxy> Proxy;
		if (Id % 3) Proxy = std::make_unique<FOwnerOnly>();
		else Proxy = std::make_unique<FImmutable>();
		Proxy->SetRenderParticipation({.bCastShadow = Id % 7 != 0, .bRenderInMainPass = false});
		FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(Id), std::move(Proxy),
			Math::TranslationMatrix(FVector3(Id % 4, 0.0, 0.0)), Id % 5 != 0);
	}
	FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	ASSERT_EQ(Scene.GetPrimitiveSceneInfos().size(), Count);
	FPreparedDirectionalShadowView Shadow;
	Shadow.CascadeCount = MaxDirectionalShadowCascades;
	for (uint32 Index = 0; Index < Shadow.CascadeCount; ++Index)
	{
		auto& Cascade = Shadow.Cascades[Index];
		Cascade.bEnabled = Index != 1;
		auto& Volume = Cascade.CasterVolume;
		Volume.Right = {1.0, 0.0, 0.0};
		Volume.Up = {0.0, 1.0, 0.0};
		Volume.Forward = {0.0, 0.0, 1.0};
		Volume.MinimumXY = FVector2(-1.0);
		Volume.Maximum = FVector3(Index + 0.5);
	}
	FViewInfo View;
	View.Logical.PreparedView.emplace().DirectionalShadows.emplace_back().View = Shadow;
	ASSERT_TRUE(GatherShadowPrimitives(Scene.GetPrimitiveSceneInfos(), Scene.GetPrimitiveBounds(),
		Scene.GetPrimitiveFlagsCompact(), View).GetResult());
	const auto& Stats = View.Observation.Telemetry.View.DirectionalShadow;
	const size_t Submitted = Count - Count / 7;
	const size_t Hidden = Count / 5 - Count / 35;
	EXPECT_EQ(Stats.ShadowSceneTraversals, 1u);
	EXPECT_EQ(Stats.ShadowUniqueSubmittedCasters, Submitted);
	EXPECT_EQ(Stats.ShadowUniqueHiddenCasters, Hidden);
	EXPECT_EQ(Stats.ShadowCascadeClassificationTests, 2 * (Submitted - Hidden));
	size_t Membership = 0;
	for (uint32 Index = 0; Index < Shadow.CascadeCount; ++Index)
	{
		std::vector<const FPrimitiveSceneInfo*> Expected;
		for (const auto* Info : Scene.GetPrimitiveSceneInfos())
		{
			const auto Id = Info->GetId().Value;
			if (Index == 1 || !(Id % 7) || !(Id % 5) || Id % 4 > Index) continue;
			Expected.push_back(Info);
		}
		EXPECT_EQ(ShadowBuilds(View, Index), Expected);
		auto& Cascade = View.Resolved.Scene.DirectionalShadows[0].Cascades[Index];
		for (auto& Packet : Cascade.Casters)
			for (const auto& [Info, Item] : Packet.Builds)
				EXPECT_EQ(bool(Item.Dynamic), Info->GetId().Value % 3 == 0);
		if (Index != 1) EXPECT_EQ(Stats.ShadowCascades[Index].CulledCasters, Submitted - Hidden - Expected.size());
		Membership += Expected.size();
	}
	EXPECT_EQ(Stats.ShadowMembershipPopcount, Membership);
	EnqueueRenderCommand("FinishShadowRanges", [&](FRHICommandListImmediate&) {
		for (uint32 C = 0; C < Shadow.CascadeCount; ++C)
		{
			const auto Expected = ShadowBuilds(View, C);
			FSceneVisibilityResult Selection;
			for (auto& Packet : View.Resolved.Scene.DirectionalShadows[0].Cascades[C].Casters)
				ASSERT_TRUE(Packet.AppendToSelection(Shadow.Cascades[C].CasterView, Selection));
			ASSERT_EQ(Selection.BuildRequests.size(), Expected.size());
			for (size_t Index = 0; Index < Expected.size(); ++Index)
			{
				const auto& Request = Selection.BuildRequests[Index];
				EXPECT_EQ(Request.Info, Expected[Index]);
				ASSERT_TRUE(Request.Relevance);
				EXPECT_TRUE(Request.Relevance->Dynamic);
			}
		}
	});
	FlushRenderingCommands();
}

TEST_F(FRendererSceneVulkanTests, ShadowGatherSharesOneTraversalAcrossLightsAndCascadeMasks)
{
	FMeshTestScene Mesh;
	auto& RenderData = Mesh.RenderData;
	auto& Scene = *Mesh.Owner;
	RenderData.LocalBounds = Durin::FBox(
		Durin::FVector3(-0.05), Durin::FVector3(0.05)
	);
	for (const auto [Id, X] : std::array{
			 std::pair<uint64, double>{1u, 0.0},
			 std::pair<uint64, double>{2u, 1.5},
			 std::pair<uint64, double>{3u, 2.5},
			 std::pair<uint64, double>{4u, 10.0}
		 })
	{
		Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(Id), std::make_unique<FBoundsCasterProxy>(&RenderData), Durin::Math::TranslationMatrix(Durin::FVector3(X, 0.0, 0.0)));
	}
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);

	Durin::FPreparedDirectionalShadowView Shadow;
	Shadow.bEnabled = true;
	Shadow.CascadeCount = Durin::MaxDirectionalShadowCascades;
	for (uint32 CascadeIndex = 0;
		 CascadeIndex < Shadow.CascadeCount; ++CascadeIndex)
	{
		auto& Cascade = Shadow.Cascades[CascadeIndex];
		Cascade.bEnabled = true;
		Cascade.CasterVolume.Right = {1.0, 0.0, 0.0};
		Cascade.CasterVolume.Up = {0.0, 1.0, 0.0};
		Cascade.CasterVolume.Forward = {0.0, 0.0, 1.0};
		const double Extent = static_cast<double>(CascadeIndex + 1);
		Cascade.CasterVolume.MinimumXY = {-Extent, -Extent};
		Cascade.CasterVolume.Maximum = {Extent, Extent, Extent};
	}
	Durin::FViewInfo View;
	auto& Lights = View.Logical.PreparedView.emplace().DirectionalShadows;
	Lights.emplace_back().View = Shadow;
	auto& Other = Lights.emplace_back().View;
	Other.CascadeCount = 1;
	Other.Cascades[0] = Shadow.Cascades[0];
	Other.Cascades[0].CasterVolume.MinimumXY.x = 9.0;
	Other.Cascades[0].CasterVolume.Maximum.x = 11.0;
	ASSERT_TRUE(Durin::GatherShadowPrimitives(Scene.GetPrimitiveSceneInfos(), Scene.GetPrimitiveBounds(),
		Scene.GetPrimitiveFlagsCompact(), View).GetResult());
	const auto& Stats = View.Observation.Telemetry.View.DirectionalShadow;
	EXPECT_EQ(Stats.ShadowUniqueSubmittedCasters, 4u);
	std::array<uint8, 4> Masks{};
	for (uint32 Index = 0; Index < Shadow.GetProjections().size(); ++Index)
	{
		for (const auto* Info : ShadowBuilds(View, Index))
		{
			ASSERT_NE(Info, nullptr);
			const auto Id = Info->GetId().Value;
			ASSERT_GE(Id, 1u);
			ASSERT_LE(Id, Masks.size());
			Masks[Id - 1] |= static_cast<uint8>(1u << Index);
		}
	}
	EXPECT_EQ(Masks[0], 0b111u);
	EXPECT_EQ(Masks[1], 0b110u);
	EXPECT_EQ(Masks[2], 0b100u);
	EXPECT_EQ(Masks[3], 0u);
	EXPECT_EQ(Stats.ShadowSceneTraversals, 1u);
	EXPECT_EQ(Stats.ShadowCascadeClassificationTests, 16u);
	EXPECT_EQ(Stats.ShadowMembershipPopcount, 7u);
	const auto Single = ShadowBuilds(View, 0, 1);
	ASSERT_EQ(Single.size(), 1u);
	EXPECT_EQ(Single.front()->GetId(), Durin::FPrimitiveComponentId(4));
}

TEST_F(FRendererSceneVulkanTests, PrimitiveMembershipOwnsClassificationBoundsAndFifoLifetime)
{
	FMeshTestScene Mesh;
	auto& RenderData = Mesh.RenderData;
	auto& Scene = *Mesh.Owner;
	RenderData.LocalBounds = Durin::FBox(
		Durin::FVector3(-1.0, -2.0, -3.0),
		Durin::FVector3(1.0, 2.0, 3.0)
	);
	const Durin::FPrimitiveComponentId Id(41);
	const Durin::FMatrix InitialTransform = Durin::Math::TranslationMatrix(
		Durin::FVector3(10.0, 20.0, 30.0)
	);

	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Id, std::make_unique<Durin::FStaticMeshSceneProxy>(&RenderData, std::vector<Durin::FMaterialRenderProxy*>{}), InitialTransform);
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	ASSERT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);
	ASSERT_EQ(Scene.GetPrimitiveBounds().size(), 1u);
	const Durin::FPrimitiveSceneInfo* Info = Scene.GetPrimitiveSceneInfos().front();
	EXPECT_EQ(Info->GetId(), Id);
	EXPECT_TRUE(Info->GetLocalBounds().bIsValid);
	EXPECT_EQ(Info->GetWorldBounds().Min, Durin::FVector3(9.0, 18.0, 27.0));
	EXPECT_EQ(Info->GetWorldBounds().Max, Durin::FVector3(11.0, 22.0, 33.0));
	Scene.UpdatePrimitiveVisibility(Id, false);
	Durin::FlushRenderingCommands();
	EXPECT_FALSE(Info->IsVisible());
	EXPECT_FALSE(Scene.GetPrimitiveFlagsCompact()[0].bVisible);
	Scene.UpdatePrimitiveVisibility(Id, true);
	Durin::FlushRenderingCommands();
	EXPECT_TRUE(Info->IsVisible());
	EXPECT_TRUE(Scene.GetPrimitiveFlagsCompact()[0].bVisible);
	Scene.UpdatePrimitiveTransform(
		Id,
		Durin::Math::ScaleMatrix(Durin::FVector3(-2.0, 3.0, 0.5))
	);
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	EXPECT_EQ(Info->GetWorldBounds().Min, Durin::FVector3(-2.0, -6.0, -1.5));
	EXPECT_EQ(Info->GetWorldBounds().Max, Durin::FVector3(2.0, 6.0, 1.5));
	EXPECT_EQ(Scene.GetPrimitiveBounds()[0].BoxSphereBounds.Origin, Info->GetWorldBounds().GetCenter());
	EXPECT_EQ(Scene.GetPrimitiveBounds()[0].BoxSphereBounds.BoxExtent, Info->GetWorldBounds().GetExtent());
	EXPECT_DOUBLE_EQ(Scene.GetPrimitiveBounds()[0].BoxSphereBounds.SphereRadius, 6.5);

	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Id, nullptr, Durin::FMatrix(1.0));
	Durin::FlushRenderingCommands();
	EXPECT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);

	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, Id);
	Scene.UpdatePrimitiveTransform(Id, Durin::FMatrix(2.0));
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	EXPECT_TRUE(Scene.GetPrimitiveSceneInfos().empty());
	EXPECT_TRUE(Scene.GetPrimitiveBounds().empty());
	EXPECT_TRUE(Scene.GetPrimitiveFlagsCompact().empty());

	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Id, std::make_unique<Durin::FStaticMeshSceneProxy>(&RenderData, std::vector<Durin::FMaterialRenderProxy*>{}), Durin::FMatrix(1.0));
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	EXPECT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);
}

TEST_F(FRendererSceneVulkanTests, VisibilityClassifiesOnceAndKeepsFallbacksVisible)
{
	Durin::FStaticMeshRenderData InvalidBoundsRenderData;
	FMeshTestScene Mesh;
	auto& RenderData = Mesh.RenderData;
	auto& Scene = *Mesh.Owner;
	RenderData.LocalBounds = Durin::FBox(
		Durin::FVector3(-0.5), Durin::FVector3(0.5)
	);

	auto AddStaticMesh = [&](uint64 Id, const Durin::FVector3& Location,
							 bool bVisible, const Durin::FStaticMeshRenderData* RenderData) {
		Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(Id), std::make_unique<FBoundsCasterProxy>(RenderData), Durin::Math::TranslationMatrix(Location), bVisible);
	};
	AddStaticMesh(1, {3.0, 0.0, 0.0}, true, &RenderData);
	AddStaticMesh(2, {3.0, 0.0, 0.0}, false, &RenderData);
	AddStaticMesh(3, {3.0, 20.0, 0.0}, true, &RenderData);
	AddStaticMesh(4, {3.0, 0.0, 0.0}, true, &InvalidBoundsRenderData);
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);

	Durin::FSceneView View;
	View.ProjectionMatrix = MakePerspectiveProjection();
	View.ViewProjectionMatrix = View.ProjectionMatrix;
	Durin::FSceneVisibilityResult Visibility;
	Durin::PrepareSceneVisibility(Scene, View, Visibility, true);
	EXPECT_EQ(Visibility.PrimitiveRecords.size(), 4u);
	EXPECT_EQ(Visibility.Counts.SubmittedPrimitives, 4u);
	EXPECT_EQ(Visibility.Counts.HiddenPrimitives, 1u);
	EXPECT_EQ(Visibility.Counts.FrustumCulledPrimitives, 1u);
	EXPECT_EQ(Visibility.Counts.InvalidBoundsFallbacks, 1u);

	Durin::FProjectedShadowInfo Projection;
	Projection.bEnabled = true;
	Projection.CasterVolume.Right = {1, 0, 0};
	Projection.CasterVolume.Up = {0, 1, 0};
	Projection.CasterVolume.Forward = {0, 0, 1};
	Projection.CasterVolume.MinimumXY = {-4, -4};
	Projection.CasterVolume.Maximum = {4, 4, 4};
	Durin::FViewInfo ShadowView;
	auto& Fit = ShadowView.Logical.PreparedView.emplace().DirectionalShadows.emplace_back().View;
	Fit.CascadeCount = 1;
	Fit.Cascades[0] = Projection;
	ASSERT_TRUE(Durin::GatherShadowPrimitives(Scene.GetPrimitiveSceneInfos(), Scene.GetPrimitiveBounds(),
		Scene.GetPrimitiveFlagsCompact(), ShadowView).GetResult());
	const auto Casters = ShadowBuilds(ShadowView, 0);
	ASSERT_EQ(Casters.size(), 2u);
	EXPECT_EQ(Casters[0]->GetId().Value, 1u);
	EXPECT_EQ(Casters[1]->GetId().Value, 4u);
	EXPECT_EQ(ShadowView.Observation.Telemetry.View.DirectionalShadow.ShadowInvalidBoundsFallbacks, 1u);
	EXPECT_EQ(ShadowView.Observation.Telemetry.View.DirectionalShadow.ShadowCulledCasters, 1u);

	EXPECT_EQ(Visibility.Counts.InvalidViewFallbacks, 0u);
	EXPECT_EQ(Visibility.SceneInfos.size(), 2u);
	const auto CandidateCapacity = Visibility.SceneInfos.capacity();
	Durin::PrepareSceneVisibility(Scene, View, Visibility);
	EXPECT_TRUE(Visibility.PrimitiveRecords.empty());
	EXPECT_EQ(Visibility.SceneInfos.size(), 2u);
	EXPECT_EQ(Visibility.SceneInfos.capacity(), CandidateCapacity);
	EXPECT_EQ(Visibility.Counts.SubmittedPrimitives, 4u);

	View.Settings.Mode.VisibilityMode =
		Durin::EViewVisibilityMode::FrustumCullingDisabled;
	const Durin::FSceneVisibilityResult Disabled =
		Durin::PrepareSceneVisibility(Scene, View);
	EXPECT_EQ(Disabled.Counts.HiddenPrimitives, 1u);
	EXPECT_EQ(Disabled.Counts.FrustumCulledPrimitives, 0u);
	EXPECT_EQ(Disabled.SceneInfos.size(), 3u);
	EXPECT_TRUE(Disabled.PrimitiveRecords.empty());
	EXPECT_EQ(Disabled.PrimitiveRecords.capacity(), 0u);

	View.Settings.Mode.VisibilityMode = Durin::EViewVisibilityMode::Normal;
	View.ProjectionMatrix[0][0] =
		std::numeric_limits<double>::quiet_NaN();
	const Durin::FSceneVisibilityResult InvalidView =
		Durin::PrepareSceneVisibility(Scene, View);
	EXPECT_EQ(InvalidView.Counts.HiddenPrimitives, 1u);
	EXPECT_EQ(InvalidView.Counts.InvalidViewFallbacks, 3u);
	EXPECT_EQ(InvalidView.SceneInfos.size(), 3u);

	// A moved primitive keeps its GPUScene identity and receives subsequent updates at its new slot.
	const auto* Last = Scene.GetPrimitiveSceneInfos().back();
	ASSERT_TRUE(Last->IsIndexValid());
	EXPECT_EQ(Last->GetIndex(), 3);
	const auto Persistent = Last->GetPersistentIndex();
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(2));
	Scene.UpdatePrimitiveTransform(Durin::FPrimitiveComponentId(3),
		Durin::Math::TranslationMatrix(Durin::FVector3(3.0, 0.0, 0.0)));
	Scene.UpdatePrimitiveVisibility(Durin::FPrimitiveComponentId(4), false);
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	ASSERT_EQ(Scene.GetPrimitiveBounds().size(), 3u);
	ASSERT_EQ(Scene.GetPrimitiveFlagsCompact().size(), 3u);
	EXPECT_EQ(Scene.GetPrimitiveSceneInfos()[1], Last);
	EXPECT_EQ(Last->GetIndex(), 1);
	EXPECT_EQ(Last->GetPersistentIndex(), Persistent);
	EXPECT_FALSE(Scene.GetPrimitiveFlagsCompact()[1].bVisible);
	EXPECT_FALSE(Scene.GetPrimitiveBounds()[1].BoxSphereBounds.IsValid());
	EXPECT_TRUE(Scene.GetPrimitiveFlagsCompact()[2].bVisible);
	EXPECT_EQ(Scene.GetPrimitiveSceneInfos()[2]->GetIndex(), 2);
	EXPECT_EQ(Scene.GetPrimitiveBounds()[2].BoxSphereBounds.Origin, Durin::FVector3(3.0, 0.0, 0.0));
	View.ProjectionMatrix = MakePerspectiveProjection();
	Durin::PrepareSceneVisibility(Scene, View, Visibility);
	ASSERT_EQ(Visibility.SceneInfos.size(), 2u);
	EXPECT_EQ(Visibility.SceneInfos[0]->GetId().Value, 1u);
	EXPECT_EQ(Visibility.SceneInfos[1]->GetId().Value, 3u);
	EXPECT_EQ(Visibility.Counts.HiddenPrimitives, 1u);
	EXPECT_EQ(Visibility.Counts.FrustumCulledPrimitives, 0u);

	// Delete the moved entry while static mesh updates are still queued.
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(4));
	Scene.UpdatePrimitiveVisibility(Durin::FPrimitiveComponentId(3), false);
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	ASSERT_EQ(Scene.GetPrimitiveSceneInfos().size(), 2u);
	EXPECT_EQ(Scene.GetPrimitiveSceneInfos()[1]->GetId().Value, 3u);
	EXPECT_EQ(Scene.GetPrimitiveSceneInfos()[1]->GetIndex(), 1);
	EXPECT_FALSE(Scene.GetPrimitiveFlagsCompact()[1].bVisible);
}

TEST_F(FRendererSceneVulkanTests, MainPassRelevanceFollowsProxyReplacementAndViewReuse)
{
	using namespace Durin;
	FMeshTestScene Mesh;
	auto& Scene = *Mesh.Owner;
	FSceneView View;
	View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
	FSceneVisibilityResult Result;
	const auto Replace = [&](bool Main, bool Shadow) {
		auto Proxy = std::make_unique<FStaticMeshSceneProxy>(&Mesh.RenderData, std::vector<FMaterialRenderProxy*>{});
		Proxy->SetRenderParticipation({.bCastShadow = Shadow, .bRenderInMainPass = Main});
		FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(1), std::move(Proxy), FMatrix(1.0));
		FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
		PrepareSceneVisibility(Scene, View, Result);
	};
	Replace(false, true);
	ASSERT_EQ(Result.PrimitiveViewRelevanceMap.size(), 1u);
	EXPECT_EQ(Result.Counts.VisiblePrimitives, 1u);
	EXPECT_EQ(Result.Counts.DrawRelevantPrimitives, 0u);
	EXPECT_FALSE(Result.PrimitiveViewRelevanceMap[0].Flags.bDrawRelevance);
	EXPECT_TRUE(Result.PrimitiveViewRelevanceMap[0].Flags.bShadowRelevance);
	Replace(true, false);
	ASSERT_EQ(Result.PrimitiveViewRelevanceMap.size(), 1u);
	EXPECT_EQ(Result.Counts.DrawRelevantPrimitives, 1u);
	EXPECT_TRUE(Result.PrimitiveViewRelevanceMap[0].Flags.bRenderInMainPass);
	EXPECT_FALSE(Result.PrimitiveViewRelevanceMap[0].Flags.bShadowRelevance);
	FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, FPrimitiveComponentId(1));
	FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	PrepareSceneVisibility(Scene, View, Result);
	EXPECT_TRUE(Result.PrimitiveViewRelevanceMap.empty());
	EXPECT_TRUE(Result.PrimitiveDefinitelyUnoccludedMap.empty());
	EXPECT_TRUE(Result.PrimitiveVisibilityMap.empty());
	EXPECT_EQ(Result.Counts, FSceneViewVisibilityStatistics{});
}

TEST_F(FRendererSceneVulkanTests, VisibilityWordsPreservePackedOrderAcrossViewsAndRemoval)
{
	using namespace Durin;
	FMeshTestScene Mesh;
	auto& Scene = *Mesh.Owner;
	Mesh.RenderData.LocalBounds = FBox(FVector3(-0.5), FVector3(0.5));
	FViewInfo Main, Auxiliary;
	Main.ProjectionMatrix = MakePerspectiveProjection();
	Main.ViewProjectionMatrix = Main.ProjectionMatrix;
	Auxiliary.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
	auto& Visible = Main.Logical.Visibility;
	PrepareSceneVisibility(Scene, Main, Visible);
	EXPECT_TRUE(Visible.FrustumVisibilityMap.empty());
	{
		FVisibilityTaskData Empty;
		Empty.LaunchVisibilityTasks(Scene, std::span(&Main, 1));
		EXPECT_TRUE(Empty.GetFrustumTask(0).IsCompleted());
		ASSERT_TRUE(Empty.ProcessRenderThreadTasks(0));
		EXPECT_TRUE(Visible.SceneInfos.empty());
	}
	for (uint64 Index = 0; Index < 1025; ++Index)
	{
		FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(Index + 1),
			std::make_unique<FStaticMeshSceneProxy>(&Mesh.RenderData, std::vector<FMaterialRenderProxy*>{}),
			Math::TranslationMatrix(FVector3(3.0, Index % 3 == 0 ? 20.0 : 0.0, 0.0)), Index % 5 != 0);
	}
	FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	const auto CheckMain = [&] {
		PrepareSceneVisibility(Scene, Main, Visible);
		const auto& Packed = Scene.GetPrimitiveSceneInfos();
		const auto Inline = ClassifySceneVisibility(Scene.GetPrimitiveBounds(), Scene.GetPrimitiveFlagsCompact(), Main, false);
		ASSERT_EQ(Inline.Primitives.size(), Packed.size());
		ASSERT_EQ(Inline.TaskCount, 0u);
		EXPECT_EQ(Visible.PrimitiveViewRelevanceMap.size(), Packed.size());
		EXPECT_EQ(Visible.PrimitiveVisibilityMap, Visible.FrustumVisibilityMap);
		EXPECT_EQ(Visible.PrimitiveDefinitelyUnoccludedMap, Visible.PrimitiveVisibilityMap);
		std::vector<uint64> Expected((Packed.size() + 63) / 64);
		size_t Candidate = 0;
		for (size_t Index = 0; Index < Packed.size(); ++Index)
		{
			const auto Source = Packed[Index]->GetId().Value - 1;
			const bool bExpected = Source % 5 != 0 && Source % 3 != 0;
			const auto Class = Inline.Primitives[Index];
			EXPECT_EQ(Class != EPrimitiveVisibilityClassification::Hidden
				&& Class != EPrimitiveVisibilityClassification::FrustumCulled, bExpected);
			EXPECT_EQ(bool(Visible.PrimitiveViewRelevanceMap[Index].Flags.bDrawRelevance), bExpected);
			if (!bExpected) continue;
			Expected[Index / 64] |= uint64{1} << (Index % 64);
			ASSERT_LT(Candidate, Visible.SceneInfos.size());
			EXPECT_EQ(Visible.SceneInfos[Candidate++], Packed[Index]);
		}
		EXPECT_EQ(Visible.FrustumVisibilityMap, Expected);
		EXPECT_EQ(Visible.Counts.DrawRelevantPrimitives, Candidate);
		EXPECT_EQ(Visible.Counts.VisiblePrimitives, Candidate);
		EXPECT_EQ(Visible.Counts.FrustumVisiblePrimitives, Candidate);
		EXPECT_EQ(Visible.SceneInfos.size(), Candidate);
		EXPECT_TRUE(Visible.PrimitiveRecords.empty());
		EXPECT_EQ(Visible.Counts.HiddenPrimitives + Visible.Counts.FrustumCulledPrimitives + Candidate, Packed.size());
	};
	CheckMain();
	const auto Saved = Visible.FrustumVisibilityMap;
	PrepareSceneVisibility(Scene, Auxiliary, Auxiliary.Logical.Visibility, true);
	EXPECT_NE(Auxiliary.Logical.Visibility.FrustumVisibilityMap, Saved);
	EXPECT_EQ(Visible.FrustumVisibilityMap, Saved);
	ASSERT_EQ(Auxiliary.Logical.Visibility.PrimitiveRecords.size(), 1025u);
	ASSERT_NE(PublishLightForTest<FDirectionalLightSceneProxy>(Scene, FLightComponentId(1),
		FDirectionalLightSceneData{.Intensity = 1.0f}, 2), nullptr);
	FlushRenderingCommands();
	const auto CheckFamily = [&](bool bTasks) {
		std::vector<FViewInfo> Views(2);
		Views[0].ViewLightingChannelMask = 1;
		Views[1].ViewLightingChannelMask = 2;
		Views[0].Logical.MainViewCulling = ResolveMainViewCullingPolicy(Main);
		Views[1].Logical.MainViewCulling = ResolveMainViewCullingPolicy(Auxiliary);
		FVisibilityTaskData Work;
		Work.LaunchVisibilityTasks(Scene, Views, bTasks);
		EXPECT_EQ(Work.GetFrustumTask(0).IsValid(), bTasks);
		ASSERT_TRUE(Work.FinishLightVisibility());
		ASSERT_EQ(Views[0].VisibleLightInfos.size(), 1u);
		ASSERT_EQ(Views[1].VisibleLightInfos.size(), 1u);
		EXPECT_FALSE(Views[0].VisibleLightInfos[0].bVisible);
		EXPECT_TRUE(Views[1].VisibleLightInfos[0].bVisible);
		for (const size_t Index : {1u, 0u})
		{
			ASSERT_TRUE(Work.ProcessRenderThreadTasks(Index));
			const auto& Expected = Index ? Auxiliary.Logical.Visibility : Visible;
			const auto& Actual = Views[Index].Logical.Visibility;
			EXPECT_EQ(Actual.FrustumVisibilityMap, Expected.FrustumVisibilityMap);
			EXPECT_EQ(Actual.PrimitiveVisibilityMap, Expected.PrimitiveVisibilityMap);
			EXPECT_EQ(Actual.Counts.VisiblePrimitives, Expected.Counts.VisiblePrimitives);
			EXPECT_EQ(Actual.Counts.HiddenPrimitives, Expected.Counts.HiddenPrimitives);
			EXPECT_EQ(Actual.Counts.FrustumCulledPrimitives, Expected.Counts.FrustumCulledPrimitives);
		}
		Work.Finish();
		Tasks::FTask Unconsumed;
		{
			FVisibilityTaskData Abandoned;
			Abandoned.LaunchVisibilityTasks(Scene, Views, bTasks);
			Unconsumed = Abandoned.GetFrustumTask(1);
		}
		EXPECT_TRUE(Unconsumed.IsCompleted());
	};
	EnqueueRenderCommand("CheckFamilyRelevance", [&](FRHICommandListImmediate&) {
		CheckFamily(false);
		CheckFamily(true);
	});
	FlushRenderingCommands();
	FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, FPrimitiveComponentId(1));
	FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	ASSERT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1024u);
	CheckMain();
}

TEST_F(FRendererSceneVulkanTests, ShadowGatherDependsOnPublicationAndSkipsNonCastersBeforeProjection)
{
	using namespace Durin;
	struct FProvider final : FParallelMeshBatchProvider
	{
		mutable std::atomic<uint32> Visits = 0;
		FMeshLODSelectionSnapshot LODs{{0.5f, false}, {0.25f, true}, {0.0f, true}};
		auto GetParallelLODs() const -> std::span<const FMeshLODSelectionEntry> override { return LODs; }
		auto GetLocalBounds() const -> FBox override { return FBox(FVector3(-0.01), FVector3(0.01)); }
		void CollectMeshBatches(const FMeshCollectionContext& Context, FMeshBatchCollector&) const override
		{
			EXPECT_EQ(Context.Purpose, Context.PrimitiveId.Value == 3 ? EMeshCollectionPurpose::Receiver : EMeshCollectionPurpose::Shadow);
			EXPECT_TRUE(Context.PreparedLOD);
			EXPECT_TRUE(Context.bAllowInstanceRanges);
			++Visits;
		}
	};
	FMeshTestScene Mesh;
	auto& Scene = *Mesh.Owner;
	Tasks::FTaskEvent Gate("Shadow.Publication");
	FProvider* ReceiverOnly = nullptr;
	for (uint32 Index = 0; Index < 3; ++Index)
	{
		auto Provider = std::make_unique<FProvider>();
		if (Index == 2) ReceiverOnly = Provider.get();
		Provider->SetRenderParticipation({.bCastShadow = Index != 2, .bRenderInMainPass = Index == 2});
		FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(Index + 1),
			std::move(Provider), Math::TranslationMatrix(FVector3(4.0, 0.0, 0.0)));
	}
	FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	ASSERT_TRUE(IsTaskSchedulerRunning());
	FViewInfo View;
	View.Logical.bAllowInstanceRanges = true;
	auto& Fit = View.Logical.PreparedView.emplace().DirectionalShadows.emplace_back().View;
	Fit.CascadeCount = 2;
	Fit.Cascades[0].bEnabled = Fit.Cascades[1].bEnabled = true;
	Fit.Cascades[0].CasterView.Settings.Mode.LODMode = EViewLODMode::ForceLOD0;
	auto& Far = Fit.Cascades[1].CasterView;
	Far.ViewRect.Width = 1920;
	Far.ViewRect.Height = 1080;
	Far.ProjectionMatrix = MakePerspectiveProjection();
	Far.ViewProjectionMatrix = Far.ProjectionMatrix;
	FVisibilityTaskData Visibility;
	Visibility.LaunchVisibilityTasks(Scene, {&View, 1});
	ASSERT_TRUE(Visibility.FinishLightVisibility());
	EXPECT_EQ(ReceiverOnly->Visits.load(), 0u);
	auto Gather = GatherShadowPrimitives(Scene.GetPrimitiveSceneInfos(), Scene.GetPrimitiveBounds(),
		Scene.GetPrimitiveFlagsCompact(), View, Gate, true);
	EXPECT_TRUE(Visibility.ProcessRenderThreadTasks(0));
	EXPECT_EQ(ReceiverOnly->Visits.load(), 1u);
	EXPECT_EQ(View.Logical.Visibility.BuildRequests.size(), 1u);
	// A pending caster must not prevent receiver commands from reaching sorted pass order.
	RendererPrivate::FMeshDrawCommand Cached;
	Cached.bCached = Cached.bFinalized = true;
	FMeshDrawCommandPassSet Receiver;
	auto& Base = Receiver.Get(RendererPrivate::EMeshPipelinePass::GBuffer);
	Base.ReservePassInputs(2);
	for (int32 Bucket : {3, 1})
		Base.AddCachedMeshDrawCommand(Cached, {}, Base.AddInstance({}), Bucket);
	RendererPrivate::DispatchPassSetup(Receiver);
	EXPECT_TRUE(Base.GetSetupTask().IsValid());
	EXPECT_TRUE(Base.GetSetupTask().Wait());
	EXPECT_EQ(Base.GetMeshDrawCommands().front().StateBucketId, 1);
	EXPECT_FALSE(Gather.IsCompleted());
	Gate.Trigger();
	ASSERT_TRUE(Gather.GetResult());
	EXPECT_EQ(View.Observation.Telemetry.View.DirectionalShadow.ShadowCascadeClassificationTests, 4u);
	for (const auto* Info : Scene.GetPrimitiveSceneInfos())
		EXPECT_EQ(static_cast<const FProvider&>(Info->GetProxy()).Visits.load(), Info->GetId().Value == 3 ? 1u : 2u);
	const auto& Cascades = View.Resolved.Scene.DirectionalShadows[0].Cascades;
	for (size_t C = 0; C < 2; ++C)
	{
		const auto& Builds = Cascades[C].Casters.at(0).Builds;
		ASSERT_EQ(Builds.size(), 2u);
		for (const auto& [Info, Item] : Builds)
		{
			ASSERT_TRUE(Item.ViewFact.LOD);
			if (!C) EXPECT_EQ(Item.ViewFact.LOD->Requested, 0u);
			EXPECT_EQ(Item.ViewFact.LOD->Selected, C ? 2u : 1u);
		}
	}
}

TEST_F(FRendererSceneVulkanTests, RelevanceAdvancesWhileAnotherRangeIsGathering)
{
	using namespace Durin;
	struct FImmutable final : FParallelMeshBatchProvider
	{
		Tasks::FTask Delay;
		std::atomic<uint32>* Visits = nullptr;
		auto GetLocalBounds() const -> FBox override { return FBox(FVector3(-0.5), FVector3(0.5)); }
		void CollectMeshBatches(const FMeshCollectionContext&, FMeshBatchCollector&) const override
		{
			if (Delay.IsValid()) require(Delay.Wait());
			++*Visits;
		}
	};
	struct FOwnerOnly final : FPrimitiveSceneProxy
	{
		uint32* Visits = nullptr;
		auto GetLocalBounds() const -> FBox override { return FBox(FVector3(-0.5), FVector3(0.5)); }
		void CollectMeshBatches(const FMeshCollectionContext&, FMeshBatchCollector&) const override
		{
			EXPECT_TRUE(IsInRenderingThread());
			++*Visits;
		}
	};
	FMeshTestScene Mesh;
	auto& Scene = *Mesh.Owner;
	Tasks::FTaskEvent Gate("Visibility.DelayedProvider");
	std::atomic<uint32> Early = 0, Late = 0;
	uint32 OwnerVisits = 0;
	for (uint32 Index = 0; Index < 1025; ++Index)
	{
		std::unique_ptr<FPrimitiveSceneProxy> Proxy;
		if (Index == 0 || Index == 1024)
		{
			auto Provider = std::make_unique<FImmutable>();
			Provider->Visits = Index ? &Late : &Early;
			if (Index) Provider->Delay = Gate;
			Proxy = std::move(Provider);
		}
		else
		{
			auto Provider = std::make_unique<FOwnerOnly>();
			Provider->Visits = &OwnerVisits;
			Proxy = std::move(Provider);
		}
		FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(Index + 1),
			std::move(Proxy), FMatrix(1.0), Index <= 1 || Index == 1024);
	}
	FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	ASSERT_TRUE(IsTaskSchedulerRunning());
	FViewInfo View;
	FVisibilityTaskData Work;
	Work.LaunchVisibilityTasks(Scene, std::span(&View, 1));
	EXPECT_TRUE(Work.GetRelevanceTask(0, 0).Wait(5.0));
	EXPECT_FALSE(Work.GetRelevanceTask(0, 2).IsCompleted());
	EXPECT_EQ(Early.load(), 1u);
	EXPECT_EQ(Late.load(), 0u);
	EXPECT_EQ(OwnerVisits, 0u);
	Gate.Trigger();
	EnqueueRenderCommand("FinishReceiverRanges", [&](FRHICommandListImmediate&) {
		ASSERT_TRUE(Work.ProcessRenderThreadTasks(0));
	});
	FlushRenderingCommands();
	EXPECT_EQ(OwnerVisits, 1u);
	EXPECT_EQ(Late.load(), 1u);
	const auto& Visible = View.Logical.Visibility;
	EXPECT_EQ(Visible.Counts.VisiblePrimitives, 3u);
	EXPECT_EQ(Visible.Counts.DrawRelevantPrimitives, 3u);
	EXPECT_TRUE(Visible.SceneInfos.empty());
	EXPECT_TRUE(Visible.CommandPackets.empty());
	const auto& Requests = Visible.BuildRequests;
	ASSERT_EQ(Requests.size(), 3u);
	for (const auto& Request : Requests)
	{
		EXPECT_EQ(Request.Relevance, &Visible.PrimitiveViewRelevanceMap[Request.Info->GetIndex()]);
		EXPECT_TRUE(Request.Relevance->Dynamic);
	}
	EXPECT_EQ(Requests[0].Info->GetId(), FPrimitiveComponentId(1));
	EXPECT_EQ(Requests[1].Info->GetId(), FPrimitiveComponentId(2));
	EXPECT_EQ(Requests[2].Info->GetId(), FPrimitiveComponentId(1025));
}

TEST_F(FRendererSceneVulkanTests, VisibilityPolicyAndSequentialViewsAreIndependent)
{
	FMeshTestScene Mesh;
	auto& RenderData = Mesh.RenderData;
	auto& Scene = *Mesh.Owner;
	RenderData.LocalBounds = Durin::FBox(
		Durin::FVector3(-0.5), Durin::FVector3(0.5)
	);
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Durin::FPrimitiveComponentId(9), std::make_unique<Durin::FStaticMeshSceneProxy>(&RenderData, std::vector<Durin::FMaterialRenderProxy*>{}), Durin::Math::TranslationMatrix(Durin::FVector3(3.0, 0.0, 0.0)));
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);

	Durin::FSceneView MainView;
	MainView.ProjectionMatrix = MakePerspectiveProjection();
	MainView.ViewProjectionMatrix = MainView.ProjectionMatrix;
	Durin::FSceneView AuxiliaryView = MainView;
	AuxiliaryView.ViewProjectionMatrix = AuxiliaryView.ProjectionMatrix
										 * Durin::Math::TranslationMatrix(Durin::FVector3(0.0, -20.0, 0.0));

	Durin::FSceneVisibilityResult Scratch;
	Durin::PrepareSceneVisibility(Scene, AuxiliaryView, Scratch);
	EXPECT_TRUE(Scratch.SceneInfos.empty());
	EXPECT_EQ(Scratch.SceneInfos.capacity(), 0u);
	Durin::PrepareSceneVisibility(Scene, MainView, Scratch, true);
	ASSERT_EQ(Scratch.SceneInfos.size(), 1u);
	ASSERT_EQ(Scratch.PrimitiveRecords.size(), 1u);
	const auto* CandidateStorage = Scratch.SceneInfos.data();
	Durin::PrepareSceneVisibility(Scene, AuxiliaryView, Scratch);
	EXPECT_TRUE(Scratch.SceneInfos.empty());
	EXPECT_TRUE(Scratch.PrimitiveRecords.empty());
	Durin::PrepareSceneVisibility(Scene, MainView, Scratch);
	ASSERT_EQ(Scratch.SceneInfos.size(), 1u);
	EXPECT_EQ(Scratch.SceneInfos.data(), CandidateStorage);
	EXPECT_EQ(Scratch.SceneInfos.front()->GetId(), Durin::FPrimitiveComponentId(9));
	EXPECT_EQ(
		Durin::PrepareSceneVisibility(Scene, MainView)
			.SceneInfos.size(),
		1u
	);
	EXPECT_TRUE(
		Durin::PrepareSceneVisibility(Scene, AuxiliaryView)
			.SceneInfos.empty()
	);
	EXPECT_EQ(
		Durin::PrepareSceneVisibility(Scene, MainView)
			.SceneInfos.size(),
		1u
	);

	Durin::FSceneView SubmittedView = MainView;
	SubmittedView.Settings.Mode.VisibilityMode =
		Durin::EViewVisibilityMode::FrustumCullingDisabled;
	auto ObservedMode = std::make_shared<Durin::EViewVisibilityMode>(
		Durin::EViewVisibilityMode::Normal
	);
	Durin::EnqueueRenderCommand("ObserveVisibilityPolicy",
		[ViewSnapshot = SubmittedView, ObservedMode](
			Durin::FRHICommandListImmediate&
		) {
			*ObservedMode = ViewSnapshot.Settings.Mode.VisibilityMode;
		}
	);
	SubmittedView.Settings.Mode.VisibilityMode = Durin::EViewVisibilityMode::Normal;
	Durin::FlushRenderingCommands();
	EXPECT_EQ(
		*ObservedMode,
		Durin::EViewVisibilityMode::FrustumCullingDisabled
	);
}

TEST_F(FRendererSceneVulkanTests, DirectionalLightProxyOutlivesPublisherAndUsesFifoRetirement)
{
	Durin::FSceneTestOwner SceneOwner;
	Durin::FScene& Scene = *SceneOwner;
	EXPECT_EQ(PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
		Scene, Durin::InvalidLightComponentId, Durin::FDirectionalLightSceneData{}), nullptr);
	const Durin::FLightComponentId Id(7);
	Durin::FLightSceneProxy* FirstToken = nullptr;
	{
		Durin::FDirectionalLightSceneData Data;
		Data.Intensity = 2.0f;
		FirstToken = PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
			Scene, Id, Data
		);
	}
	Durin::FlushRenderingCommands();
	FObservedLight Observed = ObserveLight(Scene);
	ASSERT_TRUE(Observed.bPresent);
	EXPECT_EQ(Observed.Data.Intensity, 2.0f);

	Durin::FDirectionalLightSceneData Replacement;
	Replacement.Intensity = 5.0f;
	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, FirstToken);
	auto* ReplacementToken =
		PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
			Scene, Id, Replacement
		);
	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, ReplacementToken);
	Durin::FlushRenderingCommands();
	EXPECT_FALSE(ObserveLight(Scene).bPresent);

	PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
		Scene, Id, Replacement
	);
	Durin::FlushRenderingCommands();
	Observed = ObserveLight(Scene);
	ASSERT_TRUE(Observed.bPresent);
	EXPECT_EQ(Observed.Data.Intensity, 5.0f);
}

TEST(FStoppedRenderQueueTests, ComponentPublicationRequiresCommandAdmission)
{
	Durin::Testing::FScopedRHIEnvironment Device(Durin::ERHIBackend::Vulkan,
		Durin::ResolveRHIExecutionMode(std::getenv("DURIN_RHI_EXECUTION")));
	ASSERT_FALSE(Durin::IsRenderingThreadRunning());
	EXPECT_DEATH_IF_SUPPORTED({
		Durin::FRendererModule Factory;
		auto* World = Durin::NewObject<Durin::DWorld>();
		EXPECT_TRUE(World->InitWorld({.Renderer = &Factory}));
		auto* Level = World->GetPersistentLevel();
		Level->SpawnActor<Durin::ADirectionalLightActor>("RejectedScenePublicationLight"); }, "");
}

TEST_F(FRendererSceneVulkanTests, LightRemovalCompactsSceneIndicesAndPreservesComponentIdentity)
{
	Durin::FSceneTestOwner SceneOwner;
	Durin::FScene& Scene = *SceneOwner;
	Durin::FPointLightSceneData Point;
	Point.Intensity = 1.0f;
	auto* PointToken = PublishLightForTest<Durin::FPointLightSceneProxy>(
		Scene, Durin::FLightComponentId(77), Point
	);
	Durin::FSpotLightSceneData Spot;
	Spot.Intensity = 1.0f;
	auto* Surviving = PublishLightForTest<Durin::FPointLightSceneProxy>(Scene, Durin::FLightComponentId(9001), Point);
	Durin::FlushRenderingCommands();
	ASSERT_EQ(Scene.GetLightSceneInfos().size(), 2u);
	const auto* Moved = Scene.GetLightSceneInfos().back();
	EXPECT_EQ(Moved->GetSceneIndex(), 1u);
	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, PointToken);
	PublishLightForTest<Durin::FSpotLightSceneProxy>(Scene, Durin::FLightComponentId(77), Spot);
	Durin::FlushRenderingCommands();
	ASSERT_EQ(Scene.GetLightSceneInfos().size(), 2u);
	EXPECT_EQ(Scene.GetLightSceneInfos().front(), Moved);
	EXPECT_EQ(Moved->GetSceneIndex(), 0u);
	EXPECT_EQ(Moved->GetId().Value, 9001u);
	EXPECT_EQ(Scene.GetLightSceneInfos().back()->GetSceneIndex(), 1u);
	Durin::FSceneInterfaceTestAccess::TryRemoveLightProxy(Scene, Surviving);
	Durin::FlushRenderingCommands();
	const auto Lights = Scene.GetLightSceneInfos();
	ASSERT_EQ(Lights.size(), 1u);
	EXPECT_EQ(Lights.front()->GetKind(), Durin::ELightSceneProxyKind::Spot);
	EXPECT_EQ(Lights.front()->GetId().Value, 77u);
	EXPECT_EQ(Lights.front()->GetSceneIndex(), 0u);
}

TEST_F(FRendererSceneVulkanTests, PreparedLightsKeepStableTypeAndIdOrder)
{
	for (const bool bReverse : {false, true})
	{
		Durin::FSceneTestOwner SceneOwner;
		Durin::FScene& Scene = *SceneOwner;
		for (uint64 Id : {101u, 100u})
		{
			Durin::FDirectionalLightSceneData Data;
			Data.Intensity = 1.0f;
			PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
				Scene, Durin::FLightComponentId(Id), Data
			);
		}
		for (const auto& [Id, Direction] : std::array<std::pair<uint64, Durin::FVector3>, 3>{{
			{102, {0, 0, 0}}, {103, {1e-6, 0, 0}}, {104, {std::numeric_limits<double>::quiet_NaN(), 0, 0}}}})
		{
			PublishLightForTest<Durin::FDirectionalLightSceneProxy>(Scene, Durin::FLightComponentId(Id),
				Durin::FDirectionalLightSceneData{.Direction = Direction, .Intensity = 10, .ForwardShadingPriority = 9});
		}
		for (uint64 Index = 0; Index < 6; ++Index)
		{
			const uint64 Id = bReverse ? 6 - Index : Index + 1;
			if ((Id & 1u) == 0)
			{
				Durin::FPointLightSceneData Data;
				Data.Intensity = static_cast<float>(Id);
				Data.Range = 5.0f;
				PublishLightForTest<Durin::FPointLightSceneProxy>(
					Scene, Durin::FLightComponentId(Id), Data
				);
			}
			else
			{
				Durin::FSpotLightSceneData Data;
				Data.Intensity = static_cast<float>(Id);
				Data.Range = 5.0f;
				PublishLightForTest<Durin::FSpotLightSceneProxy>(
					Scene, Durin::FLightComponentId(Id), Data
				);
			}
		}
		Durin::FlushRenderingCommands();
		auto Observed = std::make_shared<Durin::FSortedLightSetSceneInfo>();
		Durin::FSceneView View;
		View.Settings.Mode.RenderMode = Durin::ERenderMode::Lit;
		View.Settings.Mode.VisibilityMode = Durin::EViewVisibilityMode::FrustumCullingDisabled;
		Durin::EnqueueRenderCommand("PrepareLights",
			[&Scene, View, Observed](Durin::FRHICommandListImmediate&) {
				*Observed = PrepareLightsForContract(Scene, View);
			}
		);
		Durin::FlushRenderingCommands();
		ASSERT_EQ(Observed->GetDirectionalLights().size(), 2u);
		Durin::FViewInfo RenderView;
		RenderView.VisibleLightInfos.resize(Scene.GetLightSceneInfos().size(), {true});
		RenderView.SelectDirectionalLights(*Observed);
		ASSERT_EQ(RenderView.VisibleDirectionalLights.size(), 2u);
		ASSERT_NE(RenderView.GetMainDirectionalLight(), nullptr);
		EXPECT_EQ(RenderView.GetMainDirectionalLight()->GetDesc().Id.Value, 100u);
		ASSERT_EQ(Observed->GetLocalLights().size(), 6u);
		const std::array ExpectedIds{2u, 4u, 6u, 1u, 3u, 5u};
		for (size_t Index = 0; Index < Observed->GetLocalLights().size(); ++Index)
			EXPECT_EQ(Observed->GetLocalLights()[Index].LightSceneInfo->GetId().Value, ExpectedIds[Index]);
	}
}

TEST_F(FRendererSceneVulkanTests, PreparedLightsCullOnlyOutsideLocalInfluenceBounds)
{
	Durin::FSceneTestOwner SceneOwner;
	Durin::FScene& Scene = *SceneOwner;
	auto AddPoint = [&](uint64 Id, const Durin::FVector3& Position) {
		Durin::FPointLightSceneData Data;
		Data.Position = Position;
		Data.Intensity = 1.0f;
		Data.Range = 1.0f;
		PublishLightForTest<Durin::FPointLightSceneProxy>(
			Scene, Durin::FLightComponentId(Id), Data
		);
	};
	AddPoint(1, {3.0, 0.0, 0.0});
	AddPoint(2, {3.0, 20.0, 0.0});
	AddPoint(3, {3.0, 7.0, 0.0}); // Center outside the side plane, influence overlaps.
	Durin::FlushRenderingCommands();
	auto Observed = std::make_shared<Durin::FSortedLightSetSceneInfo>();
	Durin::FSceneView View;
	View.Settings.Mode.RenderMode = Durin::ERenderMode::Lit;
	View.ProjectionMatrix = MakePerspectiveProjection();
	View.ViewProjectionMatrix = View.ProjectionMatrix;
	const auto Gather = [&](double CameraY, bool Cull) {
		*Observed = {};
		View.ViewProjectionMatrix = View.ProjectionMatrix * Durin::Math::TranslationMatrix(Durin::FVector3{0, -CameraY, 0});
		View.Settings.Mode.VisibilityMode = Cull ? Durin::EViewVisibilityMode::Normal
			: Durin::EViewVisibilityMode::FrustumCullingDisabled;
		Durin::EnqueueRenderCommand("CullLights",
			[&Scene, View, Observed](Durin::FRHICommandListImmediate&) {
				*Observed = PrepareLightsForContract(Scene, View);
			});
		Durin::FlushRenderingCommands();
		std::vector<uint64> Ids;
		for (const auto& Entry : Observed->GetLocalLights()) Ids.push_back(Entry.LightSceneInfo->GetId().Value);
		return Ids;
	};
	EXPECT_EQ(Gather(0, true), (std::vector<uint64>{1, 3}));
	EXPECT_EQ(Gather(20, true), (std::vector<uint64>{2}));
	EXPECT_TRUE(Gather(100, true).empty());
	EXPECT_EQ(Gather(100, false), (std::vector<uint64>{1, 2, 3}));
	EXPECT_EQ(Gather(0, true), (std::vector<uint64>{1, 3}));
}

TEST_F(FRendererSceneVulkanTests, SplineDeformationAndBoundsUpdateAtomicallyInTypedMembership)
{
	FMeshTestScene Mesh;
	auto& RenderData = Mesh.RenderData;
	auto& Scene = *Mesh.Owner;
	Durin::FSplineMeshRenderDynamicData First{
		.Params = {},
		.LocalBounds = Durin::FBox({0.0, -1.0, -1.0}, {10.0, 1.0, 1.0})
	};
	const Durin::FPrimitiveComponentId Id(92);
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Id, std::make_unique<Durin::FSplineMeshSceneProxy>(&RenderData, std::vector<Durin::FMaterialRenderProxy*>{}, First), Durin::Math::TranslationMatrix(Durin::FVector3(2.0, 0.0, 0.0)));
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	ASSERT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);
	const Durin::FPrimitiveSceneInfo* Info = Scene.GetPrimitiveSceneInfos().front();
	EXPECT_EQ(Info->GetSplineMeshProxy().GetDynamicData().Params, First.Params);
	EXPECT_EQ(Info->GetWorldBounds().Min.x, 2.0);

	auto Second = First;
	Second.Params.EndPosition = {20.0, 10.0, 0.0};
	Second.LocalBounds = Durin::FBox({-2.0, -3.0, -1.0}, {23.0, 13.0, 1.0});
	Scene.UpdateSplineMeshDynamicData(Id, Second);
	Durin::FlushRenderingCommands();
	Info = Scene.GetPrimitiveSceneInfos().front();
	EXPECT_EQ(Info->GetSplineMeshProxy().GetDynamicData().Params, Second.Params);
	EXPECT_EQ(Info->GetSplineMeshProxy().GetAcceptedDynamicUpdateCount(), 1u);
	EXPECT_EQ(Info->GetLocalBounds().Min.x, -2.0);
	EXPECT_EQ(Info->GetWorldBounds().Min.x, 0.0);
	ASSERT_EQ(Scene.GetPrimitiveBounds().size(), 1u);
	EXPECT_EQ(Scene.GetPrimitiveBounds()[0].BoxSphereBounds.Origin, Info->GetWorldBounds().GetCenter());
	auto Invalid = Second;
	Invalid.LocalBounds = {};
	Scene.UpdateSplineMeshDynamicData(Id, Invalid);
	Invalid = First;
	Invalid.Params.EndScale.x = std::numeric_limits<double>::quiet_NaN();
	Scene.UpdateSplineMeshDynamicData(Id, Invalid);
	Durin::FlushRenderingCommands();
	Info = Scene.GetPrimitiveSceneInfos().front();
	EXPECT_EQ(Info->GetSplineMeshProxy().GetDynamicData().Params, Second.Params);
	EXPECT_EQ(Info->GetSplineMeshProxy().GetAcceptedDynamicUpdateCount(), 1u);
	EXPECT_EQ(Info->GetLocalBounds().Min.x, -2.0);

	Durin::FSceneView View;
	View.Settings.Mode.VisibilityMode = Durin::EViewVisibilityMode::FrustumCullingDisabled;
	const Durin::FSceneVisibilityResult Visibility =
		Durin::PrepareSceneVisibility(Scene, View);
	ASSERT_EQ(Visibility.SceneInfos.size(), 1u);
	EXPECT_EQ(Visibility.SceneInfos.front()->GetId(), Id);
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, Id);
	Scene.UpdateSplineMeshDynamicData(Id, Second); // No membership; cannot affect the replacement.
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Id, std::make_unique<Durin::FSplineMeshSceneProxy>(&RenderData,
		std::vector<Durin::FMaterialRenderProxy*>{}, First), Durin::FMatrix(1.0));
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	ASSERT_EQ(Scene.GetPrimitiveSceneInfos().size(), 1u);
	EXPECT_EQ(Scene.GetPrimitiveSceneInfos().front()->GetSplineMeshProxy().GetDynamicData().Params, First.Params);
	Scene.UpdateSplineMeshDynamicData(Id, Second);
	Scene.UpdateSplineMeshDynamicData(Id, First); // Later submission wins even when its values repeat.
	Durin::FlushRenderingCommands();
	EXPECT_EQ(Scene.GetPrimitiveSceneInfos().front()->GetSplineMeshProxy().GetDynamicData().Params, First.Params);
	EXPECT_EQ(Scene.GetPrimitiveSceneInfos().front()->GetSplineMeshProxy().GetAcceptedDynamicUpdateCount(), 2u);

}

TEST_F(FRendererSceneVulkanTests, CollectionSnapshotsDoNotMergeAcrossConsumersOrRemoval)
{
    using namespace Durin;
    FSceneTestOwner SceneOwner;
    auto& Scene = *SceneOwner;
    const FGuid Id(5, 6, 7, 8);
    auto First = std::make_shared<FMaterialParameterCollectionSnapshot>();
    First->Layout.CollectionId = Id;
    auto Second = std::make_shared<FMaterialParameterCollectionSnapshot>(*First);
    Second->Payload.resize(sizeof(float));
    std::promise<void> Started, Release;
    auto StartedEvent = Started.get_future();
    auto ReleaseEvent = Release.get_future().share();
    EnqueueRenderCommand("BlockCollectionPublication", [&](FRHICommandListImmediate&) {
        Started.set_value(); ReleaseEvent.wait();
    });
    StartedEvent.wait();
    Scene.UpdateMaterialParameterCollection(First);
    std::shared_ptr<const FMaterialParameterCollectionSnapshot> Between, Removed, Final;
    EnqueueRenderCommand("ReadFirstCollection", [&](FRHICommandListImmediate&) {
        Between = FSceneInterfaceTestAccess::GetCollectionSnapshot_RenderThread(Scene, Id);
    });
    Scene.UpdateMaterialParameterCollection(Second);
    Scene.RemoveMaterialParameterCollection(Id);
    EnqueueRenderCommand("ReadRemovedCollection", [&](FRHICommandListImmediate&) {
        Removed = FSceneInterfaceTestAccess::GetCollectionSnapshot_RenderThread(Scene, Id);
    });
    Scene.UpdateMaterialParameterCollection(First);
    EnqueueRenderCommand("ReadRepublishedCollection", [&](FRHICommandListImmediate&) {
        Final = FSceneInterfaceTestAccess::GetCollectionSnapshot_RenderThread(Scene, Id);
    });
    Release.set_value();
    FlushRenderingCommands();
    EXPECT_EQ(Between, First);
    EXPECT_FALSE(Removed);
    EXPECT_EQ(Final, First);
}
