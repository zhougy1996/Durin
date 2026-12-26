#include "EngineTestEnvironment.h"
#include "Tasks/TaskScheduler.h"
#include "VulkanRenderingTest.h"
#include "CoreMinimal.h"
#include "Asset/AssetCompilingManager.h"
#include "StaticMeshRenderPreparationTestSupport.h"
#include "StaticMeshTestAccess.h"
#include "StaticMesh/StaticMesh.h"
#include "Components/StaticMeshComponent.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "PSOPrecacheComponent.h"
#include "PSOPrecache.h"
#include "PSOPrecacheMaterial.h"
#include "Tasks/Task.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialRenderProxy.h"
#include "Renderers/MaterialPSOPrecacheCollector.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshVertexFactory.h"
#include "Modules/ModuleManager.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "Modules/ModuleTestSupport.h"
#include "RendererModule.h"
#include "RenderingThread.h"
#include "RHIGlobals.h"
#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "Asset/Load.h"
#include "AssetRegistry/Scan.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/MountPaths.h"
#include "SceneTestAccess.h"
#include "SceneInfo.h"
#include "GPUScene.h"
#include "Resources/RendererResourceCoordinator.h"
#include "SceneView.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include "Engine/Actor.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Rendering/SplineMeshSceneProxy.h"
#include "Components/SplineMeshComponent.h"
#include "Renderers/SceneVisibility.h"
#include "Rendering/StaticMeshBatchPublication.h"
#include "Renderers/SceneViewPreparation.h"
#include <gtest/gtest.h>

namespace
{
	using namespace Durin::Tests::Preparation;
}

using FComponentPSOPrecacheVulkanTests = Durin::Testing::FVulkanRenderingTest;

TEST_F(FComponentPSOPrecacheVulkanTests, MaterialPSOPrecacheSharesNativeWorkAndRetiresChangedOwnersAndComponents)
{
	using namespace Durin;
	using namespace Durin::Tests;
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
	std::vector<FMaterialPSOPrecacheRequestID> SurvivingRequests;
	{
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		TStrongObjectPtr<DMaterialExpressionScalarParameter> Parameter(NewObject<DMaterialExpressionScalarParameter>());
		Parameter->Id = FGuid::NewGuid(); Parameter->Metadata = {.Id = FGuid::NewGuid(), .Name = "PSOScalar"};
		Parameter->DefaultValue = 0.5f;
		FMaterialStaticProperties Properties; Properties.ShadingModel = EMaterialShadingModel::DefaultLit;
		ASSERT_TRUE(Material->SetStaticProperties(Properties));
		FMaterialRootInputs Outputs; Outputs.Get(EMaterialProperty::MP_Roughness) = {Parameter.Get()};
		const std::array<DMaterialExpression*, 1> Expressions{Parameter.Get()};
		ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ASSERT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
		TStrongObjectPtr<DMaterialInstance> Instance(DMaterialInstanceDynamic::Create(Material.Get()));
		ASSERT_NE(Instance.Get(), nullptr);
		const auto Local = RendererPrivate::FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
		const auto Spline = RendererPrivate::FindMeshVertexFactory(FSplineMeshBatchBinding{}.GetFactoryKey());
		ASSERT_TRUE(Local && Spline);
		const std::array Factories{FPSOPrecacheVertexFactoryData(&Local->GetType()), FPSOPrecacheVertexFactoryData(&Spline->GetType())};
		FPSOPrecacheParams Options;
		std::vector<FMaterialPSOPrecacheRequestID> Root, Dynamic, Duplicate;
		auto Mismatched = FMaterialPSOPrecacheParams::FromMaterial(*Material, FSceneInterface::GetDefaultFeatureLevel());
		ASSERT_TRUE(Mismatched);
		Mismatched->VertexFactoryData = Factories.front();
		Mismatched->FeatureLevel = Mismatched->FeatureLevel == ERHIFeatureLevel::SM5 ? ERHIFeatureLevel::ES3_1 : ERHIFeatureLevel::SM5;
		EXPECT_FALSE(Renderer.PrecacheMaterialPSOs(*Mismatched));
		Material->PrecachePSOs(Renderer, FSceneInterface::GetDefaultFeatureLevel(), Factories, Options, EPSOPrecachePriority::Medium, Root);
		Instance->PrecachePSOs(Renderer, FSceneInterface::GetDefaultFeatureLevel(), Factories, Options, EPSOPrecachePriority::Medium, Dynamic);
		Material->PrecachePSOs(Renderer, FSceneInterface::GetDefaultFeatureLevel(), Factories, Options, EPSOPrecachePriority::Medium, Duplicate);
		ASSERT_EQ(Root.size(), 2u); ASSERT_EQ(Dynamic.size(), 2u);
		EXPECT_EQ(Root[0], Dynamic[0]); EXPECT_EQ(Root[0], Duplicate[0]);
		Duplicate.clear();
		const std::array Mixed{FPSOPrecacheVertexFactoryData{}, Factories.front(), Factories.front()};
		Material->PrecachePSOs(Renderer, FSceneInterface::GetDefaultFeatureLevel(),
			Mixed, Options, EPSOPrecachePriority::Medium, Duplicate);
		ASSERT_EQ(Duplicate.size(), 1u);
		EXPECT_EQ(Duplicate.front(), Root.front());
		Duplicate.clear();
		ASSERT_TRUE(Instance->SetScalarParameterValue("PSOScalar", 0.2f));
		EXPECT_NE(FMaterialPSORequestManager::Get().GetState(Dynamic[0]), EMaterialPSOPrecacheState::Stale);
		auto WaitForRequests = [&](const auto& Requests) {
			ASSERT_TRUE(Tasks::Wait(FMaterialPSORequestManager::Get().GetCompletionTasks(Requests), 30.0));
			for (const auto& Id : Requests)
			{
				EXPECT_EQ(FMaterialPSORequestManager::Get().GetState(Id), EMaterialPSOPrecacheState::Completed);
			}
		};
		WaitForRequests(Dynamic);
		EXPECT_EQ(FMaterialPSORequestManager::Get().GetState(Root[0]), EMaterialPSOPrecacheState::Completed);
		// Completion releases the resource and native observations without
		// changing the deduplication key for another owner of the same resource.
		Material->PrecachePSOs(Renderer, FSceneInterface::GetDefaultFeatureLevel(), Factories, Options, EPSOPrecachePriority::Medium, Duplicate);
		EXPECT_EQ(Duplicate[0], Root[0]);
		EXPECT_EQ(FMaterialPSORequestManager::Get().GetState(Duplicate[0]), EMaterialPSOPrecacheState::Completed);
		Testing::FRenderTestEngine Host(Renderer, EWorldType::Game);
		Testing::FEngineTestEnvironment Environment(&Host);
		TStrongObjectPtr<DStaticMeshComponent> Component(NewObject<DStaticMeshComponent>());
		Component->GetPSOPrecacheComponentData().SetRequests(Dynamic);
		EXPECT_FALSE(Component->IsPSOPrecaching());
		Component->MarkRenderStateDirty();
		EXPECT_TRUE(Component->GetPSOPrecacheComponentData().IsPSOPrecacheCalled());
		EXPECT_TRUE(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().empty());
		EXPECT_EQ(FMaterialPSORequestManager::Get().GetState(Root[0]), EMaterialPSOPrecacheState::Completed);
		// Invalidate collected coverage even if the resource and its shader map stay the same.
		auto Pending = FMaterialPSOPrecacheParams::FromMaterial(*Material, FSceneInterface::GetDefaultFeatureLevel());
		ASSERT_TRUE(Pending);
		Pending->VertexFactoryData = Factories.front();
		Pending->PrecachePSOParams.bOrientationChanging = !Options.bOrientationChanging;
		const auto Old = Renderer.PrecacheMaterialPSOs(*Pending);
		ASSERT_NE(Old, 0u);
		const auto Map = Pending->Material->GetGameThreadShaderMap();
		Properties.DepthWritePolicy = EMaterialDepthWritePolicy::Disabled;
		ASSERT_TRUE(Material->SetStaticProperties(Properties));
		ASSERT_EQ(Material->GetMaterialResource(Pending->FeatureLevel), Pending->Material.get());
		ASSERT_EQ(Pending->Material->GetGameThreadShaderMap(), Map);
		EXPECT_EQ(FMaterialPSORequestManager::Get().GetState(Old), EMaterialPSOPrecacheState::Stale);
		EXPECT_EQ(FMaterialPSORequestManager::Get().GetState(Root[0]), EMaterialPSOPrecacheState::Stale);
		const auto Current = Renderer.PrecacheMaterialPSOs(*Pending);
		ASSERT_NE(Current, 0u);
		EXPECT_NE(Current, Old);
		Root.clear();
		Material->PrecachePSOs(Renderer, FSceneInterface::GetDefaultFeatureLevel(), Factories, Options, EPSOPrecachePriority::Medium, Root);
		WaitForRequests(Root);
		WaitForRequests(std::array{Current});
		Properties.bTwoSided = true; ASSERT_TRUE(Material->SetStaticProperties(Properties));
		EXPECT_EQ(FMaterialPSORequestManager::Get().GetState(Root[0]), EMaterialPSOPrecacheState::Stale);
		EXPECT_EQ(FMaterialPSORequestManager::Get().GetState(Dynamic[0]), EMaterialPSOPrecacheState::Stale);
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ASSERT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
		Material->PrecachePSOs(Renderer, FSceneInterface::GetDefaultFeatureLevel(), Factories, Options, EPSOPrecachePriority::Medium, SurvivingRequests);
		EXPECT_NE(SurvivingRequests[0], Root[0]);
		WaitForRequests(SurvivingRequests);
	}
	Rendering->ReleaseRenderer();
	for (const auto& Request : SurvivingRequests) EXPECT_EQ(FMaterialPSORequestManager::Get().GetState(Request), EMaterialPSOPrecacheState::Stale);
}

TEST_F(FComponentPSOPrecacheVulkanTests, ComponentsAutomaticallyPrecacheAndGateCurrentProxyBatch)
{
	using namespace Durin; using namespace Durin::Tests;
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints()); ASSERT_TRUE(Durin::RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
	Durin::Testing::FEngineTestEnvironment EngineEnv;
	ASSERT_TRUE(EngineEnv.InitForRendering(Renderer, EWorldType::Game));
	const auto DefaultMaterialProxy = DMaterial::GetDefaultMaterial()->GetRenderProxy();
	{
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		FMaterialStaticProperties Properties; Properties.ShadingModel = EMaterialShadingModel::DefaultLit;
		ASSERT_TRUE(Material->SetStaticProperties(Properties));
		TStrongObjectPtr<DMaterialExpressionScalarParameter> Parameter(NewObject<DMaterialExpressionScalarParameter>());
		Parameter->Id = FGuid::NewGuid(); Parameter->Metadata = {.Id = FGuid::NewGuid(), .Name = "ComponentPSORoughness"}; Parameter->DefaultValue = 0.5f;
		FMaterialRootInputs Outputs; Outputs.Get(EMaterialProperty::MP_Roughness) = {Parameter.Get()};
		const std::array<DMaterialExpression*, 1> Expressions{Parameter.Get()};
		ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ASSERT_TRUE(Material->GetGameThreadShaderMap());
		auto* Mesh = NewObject<DStaticMesh>();
		struct FMeshCleanup
		{
			DStaticMesh* Mesh;
			~FMeshCleanup() {
				auto* Data = FStaticMeshTestAccess::GetMutableRenderData(Mesh);
				if (Data) EnqueueRenderCommand("CapturePreparedStaticMeshView", [Data](FRHICommandListImmediate&) { Data->ReleaseResources(); });
				FlushRenderingCommands(); MarkAsGarbage(Mesh); CollectGarbage(Durin::EObjectFlags::Standalone); FlushRenderingCommands();
			}
		} MeshCleanup{Mesh};
		std::vector<FMeshMaterialSlotDefinition> Slots;
		for (uint32 Index = 0; Index < 4; ++Index) Slots.push_back({.Name = FName(std::format("Section{}", Index)), .SourceMaterialIndex = Index, .DefaultMaterial = Material.Get()});
		auto RenderData = MakeRenderData();
		FStaticMeshTestAccess::SetMaterialSlots(Mesh, std::move(Slots));
		ASSERT_TRUE(PublishStaticMeshRenderData(*Mesh, std::move(RenderData)));
		TStrongObjectPtr<DWorld> World(NewObject<DWorld>());
		struct FCleanup
		{
			DWorld* World;
			~FCleanup() { World->CleanupWorld(); FlushRenderingCommands(); }
		} Cleanup{World.Get()};
		ASSERT_TRUE(World->InitWorld({.Renderer = &Renderer}));
		auto& Scene = *static_cast<FScene*>(World->GetRenderScene());
		auto* Level = World->GetPersistentLevel();
		auto* Actor = Level->SpawnActor<AActor>(); ASSERT_NE(Actor, nullptr);
		auto* Component = Cast<DStaticMeshComponent>(Actor->AddInstanceComponent(DStaticMeshComponent::StaticClass()));
		ASSERT_NE(Component, nullptr); Component->SetStaticMesh(Mesh);
		ASSERT_TRUE(Component->IsRegistered());
		ASSERT_EQ(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().size(), 1u);
		FComponentPSOPrecacheParamsList Collected;
		Component->CollectPSOPrecacheData({}, Collected);
		ASSERT_EQ(Collected.size(), 1u);
		EXPECT_TRUE(Collected[0].PSOPrecacheParams.Participation.bCastShadow);
		EXPECT_TRUE(Collected[0].PSOPrecacheParams.Participation.bRenderInMainPass);

		auto OldRequests = std::vector<FMaterialPSOPrecacheRequestID>(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().begin(),
			Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().end());
		auto Count = [&] {
			size_t Result = 0;
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate&) {
				Scene.UpdateAllPrimitiveSceneInfos();
				Result = Scene.GetPrimitiveSceneInfos().size();
			});
			FlushRenderingCommands(); return Result;
		};
		auto ExpectSceneSize = [&](size_t Expected) {
			World->SendAllEndOfFrameUpdates();
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
			do {
				ProcessThreadUntilIdle();
				if (Count() == Expected) break;
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			} while (std::chrono::steady_clock::now() < Deadline);
			EXPECT_EQ(Count(), Expected);
			for (const auto& Request : Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests())
				EXPECT_EQ(FMaterialPSORequestManager::Get().GetState(Request), EMaterialPSOPrecacheState::Completed);
		};
		ExpectSceneSize(1);
		// Hold two material IDs in collection so their completion order is deterministic.
		// A queued task for the old set must leave its replacement alone.
		auto& Manager = FMaterialPSORequestManager::Get();
		auto Input = FMaterialPSOPrecacheParams::FromMaterial(*Material, Scene.GetFeatureLevel());
		ASSERT_TRUE(Input);
		Input->PreparationConfig = Renderer.GetSceneRenderPreparationConfig(Input->FeatureLevel);
		Input->VertexFactoryData = Collected.front().VertexFactoryDataList.front();
		Input->PrecachePSOParams.bWireframe = true;
		auto* Peer = Cast<DStaticMeshComponent>(Actor->AddInstanceComponent(DStaticMeshComponent::StaticClass()));
		ASSERT_TRUE(Peer);
		Peer->SetStaticMesh(Mesh);
		World->SendAllEndOfFrameUpdates();
		Peer->DestroyRenderState();
		Component->DestroyRenderState();
		TStrongObjectPtr<DStaticMeshComponent> Immediate(NewObject<DStaticMeshComponent>());
		Immediate->SetPSOPrecacheProxyCreationStrategy(EPSOPrecacheProxyCreationStrategy::AlwaysCreate);
		auto Empty = [](const auto&, auto&) -> FPSOCollectorResult { return {}; };
		bool Registered = false;
		const auto Outer = Manager.PrecachePSOs(*Input, [&](const auto& A, auto&) -> FPSOCollectorResult {
			const auto First = Manager.PrecachePSOs(A, Empty);
			Immediate->GetPSOPrecacheComponentData().SetRequests({First});
			EXPECT_TRUE(Immediate->IsPSOPrecaching());
			EXPECT_TRUE(Immediate->IsPSOPrecacheReadyForProxyCreation());
			auto B = A;
			B.PrecachePSOParams.bOrientationChanging = true;
			const auto Inner = Manager.PrecachePSOs(B, [&](const auto& Params, auto&) -> FPSOCollectorResult {
				const auto Second = Manager.PrecachePSOs(Params, Empty);
				Component->GetPSOPrecacheComponentData().SetRequests({First, Second, First}, Component);
				EXPECT_FALSE(Component->IsPSOPrecacheReadyForProxyCreation());
				Peer->GetPSOPrecacheComponentData().SetRequests({Second}, Peer);
				Registered = true;
				return {};
			});
			EXPECT_TRUE(Inner);
			Peer->GetPSOPrecacheComponentData().SetRequests({Inner}, Peer);
			ProcessThreadUntilIdle();
			EXPECT_EQ(Count(), 0u);
			return {};
		});
		ASSERT_TRUE(Outer && Registered);
		ProcessThreadUntilIdle();
		EXPECT_TRUE(Component->HasSceneProxy());
		EXPECT_FALSE(Peer->HasSceneProxy());
		EXPECT_EQ(Count(), 1u);
		Peer->UnregisterComponent();
		Component->RecreateRenderState();
		ExpectSceneSize(1);
		// Rebinding one slot must leave requests for the other slots intact.
		TStrongObjectPtr<DMaterialInstanceConstant> Child(NewObject<DMaterialInstanceConstant>());
		ASSERT_TRUE(Child->SetParentEditorOnly(Material.Get()));
		ASSERT_TRUE(Component->SetMaterial(0, Child.Get()));
		ASSERT_TRUE(Component->SetMaterial(0, Material.Get()));
		ASSERT_TRUE(Component->SetMaterial(0, Child.Get()));
		World->SendAllEndOfFrameUpdates();
		ExpectSceneSize(1);
		TStrongObjectPtr<DMaterial> OtherParent(NewObject<DMaterial>());
		ASSERT_TRUE(OtherParent->SetStaticProperties(Properties));
		ASSERT_TRUE(OtherParent->SetMaterialExpressions(Expressions, Outputs));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*OtherParent);
		ASSERT_TRUE(OtherParent->GetGameThreadShaderMap());
		ASSERT_TRUE(Child->SetParentEditorOnly(OtherParent.Get()));
		World->SendAllEndOfFrameUpdates();
		// The other parent can immediately reuse the same native PSOs.
		const auto Rebound = Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests();
		ASSERT_EQ(Rebound.size(), 2u);
		EXPECT_NE(Rebound.front(), Rebound.back());
		EXPECT_EQ(Count(), !Component->IsPSOPrecaching() ? 1u : 0u);
		EXPECT_NE(FMaterialPSORequestManager::Get().GetState(OldRequests.front()), EMaterialPSOPrecacheState::Stale);
		ASSERT_TRUE(Child->SetParentEditorOnly(Material.Get()));
		ExpectSceneSize(1);
		// Changing only the child's draw policy must refresh the component even
		// though the parent's shared request is still current for the other slots.
		FMaterialPropertyOverrides Depth;
		Depth.bOverrideDepthWritePolicy = true;
		Depth.Values.DepthWritePolicy = EMaterialDepthWritePolicy::Disabled;
		ASSERT_TRUE(Child->SetPropertyOverrides(Depth));
		ExpectSceneSize(1);
		EXPECT_EQ(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().size(), 2u);
		EXPECT_EQ(Manager.GetState(OldRequests.front()), EMaterialPSOPrecacheState::Completed);
		ASSERT_TRUE(Child->SetPropertyOverrides({}));
		ExpectSceneSize(1);
		EXPECT_EQ(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().size(), 1u);
		const auto* ChildProxy = Child->GetRenderProxy(Scene.GetFeatureLevel(), Scene.GetMaterialQuality());
		auto CheckChildBinding = [&](const FMaterialRenderProxy* Expected) {
			EnqueueRenderCommand("CheckChildBinding", [ChildProxy, Expected](FRHICommandListImmediate&) {
				FStaticMeshBatchCaptureContext Materials;
				EXPECT_EQ(Materials.ResolveMaterial(ChildProxy), Expected);
			});
			FlushRenderingCommands();
		};
		{
			ASSERT_TRUE(Child->SetParentEditorOnly(nullptr));
			ExpectSceneSize(1);
			EXPECT_EQ(Child->GetMaterialCompileStatus().State, EMaterialCompileState::Failed);
			CheckChildBinding(DefaultMaterialProxy);
			const auto FailedRequest = Child->GetMaterialCompileDebugInfo().RequestId;
			for (int Frame = 0; Frame < 8; ++Frame)
			{
				World->SendAllEndOfFrameUpdates();
			}
			EXPECT_EQ(Child->GetMaterialCompileDebugInfo().RequestId, FailedRequest);
			EXPECT_FALSE(Component->IsPSOPrecaching());
			EXPECT_EQ(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().size(), 1u);
			ASSERT_TRUE(Child->SetParentEditorOnly(Material.Get()));
			ExpectSceneSize(1);
			CheckChildBinding(ChildProxy);
			EXPECT_EQ(Child->GetGameThreadShaderMap(), Material->GetGameThreadShaderMap());
		}
		ASSERT_TRUE(Component->SetMaterial(0, Material.Get()));
		ExpectSceneSize(1);
		// A published component must fall back while its material is unavailable.
		const auto MaterialProxy = Material->GetRenderProxy(Scene.GetFeatureLevel());
		const auto Accepted = FMaterialPSOPrecacheParams::FromMaterial(*Material, Scene.GetFeatureLevel());
		ASSERT_TRUE(Accepted);
		auto CheckDraws = [&](bool bUseDefault, ERenderMode Mode) {
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&, bUseDefault, Mode](FRHICommandListImmediate& Commands) {
				FSceneView View;
				View.Settings.Mode.RenderMode = Mode;
				View.ViewRect.Width = View.ViewRect.Height = 64;
				ASSERT_FALSE(Scene.GetPrimitiveSceneInfos().empty());
				const auto& Meshes = Scene.GetPrimitiveSceneInfos().front()->GetStaticMeshes();
				ASSERT_TRUE(Meshes && !Meshes->Meshes.empty());
				FStaticMeshBatchCaptureContext Materials;
				const auto* Selected = Materials.ResolveMaterial(Meshes->Meshes.front().RequestedMaterial);
				EXPECT_EQ(Selected, bUseDefault ? DefaultMaterialProxy : MaterialProxy);
				ASSERT_TRUE(Selected && Selected->GetMaterialNoFallback(Scene.GetFeatureLevel()));
			});
		};
		MaterialProxy->SetMaterial_GameThread(nullptr, {});
		CheckDraws(true, ERenderMode::Lit);
		CheckDraws(true, ERenderMode::Unlit);
		MaterialProxy->SetMaterial_GameThread(Accepted->Material, Material->GetMaterialRenderParameters(Scene.GetFeatureLevel()));
		CheckDraws(false, ERenderMode::Unlit);
		CheckDraws(false, ERenderMode::Lit);
		FlushRenderingCommands();
		Component->SetRelativeScale3D(FVector3(-1, 1, 1));
		ExpectSceneSize(1);
		const auto PublishedId = Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().front();
		FPrimitiveSceneInfoRef Membership;
		EnqueueRenderCommand("CapturePSOMembership", [&](FRHICommandListImmediate&) {
			Membership = Scene.GetPrimitiveSceneInfos().front()->GetSceneInfoRef();
		});
		FlushRenderingCommands();
		ASSERT_TRUE(Membership.IsSceneBound());
		// Hold a shared request in collection while invalidation retires it.
		// Retirement leaves the accepted task dependent on the collector.
		{
			TStrongObjectPtr<DStaticMeshComponent> Loaded(NewObject<DStaticMeshComponent>());
			Loaded->SetStaticMesh(Mesh);
			Loaded->PostLoad();
			ASSERT_FALSE(Loaded->IsRegistered());
			ASSERT_EQ(Loaded->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().size(), 1u);
			const auto LoadedId = Loaded->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().front();
			Peer->RegisterComponent();
			Peer->DestroyRenderState();
			Input->PrecachePSOParams.Participation.bCastShadow = false;
			FMaterialPSOPrecacheRequestID Retired = 0;
			const auto Result = Manager.PrecachePSOs(*Input, [&](const auto& Params, auto&) -> FPSOCollectorResult {
				Retired = Manager.PrecachePSOs(Params, Empty);
				Peer->GetPSOPrecacheComponentData().SetRequests({Retired, Retired}, Peer);
				EXPECT_TRUE(Peer->IsPSOPrecaching());
				EXPECT_TRUE(Renderer.RequestResourceInvalidation(ERendererResourceInvalidationCause::ManualRetry).bSuccess);
				FlushRenderingCommands();
				ProcessThreadUntilIdle();
				EXPECT_FALSE(Peer->HasSceneProxy());
				return {};
			});
			EXPECT_EQ(Result, 0u);
			ASSERT_NE(Retired, 0u);
			EXPECT_EQ(Manager.GetState(Retired), EMaterialPSOPrecacheState::Stale);
			ProcessThreadUntilIdle();
			EXPECT_TRUE(Peer->HasSceneProxy());
			EXPECT_EQ(Count(), 2u);
			EXPECT_FALSE(Loaded->HasSceneProxy());
			EXPECT_EQ(Manager.GetState(LoadedId), EMaterialPSOPrecacheState::Stale);
			const auto LoadedRequests = Loaded->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests();
			ASSERT_EQ(LoadedRequests.size(), 1u);
			EXPECT_EQ(LoadedRequests.front(), LoadedId);
			const auto Requests = Peer->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests();
			ASSERT_EQ(Requests.size(), 2u);
			EXPECT_EQ(Requests.front(), Retired);
			Peer->UnregisterComponent();
		}
		EXPECT_EQ(Manager.GetState(PublishedId), EMaterialPSOPrecacheState::Stale);
		for (int Frame = 0; Frame < 4; ++Frame) World->SendAllEndOfFrameUpdates();
		EXPECT_EQ(Count(), 1u);
		EXPECT_EQ(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().front(), PublishedId);
		EnqueueRenderCommand("VerifyPSOMembership", [&](FRHICommandListImmediate&) {
			EXPECT_NE(Membership.Resolve(), nullptr);
		});
		CheckDraws(false, ERenderMode::Lit);
		FlushRenderingCommands();
		Properties.bTwoSided = true; ASSERT_TRUE(Material->SetStaticProperties(Properties));
		World->SendAllEndOfFrameUpdates();
		EXPECT_EQ(FMaterialPSORequestManager::Get().GetState(OldRequests[0]), EMaterialPSOPrecacheState::Stale);
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ASSERT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
		ExpectSceneSize(1);
		TStrongObjectPtr<DMaterial> AddedMaterial(NewObject<DMaterial>());
		ASSERT_TRUE(Component->SetMaterial(0, AddedMaterial.Get()));
		World->SendAllEndOfFrameUpdates();
		EXPECT_FALSE(Component->IsPSOPrecaching());
		EXPECT_EQ(Count(), 1u);
		ASSERT_TRUE(AddedMaterial->SetStaticProperties(Properties));
		ASSERT_TRUE(AddedMaterial->SetMaterialExpressions(Expressions, Outputs));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*AddedMaterial);
		ExpectSceneSize(1);
		auto* Spline = Cast<DSplineMeshComponent>(Actor->AddInstanceComponent(DSplineMeshComponent::StaticClass()));
		ASSERT_NE(Spline, nullptr); Spline->SetStaticMesh(Mesh);
		ASSERT_EQ(Spline->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().size(), 1u);
		const auto PendingSpline = Manager.GetCompletionTasks(Spline->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests());
		Spline->UnregisterComponent();
		ASSERT_TRUE(Tasks::Wait(PendingSpline, 30.0));
		ProcessThreadUntilIdle();
		EXPECT_EQ(Count(), 1u);
		Spline->RegisterComponent(); ExpectSceneSize(2);
		const auto SplineID = Spline->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().front();
		auto Shape = Spline->GetSplineMeshParams();
		Shape.EndScale.x = 0.75;
		Spline->SetSplineMeshParams(Shape);
		Shape.StartScale.x = Shape.EndScale.x = -1;
		Spline->SetSplineMeshParams(Shape);
		EXPECT_EQ(Spline->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().front(), SplineID);
		Shape.EndScale.x = 1;
		Spline->SetSplineMeshParams(Shape);
		ExpectSceneSize(2);
		EXPECT_NE(Spline->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().front(), SplineID);
		auto CheckParticipation = [&](bool bMain, bool bShadow) {
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
				FSceneView View;
				View.ViewRect.Width = View.ViewRect.Height = 64;
				Scene.UpdateAllPrimitiveSceneInfos();
				for (const auto* Info : Scene.GetPrimitiveSceneInfos()) {
					EXPECT_EQ(Info->GetProxy().GetRenderParticipation().bRenderInMainPass, bMain);
					EXPECT_EQ(Info->GetProxy().GetRenderParticipation().bCastShadow, bShadow);
				}
				View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
				const auto Visibility = PrepareSceneVisibility(Scene, View);
				EXPECT_EQ(Visibility.Counts.DrawRelevantPrimitives != 0, bMain);
			});
			FlushRenderingCommands();
		};
		Component->SetCastShadow(false); Spline->SetCastShadow(false); ExpectSceneSize(2);
		CheckParticipation(true, false);
		Component->SetCastShadow(false);
		Component->SetRenderInMainPass(false); Spline->SetRenderInMainPass(false); ExpectSceneSize(2);
		EXPECT_TRUE(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().empty());
		CheckParticipation(false, false);
		Component->SetCastShadow(true); Spline->SetCastShadow(true); ExpectSceneSize(2);
		CheckParticipation(false, true);
		for (const auto* Primitive : {static_cast<DPrimitiveComponent*>(Component), static_cast<DPrimitiveComponent*>(Spline)}) {
			FPSOPrecacheParams Params;
			Primitive->SetupPrecachePSOParams(Params);
			EXPECT_TRUE(Params.Participation.bCastShadow);
			EXPECT_FALSE(Params.Participation.bRenderInMainPass);
		}
		Component->SetRenderInMainPass(true); Spline->SetRenderInMainPass(true); ExpectSceneSize(2);
		CheckParticipation(true, true);
		const auto Config = Renderer.GetSceneRenderPreparationConfig(Scene.GetFeatureLevel());
		auto Settings = Config.Settings;
		Settings.bHitProxy = !Settings.bHitProxy;
		const auto BeforeSettings = Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().front();
		ASSERT_TRUE(Renderer.SetPreparationSettings(Settings));
		FlushRenderingCommands();
		World->SendAllEndOfFrameUpdates();
		EXPECT_EQ(Count(), 2u);
		EXPECT_EQ(Manager.GetState(BeforeSettings), EMaterialPSOPrecacheState::Stale);
		EXPECT_EQ(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().front(), BeforeSettings);
		Properties.bTwoSided = false;
		ASSERT_TRUE(Material->SetStaticProperties(Properties));
		FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ExpectSceneSize(2);
		Component->UnregisterComponent(); Spline->UnregisterComponent(); EXPECT_EQ(Count(), 0u);
	}
}
