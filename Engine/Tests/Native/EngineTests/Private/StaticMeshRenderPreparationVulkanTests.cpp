#include "NativeCookFixture.h"
#include "AssetForgeBuiltinsEnvironment.h"
#include "NativeTestEnvironments.h"
#include "EngineTestEnvironment.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeRenderingEnvironment.h"
#include "RenderingTest.h"
#include "NativeTaskEnvironment.h"
#include "RHIGlobals.h"
#include "ShaderCore.h"
#include "Tasks/TaskScheduler.h"
#include "Tasks/Task.h"
#include "Shader/ShaderMapPreparation.h"
#include "Shader/GlobalShader.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Threading/ThreadEvent.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "StaticMeshRenderDataTestSupport.h"
#include "StaticMeshTestAccess.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Asset/AssetCompilingManager.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "SceneView.h"
#include "HitProxy.h"
#include "Rendering/SceneInterface.h"
#include "Asset/PackageSerialization.h"
#include "Asset/CookedMeshLoadManager.h"
#include "Asset/CookedMeshLoadManagerPrivate.h"
#include "StaticMesh/StaticMeshLoadUpdate.h"
#include "Asset/Load.h"
#include "Asset/AssetCook.h"
#include "Components/StaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Actors/CameraActor.h"
#include "Actors/SkyLightActor.h"
#include "Components/SkyLightComponent.h"
#include "Rendering/SkyLightSceneProxy.h"
#include "Actors/StaticMeshActor.h"
#include "WorldPartition/WorldPartition.h"
#include "Scene.h"
#include "SceneInfo.h"
#include "Components/CameraComponent.h"
#include "Components/SplineMeshComponent.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "DObject/Class.h"
#include "DObject/ObjectLifecycle.h"
#include "DynamicRHI.h"
#include "Asset/Cook.h"
#include "AssetRegistry/Catalog.h"
#include "AssetRegistry/Scan.h"
#include "DObject/DObjectGlobals.h"
#include "Rendering/MeshGeometryRecord.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Materials/Material.h"
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"
#include "NativeTestSupport.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "RendererModule.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshBuild.h"
#include "StaticMesh/StaticMeshResources.h"
#include <barrier>
#include <gtest/gtest.h>
#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "MeshShaderEnvironment.h"
#include "GeometryViewTestSupport.h"

namespace Durin::Tests
{
	class FPublicationVertexShader final : public FGlobalShader
	{
	public:
		DURIN_DECLARE_GLOBAL_SHADER(FPublicationVertexShader, FGlobalShader, "/Engine/PostProcess", EShaderFrequency::Vertex, "VertexMain");
	};
	DURIN_IMPLEMENT_GLOBAL_SHADER(FPublicationVertexShader);

	class FGeometryQualificationEnvironment final : public FMeshShaderEnvironment
	{
	public:
		FGeometryQualificationEnvironment() : FMeshShaderEnvironment({.bGameThreadExecutor = true}) {}
	};

	static Durin::Testing::TTestEnvironments<Durin::Testing::FDerivedDataCacheEnvironment,
		FGeometryQualificationEnvironment, Durin::Testing::FAssetForgeBuiltinsEnvironment> Environments;
}

namespace
{
	using namespace Durin::Tests::Preparation;

	struct FCellSceneCleanup
	{
		Durin::DWorld* World;
		Durin::DStaticMesh* Mesh = nullptr;
		~FCellSceneCleanup()
		{
			World->CleanupWorld();
			if (Mesh) Mesh->ReleaseResources();
			Durin::FlushRenderingCommands();
		}
	};

	class FScopedRenderThreadBlocker final
	{
	public:
		FScopedRenderThreadBlocker()
			: State(std::make_shared<FState>())
		{
			Durin::EnqueueRenderCommand("BlockCookedStaticMeshInitialization",
				[State = State](Durin::FRHICommandListImmediate&) {
					std::unique_lock Lock(State->Mutex);
					State->bEntered = true;
					State->CV.notify_all();
					State->CV.wait(Lock, [&] { return State->bReleased; });
				});
			std::unique_lock Lock(State->Mutex);
			State->CV.wait(Lock, [&] { return State->bEntered; });
		}

		~FScopedRenderThreadBlocker()
		{
			Release();
		}

		auto Release() -> void
		{
			std::lock_guard Lock(State->Mutex);
			State->bReleased = true;
			State->CV.notify_all();
		}

	private:
		struct FState
		{
			std::mutex Mutex;
			std::condition_variable CV;
			bool bEntered = false;
			bool bReleased = false;
		};


		std::shared_ptr<FState> State;
	};
} // namespace

TEST(FStaticMeshStartupVulkanTests,
	BlockingMeshCpuResidencyDoesNotInitializeGpuResources)
{
	auto* StaticMesh = Durin::NewObject<Durin::DStaticMesh>();
	EXPECT_FALSE(StaticMesh->HasPendingRenderResourceInitialization());
	std::string Error;
	Durin::FStaticMeshTestAccess::SetMaterialSlots(StaticMesh, {
		{.Name = Durin::FName("Section0"), .SourceMaterialIndex = 0},
		{.Name = Durin::FName("Section1"), .SourceMaterialIndex = 1},
		{.Name = Durin::FName("Section2"), .SourceMaterialIndex = 2},
		{.Name = Durin::FName("Section3"), .SourceMaterialIndex = 3}});
	ASSERT_TRUE(Durin::PublishStaticMeshRenderData(*StaticMesh, MakeRenderData()));
	ASSERT_EQ(Durin::GDynamicRHI, nullptr);
	Durin::FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::FScopedRenderingEnvironment Rendering;
	auto CheckCpuOnlyAndGpuInitialization = [](auto* Mesh) {
		const auto Before = Mesh->GetRenderResourceStatus();
		const auto Loaded = Mesh->EnsureRenderDataLoadedBlocking();
		ASSERT_TRUE(static_cast<bool>(Loaded)) << Durin::FormatCookedMeshLoadError(Loaded.error());
		EXPECT_EQ(Mesh->GetRenderResourceStatus().Readiness, Durin::EStaticMeshRenderResourceReadiness::Unavailable);
		EXPECT_FALSE(Mesh->HasPendingRenderResourceInitialization());
		EXPECT_EQ(Mesh->GetRenderResourceStatus().Revision, Before.Revision);
		const auto Repeated = Mesh->EnsureRenderDataLoadedBlocking();
		ASSERT_TRUE(static_cast<bool>(Repeated)) << Durin::FormatCookedMeshLoadError(Repeated.error());
		EXPECT_FALSE(Mesh->HasPendingRenderDataLoad());
		EXPECT_EQ(Mesh->GetRenderResourceStatus().Revision, Before.Revision);
		auto* Spline = Durin::NewObject<Durin::DSplineMeshComponent>();
		std::shared_ptr<const Durin::FSplineMeshDerivedState> SplineState;
		{
			FScopedRenderThreadBlocker Blocker;
			Mesh->InitResources();
			Spline->SetStaticMesh(Mesh);
			SplineState = Spline->GetDerivedState();
			ASSERT_TRUE(SplineState->IsValid());
			const auto Queued = Mesh->GetRenderResourceStatus();
			const auto WhileQueued = Mesh->EnsureRenderDataLoadedBlocking();
			EXPECT_TRUE(static_cast<bool>(WhileQueued));
			EXPECT_EQ(Mesh->GetRenderResourceStatus().Readiness, Durin::EStaticMeshRenderResourceReadiness::Queued);
			EXPECT_FALSE(Mesh->GetRenderResourceStatus().IsReady());
			EXPECT_TRUE(Mesh->HasPendingRenderResourceInitialization());
			Mesh->InitResources();
			EXPECT_EQ(Mesh->GetRenderResourceStatus().Revision, Queued.Revision);
		}
		Durin::FlushRenderingCommands();
		const auto Ready = Mesh->GetRenderResourceStatus();
		EXPECT_TRUE(Ready.IsReady());
		EXPECT_FALSE(Mesh->HasPendingRenderResourceInitialization());
		Mesh->InitResources();
		EXPECT_EQ(Mesh->GetRenderResourceStatus().Revision, Ready.Revision);
		EXPECT_EQ(Spline->GetDerivedState(), SplineState);
		EXPECT_EQ(Spline->ContainsPhysicsTriMeshData(), Mesh->ContainsPhysicsTriMeshData());
		if (Mesh->ContainsPhysicsTriMeshData()) EXPECT_TRUE(Spline->GetPhysicsTriMeshData().has_value());
		Durin::MarkAsGarbage(Spline);
	};
	CheckCpuOnlyAndGpuInitialization(StaticMesh);
	Durin::MarkAsGarbage(StaticMesh);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	Durin::FlushRenderingCommands();
}

TEST(FStaticMeshStartupVulkanTests,
	CookedMeshCompletesDeferredResourceInitialization)
{
	std::optional<Durin::UnifiedError::FError> LoadedError;
	const std::filesystem::path Root =
		Durin::Testing::CreateTestFixtureDirectory(
			"CookedStaticMeshRenderPreparationVulkan");
	std::filesystem::create_directories(Root / "Content");
	const std::filesystem::path CookRoot =
		std::filesystem::absolute(Root / "Cook");
	const std::array Mounts{
		Durin::FMountPoint{
			.VirtualRoot = "/CookedStaticMeshRenderPreparation/",
			.Owner = Durin::EMountOwner::Test,
			.Root = Root / "Content",
			.bAutoScan = true,
			.bContentWritable = true}};
	Durin::Testing::FScopedMountRegistryFixture MountFixture(Mounts);
	ASSERT_TRUE(MountFixture.IsValid()) << MountFixture.GetError();
	Durin::FPackagePath AuthoredPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/CookedStaticMeshRenderPreparation/Mesh", AuthoredPath));
	// This fixture cooks only mesh bulk data. Keep its explicit surface alive across the mount change.
	Durin::FModuleManager::Get().LoadModule("RenderCore");
	Durin::TStrongObjectPtr<Durin::DMaterial> Surface(Durin::NewObject<Durin::DMaterial>());
	constexpr auto Level = Durin::ERHIFeatureLevel::ES3_1;
	Surface->CacheResourceShadersForRendering(Level, Durin::EMaterialShaderPrecompileMode::Synchronous);
	ASSERT_TRUE(Surface->GetGameThreadShaderMap(Level)) << Durin::FormatMaterialProgramDiagnostics(Surface->GetMaterialResourceDiagnostics());
	Durin::DStaticMesh* AuthoredMesh = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(AuthoredPath, AuthoredMesh));
	ASSERT_NE(AuthoredMesh, nullptr);
	std::string Error;
	Durin::FStaticMeshTestAccess::SetMaterialSlots(AuthoredMesh, {
			{.Name = Durin::FName("Section0"), .SourceMaterialIndex = 0},
			{.Name = Durin::FName("Section1"), .SourceMaterialIndex = 1},
			{.Name = Durin::FName("Section2"), .SourceMaterialIndex = 2},
			{.Name = Durin::FName("Section3"), .SourceMaterialIndex = 3}});
	ASSERT_TRUE(Durin::PublishStaticMeshRenderData(*AuthoredMesh, MakeRenderData()));

	Durin::FCookContext CookContext(
		Durin::ECookTargetPlatform::Win64,
		Durin::ECookTargetProfile::Game);
	ASSERT_TRUE(CookContext.AddPackage(AuthoredMesh->GetPackage())) << Error;
	ASSERT_TRUE(Durin::Testing::PublishCookFixture(CookContext, CookRoot)) << Error;
	ASSERT_TRUE(Durin::UnloadPackage(
		AuthoredPath,
		Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
	Durin::ShutdownAssetRuntime();
	Durin::CollectGarbage(Durin::EObjectFlags::NoFlags);

	const std::array CookedMounts{
		Durin::FMountPoint{
			.VirtualRoot = "/CookedStaticMeshRenderPreparation/",
			.Owner = Durin::EMountOwner::Test,
			.Root = CookRoot / "Content/CookedStaticMeshRenderPreparation",
			.bAutoScan = true,
			.bContentWritable = false}};
	Durin::Testing::FScopedMountRegistryFixture CookedMountFixture(CookedMounts);
	ASSERT_TRUE(CookedMountFixture.IsValid()) << CookedMountFixture.GetError();
	auto CookedConfiguration =
		Durin::FAssetRuntimeConfiguration::Authored();
	ASSERT_TRUE(Durin::FAssetRuntimeConfiguration::Cooked(
		CookRoot, CookedConfiguration));
	ASSERT_TRUE(Durin::InitializeAssetRuntime(
		std::move(CookedConfiguration)));
	ASSERT_TRUE(Durin::RefreshAssetRegistry(
		Durin::EAssetRegistryScanMode::FullValidation));
	Durin::FPackagePath CookedPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/CookedStaticMeshRenderPreparation/Mesh", CookedPath));
	Durin::DStaticMesh* CookedMesh = nullptr;
	const auto Loaded =
		Durin::LoadObject<Durin::DStaticMesh>(Durin::Testing::MakeTopLevelAssetObjectPathForTests(
			CookedPath, AuthoredPath.GetPackageName()), &LoadedError);
		CookedMesh = Loaded;
	ASSERT_TRUE(Loaded) << (LoadedError ? LoadedError->ToString() : "");
	ASSERT_NE(CookedMesh, nullptr);
	ASSERT_EQ(CookedMesh->GetRenderData(), nullptr);
	ASSERT_TRUE(Durin::InitializeCookedMeshLoadManager());

	ASSERT_EQ(Durin::GDynamicRHI, nullptr);
	Durin::FModuleManager::Get().LoadModule("RenderCore");
	std::optional<Durin::Testing::FScopedRenderingEnvironment> Rendering(std::in_place);
	for (bool bUseManager : {true, false})
	{
		if (!bUseManager) Durin::ShutdownCookedMeshLoadManager();
		std::unique_ptr<Durin::FCookedMeshLoadManager> Scheduler;
		Durin::TStrongObjectPtr<Durin::DStaticMesh> Blocker;
		if (bUseManager)
		{
			Scheduler = std::make_unique<Durin::FCookedMeshLoadManager>(
				Durin::FCookedMeshLoadManagerConfig{.MaxConcurrentRequests = 1});
			ASSERT_TRUE(Scheduler->Initialize());
			Blocker = Durin::TStrongObjectPtr<Durin::DStaticMesh>(
				Durin::NewObject<Durin::DStaticMesh>());
			auto Bulk = Durin::FBulkData::TryCreateDetached(Durin::FByteBuffer{std::byte{0xff}});
			ASSERT_TRUE(Bulk);
			const_cast<Durin::FBulkData&>(Blocker->GetCookedRenderData()) = std::move(*Bulk);
			auto Active = std::make_shared<Durin::FStaticMeshLoadUpdate>(*Blocker, false);
			Durin::FStaticMeshTestAccess::SetPendingUpdate(Blocker.Get(), Active);
			ASSERT_TRUE(Scheduler->Submit(Active));
			Scheduler->Pump();
			auto Pending = std::make_shared<Durin::FStaticMeshLoadUpdate>(*CookedMesh, false);
			Durin::FStaticMeshTestAccess::SetPendingUpdate(CookedMesh, Pending);
			ASSERT_TRUE(Scheduler->Submit(Pending));
			EXPECT_EQ(Scheduler->GetDiagnostics().PendingRequestCount, 1u);
		}
		const auto CpuOnly = CookedMesh->EnsureRenderDataLoadedBlocking();
		ASSERT_TRUE(static_cast<bool>(CpuOnly)) << Durin::FormatCookedMeshLoadError(CpuOnly.error());
		if (Scheduler)
		{
			for (int Pump = 0; Pump < 3; ++Pump) Scheduler->Pump();
			Scheduler->Shutdown();
		}
		EXPECT_EQ(CookedMesh->GetRenderResourceStatus().Readiness, Durin::EStaticMeshRenderResourceReadiness::Unavailable);
		EXPECT_EQ(CookedMesh->GetRenderData()->GetNumInitializedResources(), 0u);
		ASSERT_TRUE(Durin::UnloadPackage(CookedPath));
		CookedMesh = nullptr;
		{
			auto LoadedValue = Durin::LoadObject<Durin::DStaticMesh>(Durin::Testing::MakeTopLevelAssetObjectPathForTests(
			CookedPath, AuthoredPath.GetPackageName()), Durin::EObjectLoadFlags::NoWarn);
			CookedMesh = LoadedValue;
			ASSERT_TRUE(LoadedValue);
		}
		ASSERT_EQ(CookedMesh->GetRenderData(), nullptr);
	}
	ASSERT_TRUE(Durin::InitializeCookedMeshLoadManager());
	FScopedRenderThreadBlocker RenderThreadBlocker;

	auto* Component = Durin::NewObject<Durin::DStaticMeshComponent>();
	Component->SetStaticMesh(CookedMesh);
	for (uint32 Slot = 0; Slot < 4; ++Slot) Component->SetMaterial(Slot, Surface.Get());
	Component->RegisterComponent();
	EXPECT_FALSE(CookedMesh->HasPendingRenderResourceInitialization());
	const auto Deadline = std::chrono::steady_clock::now()
		+ std::chrono::seconds(10);
	CookedMesh->RequestRenderDataAndResources();
	while (!CookedMesh->GetRenderData()
		&& std::chrono::steady_clock::now() < Deadline)
	{
		Durin::PumpCookedMeshLoadManager();
		std::this_thread::yield();
		CookedMesh->RequestRenderDataAndResources();
	}
	ASSERT_NE(CookedMesh->GetRenderData(), nullptr);
	EXPECT_EQ(
		CookedMesh->GetRenderResourceStatus().Readiness,
		Durin::EStaticMeshRenderResourceReadiness::Queued);
	RenderThreadBlocker.Release();
	Durin::FlushRenderingCommands();
	EXPECT_TRUE(CookedMesh->RequestRenderDataAndResources());
	EXPECT_NE(CookedMesh->GetRenderData(), nullptr);
	EXPECT_EQ(CookedMesh->GetRenderResourceStatus().Readiness, Durin::EStaticMeshRenderResourceReadiness::Ready);
	EXPECT_TRUE(CookedMesh->GetRenderResourceStatus().IsReady());

	Component->UnregisterComponent();
	Component->SetStaticMesh(nullptr);
	Durin::MarkAsGarbage(Component);
	Durin::ShutdownCookedMeshLoadManager();
	ASSERT_TRUE(Durin::UnloadPackage(CookedPath));
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	Durin::FlushRenderingCommands();
	Rendering.reset();
	Durin::ShutdownAssetRuntime();
	Durin::CollectGarbage(Durin::EObjectFlags::NoFlags);
	Durin::Testing::RemoveTestWorkDirectory(Root);
	ASSERT_TRUE(Durin::InitializeAssetRuntime());
}

using FStaticMeshRenderPreparationVulkanTests = Durin::Testing::FRenderingTest;

TEST_F(FStaticMeshRenderPreparationVulkanTests, CellPrimitivesSurviveProxyReplacementAndDrainOnRelease)
{
	using namespace Durin;
	Testing::FScopedMountRegistryFixture OriginalMounts;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry());
	FModuleManager::Get().LoadModuleChecked("MeshBuilder");
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	FSoftObjectPath Path;
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/Engine/Models/Box.Box", Path));
	auto* Box = LoadObject<DStaticMesh>(Path);
	ASSERT_TRUE(Box);
	FAssetCompilingManager::Get().FinishCompilationForObject(*Box);

	FRendererModule Renderer;
	TStrongObjectPtr<DWorld> World(NewObject<DWorld>());
	ASSERT_TRUE(World->InitWorld({.Renderer = &Renderer}));
	FCellSceneCleanup Cleanup{World.Get(), Box};
	ASSERT_TRUE(FSoftObjectPath::TryCreate("/Engine/Tests/SceneCell.SceneCell", Path));
	auto* Source = NewObject<DWorld>();
	Source->InitializePersistentLevel();
	auto* Cell = NewObject<DWorldPartitionCell>(World.Get());
	auto* Other = NewObject<DWorldPartitionCell>(World.Get());
	for (auto* Entry : {Cell, Other})
	{
		ASSERT_TRUE(Entry->SetWorldAsset(TSoftObjectPtr<DWorld>(Path)));
		Entry->PlayCellSource = Source;
		ASSERT_TRUE(World->AddStreamingLevel(Entry));
		Entry->SetShouldBeLoaded(true);
		Entry->SetShouldBeVisible(true);
		for (int Step = 0; Step < 8 && !Entry->IsLevelVisible(); ++Step) World->UpdateLevelStreaming();
		ASSERT_TRUE(Entry->IsLevelVisible()) << Entry->GetLastError();
	}

	auto* Level = Cell->GetLoadedLevel();
	auto* OtherActor = Other->GetLoadedLevel()->SpawnActor<AStaticMeshActor>();
	ASSERT_TRUE(OtherActor);
	auto* Unaffected = OtherActor->GetStaticMeshComponent();
	Unaffected->SetStaticMesh(Box);
	ASSERT_TRUE(Unaffected->HasSceneProxy());
	// Leave enough earlier registrations for the mesh actors to survive incremental withdrawal.
	for (int Index = 0; Index < 16; ++Index) ASSERT_TRUE(Level->SpawnActor<ACameraActor>());
	auto* FirstActor = Level->SpawnActor<AStaticMeshActor>();
	auto* SecondActor = Level->SpawnActor<AStaticMeshActor>();
	ASSERT_TRUE(FirstActor && SecondActor);
	auto* First = FirstActor->GetStaticMeshComponent();
	auto* Second = SecondActor->GetStaticMeshComponent();
	First->SetStaticMesh(Box);
	Second->SetStaticMesh(Box);
	ASSERT_TRUE(First->HasSceneProxy() && Second->HasSceneProxy());
	const auto FirstId = First->GetPrimitiveComponentId();
	const auto SecondId = Second->GetPrimitiveComponentId();
	const auto OtherId = Unaffected->GetPrimitiveComponentId();
	const auto Publish = [Scene = static_cast<FScene*>(World->GetRenderScene()), FirstId, SecondId, OtherId](bool bVisible) {
		EnqueueRenderCommand("PublishCellPrimitives", [=](FRHICommandListImmediate&) {
			Scene->UpdateAllPrimitiveSceneInfos();
			const auto& Members = Scene->GetPrimitiveSceneInfos();
			for (const auto Id : {FirstId, SecondId, OtherId})
			{
				ASSERT_EQ(std::ranges::count(Members, Id, &FPrimitiveSceneInfo::GetId), 1);
				const auto* Info = *std::ranges::find(Members, Id, &FPrimitiveSceneInfo::GetId);
				const bool bExpected = Id == OtherId || bVisible;
				EXPECT_EQ(Info->IsVisible(), bExpected);
				EXPECT_EQ(bool(Scene->GetPrimitiveFlagsCompact()[Info->GetIndex()].bVisible), bExpected);
			}
		});
		FlushRenderingCommands();
	};
	Publish(true);
	// Removing the first member moves the second. The intermediate proxy never publishes.
	First->RecreateRenderState();
	First->RecreateRenderState();
	Publish(true);

	// Remove and re-associate without publishing. New proxies were born hidden.
	World->LevelStreamingUnregisterComponentsTimeLimit = 0;
	Cell->SetShouldBeVisible(false);
	World->UpdateLevelStreaming();
	ASSERT_FALSE(Level->GetWorld());
	Cell->SetShouldBeVisible(true);
	for (int Step = 0; Step < 8 && !Cell->IsLevelVisible(); ++Step) World->UpdateLevelStreaming();
	ASSERT_TRUE(Cell->IsLevelVisible());
	Publish(true);

	// Publish a partially associated level. Then show and withdraw before the next publication.
	Cell->SetShouldBeVisible(false);
	World->UpdateLevelStreaming();
	World->LevelStreamingActorsUpdateTimeLimit = 1.e-6;
	Cell->SetShouldBeVisible(true);
	for (size_t Step = 0; Step <= Level->GetActors().size() && !Second->HasSceneProxy(); ++Step)
		World->UpdateLevelStreaming();
	ASSERT_FALSE(Level->IsVisible());
	Publish(false);
	World->LevelStreamingUnregisterComponentsTimeLimit = 1.e-6;
	Cell->OnLevelShown.AddLambda([&] {
		First->RecreateRenderState();
		Cell->SetShouldBeVisible(false);
	});
	World->UpdateLevelStreaming();
	ASSERT_TRUE(Level->GetWorld() && !Level->IsVisible());
	ASSERT_EQ(Cell->GetCurrentState(), DLevelStreaming::ECurrentState::MakingInvisible);
	Publish(false);
	// Release with both a pending deletion and an unpublished replacement.
	Second->RecreateRenderState();
}

TEST_F(FStaticMeshRenderPreparationVulkanTests, ReplacementRetiresOldResourcesAndInitializesNewResources)
{
	using namespace Durin;
	auto* Mesh = NewObject<DStaticMesh>();
	FStaticMeshTestAccess::SetMaterialSlots(Mesh, {
		{.Name = FName("Section0"), .SourceMaterialIndex = 0},
		{.Name = FName("Section1"), .SourceMaterialIndex = 1},
		{.Name = FName("Section2"), .SourceMaterialIndex = 2},
		{.Name = FName("Section3"), .SourceMaterialIndex = 3}});
	ASSERT_TRUE(PublishStaticMeshRenderData(*Mesh, MakeRenderData()));
	Mesh->InitResources();
	FlushRenderingCommands();
	ASSERT_TRUE(Mesh->GetRenderResourceStatus().IsReady());
	const auto* ResidentData = Mesh->GetRenderData();
	std::atomic_bool bObservedRelease = false;
	uint64 QueuedRevision = 0;
	{
		FScopedRenderThreadBlocker Blocker;
		Mesh->ReleaseResources();
		Mesh->InitResources();
		Mesh->ReleaseResources();
		// Observe actual resources between release and the following initialization.
		EnqueueRenderCommand("ObserveStaticMeshResourceCycle",
			[ResidentData, &bObservedRelease](FRHICommandListImmediate&) {
				bObservedRelease = ResidentData->GetNumInitializedResources() == 0;
			});
		Mesh->InitResources();
		QueuedRevision = Mesh->GetRenderResourceStatus().Revision;
		EXPECT_TRUE(Mesh->HasPendingRenderResourceInitialization());
		Blocker.Release();
	}
	FlushRenderingCommands();
	EXPECT_TRUE(bObservedRelease);
	EXPECT_EQ(Mesh->GetRenderResourceStatus().Revision, QueuedRevision);
	EXPECT_EQ(Mesh->GetRenderData(), ResidentData);
	EXPECT_TRUE(Mesh->GetRenderResourceStatus().IsReady());
	Mesh->ReleaseResources();
	FlushRenderingCommands();
	EXPECT_FALSE(Mesh->GetRenderResourceStatus().IsReady());
	EXPECT_EQ(ResidentData->GetNumInitializedResources(), 0u);
	EXPECT_EQ(Mesh->GetRenderData(), ResidentData);
	Mesh->RequestRenderDataAndResources();
	FlushRenderingCommands();
	EXPECT_TRUE(Mesh->GetRenderResourceStatus().IsReady());
	const auto Revision = Mesh->GetRenderResourceStatus().Revision;
	ASSERT_TRUE(PublishStaticMeshRenderData(*Mesh, MakeRenderData()));
	FlushRenderingCommands();
	ASSERT_NE(Mesh->GetRenderData(), nullptr);
	EXPECT_TRUE(Mesh->GetRenderResourceStatus().IsReady());
	EXPECT_GT(Mesh->GetRenderResourceStatus().Revision, Revision);
	EXPECT_GT(Mesh->GetRenderData()->GetNumInitializedResources(), 0u);
	Mesh->InitResources();
	FlushRenderingCommands();
	EXPECT_TRUE(Mesh->GetRenderResourceStatus().IsReady());
	const auto* PublishedData = Mesh->GetRenderData();
	const auto PublishedRevision = Mesh->GetRenderResourceStatus().Revision;
	EXPECT_FALSE(PublishStaticMeshRenderData(*Mesh, nullptr));
	EXPECT_EQ(Mesh->GetRenderData(), PublishedData);
	EXPECT_EQ(Mesh->GetRenderResourceStatus().Revision, PublishedRevision);
	EXPECT_TRUE(Mesh->GetRenderResourceStatus().IsReady());
	MarkAsGarbage(Mesh);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	FlushRenderingCommands();
}

TEST_F(FStaticMeshRenderPreparationVulkanTests, AuthoredLODsInitializeAllResourcesAndCollisionSelectionPreservesGeometryRecords)
{
	using namespace Durin;
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	FModuleManager::Get().LoadModuleChecked("MeshBuilder");
	FMeshDescription Primary;
	Primary.PolygonGroups.push_back({"Default", 0, "Default"});
	auto& Section = Primary.Sections.emplace_back();
	Section.Name = "Primary";
	Section.Positions = {{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}};
	Section.Indices = {0, 1, 2, 0, 2, 3};
	auto Lower = Primary;
	Lower.Sections.front().Indices = {0, 1, 2};
	FStaticMeshSource Source;
	ASSERT_TRUE(Source.InitializeLODs({std::move(Primary), std::move(Lower)}));
	auto* Mesh = NewObject<DStaticMesh>();
	const auto Built = Mesh->BuildFromSource(EStaticMeshBuildMode::Synchronous,
		{.Source = Source, .PreparedMaterialSlots = FStaticMeshTestAccess::MakeSlots(Source)});
	ASSERT_TRUE(Built) << Built.error();
	Mesh->InitResources();
	FlushRenderingCommands();
	const auto* Render = Mesh->GetRenderData();
	ASSERT_NE(Render, nullptr);
	ASSERT_EQ(Render->LODResources.size(), 2u);
	ASSERT_TRUE(Render->IsReadyForRendering());
	std::array<uint64, 2> Records;
	for (uint32 LOD = 0; LOD < 2; ++LOD)
	{
		ASSERT_TRUE(Render->LODResources[LOD].GeometryRecord);
		Records[LOD] = Render->LODResources[LOD].GeometryRecord->GetRecordId();
		EXPECT_NE(Records[LOD], 0u);
	}
	const auto RenderRevision = Mesh->GetRenderResourceStatus().Revision;
	Mesh->SetLODForCollision(1);
	FlushRenderingCommands();
	EXPECT_EQ(Mesh->GetRenderResourceStatus().Revision, RenderRevision);
	EXPECT_EQ(Mesh->GetPhysicsTriMeshData()->Indices.size(), 3u);
	for (uint32 LOD = 0; LOD < 2; ++LOD)
		EXPECT_EQ(Render->LODResources[LOD].GeometryRecord->GetRecordId(), Records[LOD]);
	MarkAsGarbage(Mesh);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	FlushRenderingCommands();
}

TEST_F(FStaticMeshRenderPreparationVulkanTests, ConcurrentShaderPublicationSurvivesMapReplacementAndRecording)
{
	using namespace Durin;
	using namespace Durin::Tests;
	const std::array<const FShaderType*, 1> Types{&FPublicationVertexShader::StaticType()};
	auto Map = std::make_shared<FShaderMapBase>();
	ASSERT_TRUE(InitializeShaderMapFromTypesSync(*Map, Types, FShaderCompileOptions(VulkanShaderTarget)));
	auto Replacement = std::make_shared<FShaderMapBase>();
	ASSERT_TRUE(InitializeShaderMapFromTypesSync(*Replacement, Types, FShaderCompileOptions(VulkanShaderTarget)));
	std::weak_ptr<FShaderMapBase> Previous = Map;
	const auto VertexIndex = Map->GetShader(Types[0])->GetResourceIndex();
	constexpr size_t Count = 8;
	std::barrier Start(Count + 1);
	std::array<std::optional<FRHICommandList>, Count> Lists;
	std::array<FShaderRHIRef, Count> Results;
	std::atomic<size_t> Executed{0};
	std::array<std::jthread, Count> Workers;
	for (size_t Index = 0; Index < Count; ++Index)
	{
		Workers[Index] = std::jthread([&, Index, Resource = Map->GetResourceRef()] {
			Start.arrive_and_wait();
			Results[Index] = Resource->GetShader(VertexIndex);
			EXPECT_EQ(Resource->GetShader(VertexIndex), Results[Index].GetReference());
			auto& List = Lists[Index].emplace();
			List.EnqueueLambda([Shader = Results[Index], &Executed] {
				EXPECT_EQ(Shader->GetFrequency(), EShaderFrequency::Vertex);
				++Executed;
			});
			List.FinishRecording();
		});
	}
	Map = std::move(Replacement);
	EXPECT_TRUE(Previous.expired());
	Start.arrive_and_wait();
	for (auto& Worker : Workers) Worker.join();
	ASSERT_NE(Results.front().GetReference(), nullptr);
	for (const auto& Result : Results) EXPECT_EQ(Result.GetReference(), Results.front().GetReference());
	EXPECT_EQ(Map->GetShader(Types[0])->GetOrCreateRHIShader(), Results.front().GetReference());
	Results = {};
	Map.reset();
	EnqueueRenderCommand("ReplayDelayedShaderReferences", [&](FRHICommandListImmediate& Cmd) {
		for (auto& List : Lists) Cmd.QueueCommandList(std::move(*List));
		Cmd.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
	});
	FlushRenderingCommands();
	EXPECT_EQ(Executed.load(), Count);
}

namespace
{
	using namespace Durin;

	void CheckCellPicking(FRendererModule& Renderer, FSceneInterface* Scene, const FSceneViewInitOptions& View,
		FPrimitiveComponentId Id, bool bExpectedHit)
	{
		FHitProxyRenderRequest Request;
		Request.View = FSceneView(View);
		Request.View.SetViewRectangle(View.UnconstrainedViewRect);
		Request.Primitives.push_back({Id.Value, {1}});
		std::shared_ptr<const FHitProxyMap> Map;
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		do
		{
			EnqueueRenderCommand("PickCell", [&](FRHICommandListImmediate& Commands) {
				FGeometryQualificationFrame Frame(Commands);
				Map = Renderer.RenderHitProxies(Commands, Scene, Request);
			});
			FlushRenderingCommands();
			if (!Map) std::this_thread::sleep_for(std::chrono::milliseconds(10));
		} while (!Map && std::chrono::steady_clock::now() < Deadline);
		ASSERT_TRUE(Map);
		bool bHit = false;
		for (uint32 Y = 0; Y < View.UnconstrainedViewRect.Height && !bHit; ++Y)
			for (uint32 X = 0; X < View.UnconstrainedViewRect.Width && !bHit; ++X)
			{
				FHitProxyPixel Pixel;
				ASSERT_TRUE(Map->ReadPixel(X, Y, Pixel));
				bHit = Pixel.Id.Value == 1;
			}
		EXPECT_EQ(bHit, bExpectedHit);
		if (!bExpectedHit) return;

		// Cover only the middle of the view. Foreground wins over world, then priority and stable order.
		const auto AddOverlay = [&](uint32 Token, bool Foreground, int32 Priority) {
			FHitProxyOverlay Overlay{.Id = {Token}, .bForeground = Foreground, .Priority = Priority};
			constexpr float R = 0.25f;
			const std::array<FVector2f, 6> Corners{{{-R, -R}, {R, -R}, {R, R}, {-R, -R}, {R, R}, {-R, R}}};
			for (size_t I = 0; I < Corners.size(); ++I)
				Overlay.Vertices[I] = {{Corners[I].x, Corners[I].y, 1.f, 1.f}, float(Token)};
			Request.Overlays.push_back(Overlay);
		};
		AddOverlay(2, true, 10);
		AddOverlay(3, true, 10);
		AddOverlay(4, true, 1);
		AddOverlay(5, false, 100);
		std::shared_ptr<const FHitProxyMap> Combined;
		EnqueueRenderCommand("OverlayPicking", [&](FRHICommandListImmediate& Commands) {
			FGeometryQualificationFrame Frame(Commands);
			Combined = Renderer.RenderHitProxies(Commands, Scene, Request);
		});
		FlushRenderingCommands();
		ASSERT_TRUE(Combined);
		const auto& Rect = View.UnconstrainedViewRect;
		FHitProxyPixel Center;
		ASSERT_TRUE(Combined->ReadPixel(Rect.Width / 2, Rect.Height / 2, Center));
		EXPECT_EQ(Center.Id.Value, 3u);
		EXPECT_FLOAT_EQ(Center.Distance, 3.f);
		for (uint32 Y = 0; Y < Rect.Height; ++Y)
			for (uint32 X = 0; X < Rect.Width; ++X)
			{
				if (X >= Rect.Width / 3 && X < Rect.Width * 2 / 3) continue;
				FHitProxyPixel Before, After;
				ASSERT_TRUE(Map->ReadPixel(X, Y, Before) && Combined->ReadPixel(X, Y, After));
				ASSERT_EQ(Before.Id.Value, After.Id.Value);
			}
	}

	void CheckCellEnvironment(FRendererModule& Renderer, DWorld& World, FPrimitiveComponentId Id)
	{
		auto* Scene = World.GetRenderScene();
		auto* SkyActor = World.SpawnActor<ASkyLightActor>();
		ASSERT_TRUE(SkyActor);
		auto* Sky = SkyActor->GetSkyLightComponent();
		Sky->SetSource(ESkyLightSourceMode::CapturedSky, nullptr);
		Sky->SetRefreshPolicy(false, 1.f);
		Sky->Recapture();
		const auto Status = Sky->GetUpdateStatus();
		Scene->UpdateEnvironmentLighting();
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		do
		{
			EnqueueRenderCommand("CaptureCellEnvironment", [&](FRHICommandListImmediate& Commands) {
				FGeometryQualificationFrame Frame(Commands);
				Renderer.BeginFrame_RenderThread(Commands);
			});
			FlushRenderingCommands();
			if (Status->CompletedUpdates.load()) break;
			ASSERT_NE(Status->State.load(), ESkyLightUpdateState::Unsupported);
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		} while (std::chrono::steady_clock::now() < Deadline);
		ASSERT_GT(Status->CompletedUpdates.load(), 0u);
		EnqueueRenderCommand("CheckCapturedCell", [Scene, Id](FRHICommandListImmediate&) {
			const auto& Members = static_cast<FScene*>(Scene)->GetPrimitiveSceneInfos();
			const auto Found = std::ranges::find(Members, Id, &FPrimitiveSceneInfo::GetId);
			ASSERT_NE(Found, Members.end());
			EXPECT_TRUE((*Found)->IsVisible());
		});
		FlushRenderingCommands();
	}
}

TEST(FInstancedLevelTests, ReopensSandboxInstancesAndDrawsFromAuthoredCameras)
{
	using namespace Durin;
	using namespace Durin::Tests;
	Testing::FScopedMountRegistryFixture OriginalMounts;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	auto Mounts = FMountPaths::GetRegisteredMountPoints();
	std::erase_if(Mounts, [](const auto& Mount) { return Mount.VirtualRoot == "/Game/"; });
	Mounts.push_back({.VirtualRoot = "/Game/", .Owner = EMountOwner::ActiveProject,
		.Root = std::filesystem::path(FPaths::RootDir()) / "Sandbox", .ContentPath = "Content",
		.bAutoScan = true, .Dependencies = {"/Engine/"}});
	Testing::FScopedMountRegistryFixture Sandbox(Mounts);
	ASSERT_TRUE(Sandbox.IsValid()) << Sandbox.GetError();
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	FModuleManager::Get().LoadModuleChecked("MeshBuilder");
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	FModuleManager::Get().LoadModuleChecked("RenderCore");
	Durin::Testing::FScopedRenderingEnvironment Rendering;
	auto& Renderer = Rendering.GetRenderer();
	Durin::Testing::FEngineTestEnvironment EngineEnv;
	ASSERT_TRUE(EngineEnv.InitForRendering(Renderer));
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/Game/Levels/GPUInstanceCulling64", Path));
	std::optional<UnifiedError::FError> Error;
	const auto AssetPath = Testing::MakePackageLeafAssetObjectPathForTests(Path);
	auto* Source = LoadObject<DWorld>(AssetPath, &Error);
	ASSERT_TRUE(Source) << (Error ? Error->ToString() : "");
	TStrongObjectPtr<DWorld> World(NewObject<DWorld>());
	ASSERT_TRUE(World->InitWorld({.Renderer = &Renderer}));
	FCellSceneCleanup Cleanup{World.Get()};
	auto* Cell = NewObject<DWorldPartitionCell>(World.Get());
	ASSERT_TRUE(Cell->SetWorldAsset(TSoftObjectPtr<DWorld>(AssetPath)));
	Cell->PlayCellSource = Source;
	ASSERT_TRUE(World->AddStreamingLevel(Cell));
	Cell->SetShouldBeLoaded(true);
	Cell->SetShouldBeVisible(false);
	for (int Step = 0; Step < 8 && !Cell->IsLevelLoaded(); ++Step) World->UpdateLevelStreaming();
	auto* Level = Cell->GetLoadedLevel();
	ASSERT_TRUE(Level);
	auto* Boxes = Level->FindActorByName("Boxes");
	ASSERT_TRUE(Boxes);
	ASSERT_EQ(Boxes->GetComponents().size(), 1u);
	auto* ISM = Boxes->FindComponentByClass<DInstancedStaticMeshComponent>();
	ASSERT_TRUE(ISM);
	auto* Mesh = ISM->GetStaticMesh();
	ASSERT_TRUE(Mesh);
	Mesh->RequestRenderDataAndResources();
	Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Mesh);
	Mesh->RequestRenderDataAndResources();
	FlushRenderingCommands();
	Cleanup.Mesh = Mesh;
	const auto Instances = ISM->ExportRenderInstances();
	ASSERT_EQ(Instances.size(), 64u);
	for (uint32 I = 0; I < Instances.size(); ++I)
	{
		SCOPED_TRACE(I);
		FStaticMeshRenderInstance Expected{.Id = I + 1};
		Expected.LocalToPrimitive = Math::ScaleMatrix(FVector3(0.4 / 1.5));
		Expected.LocalToPrimitive[3] = FVector4(0, (I % 2 ? -7.0 : 7.0) + 0.6 * ((I / 2) % 4), 0.6 * (I / 8) - 2.1, 1);
		Expected.CustomData.Values[0] = float(I + 1) / 64;
		EXPECT_EQ(Instances[I], Expected);
	}
	auto* Scene = World->GetRenderScene();
	ASSERT_TRUE(Scene);
	const auto CameraView = [&](const char* Name, FSceneViewInitOptions& View) {
		const auto* Actor = Cast<ACameraActor>(Level->FindActorByName(Name));
		ASSERT_TRUE(Actor);
		const auto* Camera = Actor->GetCameraComponent();
		View.UnconstrainedViewRect.Width = 320;
		View.UnconstrainedViewRect.Height = 180;
		View.ViewLocation = Camera->GetWorldLocation();
		View.ViewMatrix = Camera->GetViewMatrix();
		View.ProjectionMatrix = Camera->GetProjectionMatrix(320.f / 180.f);
	};
	const auto Capture = [&](const char* Name, FByteBuffer& Pixels) {
		SCOPED_TRACE(Name);
		FSceneViewInitOptions View;
		ASSERT_NO_FATAL_FAILURE(CameraView(Name, View));
		const auto Desc = FRHITextureCreateDesc::Create2D("AuthoredInstances", 320, 180, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View, Desc, &Pixels), ERenderViewResult::Success);
		ASSERT_EQ(Pixels.size(), 320u * 180u * 4u);
	};
	// Publish before association completes. Restoring actor intent cannot reveal a hidden cell.
	const auto NormalBudget = World->LevelStreamingActorsUpdateTimeLimit;
	World->LevelStreamingActorsUpdateTimeLimit = 1.e-6;
	Cell->SetShouldBeVisible(true);
	for (size_t Step = 0; Step <= Level->GetActors().size() && !ISM->HasSceneProxy(); ++Step)
		World->UpdateLevelStreaming();
	ASSERT_TRUE(ISM->HasSceneProxy());
	ASSERT_FALSE(Level->IsVisible());
	Boxes->SetActorHiddenInGame(true);
	World->SendAllEndOfFrameUpdates();
	FByteBuffer BothHidden, LevelHidden, Visible, Away, Hidden, HiddenAway;
	ASSERT_NO_FATAL_FAILURE(Capture("AllVisible", BothHidden));
	Boxes->SetActorHiddenInGame(false);
	World->SendAllEndOfFrameUpdates();
	ASSERT_NO_FATAL_FAILURE(Capture("AllVisible", LevelHidden));
	EXPECT_EQ(LevelHidden, BothHidden);
	FSceneViewInitOptions PickingView;
	ASSERT_NO_FATAL_FAILURE(CameraView("AllVisible", PickingView));
	ASSERT_NO_FATAL_FAILURE(CheckCellPicking(Renderer, Scene, PickingView, ISM->GetPrimitiveComponentId(), false));
	World->LevelStreamingActorsUpdateTimeLimit = NormalBudget;
	for (int Step = 0; Step < 8 && !Cell->IsLevelVisible(); ++Step) World->UpdateLevelStreaming();
	ASSERT_TRUE(Cell->IsLevelVisible());
	// Picking must publish the level-only change before the next main view.
	ASSERT_NO_FATAL_FAILURE(CheckCellPicking(Renderer, Scene, PickingView, ISM->GetPrimitiveComponentId(), true));
	ASSERT_NO_FATAL_FAILURE(Capture("AllVisible", Visible));
	ASSERT_NO_FATAL_FAILURE(Capture("AllCulled", Away));
	Boxes->SetActorHiddenInGame(true);
	World->SendAllEndOfFrameUpdates();
	ASSERT_NO_FATAL_FAILURE(Capture("AllVisible", Hidden));
	ASSERT_NO_FATAL_FAILURE(Capture("AllCulled", HiddenAway));
	EXPECT_NE(Visible, Hidden);
	EXPECT_EQ(Away, HiddenAway);

	EXPECT_EQ(LevelHidden, Hidden);
	Boxes->SetActorHiddenInGame(false);
	World->SendAllEndOfFrameUpdates();

	// Replace a published proxy and its unpublished successor before the next view.
	const auto Origin = ISM->GetWorldLocation();
	ISM->RecreateRenderState();
	ISM->RecreateRenderState();
	ISM->SetWorldLocation(Origin + FVector3(0, 0, 10000));
	FByteBuffer Moved, Returned;
	ASSERT_NO_FATAL_FAILURE(Capture("AllVisible", Moved));
	EXPECT_EQ(Moved, Hidden);
	ISM->SetWorldLocation(Origin);
	ASSERT_NO_FATAL_FAILURE(Capture("AllVisible", Returned));
	EXPECT_NE(Returned, Moved);

	// Re-associate without a main view. The environment update is the only publisher.
	World->LevelStreamingUnregisterComponentsTimeLimit = 0;
	Cell->SetShouldBeVisible(false);
	World->UpdateLevelStreaming();
	ASSERT_FALSE(Level->GetWorld());
	Cell->SetShouldBeVisible(true);
	for (int Step = 0; Step < 8 && !Cell->IsLevelVisible(); ++Step) World->UpdateLevelStreaming();
	ASSERT_TRUE(Cell->IsLevelVisible() && ISM->HasSceneProxy());
	ASSERT_NO_FATAL_FAILURE(CheckCellEnvironment(Renderer, *World, ISM->GetPrimitiveComponentId()));
}
