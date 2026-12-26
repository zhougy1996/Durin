#include "EngineTestEnvironment.h"
#include "Tasks/TaskScheduler.h"
#include "VulkanRenderingTest.h"
#include "CoreMinimal.h"
#include "Asset/AssetCompilingManager.h"
#include "StaticMeshRenderPreparationTestSupport.h"
#include "StaticMeshTestAccess.h"
#include "StaticMesh/StaticMesh.h"
#include "Components/StaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "PSOPrecacheComponent.h"
#include "PSOPrecache.h"
#include "PSOPrecacheMaterial.h"
#include "Tasks/Task.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialRenderProxy.h"
#include "Renderers/MeshPassProcessor.h"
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
		const auto Local = FStaticMeshBatchBinding::StaticType();
		const auto Spline = FSplineMeshBatchBinding::StaticType();
		ASSERT_TRUE(Local && Spline);
		const std::array Factories{FPSOPrecacheVertexFactoryData(Local), FPSOPrecacheVertexFactoryData(Spline)};
		FPSOPrecacheParams Options;
		std::vector<FMaterialPSOPrecacheRequestID> Root, Dynamic, Duplicate;
		Testing::FRenderTestEngine Host(Renderer, EWorldType::Game);
		Testing::FEngineTestEnvironment Environment(&Host);
		auto Mismatched = FMaterialPSOPrecacheParams::FromMaterial(*Material, FSceneInterface::GetDefaultFeatureLevel());
		ASSERT_TRUE(Mismatched);
		Mismatched->VertexFactoryData = Factories.front();
		Mismatched->FeatureLevel = Mismatched->FeatureLevel == ERHIFeatureLevel::SM5 ? ERHIFeatureLevel::ES3_1 : ERHIFeatureLevel::SM5;
		std::vector<Tasks::FTask> Events;
		Mismatched->PreparationConfig = Renderer.GetSceneRenderPreparationConfig(Mismatched->FeatureLevel);
		EXPECT_FALSE(FMaterialPSORequestManager::Get().PrecachePSOs(*Mismatched, Events));
		EXPECT_TRUE(Events.empty());
		Material->PrecachePSOs(FSceneInterface::GetDefaultFeatureLevel(), Factories, Options, EPSOPrecachePriority::Medium, Root);
		const auto DynamicEvents = Instance->PrecachePSOs(FSceneInterface::GetDefaultFeatureLevel(), Factories, Options, EPSOPrecachePriority::Medium, Dynamic);
		Material->PrecachePSOs(FSceneInterface::GetDefaultFeatureLevel(), Factories, Options, EPSOPrecachePriority::Medium, Duplicate);
		ASSERT_EQ(Root.size(), 2u); ASSERT_EQ(Dynamic.size(), 2u);
		EXPECT_EQ(Root[0], Dynamic[0]); EXPECT_EQ(Root[0], Duplicate[0]);
		Duplicate.clear();
		const std::array Mixed{FPSOPrecacheVertexFactoryData{}, Factories.front(), Factories.front()};
		Material->PrecachePSOs(FSceneInterface::GetDefaultFeatureLevel(),
			Mixed, Options, EPSOPrecachePriority::Medium, Duplicate);
		ASSERT_EQ(Duplicate.size(), 1u);
		EXPECT_EQ(Duplicate.front(), Root.front());
		Duplicate.clear();
		ASSERT_TRUE(Instance->SetScalarParameterValue("PSOScalar", 0.2f));
		ASSERT_TRUE(Tasks::Wait(DynamicEvents, 30.0));
		// A settled hit reuses the material ID without adding a dependency.
		const auto Settled = Material->PrecachePSOs(FSceneInterface::GetDefaultFeatureLevel(), Factories, Options, EPSOPrecachePriority::Medium, Duplicate);
		EXPECT_TRUE(Settled.empty());
		EXPECT_EQ(Duplicate, Root);
		TStrongObjectPtr<DStaticMeshComponent> Component(NewObject<DStaticMeshComponent>());
		Component->GetPSOPrecacheComponentData().SetRequests(Dynamic);
		EXPECT_FALSE(Component->IsPSOPrecaching());
		Component->MarkRenderStateDirty();
		EXPECT_TRUE(Component->GetPSOPrecacheComponentData().IsPSOPrecacheCalled());
		EXPECT_TRUE(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().empty());
		// Invalidate collected coverage even if the resource and its shader map stay the same.
		auto Pending = FMaterialPSOPrecacheParams::FromMaterial(*Material, FSceneInterface::GetDefaultFeatureLevel());
		ASSERT_TRUE(Pending);
		Pending->VertexFactoryData = Factories.front();
		Pending->PrecachePSOParams.bDisableBackFaceCulling = !Options.bDisableBackFaceCulling;
		Pending->PreparationConfig = Renderer.GetSceneRenderPreparationConfig(Pending->FeatureLevel);
		const auto Old = FMaterialPSORequestManager::Get().PrecachePSOs(*Pending, Events);
		ASSERT_NE(Old, 0u);
		const auto Map = Pending->Material->GetGameThreadShaderMap();
		Properties.DepthWritePolicy = EMaterialDepthWritePolicy::Disabled;
		ASSERT_TRUE(Material->SetStaticProperties(Properties));
		ASSERT_EQ(Material->GetMaterialResource(Pending->FeatureLevel), Pending->Material.get());
		ASSERT_EQ(Pending->Material->GetGameThreadShaderMap(), Map);
		Events.clear();
		const auto Current = FMaterialPSORequestManager::Get().PrecachePSOs(*Pending, Events);
		ASSERT_NE(Current, 0u);
		EXPECT_NE(Current, Old);
		Root.clear();
		const auto RootEvents = Material->PrecachePSOs(FSceneInterface::GetDefaultFeatureLevel(), Factories, Options, EPSOPrecachePriority::Medium, Root);
		ASSERT_EQ(Root.size(), Dynamic.size());
		EXPECT_NE(Root.front(), Dynamic.front());
		ASSERT_TRUE(Tasks::Wait(RootEvents, 30.0));
		ASSERT_TRUE(Tasks::Wait(Events, 30.0));
		Properties.bTwoSided = true; ASSERT_TRUE(Material->SetStaticProperties(Properties));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ASSERT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
		std::vector<FMaterialPSOPrecacheRequestID> SurvivingRequests;
		const auto SurvivingEvents = Material->PrecachePSOs(FSceneInterface::GetDefaultFeatureLevel(), Factories, Options, EPSOPrecachePriority::Medium, SurvivingRequests);
		ASSERT_EQ(SurvivingRequests.size(), Root.size());
		EXPECT_NE(SurvivingRequests[0], Root[0]);
		ASSERT_TRUE(Tasks::Wait(SurvivingEvents, 30.0));
	}
	Rendering->ReleaseRenderer();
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
		FPSOPrecacheParams Base;
		Component->SetupPrecachePSOParams(Base);
		Component->CollectPSOPrecacheData(Base, Collected);
		ASSERT_EQ(Collected.size(), 1u);
		EXPECT_TRUE(Collected[0].PSOPrecacheParams.Participation.bCastShadow);
		EXPECT_TRUE(Collected[0].PSOPrecacheParams.Participation.bRenderInMainPass);
		EXPECT_FALSE(Collected[0].PSOPrecacheParams.bReverseCulling);
		{
			TStrongObjectPtr<DInstancedStaticMeshComponent> Instanced(NewObject<DInstancedStaticMeshComponent>());
			Instanced->SetStaticMesh(Mesh);
			FComponentPSOPrecacheParamsList Ranges;
			Instanced->CollectPSOPrecacheData(Base, Ranges);
			ASSERT_EQ(Ranges.size(), 2u);
			EXPECT_NE(Ranges[0].PSOPrecacheParams.bReverseCulling, Ranges[1].PSOPrecacheParams.bReverseCulling);
		}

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
			EXPECT_FALSE(Component->IsPSOPrecaching());
		};
		ExpectSceneSize(1);
		// Control delivery independently of the driver and the synchronous collector.
		auto* Peer = Cast<DStaticMeshComponent>(Actor->AddInstanceComponent(DStaticMeshComponent::StaticClass()));
		ASSERT_TRUE(Peer);
		Peer->SetStaticMesh(Mesh);
		World->SendAllEndOfFrameUpdates();
		Peer->DestroyRenderState();
		Component->DestroyRenderState();
		TStrongObjectPtr<DStaticMeshComponent> Immediate(NewObject<DStaticMeshComponent>());
		Immediate->SetPSOPrecacheProxyCreationStrategy(EPSOPrecacheProxyCreationStrategy::AlwaysCreate);
		Tasks::FTaskEvent First("Test.FirstCompile"), Second("Test.SecondCompile");
		const std::array<Tasks::FTask, 2> Events{First, Second};
		Immediate->GetPSOPrecacheComponentData().SetRequests(OldRequests, Events);
		EXPECT_FALSE(Immediate->IsPSOPrecaching());
		EXPECT_TRUE(Immediate->IsPSOPrecacheReadyForProxyCreation());
		Component->GetPSOPrecacheComponentData().SetRequests(OldRequests, Events, Component);
		EXPECT_FALSE(Component->IsPSOPrecacheReadyForProxyCreation());
		Peer->GetPSOPrecacheComponentData().SetRequests(OldRequests, std::span(Events).last(1), Peer);
		Second.Trigger();
		// Replace the peer's set before its queued notification runs.
		Peer->GetPSOPrecacheComponentData().SetRequests(OldRequests);
		EXPECT_FALSE(Peer->IsPSOPrecaching());
		ProcessThreadUntilIdle();
		EXPECT_TRUE(Component->IsPSOPrecaching());
		EXPECT_EQ(Count(), 0u);
		First.Trigger();
		EXPECT_TRUE(Component->IsPSOPrecaching());
		EXPECT_FALSE(Component->HasSceneProxy());
		ProcessThreadUntilIdle();
		EXPECT_FALSE(Component->IsPSOPrecaching());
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
		EXPECT_TRUE(std::ranges::contains(Rebound, OldRequests.front()));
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
		EXPECT_TRUE(std::ranges::contains(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests(), OldRequests.front()));
		ASSERT_TRUE(Child->SetPropertyOverrides({}));
		ExpectSceneSize(1);
		EXPECT_EQ(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().size(), 1u);
		const auto* ChildProxy = Child->GetRenderProxy(Scene.GetFeatureLevel(), Scene.GetMaterialQuality());
		auto CheckChildBinding = [&](const FMaterialRenderProxy* Expected) {
			EnqueueRenderCommand("CheckChildBinding", [ChildProxy, Expected](FRHICommandListImmediate&) {
				const FMaterialRenderProxy* Selected = nullptr;
				ChildProxy->GetMaterialWithFallback(ChildProxy->GetFeatureLevel(), Selected);
				EXPECT_EQ(Selected, Expected);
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
				const FMaterialRenderProxy* Selected = nullptr;
				Meshes->Meshes.front().MaterialRenderProxy->GetMaterialWithFallback(Scene.GetFeatureLevel(), Selected);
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
		Component->SetupPrecachePSOParams(Base);
		EXPECT_TRUE(Base.bReverseCulling);
		ExpectSceneSize(1);
		const auto PublishedId = Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().front();
		FPrimitiveSceneInfoRef Membership;
		EnqueueRenderCommand("CapturePSOMembership", [&](FRHICommandListImmediate&) {
			Membership = Scene.GetPrimitiveSceneInfos().front()->GetSceneInfoRef();
		});
		FlushRenderingCommands();
		ASSERT_TRUE(Membership.IsSceneBound());
		// Invalidating a material ID cannot cancel an already accepted compile dependency.
		{
			TStrongObjectPtr<DStaticMeshComponent> Loaded(NewObject<DStaticMeshComponent>());
			Loaded->SetStaticMesh(Mesh);
			Loaded->PostLoad();
			ASSERT_FALSE(Loaded->IsRegistered());
			ASSERT_EQ(Loaded->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().size(), 1u);
			const auto LoadedId = Loaded->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().front();
			Peer->RegisterComponent();
			Peer->DestroyRenderState();
			Tasks::FTaskEvent Pending("Test.RetiredCompile");
			const std::array<Tasks::FTask, 1> RetiredEvents{Pending};
			Peer->GetPSOPrecacheComponentData().SetRequests({LoadedId}, RetiredEvents, Peer);
			EXPECT_TRUE(Peer->IsPSOPrecaching());
			EXPECT_TRUE(Renderer.RequestResourceInvalidation(ERendererResourceInvalidationCause::ManualRetry).bSuccess);
			FlushRenderingCommands();
			ProcessThreadUntilIdle();
			EXPECT_FALSE(Peer->HasSceneProxy());
			Loaded->PrecachePSOs();
			const auto Reloaded = Loaded->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests();
			EXPECT_TRUE(Reloaded.size() == 1 && Reloaded.front() != LoadedId);
			Pending.Trigger();
			EXPECT_TRUE(Peer->IsPSOPrecaching());
			ProcessThreadUntilIdle();
			EXPECT_FALSE(Peer->IsPSOPrecaching());
			EXPECT_TRUE(Peer->HasSceneProxy());
			EXPECT_EQ(Count(), 2u);
			EXPECT_FALSE(Loaded->HasSceneProxy());
			const auto Requests = Peer->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests();
			ASSERT_EQ(Requests.size(), 1u);
			EXPECT_EQ(Requests.front(), LoadedId);
			Peer->UnregisterComponent();
		}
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
		Spline->UnregisterComponent();
		EXPECT_FALSE(Spline->IsPSOPrecaching());
		ProcessThreadUntilIdle();
		EXPECT_EQ(Count(), 1u);
		Spline->RegisterComponent(); ExpectSceneSize(2);
		const auto SplineID = Spline->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().front();
		auto Shape = Spline->GetSplineMeshParams();
		Shape.EndScale.x = 0.75;
		Spline->SetSplineMeshParams(Shape);
		EXPECT_EQ(Spline->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().front(), SplineID);
		Shape.StartScale.x = Shape.EndScale.x = -1;
		Spline->SetSplineMeshParams(Shape);
		const auto ReversedID = Spline->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().front();
		EXPECT_NE(ReversedID, SplineID);
		FComponentPSOPrecacheParamsList Mirrored;
		Spline->CollectPSOPrecacheData(Base, Mirrored);
		ASSERT_EQ(Mirrored.size(), 1u);
		EXPECT_FALSE(Mirrored.front().PSOPrecacheParams.bReverseCulling);
		EXPECT_FALSE(Mirrored.front().PSOPrecacheParams.bDisableBackFaceCulling);
		Shape.EndScale.x = 1;
		Spline->SetSplineMeshParams(Shape);
		ExpectSceneSize(2);
		EXPECT_NE(Spline->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().front(), ReversedID);
		Mirrored.clear();
		Spline->CollectPSOPrecacheData(Base, Mirrored);
		ASSERT_EQ(Mirrored.size(), 1u);
		EXPECT_TRUE(Mirrored.front().PSOPrecacheParams.bDisableBackFaceCulling);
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
		EXPECT_EQ(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().front(), BeforeSettings);
		Properties.bTwoSided = false;
		ASSERT_TRUE(Material->SetStaticProperties(Properties));
		FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ExpectSceneSize(2);
		Component->UnregisterComponent(); Spline->UnregisterComponent(); EXPECT_EQ(Count(), 0u);
	}
}
