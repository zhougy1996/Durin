#include "EngineTestEnvironment.h"
#include "VulkanRenderingTest.h"
#include "CoreMinimal.h"
#include "Asset/AssetCompilingManager.h"
#include "ComponentPSOPrecacheTestSupport.h"
#include "StaticMeshRenderPreparationTestSupport.h"
#include "StaticMeshTestAccess.h"
#include "StaticMesh/StaticMesh.h"
#include "Components/StaticMeshComponent.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "PSOPrecacheComponent.h"
#include "PSOPrecache.h"
#include "PSOPrecacheMaterial.h"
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
#include "RenderPipelineCreation.h"
#include "RenderResourceCreation.h"
#include "Resources/RendererResourceCoordinator.h"
#include "SceneView.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include "Engine/Actor.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Rendering/SplineMeshSceneProxy.h"
#include "Components/SplineMeshComponent.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Renderers/SceneViewPreparation.h"
#include <gtest/gtest.h>

namespace
{
	using namespace Durin::Tests::Preparation;
}

using FComponentPSOPrecacheVulkanTests = Durin::Testing::FVulkanRenderingTest;

TEST_F(FComponentPSOPrecacheVulkanTests, MaterialPSOPrecacheSharesNativeWorkAndRetiresChangedOwnersAndComponents)
{
	Durin::Tests::FScopedComponentPSOPrecacheMode PrecacheMode(Durin::EComponentPSOPrecacheMode::Enabled);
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
		EXPECT_EQ(Renderer.PrecacheMaterialPSOs(*Mismatched).GetValue(), 0u);
		ASSERT_TRUE(Material->PrecachePSOs(Renderer, FSceneInterface::GetDefaultFeatureLevel(), Factories, Options, EPSOPrecachePriority::Medium, Root));
		ASSERT_TRUE(Instance->PrecachePSOs(Renderer, FSceneInterface::GetDefaultFeatureLevel(), Factories, Options, EPSOPrecachePriority::Medium, Dynamic));
		ASSERT_TRUE(Material->PrecachePSOs(Renderer, FSceneInterface::GetDefaultFeatureLevel(), Factories, Options, EPSOPrecachePriority::Medium, Duplicate));
		ASSERT_EQ(Root.size(), 2u); ASSERT_EQ(Dynamic.size(), 2u);
		EXPECT_EQ(Root[0].GetValue(), Dynamic[0].GetValue()); EXPECT_EQ(Root[0].GetValue(), Duplicate[0].GetValue());
		Duplicate[0].Cancel();
		ASSERT_TRUE(Instance->SetScalarParameterValue("PSOScalar", 0.2f));
		EXPECT_TRUE(Dynamic[0].IsCurrent());
		EXPECT_GT(Dynamic[0].GetProgress().Pipelines, 0u);
		auto PumpUntilFinished = [&](const auto& Requests) {
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
			while (std::ranges::any_of(Requests, [](const auto& Id) { return Id.GetProgress().State == EMaterialPSOPrecacheState::Pending; })
				&& std::chrono::steady_clock::now() < Deadline)
			{
				EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) { ++GRenderFrameCounterRenderThread; Renderer.BeginFrame_RenderThread(Commands); });
				FlushRenderingCommands();
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			for (const auto& Id : Requests)
			{
				EXPECT_EQ(Id.GetProgress().State, EMaterialPSOPrecacheState::Ready) << Id.GetDiagnostic();
				EXPECT_TRUE(Id.GetProgress().bRequiredReady); EXPECT_EQ(Id.GetProgress().Pipelines, GDynamicRHI->RHIGetCapabilities()->bSupportsNonSolidFill ? 12u : 8u);
			}
		};
		PumpUntilFinished(Dynamic);
		EXPECT_EQ(Root[0].GetProgress().State, EMaterialPSOPrecacheState::Ready);
		// Completion releases the resource and native observations without
		// changing the deduplication key for another owner of the same resource.
		ASSERT_TRUE(Material->PrecachePSOs(Renderer, FSceneInterface::GetDefaultFeatureLevel(), Factories, Options, EPSOPrecachePriority::Medium, Duplicate));
		EXPECT_EQ(Duplicate[0].GetValue(), Root[0].GetValue());
		EXPECT_EQ(Duplicate[0].GetProgress().State, EMaterialPSOPrecacheState::Ready);
		TStrongObjectPtr<DStaticMeshComponent> Component(NewObject<DStaticMeshComponent>());
		uint32 Completions = 0;
		Component->SetMaterialPSOPrecacheData(Dynamic, [&] { ++Completions; });
		EXPECT_EQ(Component->GetPSOPrecacheComponentData().Poll(), EMaterialPSOPrecacheState::Ready);
		EXPECT_EQ(Completions, 1u);
		Component->MarkRenderStateDirty();
		EXPECT_TRUE(Component->GetPSOPrecacheComponentData().IsPSOPrecacheCalled());
		EXPECT_TRUE(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequestIDs().empty());
		EXPECT_EQ(Root[0].GetProgress().State, EMaterialPSOPrecacheState::Ready);
		// Invalidate collected coverage even if the resource and its shader map stay the same.
		auto Pending = FMaterialPSOPrecacheParams::FromMaterial(*Material, FSceneInterface::GetDefaultFeatureLevel());
		ASSERT_TRUE(Pending);
		Pending->VertexFactoryData = Factories.front();
		Pending->PrecachePSOParams.bOrientationChanging = !Options.bOrientationChanging;
		const auto Old = Renderer.PrecacheMaterialPSOs(*Pending);
		ASSERT_NE(Old.GetValue(), 0u);
		const auto Map = Pending->Material->GetGameThreadShaderMap();
		Properties.DepthWritePolicy = EMaterialDepthWritePolicy::Disabled;
		ASSERT_TRUE(Material->SetStaticProperties(Properties));
		ASSERT_EQ(Material->GetMaterialResource(Pending->FeatureLevel), Pending->Material.get());
		ASSERT_EQ(Pending->Material->GetGameThreadShaderMap(), Map);
		EXPECT_EQ(Old.GetProgress().State, EMaterialPSOPrecacheState::Stale);
		EXPECT_EQ(Root[0].GetProgress().State, EMaterialPSOPrecacheState::Stale);
		const auto Current = Renderer.PrecacheMaterialPSOs(*Pending);
		ASSERT_NE(Current.GetValue(), 0u);
		EXPECT_NE(Current.GetValue(), Old.GetValue());
		ASSERT_TRUE(Material->PrecachePSOs(Renderer, FSceneInterface::GetDefaultFeatureLevel(), Factories, Options, EPSOPrecachePriority::Medium, Root));
		PumpUntilFinished(Root);
		PumpUntilFinished(std::array{Current});
		Properties.bTwoSided = true; ASSERT_TRUE(Material->SetStaticProperties(Properties));
		EXPECT_EQ(Root[0].GetProgress().State, EMaterialPSOPrecacheState::Stale);
		EXPECT_EQ(Dynamic[0].GetProgress().State, EMaterialPSOPrecacheState::Stale);
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ASSERT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
		ASSERT_TRUE(Material->PrecachePSOs(Renderer, FSceneInterface::GetDefaultFeatureLevel(), Factories, Options, EPSOPrecachePriority::Medium, SurvivingRequests));
		EXPECT_NE(SurvivingRequests[0].GetValue(), Root[0].GetValue());
		PumpUntilFinished(SurvivingRequests);
	}
	Rendering->ReleaseRenderer();
	for (const auto& Request : SurvivingRequests) EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Stale);
}

TEST_F(FComponentPSOPrecacheVulkanTests, ComponentsAutomaticallyPrecacheAndGateCurrentProxyBatch)
{
	Durin::Tests::FScopedComponentPSOPrecacheMode PrecacheMode(Durin::EComponentPSOPrecacheMode::Enabled);
	using namespace Durin; using namespace Durin::Tests;
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints()); ASSERT_TRUE(Durin::RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
	Durin::Testing::FEngineTestEnvironment EngineEnv;
	ASSERT_TRUE(EngineEnv.InitForRendering(Renderer));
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
		auto* Level = World->InitializePersistentLevel();
		ASSERT_TRUE(World->ActivatePersistentLevel());
		auto* Actor = Level->SpawnActor<AActor>(); ASSERT_NE(Actor, nullptr);
		auto* Component = Cast<DStaticMeshComponent>(Actor->AddInstanceComponent(DStaticMeshComponent::StaticClass()));
		ASSERT_NE(Component, nullptr); Component->SetStaticMesh(Mesh);
		ASSERT_TRUE(Component->IsRegistered());
		ASSERT_EQ(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequestIDs().size(), 1u) << Component->GetPSOPrecacheDiagnostic();
		FComponentPSOPrecacheParamsList Collected;
		Component->CollectPSOPrecacheData({}, Collected);
		ASSERT_EQ(Collected.size(), 1u);
		EXPECT_TRUE(Collected[0].PSOPrecacheParams.Participation.bCastShadow);
		EXPECT_TRUE(Collected[0].PSOPrecacheParams.Participation.bRenderInMainPass);

		auto OldRequests = std::vector<FMaterialPSOPrecacheRequestID>(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequestIDs().begin(),
			Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequestIDs().end());
		for (const auto& Request : OldRequests)
			if (!Request.GetProgress().bRequiredReady) EXPECT_EQ(Request.GetPriority(), EPSOPrecachePriority::Highest);
		auto Count = [&] {
			size_t Result = 0;
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate&) {
				Scene.UpdateAllPrimitiveSceneInfos();
				Result = Scene.GetPrimitiveSceneInfos().size();
			});
			FlushRenderingCommands(); return Result;
		};
		EXPECT_EQ(Count(), OldRequests.front().GetProgress().bRequiredReady ? 1u : 0u);
		auto Pump = [&](size_t Expected) {
			World->SendAllEndOfFrameUpdates();
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
			do {
				EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) { ++GRenderFrameCounterRenderThread; Renderer.BeginFrame_RenderThread(Commands); });
				FlushRenderingCommands(); DPrimitiveComponent::ProcessPSOPrecacheRequests(World.Get());
				if (Count() == Expected) break;
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			} while (std::chrono::steady_clock::now() < Deadline);
			EXPECT_EQ(Count(), Expected) << Component->GetPSOPrecacheDiagnostic();
			for (const auto& Request : Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequestIDs())
				EXPECT_TRUE(Request.GetProgress().bRequiredReady) << Request.GetDiagnostic();
		};
		Pump(1);
		// Rebinding one slot must leave requests for the other slots intact.
		TStrongObjectPtr<DMaterialInstanceConstant> Child(NewObject<DMaterialInstanceConstant>());
		ASSERT_TRUE(Child->SetParentEditorOnly(Material.Get()));
		const auto PriorJobs = Component->GetPSOPrecacheComponentData().GetLatestJobSet();
		ASSERT_TRUE(Component->SetMaterial(0, Child.Get()));
		ASSERT_TRUE(Component->SetMaterial(0, Material.Get()));
		ASSERT_TRUE(Component->SetMaterial(0, Child.Get()));
		DPrimitiveComponent::ProcessPSOPrecacheRequests(World.Get());
		EXPECT_EQ(Component->GetPSOPrecacheComponentData().GetLatestJobSet(), PriorJobs);
		Pump(1);
		EXPECT_GT(Component->GetPSOPrecacheComponentData().GetLatestJobSet(), PriorJobs);
		TStrongObjectPtr<DMaterial> OtherParent(NewObject<DMaterial>());
		ASSERT_TRUE(OtherParent->SetStaticProperties(Properties));
		ASSERT_TRUE(OtherParent->SetMaterialExpressions(Expressions, Outputs));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*OtherParent);
		ASSERT_TRUE(OtherParent->GetGameThreadShaderMap());
		ASSERT_TRUE(Child->SetParentEditorOnly(OtherParent.Get()));
		World->SendAllEndOfFrameUpdates();
		// The other parent can immediately reuse the same native PSOs.
		const auto Rebound = Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequestIDs();
		ASSERT_EQ(Rebound.size(), 2u);
		EXPECT_NE(Rebound.front().GetValue(), Rebound.back().GetValue());
		EXPECT_EQ(Count(), Component->GetPSOPrecacheComponentData().IsReadyForProxyCreation() ? 1u : 0u);
		EXPECT_TRUE(OldRequests.front().IsCurrent());
		ASSERT_TRUE(Child->SetParentEditorOnly(Material.Get()));
		Pump(1);
		ASSERT_TRUE(Component->SetMaterial(0, Material.Get()));
		Pump(1);
		// A published component must fall back while its material is unavailable.
		const auto MaterialProxy = Material->GetRenderProxy(Scene.GetFeatureLevel());
		const auto Accepted = FMaterialPSOPrecacheParams::FromMaterial(*Material, Scene.GetFeatureLevel());
		ASSERT_TRUE(Accepted);
		auto CheckDraws = [&](bool bUseDefault, ERenderMode Mode) {
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&, bUseDefault, Mode](FRHICommandListImmediate& Commands) {
				FRenderResourceAttemptState Attempt;
				FRenderPipelinePreparationScope Scope(Attempt, {});
				FSceneView View;
				View.Settings.Mode.RenderMode = Mode;
				View.ViewRect.Width = View.ViewRect.Height = 64;
				const auto Prepared = PrepareStaticMeshView_RenderThread(Commands, Scene.GetPrimitiveSceneInfos(), View,
					ERasterMode::Solid, ERenderPreparationMode::Full);
				EXPECT_FALSE(Prepared.HasResourceFailure());
				ASSERT_FALSE(Prepared.Opaque.empty());
				const auto& ExpectedProxy = bUseDefault ? DefaultMaterialProxy : MaterialProxy;
				const auto* Expected = ExpectedProxy->GetMaterialNoFallback(ExpectedProxy->GetFeatureLevel());
				ASSERT_NE(Expected, nullptr);
				EXPECT_EQ(Prepared.Opaque.front().Command->Material->GetRenderingThreadShaderMap(), Expected->GetRenderingThreadShaderMap());
				EXPECT_EQ(&Prepared.Opaque.front().Command->MaterialRenderProxy->GetUniformExpressionCache(), &ExpectedProxy->GetUniformExpressionCache());
				EXPECT_FALSE(Scope.HasPending());
			});
		};
		MaterialProxy->SetMaterial_GameThread(nullptr, {});
		CheckDraws(true, ERenderMode::Lit);
		CheckDraws(true, ERenderMode::Unlit);
		MaterialProxy->SetMaterial_GameThread(Accepted->Material, Material->GetMaterialRenderParameters(Scene.GetFeatureLevel()));
		CheckDraws(false, ERenderMode::Unlit);
		CheckDraws(false, ERenderMode::Lit);
		FlushRenderingCommands();
		const auto Job = Component->GetPSOPrecacheComponentData().GetLatestJobSet();
		EXPECT_EQ(DPrimitiveComponent::GetPendingPSOPrecacheComponentCount(), 0u);
		for (uint32 Frame = 0; Frame < 16; ++Frame)
			DPrimitiveComponent::ProcessPSOPrecacheRequests(World.Get());
		EXPECT_EQ(DPrimitiveComponent::GetPendingPSOPrecacheComponentCount(), 0u);
		EXPECT_EQ(Component->GetPSOPrecacheComponentData().GetLatestJobSet(), Job);
		Component->SetRelativeScale3D(FVector3(-1, 1, 1));
		EXPECT_EQ(Component->GetPSOPrecacheComponentData().GetLatestJobSet(), Job);
		// Renderer invalidation must wake a dormant component even without a
		// material change or Shader reload-generation change.
		ASSERT_TRUE(Renderer.RequestResourceInvalidation(ERendererResourceInvalidationCause::ManualRetry).bSuccess);
		FlushRenderingCommands();
		EXPECT_EQ(OldRequests[0].GetProgress().State, EMaterialPSOPrecacheState::Stale);
		DPrimitiveComponent::ProcessPSOPrecacheRequests(World.Get());
		EXPECT_GT(Component->GetPSOPrecacheComponentData().GetLatestJobSet(), Job);
		Pump(1);
		EXPECT_EQ(DPrimitiveComponent::GetPendingPSOPrecacheComponentCount(), 0u);
		Properties.bTwoSided = true; ASSERT_TRUE(Material->SetStaticProperties(Properties));
		EXPECT_GT(DPrimitiveComponent::GetPendingPSOPrecacheComponentCount(), 0u);
		EXPECT_EQ(Count(), 0u); // Material invalidation retires the old proxy before another draw.
		DPrimitiveComponent::ProcessPSOPrecacheRequests(World.Get());
		EXPECT_EQ(OldRequests[0].GetProgress().State, EMaterialPSOPrecacheState::Stale);
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		ASSERT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
		Pump(1);
		TStrongObjectPtr<DMaterial> AddedMaterial(NewObject<DMaterial>());
		ASSERT_TRUE(Component->SetMaterial(0, AddedMaterial.Get()));
		World->SendAllEndOfFrameUpdates();
		EXPECT_TRUE(Component->IsPSOPrecaching()); EXPECT_EQ(Count(), 0u);
		Component->SetPSOPrecacheProxyCreationStrategy(EPSOPrecacheProxyCreationStrategy::AlwaysCreate);
		EXPECT_EQ(Count(), 1u); EXPECT_TRUE(Component->IsPSOPrecaching());
		Component->SetPSOPrecacheProxyCreationStrategy(EPSOPrecacheProxyCreationStrategy::DelayUntilPSOPrecached);
		EXPECT_EQ(Count(), 0u);
		SetComponentPSOPrecacheMode(EComponentPSOPrecacheMode::Disabled);
		DPrimitiveComponent::ProcessPSOPrecacheRequests(World.Get());
		EXPECT_EQ(Count(), 1u); // Disabling releases a withheld proxy without waiting for the material.
		EXPECT_FALSE(Component->IsPSOPrecaching());
		EXPECT_TRUE(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequestIDs().empty());
		EXPECT_EQ(DPrimitiveComponent::GetPendingPSOPrecacheComponentCount(), 0u);
		EXPECT_EQ(OldRequests[0].GetProgress().State, EMaterialPSOPrecacheState::Stale);
		SetComponentPSOPrecacheMode(EComponentPSOPrecacheMode::Enabled);
		Component->SetPSOPrecacheProxyCreationStrategy(EPSOPrecacheProxyCreationStrategy::AlwaysCreate);
		Component->SetPSOPrecacheProxyCreationStrategy(EPSOPrecacheProxyCreationStrategy::DelayUntilPSOPrecached);
		EXPECT_EQ(Count(), 0u);
		ASSERT_TRUE(AddedMaterial->SetStaticProperties(Properties));
		ASSERT_TRUE(AddedMaterial->SetMaterialExpressions(Expressions, Outputs));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*AddedMaterial);
		Pump(1);
		auto* Spline = Cast<DSplineMeshComponent>(Actor->AddInstanceComponent(DSplineMeshComponent::StaticClass()));
		ASSERT_NE(Spline, nullptr); Spline->SetStaticMesh(Mesh);
		ASSERT_EQ(Spline->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequestIDs().size(), 1u);
		EXPECT_EQ(Count(), 1u);
		Spline->UnregisterComponent();
		for (uint32 Index = 0; Index < 4; ++Index) DPrimitiveComponent::ProcessPSOPrecacheRequests(World.Get());
		EXPECT_EQ(Count(), 1u);
		Spline->RegisterComponent(); Pump(2);
		auto CheckParticipation = [&](bool bMain, bool bShadow) {
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
				FSceneView View;
				View.ViewRect.Width = View.ViewRect.Height = 64;
				Scene.UpdateAllPrimitiveSceneInfos();
				for (const auto* Info : Scene.GetPrimitiveSceneInfos()) {
					EXPECT_EQ(Info->GetProxy().GetRenderParticipation().bRenderInMainPass, bMain);
					EXPECT_EQ(Info->GetProxy().GetRenderParticipation().bCastShadow, bShadow);
				}
				const auto Main = PrepareStaticMeshView_RenderThread(Commands, Scene.GetPrimitiveSceneInfos(), View,
					ERasterMode::Solid, ERenderPreparationMode::Full);
				const auto Shadow = PrepareStaticMeshView_RenderThread(Commands, Scene.GetPrimitiveSceneInfos(), View,
					ERasterMode::Solid, ERenderPreparationMode::ShadowDepth);
				EXPECT_EQ(Main.GetNumSections() != 0, bMain);
				EXPECT_EQ(Shadow.GetNumSections() != 0, bShadow);
				const auto CandidateCount = Scene.GetPrimitiveSceneInfos().size();
				EXPECT_EQ(Main.VisibleCandidates, CandidateCount);
				EXPECT_EQ(Shadow.VisibleCandidates, CandidateCount);
				if (!bMain) {
					EXPECT_EQ(Main.RejectedPrimitives, CandidateCount);
					EXPECT_EQ(Main.SubmissionOutcomes[static_cast<size_t>(EGeometrySubmissionOutcome::Excluded)], CandidateCount);
				}
				if (!bShadow) {
					EXPECT_EQ(Shadow.RejectedPrimitives, CandidateCount);
					EXPECT_EQ(Shadow.SubmissionOutcomes[static_cast<size_t>(EGeometrySubmissionOutcome::Excluded)], CandidateCount);
				}
			});
			FlushRenderingCommands();
		};
		const auto PreviousJobs = Component->GetPSOPrecacheComponentData().GetLatestJobSet();
		Component->SetCastShadow(false); Spline->SetCastShadow(false); Pump(2);
		EXPECT_GT(Component->GetPSOPrecacheComponentData().GetLatestJobSet(), PreviousJobs);
		CheckParticipation(true, false);
		const auto StableJobs = Component->GetPSOPrecacheComponentData().GetLatestJobSet();
		Component->SetCastShadow(false);
		EXPECT_EQ(Component->GetPSOPrecacheComponentData().GetLatestJobSet(), StableJobs);
		Component->SetRenderInMainPass(false); Spline->SetRenderInMainPass(false); Pump(2);
		EXPECT_TRUE(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequestIDs().empty());
		CheckParticipation(false, false);
		Component->SetCastShadow(true); Spline->SetCastShadow(true); Pump(2);
		CheckParticipation(false, true);
		for (const auto* Primitive : {static_cast<DPrimitiveComponent*>(Component), static_cast<DPrimitiveComponent*>(Spline)}) {
			FPSOPrecacheParams Params;
			Primitive->SetupPrecachePSOParams(Params);
			EXPECT_TRUE(Params.Participation.bCastShadow);
			EXPECT_FALSE(Params.Participation.bRenderInMainPass);
		}
		Component->SetRenderInMainPass(true); Spline->SetRenderInMainPass(true); Pump(2);
		CheckParticipation(true, true);
		Component->UnregisterComponent(); Spline->UnregisterComponent(); EXPECT_EQ(Count(), 0u);
	}
}
