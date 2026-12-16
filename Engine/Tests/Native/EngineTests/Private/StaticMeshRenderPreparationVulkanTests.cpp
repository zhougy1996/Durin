#include "RenderTracing.h"
#include <iomanip>
#include "NativeTaskScheduler.h"
#include "NativeRHITestTiming.h"
#include "../../MaterialTestCompilation.h"
#include "PreDisplayReadbackTestSupport.h"
#include "RHITransition.h"
#include "ShaderCore.h"
#include "Tasks/TaskScheduler.h"
#include "Tasks/Task.h"
#include "GBufferGraphOutput.h"
#include "RDG/RDGTextureTransfer.h"
#include "GBufferReadbackTestSupport.h"
#include "GeometryDepthCaptureTestSupport.h"
#include "TextureCopyReadbackTestSupport.h"
#include "MaterialRenderProxyUpdateTestSupport.h"
#include "DObject/Package.h"
#include "Hash/XxHash.h"
#include "Threading/ThreadEvent.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionScene.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionCustomData.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "ComponentPSOPrecacheTestSupport.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "StaticMeshRenderPreparationTestSupport.h"
#include "StaticMeshTestAccess.h"
#include "PSOPrecache.h"
#include "PSOPrecacheComponent.h"
#include "RenderPipelineCreation.h"
#include "RenderResourceCreation.h"
#include "Renderers/MeshVertexFactory.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/InstanceCulling.h"
#include "MeshReadbackTestSupport.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Resources/RendererResourceCoordinator.h"
#include "Renderers/MaterialPSOPrecacheCollector.h"
#include "Resources/RendererResourceCoordinator.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialProgramCompiler.h"

#include "GeometrySubmissionTestSupport.h"
#include "QualificationViewPreparation.h"
#include "Texture/Texture2D.h"
#include "Texture/TextureCube.h"
#include "PBRLighting.h"
#include "GBufferContract.h"
#include "Actors/SkyLightActor.h"
#include "Components/SkyLightComponent.h"
#include <glm/gtc/packing.hpp>
#include "Asset/AssetCompilingManager.h"
#include "LightSceneTestSupport.h"
#include "Renderers/MeshPipelineDescription.h"
#include "Renderers/RendererProfilingSamples.h"
#include "ShaderBuild/ShaderPaths.h"
#include "Shader/IShaderBuildModule.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "Misc/FileHelper.h"
#include "Renderers/SceneVisibility.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "Renderers/DirectionalShadowView.h"
#include "Renderers/DirectionalShadowRenderer.h"
#include "SceneView.h"
#include "Asset/PackageSerialization.h"
#include "VulkanEngineTestSupport.h"
#include "Asset/CookedMeshLoadManager.h"
#include "Asset/CookedMeshLoadManagerPrivate.h"
#include "StaticMesh/StaticMeshLoadUpdate.h"
#include "Asset/Load.h"
#include "Asset/AssetCook.h"
#include "Components/StaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Actors/CameraActor.h"
#include "Components/CameraComponent.h"
#include "Components/SplineMeshComponent.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "DObject/Class.h"
#include "DObject/ObjectLifecycle.h"
#include "DynamicRHI.h"
#include "EngineTestSupport.h"
#include "Rendering/SplineMeshSceneProxy.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "Rendering/InstancedStaticMeshSceneProxy.h"
#include "Rendering/MeshBatch.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Rendering/MeshGeometryRecord.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialRenderProxy.h"
#include "Math/Operations.h"
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"
#include "NativeTestSupport.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "RendererModule.h"
#include "../../SceneViewWarmup.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Renderers/SceneViewPreparation.h"
#include "RDG/RDG.h"
#include "Renderers/DirectionalShadowRendering.h"
#include "SceneTestAccess.h"
#include "SceneInfo.h"
#include "GPUScene.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshBuild.h"
#include "StaticMesh/StaticMeshResources.h"

#include <barrier>
#include <gtest/gtest.h>
#include <vulkan/vulkan.hpp>
#include "VulkanRHIPrivate.h"

#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"

namespace
{
	using namespace Durin::Tests::Preparation;

	auto FinishTestAssetCompilation(auto& Asset) -> void
	{
		Durin::Testing::FScopedTestPhase Phase("AssetCompilationWait");
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(Asset);
	}

	auto RefreshTestAssetRegistry()
	{
		Durin::Testing::FScopedTestPhase Phase("AssetRegistryRefresh");
		return Durin::RefreshAssetRegistry();
	}

	struct FScopedMeshDrawRecordingPolicy
	{
		std::string Previous;
		explicit FScopedMeshDrawRecordingPolicy(const char* Value)
		{
			if (const char* Existing = std::getenv("DURIN_MESH_DRAW_RECORDING")) Previous = Existing;
			Set(Value);
		}
		~FScopedMeshDrawRecordingPolicy() { Set(Previous.c_str()); }
		static auto Set(const char* Value) -> void
		{
#if defined(_WIN32)
			_putenv_s("DURIN_MESH_DRAW_RECORDING", Value);
#else
			if (*Value) setenv("DURIN_MESH_DRAW_RECORDING", Value, 1);
			else unsetenv("DURIN_MESH_DRAW_RECORDING");
#endif
		}
	};

	auto MakeMultiLODRenderData()
		-> std::unique_ptr<Durin::FStaticMeshRenderData>
	{
		Durin::Testing::FScopedTestPhase Phase("MeshPreparation");
		auto Result = std::make_unique<Durin::FStaticMeshRenderData>();
		Result->MaterialSlots.resize(1);
		Result->LODResources.resize(3);
		const std::array<std::vector<Durin::FVector3f>, 3> Positions{{
			{{5.0f, -1.0f, -1.0f}, {5.0f, 1.0f, -1.0f},
			 {5.0f, 1.0f, 1.0f}, {5.0f, -1.0f, 1.0f},
			 {5.0f, 0.0f, 0.0f}},
			{{5.0f, -1.0f, -1.0f}, {5.0f, 1.0f, -1.0f},
			 {5.0f, 1.0f, 1.0f}, {5.0f, -1.0f, 1.0f}},
			{{5.0f, -1.0f, -1.0f}, {5.0f, 1.0f, -1.0f},
			 {5.0f, 0.0f, 1.0f}}}};
		const std::array<std::vector<uint32>, 3> Indices{{
			{0, 1, 4, 1, 2, 4, 2, 3, 4, 3, 0, 4},
			{0, 1, 2, 0, 2, 3},
			{0, 1, 2}}};
		const std::array<float, 3> ScreenSizes{0.5f, 0.25f, 0.0f};
		for (size_t LODIndex = 0; LODIndex < Result->LODResources.size();
			 ++LODIndex)
		{
			auto& LOD = Result->LODResources[LODIndex];
			LOD.VertexBuffers.PositionVertexBuffer.Init(Positions[LODIndex]);
			LOD.VertexBuffers.StaticMeshVertexBuffer.TangentsVertexBuffer.Init(
				std::vector<Durin::FVector3f>(
					Positions[LODIndex].size(), {1.0f, 0.0f, 0.0f}),
				std::vector<Durin::FVector4f>(
					Positions[LODIndex].size(), {0.0f, 1.0f, 0.0f, 1.0f}));
			std::array<
				std::vector<Durin::FVector2f>,
				Durin::MaxStaticMeshUVChannels> TexCoords;
			for (auto& Channel : TexCoords)
			{
				Channel.resize(Positions[LODIndex].size());
			}
			LOD.VertexBuffers.StaticMeshVertexBuffer.TexCoordVertexBuffer.Init(
				std::move(TexCoords),
				static_cast<uint32>(Positions[LODIndex].size()), 1);
			LOD.VertexBuffers.ColorVertexBuffer.Init(
				std::vector<Durin::FVector4f>(
					Positions[LODIndex].size(), Durin::FVector4f(1.0f)),
				static_cast<uint32>(Positions[LODIndex].size()));
			LOD.IndexBuffer.Init(Indices[LODIndex]);
			LOD.Sections.push_back({
				.Name = std::format("LOD{}", LODIndex),
				.FirstIndex = 0,
				.IndexCount = static_cast<uint32>(Indices[LODIndex].size()),
				.MinVertexIndex = 0,
				.MaxVertexIndex = static_cast<uint32>(
					Positions[LODIndex].size() - 1),
				.MaterialSlotIndex = 0,
				.LocalBounds = Durin::FBox(
					{5.0, -1.0, -1.0}, {5.0, 1.0, 1.0})});
			LOD.ScreenSize = ScreenSizes[LODIndex];
			LOD.NumTexCoords = 1;
			LOD.bHasColorVertexData = true;
		}
		Result->LODVertexFactories.resize(3);
		Result->RecalculateBounds();
		return Result;
	}

	struct FPreparationSummary
	{
		size_t Opaque = 0;
		size_t Masked = 0;
		size_t Translucent = 0;
		Durin::ERHIFrontFace MirroredFrontFace = Durin::ERHIFrontFace::Clockwise;
		bool bTranslucentDepthWrite = true;
		bool bTranslucentBlend = false;
		double FirstViewDistance = 0.0;
		double SecondViewDistance = 0.0;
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

TEST(FStaticMeshRenderPreparationVulkanTests,
	BlockingMeshCpuResidencyDoesNotInitializeGpuResources)
{
	if (!Durin::GIsGameThreadIdInitialized)
	{
		Durin::GGameThreadId = Durin::FPlatformLTS::GetCurrentThreadId();
		Durin::GIsGameThreadIdInitialized = true;
	}
	InitializeDObjectSystem();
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
	Durin::Testing::InitializeTestRHI(Durin::Tests::GetVulkanEngineTestInitializationContext());
	ASSERT_NE(Durin::GDynamicRHI, nullptr);
	Durin::InitRenderingThread();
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
	Durin::ShutdownRenderingThread();
	Durin::Testing::ExitTestRHI();
}

TEST(FStaticMeshRenderPreparationVulkanTests,
	CookedComponentProxyConvergesFromCpuReadyGpuQueuedWithoutMutation)
{
	std::optional<Durin::UnifiedError::FError> LoadedError;
	if (!Durin::GIsGameThreadIdInitialized)
	{
		Durin::GGameThreadId = Durin::FPlatformLTS::GetCurrentThreadId();
		Durin::GIsGameThreadIdInitialized = true;
	}
	InitializeDObjectSystem();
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
	ASSERT_TRUE(Durin::InitializeAssetRuntime());
	Durin::FPackagePath AuthoredPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate(
		"/CookedStaticMeshRenderPreparation/Mesh", AuthoredPath));
	// This fixture cooks only mesh bulk data. Keep its explicit surface alive across the mount change.
	Durin::FModuleManager::Get().LoadModule("RenderCore");
	Durin::TStrongObjectPtr<Durin::DMaterial> Surface(Durin::NewObject<Durin::DMaterial>());
	constexpr auto Level = Durin::ERHIFeatureLevel::ES3_1;
	Surface->CacheResourceShadersForRendering(Level, Durin::EMaterialShaderPrecompileMode::Synchronous);
	ASSERT_TRUE(Surface->GetGameThreadShaderMap(Level)) << Durin::FormatMaterialProgramDiagnostics(Surface->GetMaterialCompileDiagnostics());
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
	ASSERT_TRUE(CookContext.AddPackage("/Game/CookedMesh", (*AuthoredMesh).GetPackage())) << Error;
	ASSERT_TRUE(Durin::PublishCookContext(CookContext, CookRoot)) << Error;
	ASSERT_TRUE(Durin::UnloadPackage(
		AuthoredPath,
		Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
	Durin::ShutdownAssetRuntime();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);

	const std::array CookedMounts{
		Durin::FMountPoint{
			.VirtualRoot = "/Game/",
			.Owner = Durin::EMountOwner::Test,
			.Root = CookRoot / "Game",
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
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/Game/CookedMesh", CookedPath));
	Durin::DStaticMesh* CookedMesh = nullptr;
	const auto Loaded =
		Durin::LoadObject<Durin::DStaticMesh>(Durin::Testing::MakeTopLevelAssetObjectPathForTests(
			CookedPath, AuthoredPath.GetPackageName()), nullptr, &LoadedError);
		CookedMesh = Loaded;
	ASSERT_TRUE(Loaded) << (LoadedError ? LoadedError->ToString() : "");
	ASSERT_NE(CookedMesh, nullptr);
	ASSERT_EQ(CookedMesh->GetRenderData(), nullptr);
	ASSERT_TRUE(Durin::InitializeCookedMeshLoadManager());

	ASSERT_EQ(Durin::GDynamicRHI, nullptr);
	Durin::FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::InitializeTestRHI(Durin::Tests::GetVulkanEngineTestInitializationContext());
	ASSERT_NE(Durin::GDynamicRHI, nullptr);
	Durin::InitRenderingThread();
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
	EXPECT_EQ(Component->CreateSceneProxy(), nullptr);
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
	auto QueuedProxy = Component->CreateSceneProxy();
	ASSERT_NE(QueuedProxy, nullptr);

	Durin::FSceneTestOwner SceneOwner;

	Durin::FScene& Scene = *SceneOwner;
	const Durin::FPrimitiveComponentId PrimitiveId(211);
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene,
		PrimitiveId, std::move(QueuedProxy), Durin::FMatrix(1.0));
	RenderThreadBlocker.Release();
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	EXPECT_TRUE(CookedMesh->RequestRenderDataAndResources());
	EXPECT_NE(CookedMesh->GetRenderData(), nullptr);
	EXPECT_EQ(CookedMesh->GetRenderResourceStatus().Readiness, Durin::EStaticMeshRenderResourceReadiness::Ready);
	EXPECT_TRUE(CookedMesh->GetRenderResourceStatus().IsReady());

	Durin::EnqueueRenderCommand("CapturePreparedStaticMeshView",
		[&Scene](Durin::FRHICommandListImmediate& CommandList) {
			const Durin::FPreparedStaticMeshView Prepared =
				Durin::PrepareStaticMeshView_RenderThread(
					CommandList, Scene.GetPrimitiveSceneInfos(),
					Durin::FSceneView{}, Durin::ERasterMode::Solid);
			ASSERT_EQ(Prepared.Primitives.size(), 1u);
			// MakeRenderData supplies four sections on the single cooked primitive.
			EXPECT_EQ(Prepared.GetNumSections(), 4u);
			EXPECT_EQ(Prepared.RejectedPrimitives, 0u);
		});
	Durin::FlushRenderingCommands();
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, PrimitiveId);
	Durin::FlushRenderingCommands();

	Component->UnregisterComponent();
	Component->SetStaticMesh(nullptr);
	Durin::MarkAsGarbage(Component);
	Durin::ShutdownCookedMeshLoadManager();
	ASSERT_TRUE(Durin::UnloadPackage(CookedPath));
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	Durin::FlushRenderingCommands();
	SceneOwner.Reset();
	Durin::FlushRenderingCommands();
	Durin::ShutdownRenderingThread();
	Durin::Testing::ExitTestRHI();
	Durin::ShutdownAssetRuntime();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	Durin::Testing::RemoveTestWorkDirectory(Root);
	Durin::InitializeAssetRuntime();
}

TEST(FStaticMeshRenderPreparationVulkanTests, ClassifiesResolvedSectionsAndRecomputesPerViewFacts)
{
	if (!Durin::GIsGameThreadIdInitialized)
	{
		Durin::GGameThreadId = Durin::FPlatformLTS::GetCurrentThreadId();
		Durin::GIsGameThreadIdInitialized = true;
	}
	struct FScopedScheduler
	{
		bool bOwned = false;
		~FScopedScheduler() { if (bOwned) Durin::ShutdownTaskScheduler(); }
	} Scheduler;
	if (!Durin::IsTaskSchedulerRunning())
	{
		ASSERT_TRUE(Durin::InitializeTaskScheduler(2));
		Scheduler.bOwned = true;
	}
	ASSERT_TRUE(Durin::FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::InitializeAssetRuntime());
	ASSERT_EQ(Durin::GDynamicRHI, nullptr);
	Durin::FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::InitializeTestRHI(Durin::Tests::GetVulkanEngineTestInitializationContext());
	ASSERT_NE(Durin::GDynamicRHI, nullptr);
	Durin::InitRenderingThread();

	auto RenderData = MakeRenderData();
	auto MultiLODRenderData = MakeMultiLODRenderData();
	auto Opaque = MakeMaterial(Durin::EMaterialBlendMode::Opaque);
	auto OpaqueTwoSided = MakeMaterial(
		Durin::EMaterialBlendMode::Opaque, true);
	auto Masked = MakeMaterial(Durin::EMaterialBlendMode::Masked, true);
	auto Translucent = MakeMaterial(Durin::EMaterialBlendMode::Translucent);
	Durin::FSceneTestOwner SceneOwner;
	Durin::FScene& Scene = *SceneOwner;
	auto Summary = std::make_shared<FPreparationSummary>();
	Durin::EnqueueRenderCommand("InitializePreparedStaticMeshResources",
		[&](Durin::FRHICommandListImmediate& CommandList) {
			ASSERT_TRUE(RenderData->InitResources(CommandList));
			ASSERT_TRUE(MultiLODRenderData->InitResources(CommandList));
			ASSERT_TRUE(RenderData->IsReadyForRendering());
			auto Gapped = MakeRenderData();
			auto& Sections = Gapped->LODResources[0].Sections;
			Sections.erase(Sections.begin() + 1);
			ASSERT_TRUE(Gapped->InitResources(CommandList));
			EXPECT_FALSE(Gapped->LODResources[0].ShadowGeometryRecord);
			Gapped->ReleaseResources();
			const auto PublishedId = RenderData->LODResources[0].GeometryRecord->GetRecordId();
			ASSERT_TRUE(RenderData->InitResources(CommandList));
			EXPECT_EQ(RenderData->LODResources[0].GeometryRecord->GetRecordId(), PublishedId);
			EXPECT_TRUE(std::ranges::all_of(
				MultiLODRenderData->LODResources,
				[](const Durin::FStaticMeshLODResources& LOD) {
					return LOD.IsReadyForRendering();
				}));
			auto& PublishedSection = RenderData->LODResources[0].Sections[0];
			const uint32 PublishedIndexCount = PublishedSection.IndexCount;
			PublishedSection.IndexCount = 1;
			EXPECT_TRUE(RenderData->IsReadyForRendering())
				<< "readiness must use initialization-time geometry validation";
			PublishedSection.IndexCount = PublishedIndexCount;
		}
	);
	Durin::FlushRenderingCommands();
	Durin::EnqueueRenderCommand("CapturePreparedStaticMeshView",
		[&](Durin::FRHICommandListImmediate& Commands) {
			using namespace Durin;
			FMeshCollectionContext Context;
			Context.PrimitiveId = FPrimitiveComponentId(700);
			Context.WorldBounds = RenderData->LocalBounds;
			Context.ProjectionStatus = EMeshCollectionProjectionStatus::Valid;
			FStaticMeshSceneProxy StaticProxy(RenderData.get(), {Opaque, Masked, Translucent, Opaque});
			FMeshBatchCollector Before(EMeshCollectionPurpose::Receiver);
			StaticProxy.CollectMeshBatches(Context, Before);
			ASSERT_EQ(Before.GetBatches().size(), 1u);
			const auto& Original = Before.GetBatches().front();
			ASSERT_TRUE(Original.GeometryRecord);
			EXPECT_NE(Original.GeometryRecord->GetRecordId(), 0u);
			EXPECT_EQ(Original.GeometryRecord, RenderData->LODResources[0].GeometryRecord);
			FMeshBatchCollector Repeated(EMeshCollectionPurpose::Receiver);
			StaticProxy.CollectMeshBatches(Context, Repeated);
			ASSERT_EQ(Repeated.GetBatches().size(), 1u);
			EXPECT_EQ(Original.GeometryRecord, Repeated.GetBatches()[0].GeometryRecord);
			EXPECT_EQ(Original.Binding, Repeated.GetBatches()[0].Binding);
			ASSERT_EQ(Original.GetNumElements(), 4u);
			EXPECT_TRUE(Original.Elements.empty());
			EXPECT_EQ(&Original.GetElement(1).Draw, &Original.GeometryRecord->GetElements()[1].Draw);
			EXPECT_EQ(Original.GetElement(1).Draw.FirstElement, 3u);
			EXPECT_EQ(Original.GetElement(1).MaterialRenderProxy->GetMaterialNoFallback(FSceneInterface::GetDefaultFeatureLevel())->GetBlendMode(), EMaterialBlendMode::Masked);
			StaticProxy.UpdateMaterialBinding_RenderThread({0, Translucent});
			FMeshBatchCollector After(EMeshCollectionPurpose::Receiver);
			StaticProxy.CollectMeshBatches(Context, After);
			ASSERT_EQ(After.GetBatches().size(), 1u);
			EXPECT_EQ(Original.GeometryRecord, After.GetBatches()[0].GeometryRecord);
			EXPECT_EQ(Original.Binding, After.GetBatches()[0].Binding);
			EXPECT_EQ(After.GetBatches()[0].GetElement(0).MaterialRenderProxy->GetMaterialNoFallback(FSceneInterface::GetDefaultFeatureLevel())->GetBlendMode(), EMaterialBlendMode::Translucent);
			EXPECT_EQ(Original.GetElement(0).MaterialRenderProxy->GetMaterialNoFallback(FSceneInterface::GetDefaultFeatureLevel())->GetBlendMode(), EMaterialBlendMode::Opaque);
			FSplineMeshRenderDynamicData Dynamic{.LocalBounds = Context.WorldBounds};
			FSplineMeshSceneProxy SplineProxy(RenderData.get(), {Opaque, Masked, Translucent, Opaque}, Dynamic);
			SplineProxy.CreateRenderThreadResources(Commands);
			FMeshBatchCollector SplineBefore(EMeshCollectionPurpose::Receiver);
			SplineProxy.CollectMeshBatches(Context, SplineBefore);
			ASSERT_EQ(SplineBefore.GetBatches().size(), 1u);
			const auto OldBinding = std::dynamic_pointer_cast<const FSplineMeshBatchBinding>(SplineBefore.GetBatches()[0].Binding);
			ASSERT_TRUE(OldBinding);
			ASSERT_TRUE(OldBinding->UniformBuffer);
			const auto* SplineRHI = OldBinding->UniformBuffer->GetRHI();
			ASSERT_TRUE(SplineRHI);
			const auto BeforeData = OldBinding->UniformBuffer->GetData();
			const FByteBuffer OriginalData(BeforeData.begin(), BeforeData.end());
			FMeshBatchCollector SplineRepeated(EMeshCollectionPurpose::Receiver);
			SplineProxy.CollectMeshBatches(Context, SplineRepeated);
			ASSERT_EQ(SplineRepeated.GetBatches().size(), 1u);
			EXPECT_EQ(OldBinding, SplineRepeated.GetBatches()[0].Binding);
			Dynamic.Params.EndPosition = {12.0, 34.0, 56.0};
			ASSERT_TRUE(SplineProxy.UpdateDynamicData_RenderThread(Commands, Dynamic));
			FMeshBatchCollector SplineAfter(EMeshCollectionPurpose::Shadow);
			Context.Purpose = EMeshCollectionPurpose::Shadow;
			SplineProxy.CollectMeshBatches(Context, SplineAfter);
			ASSERT_EQ(SplineAfter.GetBatches().size(), 1u);
			EXPECT_EQ(Original.GeometryRecord->GetGeometryId(), SplineAfter.GetBatches()[0].GeometryRecord->GetGeometryId());
			EXPECT_EQ(Original.GeometryRecord->GetElements().data(), SplineAfter.GetBatches()[0].GeometryRecord->GetElements().data());
			const auto NewBinding = std::dynamic_pointer_cast<const FSplineMeshBatchBinding>(SplineAfter.GetBatches()[0].Binding);
			ASSERT_TRUE(NewBinding);
			EXPECT_EQ(OldBinding->DynamicData.Params.EndPosition, FSplineMeshParams{}.EndPosition);
			EXPECT_EQ(NewBinding->DynamicData.Params.EndPosition, Dynamic.Params.EndPosition);
			EXPECT_NE(OldBinding.get(), NewBinding.get());
			ASSERT_EQ(NewBinding->UniformBuffer, OldBinding->UniformBuffer);
			EXPECT_EQ(NewBinding->UniformBuffer->GetRHI(), SplineRHI);
			EXPECT_FALSE(std::ranges::equal(OriginalData, NewBinding->UniformBuffer->GetData()));
			auto InvalidDynamic = Dynamic;
			InvalidDynamic.LocalBounds = {};
			EXPECT_FALSE(SplineProxy.UpdateDynamicData_RenderThread(Commands, InvalidDynamic));
			FMeshBatchCollector SplineRejectedUpdate(EMeshCollectionPurpose::Shadow);
			SplineProxy.CollectMeshBatches(Context, SplineRejectedUpdate);
			ASSERT_EQ(SplineRejectedUpdate.GetBatches().size(), 1u);
			EXPECT_EQ(NewBinding, SplineRejectedUpdate.GetBatches()[0].Binding);
			Context.WorldBounds = FBox{};
			FMeshBatchCollector Invalid(EMeshCollectionPurpose::Receiver);
			StaticProxy.CollectMeshBatches(Context, Invalid);
			EXPECT_TRUE(Invalid.GetBatches().empty());
			EXPECT_EQ(Invalid.GetOutcomeCount(EGeometrySubmissionOutcome::InvalidSubmission), 1u);
			FStaticMeshSceneProxy Unavailable(nullptr, {});
			FMeshBatchCollector Missing(EMeshCollectionPurpose::Receiver);
			Unavailable.CollectMeshBatches(Context, Missing);
			EXPECT_EQ(Missing.GetOutcomeCount(EGeometrySubmissionOutcome::ResourceFailure), 1u);
		});
	Durin::FlushRenderingCommands();
	Durin::FRendererModule SceneFactory;
	Durin::FScenePtr SplineSceneOwner = SceneFactory.CreateScene();
	auto& SplineScene = static_cast<Durin::FScene&>(*SplineSceneOwner);
	Durin::FSplineMeshRenderDynamicData SplineDynamic{
		.Params = {},
		.LocalBounds = Durin::FBox({-2.0, -2.0, -1.0}, {120.0, 40.0, 20.0})};
	SplineDynamic.Params.EndPosition = {100.0, 30.0, 10.0};
	SplineDynamic.Params.EndTangent = {80.0, 0.0, 10.0};
	SplineDynamic.Params.SourceForwardMin = -1.0;
	SplineDynamic.Params.SourceForwardMax = 1.0;
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(SplineScene, Durin::FPrimitiveComponentId(72),
		std::make_unique<Durin::FSplineMeshSceneProxy>(RenderData.get(),
			std::vector<Durin::FMaterialRenderProxyRef>{Opaque, Masked, Translucent, Opaque}, SplineDynamic), Durin::FMatrix(1.0));
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(SplineScene);
	Durin::EnqueueRenderCommand("CapturePreparedStaticMeshView",
		[&SplineScene](Durin::FRHICommandListImmediate& CommandList) {
			const Durin::FPreparedStaticMeshView Prepared =
				Durin::PrepareStaticMeshView_RenderThread(CommandList, SplineScene.GetPrimitiveSceneInfos(),
					Durin::FSceneView{}, Durin::ERasterMode::Solid);
			ASSERT_EQ(Prepared.Primitives.size(), 1u);
			EXPECT_EQ(Prepared.Primitives[0].VertexDomain,
				Durin::EVertexDeformationDomain::Spline);
			EXPECT_EQ(std::dynamic_pointer_cast<const Durin::FSplineMeshBatchBinding>(Prepared.Primitives[0].CollectedBinding)->DynamicData.Params.EndPosition, Durin::FVector3(100.0, 30.0, 10.0));
			ASSERT_FALSE(Prepared.Opaque.empty());
			EXPECT_EQ(Prepared.Opaque[0].Command->PipelineKey.VertexDomain,
				Durin::EVertexDeformationDomain::Spline);
		});
	Durin::FlushRenderingCommands();
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(SplineScene, Durin::FPrimitiveComponentId(72),
		std::make_unique<Durin::FStaticMeshSceneProxy>(RenderData.get(),
			std::vector<Durin::FMaterialRenderProxyRef>{Opaque, Opaque, Opaque, Opaque}), Durin::FMatrix(1.0));
	Durin::EnqueueRenderCommand("CapturePreparedStaticMeshView",
		[&](Durin::FRHICommandListImmediate& CommandList) {
			using namespace Durin;
			SplineScene.UpdateAllPrimitiveSceneInfos();
			const auto& Infos = SplineScene.GetPrimitiveSceneInfos();
			ASSERT_EQ(Infos.size(), 1u);
			const auto& List = Infos.front()->GetStaticMeshes();
			ASSERT_TRUE(List);
			ASSERT_EQ(List->Meshes.size(), 5u);
			EXPECT_FALSE(List->Meshes[0].bUseForMaterial);
			EXPECT_TRUE(List->Meshes[0].CastShadow);
			for (uint32 Section = 0; Section < 4; ++Section)
			{
				const auto& Mesh = List->Meshes[Section + 1];
				EXPECT_EQ(Mesh.SegmentIndex, Section);
				EXPECT_EQ(Mesh.GetNumElements(), 1u);
				EXPECT_TRUE(Mesh.bUseForMaterial);
				EXPECT_FALSE(Mesh.CastShadow);
			}
			const auto Prepare = [&](ERenderPreparationMode Mode) {
				return PrepareStaticMeshView_RenderThread(CommandList, Infos, FSceneView{}, ERasterMode::Solid, Mode);
			};
			const auto Receiver = Prepare(ERenderPreparationMode::Full);
			EXPECT_EQ(Receiver.GetNumSections(), 4u);
			const auto Shadow = Prepare(ERenderPreparationMode::ShadowDepth);
			ASSERT_EQ(Shadow.GetNumSections(), 1u);
			EXPECT_EQ(Shadow.SelectedTriangles, 4u);
			using namespace RendererPrivate;
			auto& Owner = *Infos.front();
			auto& Cache = SplineScene.GetCachedMeshDrawCommands(CommandList, {});
			const auto* Input = Receiver.GetPrimitive(Receiver.GetDraw(0))->CollectedBinding.get();
			ASSERT_NE(Input, nullptr);
			FGraphicsMinimalPipelineStateInitializer Initializer;
			Initializer.VertexDeclaration = Input->Declaration;
			ASSERT_TRUE(Initializer.VertexDeclaration);
			const auto Forward = FMeshPassShaderBindings(EMeshPipelinePass::Forward, Initializer);
			Initializer.DepthStencilState = RHICreateDepthStencilState({.CompareOp = ERHIDepthCompareOp::GreaterOrEqual});
			const auto Reversed = FMeshPassShaderBindings({EMeshPipelinePass::Forward, true}, Initializer);
			auto Publish = [&](const auto& Key, const auto& Pipeline) {
				FMeshDrawCommand Command;
				Command.bFinalized = Command.bCached = true;
				Command.CachedPipelineId = Pipeline.GetPipelineId();
				return Cache.Publish(Key, std::move(Command), Owner, Input);
			};
			const auto& First = Receiver.GetDraw(0);
			const auto& Second = Receiver.GetDraw(1);
			ASSERT_NE(First.StaticMeshIndex, Second.StaticMeshIndex);
			EXPECT_EQ(Shadow.GetDraw(0).StaticMeshIndex, 0u);
			const auto FirstKey = Cache.MakeKey(First, *Receiver.GetPrimitive(First), Forward);
			const auto SecondKey = Cache.MakeKey(Second, *Receiver.GetPrimitive(Second), Forward);
			const auto ReversedKey = Cache.MakeKey(First, *Receiver.GetPrimitive(First), Reversed);
			const auto FirstCommand = Publish(FirstKey, Forward);
			const auto SecondCommand = Publish(SecondKey, Forward);
			const auto ReversedCommand = Publish(ReversedKey, Reversed);
			ASSERT_EQ(Cache.Num(), 3u);
			EXPECT_EQ(Cache.FindCachedCommand(FirstKey, Owner), FirstCommand);
			EXPECT_EQ(Cache.FindCachedCommand(SecondKey, Owner), SecondCommand);
			EXPECT_EQ(Cache.FindCachedCommand(ReversedKey, Owner), ReversedCommand);
			const auto Candidate = [&](const FCachedMeshDrawCommandStorage::FKey& Key) {
				const auto& Location = Key.Mesh;
				return Cache.SelectStaticCommand(Owner, *Location.List, Location.MeshIndex, Key.Pipeline.Selection.Variant).Source;
			};
			EXPECT_EQ(Candidate(FirstKey), FirstCommand);
			EXPECT_EQ(Candidate(SecondKey), SecondCommand);
			EXPECT_EQ(Candidate(ReversedKey), ReversedCommand);
			const auto Variant = FirstKey.Pipeline.Selection.Variant;
			const auto SelectFirst = [&]() {
				return Cache.SelectStaticCommand(Owner, *FirstKey.Mesh.List, First.StaticMeshIndex, Variant, Input).Command;
			};
			const auto Owners = Forward.GetPipelineId().use_count();
			const auto Borrowed = Cache.SelectStaticCommand(Owner, *List, First.StaticMeshIndex, Variant, Input);
			EXPECT_EQ(Forward.GetPipelineId().use_count(), Owners);
			EXPECT_EQ(Borrowed.Command, Cache.GetCommand(FirstCommand));
			EXPECT_EQ(Borrowed.Source, FirstCommand);
			EXPECT_EQ(Cache.SelectStaticCommand(Owner, *List, First.StaticMeshIndex,
				ReversedKey.Pipeline.Selection.Variant, Input).Command, Cache.GetCommand(ReversedCommand));
			EXPECT_FALSE(Cache.SelectStaticCommand(Owner, *List, INDEX_NONE_U32, Variant).Source);
			FStaticMeshBatchBinding OtherInput;
			EXPECT_EQ(Cache.SelectStaticCommand(Owner, *List, First.StaticMeshIndex, Variant, Input).Source, FirstCommand);
			EXPECT_FALSE(Cache.SelectStaticCommand(Owner, *List, First.StaticMeshIndex, Variant, &OtherInput).Source);
			EXPECT_FALSE(Cache.FindCachedCommand(FirstKey, Owner, &OtherInput));
			FCachedMeshDrawCommandStorage OtherCache;
			EXPECT_FALSE(OtherCache.SelectStaticCommand(Owner, *List, First.StaticMeshIndex, Variant).Command);
			EXPECT_FALSE(OtherCache.SelectStaticCommand(Owner, *List, First.StaticMeshIndex, Variant).Source);

			const auto Base = FMeshPassShaderBindings({EMeshPipelinePass::GBuffer, true}, Initializer);
			const auto BaseKey = Cache.MakeKey(First, *Receiver.GetPrimitive(First), Base);
			const auto BaseCommand = Publish(BaseKey, Base);
			const auto Extended = FMeshPassShaderBindings({EMeshPipelinePass::GBuffer, true, true}, Initializer);
			const auto ExtendedKey = Cache.MakeKey(First, *Receiver.GetPrimitive(First), Extended);
			EXPECT_FALSE(Candidate(ExtendedKey));
			const auto ExtendedCommand = Publish(ExtendedKey, Extended);
			ASSERT_TRUE(BaseCommand && ExtendedCommand);
			EXPECT_EQ(Candidate(BaseKey), BaseCommand);
			EXPECT_EQ(Candidate(ExtendedKey), ExtendedCommand);
			EXPECT_EQ(Cache.SelectStaticCommand(Owner, *List, First.StaticMeshIndex, BaseKey.Pipeline.Selection.Variant, Input).Command, Cache.GetCommand(BaseCommand));
			EXPECT_EQ(Cache.SelectStaticCommand(Owner, *List, First.StaticMeshIndex, ExtendedKey.Pipeline.Selection.Variant, Input).Command, Cache.GetCommand(ExtendedCommand));
			EXPECT_NE(BaseCommand, ExtendedCommand);

			// Compatible scalar updates reuse the current material buffer.
			auto Description = std::make_shared<FMeshDrawDescription>();
			auto MaterialDraw = First;
			MaterialDraw.Command = Description;
			Description->MaterialRenderProxy = Opaque;
			FUniformExpressionCache Expressions;
			const auto Scalar = FGuid::NewGuid();
			const std::array Fields{FMaterialCompilerParameterDeclaration{Scalar, EMaterialParameterType::Scalar}};
			const auto Layout = CompileMaterialLayout(Fields);
			ASSERT_TRUE(Layout);
			FMaterialRenderRepresentationBuilder Builder(Layout.Layout);
			FMaterialRenderValidationDiagnostic Diagnostic;
			ASSERT_TRUE(Builder.SetScalar(Scalar, 1.0f));
			ASSERT_TRUE(Builder.Build(Expressions.Representation, Diagnostic));
			auto Map = std::make_shared<FMaterialShaderMap>();
			Map->CompilationOutput.UniformExpressionSet.Layout = Layout.Layout;
			ASSERT_TRUE(Expressions.UpdateUniformBuffer(CommandList, Map));
			EXPECT_TRUE(Expressions.IsUpToDate(Map.get()));
			Map = std::make_shared<FMaterialShaderMap>(*Map);
			EXPECT_FALSE(Expressions.IsUpToDate(Map.get()));
			ASSERT_TRUE(Expressions.UpdateUniformBuffer(CommandList, Map));
			const auto* Unshared = Expressions.UniformBuffer->GetRHI();
			ASSERT_TRUE(Builder.SetScalar(Scalar, 0.75f));
			ASSERT_TRUE(Builder.Build(Expressions.Representation, Diagnostic));
			ASSERT_TRUE(Expressions.UpdateUniformBuffer(CommandList, Map));
			EXPECT_EQ(Expressions.UniformBuffer->GetRHI(), Unshared);
			EXPECT_TRUE(std::ranges::equal(Expressions.UniformBuffer->GetData(), Expressions.Representation.GetUniformPayload()));

			// Holding a range and publishing a command must not freeze the old scalar.
			const auto OldRange = Expressions.GetRetainedUniformRange();
			ASSERT_NE(OldRange.Buffer, nullptr);
			const auto OldKey = Cache.MakeKey(MaterialDraw, *Receiver.GetPrimitive(First), Forward, OldRange.Buffer);
			const auto PreviousIndex = FirstCommand.CommandIndex;
			const auto Before = Publish(OldKey, Forward);
			ASSERT_TRUE(Before);
			ASSERT_TRUE(Builder.SetScalar(Scalar, 0.25f));
			ASSERT_TRUE(Builder.Build(Expressions.Representation, Diagnostic));
			ASSERT_TRUE(Expressions.UpdateUniformBuffer(CommandList, Map));
			EXPECT_TRUE(Expressions.IsUpToDate(Map.get()));
			EXPECT_TRUE(std::ranges::equal(Expressions.UniformBuffer->GetData(), Expressions.Representation.GetUniformPayload()));
			const auto Retained = Expressions.GetRetainedUniformRange();
			EXPECT_EQ(Retained.Buffer, OldRange.Buffer);
			EXPECT_TRUE(Cache.SelectStaticCommand(Owner, *List, First.StaticMeshIndex, Variant, Input).MatchesMaterial(MaterialDraw.Command->MaterialRenderProxy.GetReference(), Retained.Buffer));
			EXPECT_EQ(Cache.FindCachedCommand(Cache.MakeKey(MaterialDraw, *Receiver.GetPrimitive(First), Forward, Retained.Buffer), Owner), Before);

			// Explicit teardown recreates even an unchanged representation.
			const auto RetainedParameters = Expressions.Representation;
			Expressions.ReleaseRHI();
			Expressions.Representation = RetainedParameters;
			EXPECT_FALSE(Expressions.IsUpToDate(Map.get()));
			ASSERT_TRUE(Expressions.UpdateUniformBuffer(CommandList, Map));
			const auto NewRange = Expressions.GetRetainedUniformRange();
			ASSERT_NE(NewRange.Buffer, nullptr);
			ASSERT_NE(NewRange.Buffer, OldRange.Buffer);
			const auto Changed = Cache.MakeKey(MaterialDraw, *Receiver.GetPrimitive(First), Forward, NewRange.Buffer);
			const auto Direct = [&](const FRHIUniformBufferRange& Range) {
				const auto Selected = Cache.SelectStaticCommand(Owner, *List, First.StaticMeshIndex, Variant, Input);
				return Selected.MatchesMaterial(MaterialDraw.Command->MaterialRenderProxy.GetReference(), Range.Buffer) ? Selected.Command : nullptr;
			};
			EXPECT_EQ(Candidate(Changed), Before);
			EXPECT_EQ(Direct(OldRange), Cache.GetCommand(Before));
			EXPECT_FALSE(Direct(NewRange));
			EXPECT_FALSE(Cache.FindCachedCommand(Changed, Owner));
			EXPECT_TRUE(Cache.FindCachedCommand(OldKey, Owner));
			const auto Replacement = Publish(Changed, Forward);
			ASSERT_TRUE(Replacement);
			EXPECT_FALSE(Direct(OldRange));
			EXPECT_EQ(Direct(NewRange), Cache.GetCommand(Replacement));
			EXPECT_EQ(SelectFirst(), Cache.GetCommand(Replacement));
			EXPECT_FALSE(Cache.FindCachedCommand(OldKey, Owner));
			EXPECT_EQ(Replacement.CommandIndex, PreviousIndex);
			EXPECT_EQ(Candidate(FirstKey), Replacement);
			EXPECT_FALSE(Cache.FindCachedCommand(FirstKey, Owner));
			EXPECT_EQ(Cache.FindCachedCommand(Changed, Owner), Replacement);

			// A larger constant layout must miss before the pass can borrow a command.
			const auto Vector = FGuid::NewGuid();
			const auto Larger = CompileMaterialLayout(std::array{Fields[0],
				FMaterialCompilerParameterDeclaration{Vector, EMaterialParameterType::Vector4}});
			ASSERT_TRUE(Larger);
			FMaterialRenderRepresentationBuilder Expanded(Larger.Layout);
			ASSERT_TRUE(Expanded.SetScalar(Scalar, 0.25f));
			ASSERT_TRUE(Expanded.SetVector4(Vector, FVector4(1, 0, 0, 1)));
			ASSERT_TRUE(Expanded.Build(Expressions.Representation, Diagnostic));
			EXPECT_FALSE(Expressions.UpdateUniformBuffer(CommandList, Map));
			Map = std::make_shared<FMaterialShaderMap>();
			Map->CompilationOutput.UniformExpressionSet.Layout = Larger.Layout;
			ASSERT_TRUE(Expressions.UpdateUniformBuffer(CommandList, Map));
			const auto ExpandedRange = Expressions.GetRetainedUniformRange();
			ASSERT_TRUE(ExpandedRange.Buffer);
			ASSERT_NE(ExpandedRange.Buffer, NewRange.Buffer);
			const auto ExpandedKey = Cache.MakeKey(MaterialDraw, *Receiver.GetPrimitive(First), Forward, ExpandedRange.Buffer);
			EXPECT_FALSE(Cache.FindCachedCommand(ExpandedKey, Owner));
			{
				FParallelMeshDrawCommandPass Pass(EMeshPipelinePass::Forward);
				const auto TryAdd = [&](const FRHIUniformBufferRange& Range) {
					const auto Match = Direct(Range);
					if (Match) Pass.AddCachedMeshDrawCommand(*Match, {});
					return Match;
				};
				EXPECT_FALSE(TryAdd(ExpandedRange));
				EXPECT_TRUE(Pass.GetMeshDrawCommands().empty());
				const auto Rebuilt = Publish(ExpandedKey, Forward);
				ASSERT_TRUE(Rebuilt);
				EXPECT_FALSE(TryAdd(NewRange));
				EXPECT_EQ(TryAdd(ExpandedRange), Cache.GetCommand(Rebuilt));
				ASSERT_EQ(Pass.GetMeshDrawCommands().size(), 1u);
				EXPECT_EQ(Pass.GetMeshDrawCommands().front().Command, Cache.GetCommand(Rebuilt));
			}
			const auto AcceptedOpaque = Opaque->GetMaterialNoFallback(Opaque->GetFeatureLevel())->shared_from_this();
			Durin::Testing::ApplyMaterialTestState(*Opaque, {.StaticProperties = AcceptedOpaque->GetRenderingThreadProperties(), .ShaderMap = AcceptedOpaque->GetRenderingThreadShaderMap(), .bIsCompiling = true});
			SplineScene.UpdateStaticMeshes();
			EXPECT_EQ(Cache.Num(), 0u);
			EXPECT_FALSE(Candidate(Changed));
			EXPECT_FALSE(Direct(NewRange));
			EXPECT_FALSE(Cache.GetCommand(Replacement));
			const auto Updated = Prepare(ERenderPreparationMode::Full);
			const auto& UpdatedDraw = Updated.GetDraw(0);
			const auto UpdatedKey = Cache.MakeKey(UpdatedDraw, *Updated.GetPrimitive(UpdatedDraw), Forward);
			ASSERT_TRUE(Publish(UpdatedKey, Forward));
			EXPECT_FALSE(Cache.FindCachedCommand(FirstKey, Owner));
			EXPECT_FALSE(Publish(FirstKey, Forward));
			EXPECT_TRUE(Cache.FindCachedCommand(UpdatedKey, Owner));
			EXPECT_EQ(List->Meshes.size(), 4u);
			EXPECT_TRUE(std::ranges::all_of(List->Meshes, [](const auto& Batch) {
				return Batch.CastShadow && Batch.bUseForMaterial;
			}));
			Durin::Testing::ApplyMaterialTestState(*Opaque, {.StaticProperties = AcceptedOpaque->GetRenderingThreadProperties(), .ShaderMap = AcceptedOpaque->GetRenderingThreadShaderMap()});
			SplineScene.UpdateStaticMeshes();
			ASSERT_EQ(List->Meshes.size(), 5u);
			const auto Restored = Prepare(ERenderPreparationMode::Full);
			const auto& RestoredDraw = Restored.GetDraw(0);
			ASSERT_EQ(RestoredDraw.StaticMeshIndex, First.StaticMeshIndex);
			const auto RestoredKey = Cache.MakeKey(RestoredDraw, *Restored.GetPrimitive(RestoredDraw), Forward);
			ASSERT_TRUE(Publish(RestoredKey, Forward));
			EXPECT_FALSE(Candidate(FirstKey));
			EXPECT_FALSE(SelectFirst());
			EXPECT_TRUE(Cache.SelectStaticCommand(Owner, *RestoredKey.Mesh.List, First.StaticMeshIndex, Variant).Command);
			EXPECT_EQ(Candidate(RestoredKey), Cache.FindCachedCommand(RestoredKey, Owner));
			EXPECT_FALSE(Cache.FindCachedCommand(FirstKey, Owner));
			EXPECT_FALSE(Publish(FirstKey, Forward));
			EXPECT_TRUE(Cache.FindCachedCommand(RestoredKey, Owner));
			const auto Source = Candidate(RestoredKey);
			ASSERT_TRUE(Source);
			FRenderResourceGeneration ChangedGeneration;
			++ChangedGeneration.Manual;
			SplineScene.GetCachedMeshDrawCommands(CommandList, ChangedGeneration);
			EXPECT_FALSE(Cache.SelectStaticCommand(Owner, *RestoredKey.Mesh.List, RestoredKey.Mesh.MeshIndex, Variant).Command);
			EXPECT_FALSE(Cache.GetCommand(Source));
			EXPECT_FALSE(Candidate(RestoredKey));
			EXPECT_FALSE(Cache.FindCachedCommand(RestoredKey, Owner));
		});
	Durin::FlushRenderingCommands();
	Durin::FSceneInterfaceTestAccess::ReleaseScene(SplineSceneOwner);
	Durin::FlushRenderingCommands();
	const Durin::FPrimitiveComponentId Id(71);
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Id, std::make_unique<Durin::FStaticMeshSceneProxy>(RenderData.get(), std::vector<Durin::FMaterialRenderProxyRef>{Opaque, Masked, Translucent, Opaque}), Durin::Math::ScaleMatrix(Durin::FVector3(-1.0, 1.0, 1.0)));
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);

	Durin::EnqueueRenderCommand("CapturePreparedStaticMeshView",
		[&Scene, Summary](Durin::FRHICommandListImmediate& CommandList) {
			Durin::FSceneView FirstView;
			FirstView.Settings.Mode.TranslucentSortPolicy = Durin::ETranslucentSortPolicy::Distance;
			FirstView.ViewLocation = Durin::FVector3(0.0, 0.0, -10.0);
			Durin::FStaticMeshPreparationCache SharedFacts;
			Durin::FMeshDrawDescriptionCache Commands;
			Commands.BeginSubmission();
			SharedFacts.Commands = &Commands;
			const Durin::FPreparedStaticMeshView First =
				Durin::PrepareStaticMeshView_RenderThread(
					CommandList, Scene.GetPrimitiveSceneInfos(), FirstView,
					Durin::ERasterMode::Wireframe, Durin::ERenderPreparationMode::Full, &SharedFacts
				);
			ASSERT_FALSE(First.Opaque.empty());
			const auto& SceneInfos = Scene.GetPrimitiveSceneInfos();
			ASSERT_EQ(SceneInfos.size(), 1u);
			const std::vector<const Durin::FPrimitiveSceneInfo*> RepeatedStatic(256, SceneInfos.front());
			const auto Collected = Durin::CollectStaticMeshView_RenderThread(CommandList, RepeatedStatic, FirstView,
				Durin::ERasterMode::Wireframe, Durin::ERenderPreparationMode::Full, &SharedFacts);
			ASSERT_EQ(Collected->Primitives.size(), RepeatedStatic.size());
			for (const auto& Primitive : Collected->Primitives)
			{
				ASSERT_TRUE(Primitive.StaticMeshes);
				ASSERT_EQ(Primitive.Batches.size(), 4u);
				const auto& Batch = Primitive.Batches.front().GetBatch();
				EXPECT_EQ(Batch.GeometryRecord, First.Opaque.front().Command->GeometryOwner);
				EXPECT_EQ(Primitive.Batches.front().RequestedLOD, 0u);
				EXPECT_EQ(Batch.SelectedLOD, 0u);
				EXPECT_EQ(&Batch, &Collected->Primitives.front().Batches.front().GetBatch());
			}

			// A single-LOD batch can be admitted before projection. Both preparation policies
			// must still report the same invalid-view fallback as the projection oracle.
			ASSERT_FALSE(Collected->Primitives.front().ProjectionStatus.has_value());
			const auto Frozen = Durin::ResolveCollectedStaticMeshView_RenderThread(CommandList, Collected, &SharedFacts);
			for (const auto Policy : {Durin::EStaticMeshPreparationPolicy::Inline, Durin::EStaticMeshPreparationPolicy::Tasks})
			{
				const auto Prepared = Durin::FinishStaticMeshPreparation(Durin::StartStaticMeshPreparation(Frozen, Policy));
				ASSERT_TRUE(Prepared);
				EXPECT_EQ(Prepared->ProjectedSizeFallbacks, RepeatedStatic.size());
				EXPECT_EQ(Prepared->PreparationTaskCount, Policy == Durin::EStaticMeshPreparationPolicy::Tasks ? 2u : 0u);
			}

			Summary->Opaque = First.Opaque.size();
			Summary->Masked = First.Masked.size();
			Summary->Translucent = First.Translucent.size();
			ASSERT_EQ(First.Opaque.size(), 2u);
			ASSERT_EQ(First.Masked.size(), 1u);
			ASSERT_EQ(First.Translucent.size(), 1u);
			EXPECT_EQ(First.DrawDescriptionBuilds, First.GetNumSections());
			Commands.EndSubmission();
			Commands.BeginSubmission();
			Durin::FStaticMeshPreparationCache NextFrameFacts;
			NextFrameFacts.Commands = &Commands;
			auto MovedView = FirstView;
			MovedView.ViewLocation = Durin::FVector3(0.0, 0.0, 30.0);
			const auto Warm = Durin::PrepareStaticMeshView_RenderThread(CommandList,
				Scene.GetPrimitiveSceneInfos(), MovedView, Durin::ERasterMode::Wireframe,
				Durin::ERenderPreparationMode::Full, &NextFrameFacts);
			EXPECT_EQ(Warm.DrawDescriptionBuilds, 0u);
			EXPECT_EQ(Warm.DrawDescriptionReuses, First.GetNumSections());
			ASSERT_EQ(Warm.Translucent.size(), 1u);
			EXPECT_EQ(Warm.Translucent[0].Command, First.Translucent[0].Command);
			EXPECT_NE(Warm.Translucent[0].TranslucentSortDepth, First.Translucent[0].TranslucentSortDepth);
			Commands.EndSubmission();
			EXPECT_EQ(Commands.Num(), First.GetNumSections());
			EXPECT_EQ(First.DynamicGeometryInputValidations, 0u);
			EXPECT_EQ(First.PublishedGeometryElements, 4u);
			std::array OpaqueSections{
				First.Opaque[0].Command->SectionIndex, First.Opaque[1].Command->SectionIndex};
			std::ranges::sort(OpaqueSections);
			EXPECT_EQ(OpaqueSections, (std::array<uint64, 2>{0u, 3u}));
			EXPECT_EQ(First.Masked[0].Command->SectionIndex, 1u);
			EXPECT_EQ(First.Translucent[0].Command->SectionIndex, 2u);
			EXPECT_EQ(First.Translucent[0].Command->Material->GetRenderingThreadProperties().BlendMode, Durin::EMaterialBlendMode::Translucent);
			Summary->MirroredFrontFace =
				First.Opaque.front().Command->PipelineKey.Rasterizer.FrontFace;
			Summary->bTranslucentDepthWrite =
				First.Translucent.front().Command->PipelineKey.Depth.bEnableWrite;
			Summary->bTranslucentBlend =
				First.Translucent.front().Command->PipelineKey.ColorBlend.bEnable;
			Summary->FirstViewDistance =
				First.Translucent.front().TranslucentSortDepth;
			const size_t TransformBuilds = SharedFacts.Admission.GetTransformBuilds();
			const size_t MaterialBuilds = SharedFacts.MaterialBuilds;
			EXPECT_EQ(TransformBuilds, 0u);
			EXPECT_GT(MaterialBuilds, 0u);

			Durin::FSceneView SecondView;
			SecondView.Settings.Mode.TranslucentSortPolicy = Durin::ETranslucentSortPolicy::Distance;
			SecondView.ViewLocation = Durin::FVector3(0.0, 0.0, 5.0);
			const Durin::FPreparedStaticMeshView Second =
				Durin::PrepareStaticMeshView_RenderThread(
					CommandList, Scene.GetPrimitiveSceneInfos(), SecondView,
					Durin::ERasterMode::Solid, Durin::ERenderPreparationMode::Full, &SharedFacts
				);
			ASSERT_EQ(Second.GetNumSections(), First.GetNumSections());
			EXPECT_EQ(SharedFacts.Admission.GetTransformBuilds(), TransformBuilds);
			EXPECT_EQ(SharedFacts.MaterialBuilds, MaterialBuilds);
			EXPECT_EQ(Second.Opaque.front().MaterialUniformIndex, First.Opaque.front().MaterialUniformIndex);
			Summary->SecondViewDistance =
				Second.Translucent.front().TranslucentSortDepth;
			EXPECT_EQ(Second.Opaque.front().Command->PipelineKey.Rasterizer.PolygonMode, Durin::ERHIPolygonMode::Fill);
			const auto Shadow = Durin::PrepareStaticMeshView_RenderThread(CommandList,
				SceneInfos, FirstView, Durin::ERasterMode::Solid, Durin::ERenderPreparationMode::ShadowDepth, &SharedFacts);
			EXPECT_EQ(Shadow.GetNumSections(), First.Opaque.size() + First.Masked.size());
			EXPECT_TRUE(Shadow.Translucent.empty());
			for (const auto& Draw : Shadow.Opaque) EXPECT_FALSE(Draw.Command->bSupportsGBuffer);
			for (const auto& Draw : Shadow.Masked) EXPECT_FALSE(Draw.Command->bSupportsGBuffer);
			for (const auto& Draw : Second.Opaque) EXPECT_DOUBLE_EQ(Draw.TranslucentSortDepth, 0.0);
			for (const auto& Draw : Second.Masked) EXPECT_DOUBLE_EQ(Draw.TranslucentSortDepth, 0.0);
			auto ResolveShadow = [&](const Durin::FSceneView& View, Durin::ERasterMode Raster) {
				auto Captured = Durin::CollectStaticMeshView_RenderThread(CommandList, SceneInfos, View, Raster,
					Durin::ERenderPreparationMode::ShadowDepth, &SharedFacts);
				return Durin::ResolveCollectedStaticMeshView_RenderThread(CommandList, std::move(Captured), &SharedFacts);
			};
			const auto FirstCascade = ResolveShadow(FirstView, Durin::ERasterMode::Solid);
			const auto SecondCascade = ResolveShadow(SecondView, Durin::ERasterMode::Solid);
			const auto WireCascade = ResolveShadow(SecondView, Durin::ERasterMode::Wireframe);
			const auto& SolidBatch = FirstCascade->Primitives.front().GetBatch(0);
			ASSERT_TRUE(SolidBatch.StaticElements);
			EXPECT_EQ(&SolidBatch, &SecondCascade->Primitives.front().GetBatch(0));
			EXPECT_NE(&SolidBatch, &WireCascade->Primitives.front().GetBatch(0));
			const auto PreparedWire = Durin::PrepareStaticMeshInputs(*WireCascade);
			ASSERT_FALSE(PreparedWire.Opaque.empty());
			EXPECT_EQ(PreparedWire.Opaque.front().Command->PipelineKey.Rasterizer.PolygonMode, Durin::ERHIPolygonMode::Line);
			EXPECT_TRUE(PreparedWire.Translucent.empty());
			ASSERT_EQ(SharedFacts.StaticCollection.Primitives.size(), 1u);
			const auto& AdmittedBatchIndices = SharedFacts.StaticCollection.Primitives.at(SceneInfos.front()).AdmittedBatchIndices;
			ASSERT_EQ(AdmittedBatchIndices.size(), 4u);
			EXPECT_EQ(&SharedFacts.StaticCollection.Batches[AdmittedBatchIndices.front()].Snapshot->Batch, &Collected->Primitives.front().Batches.front().GetBatch());
		}
	);
	Durin::FlushRenderingCommands();

	EXPECT_EQ(Summary->Opaque, 2u);
	EXPECT_EQ(Summary->Masked, 1u);
	EXPECT_EQ(Summary->Translucent, 1u);
	EXPECT_EQ(Summary->MirroredFrontFace, Durin::ERHIFrontFace::CounterClockwise);
	EXPECT_FALSE(Summary->bTranslucentDepthWrite);
	EXPECT_TRUE(Summary->bTranslucentBlend);
	EXPECT_NE(Summary->FirstViewDistance, Summary->SecondViewDistance);

	for (Durin::FStaticMeshSection& Section :
		 RenderData->LODResources[0].Sections)
	{
		Section.LocalBounds = Durin::FBox(
			Durin::FVector3(-1.0), Durin::FVector3(1.0));
	}
	Durin::FSceneTestOwner OrderingSceneOwner;
	Durin::FScene& OrderingScene = *OrderingSceneOwner;
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(OrderingScene,
		Durin::FPrimitiveComponentId(90),
		std::make_unique<Durin::FStaticMeshSceneProxy>(
			RenderData.get(),
			std::vector<Durin::FMaterialRenderProxyRef>(4, Translucent)),
		Durin::Math::TranslationMatrix(Durin::FVector3(0.0, 0.0, 20.0)));
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(OrderingScene,
		Durin::FPrimitiveComponentId(80),
		std::make_unique<Durin::FStaticMeshSceneProxy>(
			RenderData.get(),
			std::vector<Durin::FMaterialRenderProxyRef>(4, Translucent)),
		Durin::FMatrix(1.0));
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(OrderingScene);
	Durin::EnqueueRenderCommand("CapturePreparedStaticMeshView",
		[&OrderingScene](Durin::FRHICommandListImmediate& CommandList) {
			Durin::FSceneView OriginView;
			OriginView.Settings.Mode.TranslucentSortPolicy = Durin::ETranslucentSortPolicy::Distance;
			const Durin::FPreparedStaticMeshView FromOrigin =
				Durin::PrepareStaticMeshView_RenderThread(
					CommandList, OrderingScene.GetPrimitiveSceneInfos(), OriginView,
					Durin::ERasterMode::Solid);
			ASSERT_EQ(FromOrigin.Translucent.size(), 8u);
			for (uint32 Index = 0; Index < 4; ++Index)
			{
				EXPECT_EQ(
					FromOrigin.Primitives[
						FromOrigin.Translucent[Index].PrimitiveIndex]
						.PrimitiveId.Value,
					90u);
				EXPECT_EQ(
					FromOrigin.Translucent[Index].Command->SectionIndex, Index);
				EXPECT_EQ(
					FromOrigin.Primitives[
						FromOrigin.Translucent[Index + 4].PrimitiveIndex]
						.PrimitiveId.Value,
					80u);
				EXPECT_EQ(
					FromOrigin.Translucent[Index + 4].Command->SectionIndex, Index);
			}

			Durin::FSceneView MovedView;
			MovedView.Settings.Mode.TranslucentSortPolicy = Durin::ETranslucentSortPolicy::Distance;
			MovedView.ViewLocation = Durin::FVector3(0.0, 0.0, 30.0);
			const Durin::FPreparedStaticMeshView FromMovedCamera =
				Durin::PrepareStaticMeshView_RenderThread(
					CommandList, OrderingScene.GetPrimitiveSceneInfos(), MovedView,
					Durin::ERasterMode::Solid);
			ASSERT_EQ(FromMovedCamera.Translucent.size(), 8u);
			EXPECT_EQ(
				FromMovedCamera.Primitives[
					FromMovedCamera.Translucent.front().PrimitiveIndex]
					.PrimitiveId.Value,
				80u);
			EXPECT_EQ(
				FromMovedCamera.Primitives[
					FromMovedCamera.Translucent.back().PrimitiveIndex]
					.PrimitiveId.Value,
				90u);
		}
	);
	Durin::FlushRenderingCommands();
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(OrderingScene, Durin::FPrimitiveComponentId(80));
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(OrderingScene, Durin::FPrimitiveComponentId(90));
	Durin::FlushRenderingCommands();

	Durin::FSceneTestOwner GroupingSceneOwner;

	Durin::FScene& GroupingScene = *GroupingSceneOwner;
	auto AddGroupingPrimitive = [&](uint64 PrimitiveId) {
		Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(GroupingScene,
			Durin::FPrimitiveComponentId(PrimitiveId),
			std::make_unique<Durin::FStaticMeshSceneProxy>(
				RenderData.get(),
				std::vector<Durin::FMaterialRenderProxyRef>{
					Opaque, OpaqueTwoSided, Opaque, OpaqueTwoSided}),
			Durin::FMatrix(1.0));
	};
	AddGroupingPrimitive(100);
	AddGroupingPrimitive(200);
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(GroupingScene);
	auto GroupedOrder = std::make_shared<
		std::vector<std::pair<uint64, uint64>>>();
	Durin::EnqueueRenderCommand("CapturePreparedStaticMeshView",
		[&GroupingScene, GroupedOrder](
			Durin::FRHICommandListImmediate& CommandList) {
			const Durin::FPreparedStaticMeshView Prepared =
				Durin::PrepareStaticMeshView_RenderThread(
					CommandList, GroupingScene.GetPrimitiveSceneInfos(),
					Durin::FSceneView{}, Durin::ERasterMode::Solid);
			ASSERT_EQ(Prepared.Opaque.size(), 8u);
			EXPECT_LT(
				Prepared.OpaqueStateGroups, Prepared.OpaqueInputStateGroups);
			EXPECT_EQ(Prepared.OpaqueStateGroups, 2u);
			EXPECT_EQ(Prepared.MaskedStateGroups, 0u);
			EXPECT_EQ(Prepared.OpaqueSections, 8u);
			EXPECT_EQ(Prepared.OpaqueTriangles, 8u);
			EXPECT_EQ(Prepared.SelectedSections,
				Prepared.OpaqueSections + Prepared.MaskedSections
					+ Prepared.TranslucentSections);
			for (const Durin::FPreparedStaticMeshDraw& Draw : Prepared.Opaque)
			{
				GroupedOrder->emplace_back(
					Prepared.Primitives[Draw.PrimitiveIndex].PrimitiveId.Value,
					Draw.Command->SectionIndex);
			}
			const Durin::FPreparedStaticMeshView Repeated =
				Durin::PrepareStaticMeshView_RenderThread(
					CommandList, GroupingScene.GetPrimitiveSceneInfos(),
					Durin::FSceneView{}, Durin::ERasterMode::Solid);
			ASSERT_EQ(Repeated.Opaque.size(), Prepared.Opaque.size());
			for (size_t Index = 0; Index < Prepared.Opaque.size(); ++Index)
			{
				EXPECT_EQ(
					Repeated.Opaque[Index].SortKey,
					Prepared.Opaque[Index].SortKey);
			}
			EXPECT_EQ(
				Repeated.OpaqueInputStateGroups,
				Prepared.OpaqueInputStateGroups);
			EXPECT_EQ(Repeated.OpaqueStateGroups, Prepared.OpaqueStateGroups);
		}
	);
	Durin::FlushRenderingCommands();
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(GroupingScene, Durin::FPrimitiveComponentId(100));
	Durin::FlushRenderingCommands();
	AddGroupingPrimitive(100);
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(GroupingScene);
	Durin::EnqueueRenderCommand("CapturePreparedStaticMeshView",
		[&GroupingScene, GroupedOrder](
			Durin::FRHICommandListImmediate& CommandList) {
			const Durin::FPreparedStaticMeshView Readded =
				Durin::PrepareStaticMeshView_RenderThread(
					CommandList, GroupingScene.GetPrimitiveSceneInfos(),
					Durin::FSceneView{}, Durin::ERasterMode::Solid);
			std::vector<std::pair<uint64, uint64>> ReaddedOrder;
			for (const Durin::FPreparedStaticMeshDraw& Draw : Readded.Opaque)
			{
				ReaddedOrder.emplace_back(
					Readded.Primitives[Draw.PrimitiveIndex].PrimitiveId.Value,
					Draw.Command->SectionIndex);
			}
			EXPECT_EQ(ReaddedOrder, *GroupedOrder);
			EXPECT_EQ(Readded.OpaqueStateGroups, 2u);
		}
	);
	Durin::FlushRenderingCommands();
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(GroupingScene, Durin::FPrimitiveComponentId(100));
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(GroupingScene, Durin::FPrimitiveComponentId(200));
	Durin::FlushRenderingCommands();

	Durin::FSceneTestOwner MultiLODSceneOwner;

	Durin::FScene& MultiLODScene = *MultiLODSceneOwner;
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(MultiLODScene,
		Durin::FPrimitiveComponentId(101),
		std::make_unique<Durin::FStaticMeshSceneProxy>(
			MultiLODRenderData.get(),
			std::vector<Durin::FMaterialRenderProxyRef>{Opaque}),
		Durin::FMatrix(1.0));
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(MultiLODScene);
	Durin::EnqueueRenderCommand("CapturePreparedStaticMeshView",
		[&MultiLODScene, &MultiLODRenderData](
			Durin::FRHICommandListImmediate& CommandList) {
			auto MakeOrthographicView = [](double HalfExtent) {
				Durin::FSceneView View;
				View.ProjectionMatrix = Durin::FMatrix(0.0);
				View.ProjectionMatrix[1][0] = 1.0 / HalfExtent;
				View.ProjectionMatrix[2][1] = -1.0 / HalfExtent;
				View.ProjectionMatrix[0][2] = 0.1;
				View.ProjectionMatrix[3][2] = -0.1;
				View.ProjectionMatrix[3][3] = 1.0;
				View.ViewProjectionMatrix = View.ProjectionMatrix;
				View.ViewRect.Width = 800;
				View.ViewRect.Height = 800;
				return View;
			};
			auto MakePerspectiveView = [](
				double CameraX, uint32 Width, uint32 Height) {
				Durin::FSceneView View;
				View.ViewLocation = {CameraX, 0.0, 0.0};
				View.ViewMatrix[3][0] = -CameraX;
				const double Aspect = static_cast<double>(Width) / Height;
				View.ProjectionMatrix = Durin::FMatrix(0.0);
				View.ProjectionMatrix[1][0] = 1.0 / Aspect;
				View.ProjectionMatrix[2][1] = -1.0;
				View.ProjectionMatrix[0][2] = 1.1;
				View.ProjectionMatrix[3][2] = -1.1;
				View.ProjectionMatrix[0][3] = 1.0;
				View.ViewProjectionMatrix =
					View.ProjectionMatrix * View.ViewMatrix;
				View.ViewRect.Width = Width;
				View.ViewRect.Height = Height;
				return View;
			};
			auto Prepare = [&](Durin::FSceneView View) {
				return Durin::PrepareStaticMeshView_RenderThread(
					CommandList, MultiLODScene.GetPrimitiveSceneInfos(), View,
					Durin::ERasterMode::Solid);
			};

			const Durin::FPreparedStaticMeshView Equality =
				Prepare(MakeOrthographicView(2.0));
			ASSERT_EQ(Equality.Primitives.size(), 1u);
			EXPECT_EQ(Equality.Primitives[0].RequestedLODIndex, 0u);
			EXPECT_EQ(Equality.Primitives[0].SelectedLODIndex, 0u);
			EXPECT_EQ(Equality.SelectedTriangles, 4u);
			EXPECT_EQ(Equality.SelectedSections, 1u);

			const Durin::FPreparedStaticMeshView Middle =
				Prepare(MakeOrthographicView(2.5));
			ASSERT_EQ(Middle.Primitives.size(), 1u);
			EXPECT_EQ(Middle.Primitives[0].RequestedLODIndex, 1u);
			EXPECT_EQ(Middle.Primitives[0].SelectedLODIndex, 1u);
			EXPECT_EQ(Middle.SelectedTriangles, 2u);
			EXPECT_EQ(Middle.Opaque[0].PrimitiveIndex, 0u);
			EXPECT_EQ(
				Middle.Opaque[0].Command->Indices.Buffer,
				MultiLODRenderData->LODResources[1].IndexBuffer.GetRHI());
			EXPECT_EQ(
				Middle.Primitives[Middle.Opaque[0].PrimitiveIndex].CollectedBinding->Declaration,
				MultiLODRenderData->LODVertexFactories[1].VertexFactory.GetDeclaration());

			const Durin::FPreparedStaticMeshView Small =
				Prepare(MakeOrthographicView(5.0));
			ASSERT_EQ(Small.Primitives.size(), 1u);
			EXPECT_EQ(Small.Primitives[0].SelectedLODIndex, 2u);
			EXPECT_EQ(Small.SelectedTriangles, 1u);

			Durin::FSceneView Forced = MakeOrthographicView(5.0);
			Forced.Settings.Mode.LODMode = Durin::EViewLODMode::ForceLOD0;
			const Durin::FPreparedStaticMeshView ForcedLOD0 = Prepare(Forced);
			ASSERT_EQ(ForcedLOD0.Primitives.size(), 1u);
			EXPECT_EQ(ForcedLOD0.Primitives[0].RequestedLODIndex, 0u);
			EXPECT_EQ(ForcedLOD0.Primitives[0].SelectedLODIndex, 0u);
			EXPECT_EQ(ForcedLOD0.SelectedTriangles, 4u);
			EXPECT_EQ(ForcedLOD0.ProjectedSizeFallbacks, 0u);
			auto ForcedCrossing = MakePerspectiveView(4.5, 800, 800);
			ForcedCrossing.Settings.Mode.LODMode = Durin::EViewLODMode::ForceLOD0;
			const std::vector<const Durin::FPrimitiveSceneInfo*> ForcedPrimitives(
				256, MultiLODScene.GetPrimitiveSceneInfos().front());
			for (const auto& ForcedView : {Forced, ForcedCrossing})
			{
				auto Captured = Durin::CollectStaticMeshView_RenderThread(CommandList, ForcedPrimitives,
					ForcedView, Durin::ERasterMode::Solid);
				ASSERT_EQ(Captured->Primitives.size(), ForcedPrimitives.size());
				EXPECT_FALSE(Captured->Primitives.front().ProjectionStatus.has_value());
				const auto Inputs = Durin::ResolveCollectedStaticMeshView_RenderThread(CommandList, std::move(Captured));
				const auto Deferred = Durin::FinishStaticMeshView(Durin::StartStaticMeshPreparation(Inputs));
				const auto Reference = Prepare(ForcedView);
				EXPECT_EQ(Deferred.ProjectedSizeFallbacks, ForcedPrimitives.size() * Reference.ProjectedSizeFallbacks);
				EXPECT_EQ(Deferred.SelectedTriangles, ForcedPrimitives.size() * ForcedLOD0.SelectedTriangles);
			}
			EXPECT_EQ(Prepare(ForcedCrossing).ProjectedSizeFallbacks, 1u);

			const Durin::FPreparedStaticMeshView PerspectiveLarge =
				Prepare(MakePerspectiveView(1.0, 1600, 800));
			const Durin::FPreparedStaticMeshView PerspectiveSmall =
				Prepare(MakePerspectiveView(1.0, 800, 400));
			ASSERT_EQ(PerspectiveLarge.Primitives.size(), 1u);
			ASSERT_EQ(PerspectiveSmall.Primitives.size(), 1u);
			EXPECT_EQ(PerspectiveLarge.Primitives[0].SelectedLODIndex, 1u);
			EXPECT_EQ(
				PerspectiveLarge.Primitives[0].SelectedLODIndex,
				PerspectiveSmall.Primitives[0].SelectedLODIndex);
			EXPECT_EQ(
				Prepare(MakePerspectiveView(2.9, 800, 800))
					.Primitives[0].SelectedLODIndex,
				1u);
			EXPECT_EQ(
				Prepare(MakePerspectiveView(3.0, 800, 800))
					.Primitives[0].SelectedLODIndex,
				0u);
			EXPECT_EQ(
				Prepare(MakePerspectiveView(3.1, 800, 800))
					.Primitives[0].SelectedLODIndex,
				0u);
			const Durin::FPreparedStaticMeshView NearCrossing =
				Prepare(MakePerspectiveView(4.5, 800, 800));
			ASSERT_EQ(NearCrossing.Primitives.size(), 1u);
			EXPECT_EQ(NearCrossing.Primitives[0].SelectedLODIndex, 0u);
			EXPECT_EQ(NearCrossing.ProjectedSizeFallbacks, 1u);

			MultiLODRenderData->LODVertexFactories[1]
				.VertexFactory.ReleaseResource();
			MultiLODRenderData->SetLODReady_RenderThread(1, false);
			const Durin::FPreparedStaticMeshView Fallback =
				Prepare(MakeOrthographicView(2.5));
			ASSERT_EQ(Fallback.Primitives.size(), 1u);
			EXPECT_EQ(Fallback.Primitives[0].RequestedLODIndex, 1u);
			EXPECT_EQ(Fallback.Primitives[0].SelectedLODIndex, 2u);
			EXPECT_EQ(Fallback.ResourceFallbacks, 1u);
			EXPECT_EQ(Fallback.SelectedTriangles, 1u);
			EXPECT_EQ(Fallback.VisibleCandidates,
				Fallback.Primitives.size() + Fallback.RejectedPrimitives);
			{
				Durin::FStaticMeshPreparationCache Shared;
				Durin::FMeshDrawDescriptionCache Templates;
				Templates.BeginSubmission();
				Shared.Commands = &Templates;
				auto PrepareView = [&](double Extent, Durin::ERenderPreparationMode Mode) {
					return Durin::PrepareStaticMeshView_RenderThread(CommandList, MultiLODScene.GetPrimitiveSceneInfos(),
						MakeOrthographicView(Extent), Durin::ERasterMode::Solid, Mode, &Shared);
				};
				const auto Receiver = PrepareView(5.0, Durin::ERenderPreparationMode::Full);
				const auto Cascade = PrepareView(2.5, Durin::ERenderPreparationMode::ShadowDepth);
				const auto FallbackCascade = PrepareView(2.5, Durin::ERenderPreparationMode::ShadowDepth);
				const auto SameSelectedLOD = PrepareView(5.0, Durin::ERenderPreparationMode::ShadowDepth);
				const auto NearCascade = PrepareView(2.0, Durin::ERenderPreparationMode::ShadowDepth);
				ASSERT_EQ(Receiver.Primitives.size(), 1u);
				ASSERT_EQ(Cascade.Primitives.size(), 1u);
				ASSERT_EQ(NearCascade.Primitives.size(), 1u);
				EXPECT_EQ(Receiver.Primitives[0].RequestedLODIndex, 2u);
				EXPECT_EQ(Receiver.Primitives[0].SelectedLODIndex, 2u);
				EXPECT_EQ(Cascade.Primitives[0].RequestedLODIndex, 1u);
				EXPECT_EQ(Cascade.Primitives[0].SelectedLODIndex, 2u);
				EXPECT_EQ(Cascade.ResourceFallbacks, 1u);
				ASSERT_EQ(FallbackCascade.Primitives.size(), 1u);
				ASSERT_EQ(SameSelectedLOD.Primitives.size(), 1u);
				EXPECT_EQ(FallbackCascade.Primitives.front().RequestedLODIndex, 1u);
				EXPECT_EQ(SameSelectedLOD.Primitives.front().RequestedLODIndex, 2u);
				EXPECT_EQ(SameSelectedLOD.Primitives.front().SelectedLODIndex, 2u);
				EXPECT_EQ(SameSelectedLOD.ResourceFallbacks, 0u);
				EXPECT_EQ(NearCascade.Primitives[0].SelectedLODIndex, 0u);
				EXPECT_EQ(Shared.StaticCollection.Primitives.at(MultiLODScene.GetPrimitiveSceneInfos().front()).AdmittedBatchIndices.size(), 2u);
				Templates.EndSubmission();
			}
			MultiLODRenderData->LODVertexFactories[0]
				.VertexFactory.ReleaseResource();
			MultiLODRenderData->SetLODReady_RenderThread(0, false);
			MultiLODRenderData->LODVertexFactories[2]
				.VertexFactory.ReleaseResource();
			MultiLODRenderData->SetLODReady_RenderThread(2, false);
			const Durin::FPreparedStaticMeshView Unavailable =
				Prepare(MakeOrthographicView(2.5));
			EXPECT_TRUE(Unavailable.Primitives.empty());
			EXPECT_EQ(Unavailable.RejectedPrimitives, 1u);
			ASSERT_TRUE(MultiLODRenderData->InitResources(CommandList));
			const Durin::FPreparedStaticMeshView Retried =
				Prepare(MakeOrthographicView(2.5));
			ASSERT_EQ(Retried.Primitives.size(), 1u);
			EXPECT_EQ(Retried.Primitives[0].SelectedLODIndex, 1u);
			EXPECT_EQ(Retried.ResourceFallbacks, 0u);
			EXPECT_EQ(
				Retried.SelectedSections,
				Retried.Opaque.size() + Retried.Masked.size()
					+ Retried.Translucent.size());
		}
	);
	Durin::FlushRenderingCommands();
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(MultiLODScene,
		Durin::FPrimitiveComponentId(101),
		std::make_unique<Durin::FStaticMeshSceneProxy>(
			MultiLODRenderData.get(),
			std::vector<Durin::FMaterialRenderProxyRef>{Opaque}),
		Durin::Math::ScaleMatrix(Durin::FVector3(1.0, 0.5, 2.0)));
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(MultiLODScene);
	Durin::EnqueueRenderCommand("CapturePreparedStaticMeshView",
		[&MultiLODScene](Durin::FRHICommandListImmediate& CommandList) {
			Durin::FSceneView View;
			View.ProjectionMatrix = Durin::FMatrix(0.0);
			View.ProjectionMatrix[1][0] = 0.2;
			View.ProjectionMatrix[2][1] = -0.2;
			View.ProjectionMatrix[0][2] = 0.1;
			View.ProjectionMatrix[3][2] = -0.1;
			View.ProjectionMatrix[3][3] = 1.0;
			View.ViewProjectionMatrix = View.ProjectionMatrix;
			View.ViewRect.Width = 800;
			View.ViewRect.Height = 800;
			const Durin::FPreparedStaticMeshView Nonuniform =
				Durin::PrepareStaticMeshView_RenderThread(
					CommandList, MultiLODScene.GetPrimitiveSceneInfos(), View,
					Durin::ERasterMode::Solid);
			ASSERT_EQ(Nonuniform.Primitives.size(), 1u);
			EXPECT_EQ(Nonuniform.Primitives[0].SelectedLODIndex, 1u);
			const Durin::FMatrix4f& NormalToWorld =
				Nonuniform.Primitives[0].NormalToWorld;
			EXPECT_FLOAT_EQ(NormalToWorld[0][0], 1.0f);
			EXPECT_FLOAT_EQ(NormalToWorld[1][1], 2.0f);
			EXPECT_FLOAT_EQ(NormalToWorld[2][2], 0.5f);
		}
	);
	Durin::FlushRenderingCommands();
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(MultiLODScene, Durin::FPrimitiveComponentId(101));
	Durin::FlushRenderingCommands();

	Durin::FSceneTestOwner DegenerateTransformSceneOwner;

	Durin::FScene& DegenerateTransformScene = *DegenerateTransformSceneOwner;
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(DegenerateTransformScene,
		Durin::FPrimitiveComponentId(102),
		std::make_unique<Durin::FStaticMeshSceneProxy>(
			MultiLODRenderData.get(),
			std::vector<Durin::FMaterialRenderProxyRef>{Opaque}),
		Durin::Math::ScaleMatrix(Durin::FVector3(0.0, 1.0, 1.0)));
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(DegenerateTransformScene,
		Durin::FPrimitiveComponentId(103),
		std::make_unique<Durin::FStaticMeshSceneProxy>(
			MultiLODRenderData.get(),
			std::vector<Durin::FMaterialRenderProxyRef>{Opaque}),
		Durin::Math::ScaleMatrix(Durin::FVector3(1.0e-12, 1.0, 1.0)));
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(DegenerateTransformScene);
	Durin::EnqueueRenderCommand("CapturePreparedStaticMeshView",
		[&DegenerateTransformScene](
			Durin::FRHICommandListImmediate& CommandList) {
			const Durin::FPreparedStaticMeshView Prepared =
				Durin::PrepareStaticMeshView_RenderThread(
					CommandList,
					DegenerateTransformScene.GetPrimitiveSceneInfos(),
					Durin::FSceneView{}, Durin::ERasterMode::Solid);
			EXPECT_TRUE(Prepared.Primitives.empty());
			EXPECT_EQ(Prepared.GetNumSections(), 0u);
			EXPECT_EQ(Prepared.RejectedPrimitives, 2u);
		});
	Durin::FlushRenderingCommands();
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(DegenerateTransformScene, Durin::FPrimitiveComponentId(102));
	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(DegenerateTransformScene, Durin::FPrimitiveComponentId(103));
	Durin::FlushRenderingCommands();

	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Id, std::make_unique<Durin::FStaticMeshSceneProxy>(RenderData.get(), std::vector<Durin::FMaterialRenderProxyRef>{Opaque, Masked, Translucent, Opaque}), Durin::FMatrix(1.0));
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	Durin::EnqueueRenderCommand("CapturePreparedStaticMeshView",
		[&Scene](Durin::FRHICommandListImmediate& CommandList) {
			const Durin::FPreparedStaticMeshView Replaced =
				Durin::PrepareStaticMeshView_RenderThread(
					CommandList, Scene.GetPrimitiveSceneInfos(), Durin::FSceneView{},
					Durin::ERasterMode::Solid
				);
			ASSERT_EQ(Replaced.GetNumSections(), 4u);
			EXPECT_EQ(Replaced.Opaque.front().Command->PipelineKey.Rasterizer.FrontFace, Durin::ERHIFrontFace::Clockwise);
		}
	);
	Durin::FlushRenderingCommands();

	Durin::FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, Id);
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	EXPECT_TRUE(Scene.GetPrimitiveSceneInfos().empty());
	Durin::EnqueueRenderCommand("CapturePreparedStaticMeshView",
		[&](Durin::FRHICommandListImmediate& CommandList) {
			EXPECT_EQ(Durin::PrepareStaticMeshView_RenderThread(
				CommandList, Scene.GetPrimitiveSceneInfos(), Durin::FSceneView{},
				Durin::ERasterMode::Solid).GetNumSections(), 0u);
			auto RetainedGeometry = RenderData->LODResources[0].GeometryRecord;
			ASSERT_TRUE(RetainedGeometry);
			std::shared_ptr<const Durin::FCollectedStaticMeshView> Collected;
			Durin::FPreparedStaticMeshView RetainedFrame;
			{
				const auto RetainedProxy = std::make_shared<Durin::FStaticMeshSceneProxy>(RenderData.get(),
					std::vector<Durin::FMaterialRenderProxyRef>{Opaque, Masked, Translucent, Opaque});
				RetainedProxy->SetFeatureLevel(Scene.GetFeatureLevel());
				auto RetainedInfo = std::make_unique<Durin::FPrimitiveSceneInfo>(Durin::FPrimitiveComponentId(710), RetainedProxy, Durin::FMatrix(1.0), &Scene);
				RetainedInfo->AddStaticMeshes();
				Scene.GPUScene->AddPrimitive(*RetainedInfo);
				const std::array<const Durin::FPrimitiveSceneInfo*, 1> RetainedInfos{RetainedInfo.get()};
				Durin::FSceneView SourceView;
				Collected = Durin::CollectStaticMeshView_RenderThread(CommandList, RetainedInfos,
					SourceView, Durin::ERasterMode::Solid);
				RetainedFrame = Durin::PrepareStaticMeshView_RenderThread(CommandList, RetainedInfos,
					SourceView, Durin::ERasterMode::Solid);
				RetainedInfo->SetTransform(Durin::FMatrix(0.0));
				EXPECT_FALSE(RetainedProxy->GetPrimitiveSceneTransform().bAdmissible);
				const auto Singular = Durin::PrepareStaticMeshView_RenderThread(CommandList, RetainedInfos,
					SourceView, Durin::ERasterMode::Solid);
				EXPECT_EQ(Singular.GetNumSections(), 0u);
				const auto Mirrored = Durin::Math::ScaleMatrix(Durin::FVector3(-2.0, 1.0, 1.0));
				RetainedInfo->SetTransform(Mirrored);
				EXPECT_EQ(RetainedProxy->GetLocalToWorld(), Mirrored);
				const auto Updated = Durin::PrepareStaticMeshView_RenderThread(CommandList, RetainedInfos,
					SourceView, Durin::ERasterMode::Solid);
				ASSERT_FALSE(Updated.Primitives.empty());
				EXPECT_DOUBLE_EQ(Updated.Primitives.front().WorldToLocal[0][0], -0.5);
				const auto Captured = Durin::ResolveCollectedStaticMeshView_RenderThread(CommandList, Collected);
				EXPECT_EQ(Captured->Primitives.front().GetBatch(0).Transform.WorldToLocal, Durin::FMatrix(1.0));
				SourceView.ViewLocation = Durin::FVector3(500.0);
				SourceView.DepthConvention = Durin::ESceneDepthConvention::ReversedZ;
				Scene.GPUScene->RemovePrimitive(*RetainedInfo);
			}
			ASSERT_EQ(RetainedFrame.GetNumSections(), 4u);
			EXPECT_EQ(RetainedFrame.Primitives[0].GeometryRecord, RetainedGeometry);
			std::weak_ptr<const Durin::FMeshGeometryRecord> RetiredGeometry = RetainedGeometry;
			const auto OldRecordId = RetainedGeometry->GetRecordId();
			RenderData->ReleaseResources();
			EXPECT_FALSE(RenderData->LODResources[0].GeometryRecord);
			EXPECT_TRUE(RetainedGeometry->GetElements()[0].Vertices.IsValid());
			EXPECT_TRUE(RetainedGeometry->GetElements()[0].Indices.IsValid());
			EXPECT_TRUE(RetainedGeometry->GetBinding()->Declaration);
			ASSERT_TRUE(RenderData->InitResources(CommandList));
			EXPECT_NE(RenderData->LODResources[0].GeometryRecord->GetRecordId(), OldRecordId);
			EXPECT_NE(RenderData->LODResources[0].GeometryRecord->GetBinding(), RetainedGeometry->GetBinding());
			EXPECT_EQ(RetainedGeometry->GetRecordId(), OldRecordId);
			// Scene info/proxy and source view are gone, and asset resources have a
			// new publication. Replaying the captured collection still uses old facts.
			auto Replay = Durin::FinishStaticMeshView(Durin::StartStaticMeshPreparation(
				Durin::ResolveCollectedStaticMeshView_RenderThread(CommandList, Collected)));
			// Source removal invalidates preparation; captured CPU facts are not a historical render submission.
			EXPECT_EQ(Replay.GetNumSections(), 0u);
			RetainedGeometry.reset();
			EXPECT_FALSE(RetiredGeometry.expired());
			EXPECT_TRUE(RetainedFrame.Opaque[0].Command->Vertices.IsValid());
			EXPECT_EQ(RetainedFrame.Primitives[0].GeometryRecord->GetRecordId(), OldRecordId);
			RetainedFrame = {};
			Replay = {};
			EXPECT_FALSE(RetiredGeometry.expired());
			Collected.reset();
			EXPECT_TRUE(RetiredGeometry.expired());
			RenderData->ReleaseResources();
			MultiLODRenderData->ReleaseResources();
			EXPECT_TRUE(std::ranges::none_of(
				MultiLODRenderData->LODResources,
				[](const Durin::FStaticMeshLODResources& LOD) {
					return LOD.IsReadyForRendering();
				}));
		}
	);
	Durin::FlushRenderingCommands();
	DegenerateTransformSceneOwner.Reset();
	MultiLODSceneOwner.Reset();
	GroupingSceneOwner.Reset();
	OrderingSceneOwner.Reset();
	SceneOwner.Reset();
	Durin::FlushRenderingCommands();
	Durin::ShutdownRenderingThread();
	Durin::Testing::ExitTestRHI();
}

TEST(FStaticMeshRenderPreparationVulkanTests,
	PreparesMixedGeometryAcrossRepeatedViews)
{
	if (!Durin::GIsGameThreadIdInitialized)
	{
		Durin::GGameThreadId = Durin::FPlatformLTS::GetCurrentThreadId();
		Durin::GIsGameThreadIdInitialized = true;
	}
	InitializeDObjectSystem();
	ASSERT_EQ(Durin::GDynamicRHI, nullptr);
	Durin::FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::InitializeTestRHI(Durin::Tests::GetVulkanEngineTestInitializationContext());
	ASSERT_NE(Durin::GDynamicRHI, nullptr);
	Durin::InitRenderingThread();

	auto RenderData = MakeRenderData();
	const std::vector<Durin::FMaterialRenderProxyRef> Materials{
		MakeMaterial(Durin::EMaterialBlendMode::Opaque),
		MakeMaterial(Durin::EMaterialBlendMode::Masked),
		MakeMaterial(Durin::EMaterialBlendMode::Translucent),
		MakeMaterial(Durin::EMaterialBlendMode::Opaque, true)};
	Durin::FSceneTestOwner SceneOwner;
	auto& Scene = *SceneOwner;
	Durin::EnqueueRenderCommand("InitializePreparedStaticMeshResources",
		[&](Durin::FRHICommandListImmediate& CommandList) {
			ASSERT_TRUE(RenderData->InitResources(CommandList));
		});
	Durin::FlushRenderingCommands();

	constexpr size_t PrimitiveCount = 4;
	for (size_t Index = 0; Index < PrimitiveCount; ++Index)
	{
		std::unique_ptr<Durin::FPrimitiveSceneProxy> Proxy;
		if (Index % 2 == 0)
		{
			Proxy = std::make_unique<Durin::FStaticMeshSceneProxy>(
				RenderData.get(), Materials);
		}
		else
		{
			Durin::FSplineMeshRenderDynamicData Dynamic{
				.Params = {},
				.LocalBounds = Durin::FBox({-2.0, -2.0, -1.0}, {120.0, 40.0, 20.0})};
			Dynamic.Params.EndPosition = {100.0, 30.0, 10.0};
			Dynamic.Params.EndTangent = {80.0, 0.0, 10.0};
			Dynamic.Params.SourceForwardMin = -1.0;
			Dynamic.Params.SourceForwardMax = 1.0;
			Proxy = std::make_unique<Durin::FSplineMeshSceneProxy>(
				RenderData.get(), Materials, Dynamic);
		}
		Durin::FSceneInterfaceTestAccess::AddPrimitiveProxy(
			Scene, Durin::FPrimitiveComponentId(1000 + Index), std::move(Proxy),
			Durin::FMatrix(1.0));
	}
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);

	Durin::EnqueueRenderCommand("CapturePreparedStaticMeshView",
		[&](Durin::FRHICommandListImmediate& CommandList) {
			for (size_t Frame = 0; Frame < 2; ++Frame)
			{
				const auto Prepared = Durin::PrepareStaticMeshView_RenderThread(
					CommandList, Scene.GetPrimitiveSceneInfos(), Durin::FSceneView{},
					Durin::ERasterMode::Solid);
				ASSERT_EQ(Prepared.Primitives.size(), PrimitiveCount);
				EXPECT_EQ(Prepared.Opaque.size(), 8u);
				EXPECT_EQ(Prepared.Masked.size(), 4u);
				EXPECT_EQ(Prepared.Translucent.size(), 4u);
				EXPECT_EQ(Prepared.RejectedPrimitives, 0u);
				EXPECT_EQ(Prepared.PreparedSplinePrimitives, 2u);
			}
		});
	Durin::FlushRenderingCommands();
	SceneOwner.Reset();
	Durin::FlushRenderingCommands();
	Durin::EnqueueRenderCommand("InitializePreparedStaticMeshResources",
		[&](Durin::FRHICommandListImmediate&) { RenderData->ReleaseResources(); });
	Durin::FlushRenderingCommands();
	Durin::ShutdownRenderingThread();
	Durin::Testing::ExitTestRHI();
}

namespace Durin::Tests
{
	DURIN_IMPLEMENT_MESH_MATERIAL_SHADER(FQualificationVertexShader);
	DURIN_IMPLEMENT_MESH_MATERIAL_SHADER(FForwardQualificationVertexShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDepthCaptureVertexShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDepthCaptureFragmentShader);
}

namespace Durin::Tests
{
	// Own shader setup and terminal compiler shutdown for the entire target.
	class FGeometryQualificationEnvironment final : public testing::Environment
	{
	public:
		auto SetUp() -> void override
		{
			GGameThreadId = FPlatformLTS::GetCurrentThreadId();
			GIsGameThreadIdInitialized = true;
			const auto Root = Testing::CreateTestFixtureDirectory("GeometryQualification");
			std::filesystem::create_directories(Root / "Source");
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::span(reinterpret_cast<const std::byte*>(DepthCaptureSource.data()), DepthCaptureSource.size()), Root / "Source/Depth.slang"));
			FShaderPaths::RegisterMountPoint("/GeometryQualification/", (Root / "Source").generic_string(), (Root / "Cache").generic_string());
			ASSERT_TRUE(RendererPrivate::RegisterMeshVertexFactory(std::make_shared<FQualificationFactory>()));
			ASSERT_TRUE(RendererPrivate::RegisterMeshVertexFactory(std::make_shared<FQualificationFactory>(true)));
			FModuleManager::Get().LoadModuleChecked("ShaderBuild");
			ASSERT_TRUE(PrepareGeometryDepthCaptureShadersSync());
		}
		auto TearDown() -> void override
		{
			// Per-case shutdown would make later cases attempt a forbidden restart.
			GeometryDepthCaptureOutput = {};
			ShutdownAssetCompilingManager();
			FModuleManager::Get().ShutdownModule("ShaderBuild");
		}
	};
	[[maybe_unused]] const auto GeometryEnvironment = testing::AddGlobalTestEnvironment(new FGeometryQualificationEnvironment());
}

namespace
{
	// Every preparation pump owns a complete frame, including early Pending exits.
	class FGeometryQualificationFrame final
	{
	public:
		explicit FGeometryQualificationFrame(Durin::FRHICommandListImmediate& InCommands) : Commands(InCommands)
		{
			++Durin::GRenderFrameCounterRenderThread;
			Commands.GetExecutor().SubmitBeginFrame();
		}
		~FGeometryQualificationFrame()
		{
			Durin::SetViewRenderTelemetrySink(nullptr);
			Commands.GetExecutor().SubmitEndFrame();
		}
	private:
		Durin::FRHICommandListImmediate& Commands;
	};

	auto WaitForRenderCommand(Durin::ERenderCommandFenceMode Mode) -> void
	{
		Durin::FRenderCommandFence Fence;
		Fence.BeginFence(Mode);
		Fence.Wait();
	}

	auto PollGeometryTimings() -> void
	{
		using namespace Durin;
		// Vulkan resolves timestamp queries when it collects completed submissions.
		EnqueueRenderCommand("PollGeometryTimings", [](FRHICommandListImmediate&) {
			GDynamicRHI->RHICollectCompletedResources();
		});
		WaitForRenderCommand(ERenderCommandFenceMode::RenderThread);
	}

	auto ReadVisibilityCounts(const Durin::FInstanceCullingCapture& Capture)
		-> std::optional<Durin::FGPUCullingVisibilityCounts>
	{
		using namespace Durin;
		if (!Capture.PollVisibility) return {};
		FGPUCullingVisibilityCounts Counts;
		auto State = Capture.PollVisibility(Counts);
		for (uint32 Poll = 0; State == ERHIGPUReadbackState::Pending && Poll < 128; ++Poll)
		{
			EnqueueRenderCommand("PollGeometryVisibility", [](FRHICommandListImmediate& Commands) {
				Commands.PollReadbacks();
			});
			WaitForRenderCommand(ERenderCommandFenceMode::RHIThread);
			State = Capture.PollVisibility(Counts);
		}
		EXPECT_EQ(State, ERHIGPUReadbackState::Ready);
		if (State == ERHIGPUReadbackState::Ready) return Counts;
		return {};
	}

	class FGeometryRendererCleanup final
	{
	public:
		explicit FGeometryRendererCleanup(Durin::FModuleTestHarness& InLifecycle) : Lifecycle(InLifecycle) {}
		~FGeometryRendererCleanup()
		{
			Durin::Testing::FScopedTestPhase Phase("RendererCleanup");
			Durin::FlushRenderingCommands();
			Lifecycle.Shutdown();
			Durin::FlushRenderingCommands();
			Durin::ShutdownRenderingThread();
			Durin::Testing::ExitTestRHI();
		}
	private:
		Durin::FModuleTestHarness& Lifecycle;
	};

	auto MakeGeometryTestView(const Durin::FSceneViewInitOptions& Options) -> Durin::FSceneView
	{
		Durin::FSceneView View(Options);
		View.SetViewRectangle(Options.UnconstrainedViewRect);
		return View;
	}

	auto CaptureFirstShadowCascade(Durin::Tests::FPassCapture& Reads, Durin::FByteBuffer& Pixels) -> void
	{
		Reads.TextureCaptures.push_back({"Scene.DirectionalShadow", 0, true,
			[&Pixels](Durin::FRDGBuilder& Graph, const Durin::FRDGTextureParameter& Depth, uint32) {
				ASSERT_EQ(Depth.Range.FirstArrayLayer, 0u);
				ASSERT_EQ(Depth.Range.NumArrayLayers, 1u);
				Durin::Tests::AddDepthReadbackPass(Graph, Depth.Texture, Pixels);
			}});
	}

	struct FGeometryViewCapture
	{
		Durin::FSceneViewRenderOptions Options{};
		uint64* WarmupNanoseconds = nullptr;
		uint64* RecordingNanoseconds = nullptr;
		Durin::FSceneViewStatistics* Statistics = nullptr;
		const Durin::Tests::FPassCapture* Readbacks = nullptr;
		Durin::FInstanceCullingCapture* CullingCapture = nullptr;
		Durin::FRDGCapture* OutGraph = nullptr;
		// Stateless pixel checks can observe the first ready draw. Timed and history-sensitive views warm up separately.
		bool bCaptureFirstReadyFrame = false;
	};

	struct FReleaseMesh
	{
		Durin::FStaticMeshRenderData& Data;
		~FReleaseMesh()
		{
			Durin::EnqueueRenderCommand("ReleasePreparedStaticMeshResources", [this](Durin::FRHICommandListImmediate&) { Data.ReleaseResources(); });
			Durin::FlushRenderingCommands();
		}
	};

	auto RenderPreparedGeometryView(Durin::FRendererModule& Renderer, Durin::FSceneInterface& Scene,
		const Durin::FSceneViewInitOptions& View, const Durin::FRHITextureCreateDesc& TargetDesc,
		const std::function<void()>& BeforeDraw = {},
		const std::function<void(Durin::FRHICommandListImmediate&, Durin::FRHITexture*)>& AfterDraw = {},
		const FGeometryViewCapture& Capture = {}) -> Durin::ERenderViewResult
	{
		using namespace Durin;
		if (Capture.WarmupNanoseconds) *Capture.WarmupNanoseconds = 0;
		if (Capture.RecordingNanoseconds) *Capture.RecordingNanoseconds = 0;
		FTextureRHIRef PendingTarget;
		auto Result = ERenderViewResult::RendererResourcesPending;
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		do
		{
			Durin::Testing::FScopedTestPhase Attempt("GeometryView");
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
				auto Target = std::move(PendingTarget);
				FGeometryQualificationFrame Frame(Commands);
				if (!Target) Target = GDynamicRHI->RHICreateTexture(Commands, TargetDesc);
				if (!Target) { Result = ERenderViewResult::RendererResourcesUnavailable; return; }
				FSceneViewFamily Family(&Scene, View, Capture.Options);
				Family.StatisticsScope = Capture.Statistics ? EViewStatisticsScope::PrimaryView : EViewStatisticsScope::None;
				FRenderResourceAttemptState Preparation;
				std::optional<FRenderPipelinePreparationScope> Resources;
				if (Capture.bCaptureFirstReadyFrame)
				{
					ASSERT_FALSE(View.ViewState.IsValid());
					Resources.emplace(Preparation, FRenderResourceGeneration{});
				}
				else
				{
					const auto Start = std::chrono::steady_clock::now();
					const auto State = Durin::Tests::WarmupView(Renderer, Commands, Family, Target);
					if (Capture.WarmupNanoseconds) *Capture.WarmupNanoseconds += static_cast<uint64>(
						std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - Start).count());
					if (State == ERenderViewResult::RendererResourcesPending)
					{
						PendingTarget = std::move(Target);
						return;
					}
					if (State != ERenderViewResult::Success)
					{ Result = ERenderViewResult::RendererResourcesUnavailable; return; }
				}
				if (BeforeDraw) BeforeDraw();
				if (Capture.Readbacks) Capture.Readbacks->AttachTo(Family);
				if (testing::Test::HasFatalFailure())
				{ Result = ERenderViewResult::RendererResourcesUnavailable; return; }
				Family.bCaptureGraph = Capture.CullingCapture || Capture.OutGraph;
				const auto RecordingStart = std::chrono::steady_clock::now();
				const auto Outcome = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
				Result = Outcome.Result;
				if (Resources && Resources->HasPending() && Result != ERenderViewResult::InvalidOutput)
				{
					Result = ERenderViewResult::RendererResourcesPending;
					PendingTarget = std::move(Target);
					return;
				}
				if (Capture.OutGraph && Result == ERenderViewResult::Success)
				{
					ASSERT_TRUE(Outcome.GraphCapture);
					*Capture.OutGraph = *Outcome.GraphCapture;
				}
				if (Capture.CullingCapture) *Capture.CullingCapture = Outcome.InstanceCulling;
				if (Capture.Statistics && Result == ERenderViewResult::Success)
				{
					ASSERT_EQ(Outcome.PerViewStatistics.size(), 1u);
					*Capture.Statistics = Outcome.PerViewStatistics.front();
				}
				if (Capture.RecordingNanoseconds) *Capture.RecordingNanoseconds += static_cast<uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
					std::chrono::steady_clock::now() - RecordingStart).count());
				if (Result == ERenderViewResult::Success && AfterDraw) AfterDraw(Commands, Target);
			});
			FlushRenderingCommands();
			if (Result != ERenderViewResult::RendererResourcesPending || testing::Test::HasFatalFailure()) break;
			Attempt.SetName("RendererResourcesPending");
			// Only the host yields between frames; the render thread never joins Shader work.
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		} while (std::chrono::steady_clock::now() < Deadline);
		if (Result == ERenderViewResult::RendererResourcesPending)
		{
			EnqueueRenderCommand("CancelPreparedStaticMeshView", [&](FRHICommandListImmediate&) {
				PendingTarget = {};
			});
			FlushRenderingCommands();
		}
		return Result;
	}
}

static void CheckMeshPreparationDuringSchedulerShutdown()
{
	using namespace Durin;
	ASSERT_FALSE(IsTaskSchedulerRunning());
	ASSERT_TRUE(InitializeTaskScheduler(1));
	FThreadEvent Started;
	struct FShutdown { ~FShutdown() { ShutdownTaskScheduler(); } } Shutdown;
	auto Blocker = Tasks::Launch("Hold worker until scheduler closes admission", [&] {
		Started.Trigger();
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (IsTaskSchedulerRunning() && std::chrono::steady_clock::now() < Deadline)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		return !IsTaskSchedulerRunning();
	});
	ASSERT_TRUE(Started.WaitFor(5));
	auto Collected = std::make_shared<FCollectedStaticMeshView>();
	Collected->Primitives.resize(256);
	for (auto& Primitive : Collected->Primitives) Primitive.bPresent = true;
	auto Inputs = std::make_shared<FStaticMeshPreparationInputs>();
	Inputs->Primitives.resize(Collected->Primitives.size());
	Inputs->Collected = std::move(Collected);
	const std::weak_ptr<const FStaticMeshPreparationInputs> Lifetime = Inputs;
	auto Work = StartStaticMeshPreparation(std::move(Inputs));
	EXPECT_EQ(Work.Workers.size(), 2u);
	EXPECT_FALSE(Work.Completion.IsCompleted());
	EXPECT_FALSE(Lifetime.expired());
	ShutdownTaskScheduler();
	EXPECT_TRUE(Blocker.GetResult());
	for (const auto& Worker : Work.Workers) EXPECT_TRUE(Worker.IsCompleted());
	EXPECT_TRUE(Work.Completion.IsCompleted());
	auto Prepared = FinishStaticMeshPreparation(std::move(Work));
	ASSERT_TRUE(Prepared);
	EXPECT_EQ(Prepared->PreparationTaskCount, 2u);
	EXPECT_EQ(Prepared->RejectedPrimitives, 256u);
	EXPECT_TRUE(Lifetime.expired());
}

TEST(FStaticMeshRenderPreparationVulkanTests, SchedulerShutdownDrainsAdmittedMeshPreparation)
{
	// Other Vulkan cases share a process-wide scheduler and may run in any order.
	GTEST_FLAG_SET(death_test_style, "threadsafe");
	EXPECT_EXIT({
		CheckMeshPreparationDuringSchedulerShutdown();
		std::_Exit(testing::Test::HasFailure() ? EXIT_FAILURE : EXIT_SUCCESS);
	}, testing::ExitedWithCode(EXIT_SUCCESS), "");
}

TEST(FStaticMeshRenderPreparationVulkanTests, QualifiesIndependentMultiBatchGeometryAndFactory)
{
	using namespace Durin;
	using namespace Durin::Tests;
	GGameThreadId = FPlatformLTS::GetCurrentThreadId();
	GIsGameThreadIdInitialized = true;
	InitializeDObjectSystem();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(InitializeAssetRuntime());
	ASSERT_TRUE(RefreshTestAssetRegistry());
	FModuleManager::Get().LoadModule("RenderCore");

	Durin::Testing::InitializeTestRHI(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness RendererLifecycle("GeometryQualification");
	RendererLifecycle.Start(Renderer);
	struct FRendererCleanup
	{
		FModuleTestHarness& Lifecycle;
		~FRendererCleanup()
		{
			FlushRenderingCommands();
			Lifecycle.Shutdown();
			ShutdownRenderingThread();
			FRHICommandListImmediate::Get().SwitchPipeline(ERHIPipeline::None);
			Durin::Testing::ExitTestRHI();
		}
	} Cleanup{RendererLifecycle};
	ASSERT_TRUE(DMaterial::InitDefaultMaterials());
	struct FDefaultCleanup { ~FDefaultCleanup() { DMaterial::ShutdownDefaultMaterials(); } } DefaultCleanup;
	FSceneTestOwner Owner;
	auto& Scene = *Owner;
	const auto Opaque = MakeMaterial(EMaterialBlendMode::Opaque, true);
	const auto Masked = MakeMaterial(EMaterialBlendMode::Masked, true);
	std::array<FProceduralGeometry, 2> Geometries;
	std::array<Durin::Testing::FMaterialTestState, 2> Materials;
	std::shared_ptr<const FStaticMeshPreparationInputs> FrozenInput;
	FPreparedStaticMeshView FrozenExpected;
	EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& CommandList) {
		Materials[0] = {.StaticProperties = Opaque->GetMaterialNoFallback(Opaque->GetFeatureLevel())->GetRenderingThreadProperties(), .ShaderMap = Opaque->GetMaterialNoFallback(Opaque->GetFeatureLevel())->GetRenderingThreadShaderMap()};
		Materials[1] = {.StaticProperties = Masked->GetMaterialNoFallback(Masked->GetFeatureLevel())->GetRenderingThreadProperties(), .ShaderMap = Masked->GetMaterialNoFallback(Masked->GetFeatureLevel())->GetRenderingThreadShaderMap()};
		// Keep the entry-point collision that previously substituted the
		// generated Local vertex stage for this independent factory's shader.
		for (const auto& Material : Materials)
		{
			ASSERT_TRUE(Material.ShaderMap);
			const auto& Program = *Material.ShaderMap;
			const auto& Type = FQualificationVertexShader::StaticType();
			ASSERT_TRUE(Program.FindShaderIndex(Type, GetQualificationType(), 0));
			ASSERT_TRUE(Program.FindShaderIndex(Type, GetQualificationType(), 1));
			EXPECT_FALSE(Program.FindShaderIndex(Type, GetForwardQualificationType(), 0));
			EXPECT_FALSE(Program.FindShaderIndex(Type, GetQualificationType(), 2));
			ASSERT_TRUE(std::ranges::any_of(Material.ShaderMap->CompiledShaders,
				[](const FShaderCode& Shader) {
					return Shader.Frequency == EShaderFrequency::Vertex
						&& Shader.SourceEntryPoint == FQualificationVertexShader::StaticType().GetEntryPoint();
				}));
		}
		Geometries[0] = FProceduralGeometry::Create(CommandList, 1, false);
		Geometries[1] = FProceduralGeometry::Create(CommandList, 2, true,
			ETestTriangleLayout::SideBySide, {0.05f, 0.0f, 0.0f, 0.8f});
	});
	FlushRenderingCommands();
	// Change only this independent factory's vertex permutation. Both preparations use the same
	// material program, fragment shader, geometry declaration and GBuffer state.
	{
		std::array<FRenderResourceAttemptState, 2> Attempts;
		std::array<FGraphicsPipelineStateRef, 2> PSOs;
		std::array<FGraphicsPipelineStateInitializer, 2> Initializers;
		std::array<RendererPrivate::FMeshPassShaderBindings, 2> PreparedPipelines;
		EnqueueRenderCommand("PrepareMaterialVertexVariants", [&](FRHICommandListImmediate& Commands) {
			using namespace RendererPrivate;
			const auto& Binding = *Geometries[1].Binding;
			const auto& Processor = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::GBuffer);
			for (size_t Index = 0; Index < PSOs.size(); ++Index)
			{
				FRenderPipelinePreparationScope Preparation(Attempts[Index], {});
				const FQualificationFactory Factory(false, static_cast<uint32>(Index));
				const FMeshPassProcessorBatch Batch{*Materials[0].StaticProperties, Factory, {}, EGeometryTopology::TriangleList, {}, true};
				FMeshPassShaders Shaders;
				const auto Result = Processor.PrepareShaders(Batch, Materials[0].ShaderMap, Shaders);
				ASSERT_TRUE(Result) << Result.error();
				auto& Pipeline = PreparedPipelines[Index];
				ASSERT_TRUE(Processor.PreparePipeline(Batch, Shaders, Binding.Declaration, Pipeline));
				ASSERT_TRUE(Processor.BuildPSOInitializer(Batch, Shaders, Binding.Declaration, Initializers[Index]));
				PSOs[Index] = PipelineStateCache::GetAndOrCreateGraphicsPipelineState(Commands, Initializers[Index]);
				ASSERT_TRUE(PSOs[Index]);
			}
		});
		FlushRenderingCommands();
		ASSERT_TRUE(PSOs[0] && PSOs[1]);
		ASSERT_EQ(PSOs[0]->Wait(), ERHIPipelineState::Ready);
		ASSERT_EQ(PSOs[1]->Wait(), ERHIPipelineState::Ready);
		EXPECT_NE(PSOs[0]->GetRHIPipeline(), PSOs[1]->GetRHIPipeline());
		const auto First = BuildGraphicsPipelineStateKey(Initializers[0], GDynamicRHI->RHIGetCapabilities());
		ASSERT_TRUE(First);
		const auto Changed = BuildGraphicsPipelineStateKey(Initializers[1], GDynamicRHI->RHIGetCapabilities());
		ASSERT_TRUE(Changed);
		EXPECT_NE(First->VertexShaderHash, Changed->VertexShaderHash);
		Initializers[1].BoundShaders.VertexShader = Initializers[0].BoundShaders.VertexShader;
		EXPECT_EQ(BuildGraphicsPipelineStateKey(Initializers[1], GDynamicRHI->RHIGetCapabilities()), First);
	}
	for (size_t I = 0; I < Geometries.size(); ++I)
	{
		auto Proxy = std::make_unique<FProceduralProxy>();
		Proxy->Geometry = Geometries[I]; Proxy->Materials = {Opaque, Masked}; Proxy->bReverse = I == 1;
		FSceneInterfaceTestAccess::AddPrimitiveProxy(Scene, FPrimitiveComponentId(100 + I), std::move(Proxy), FMatrix(1.0));
	}
	FlushRenderingCommands();
	FPreparedStaticMeshView Snapshot;
	EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& CommandList) {
		FSceneView View;
		View.ViewRect.Width = 192; View.ViewRect.Height = 108;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		Scene.UpdateAllPrimitiveSceneInfos();
		const auto Visible = PrepareSceneVisibility(Scene, View);
		ASSERT_EQ(Visible.SceneInfos.size(), 2u);
		Snapshot = PrepareStaticMeshView_RenderThread(CommandList, Visible.SceneInfos, View, ERasterMode::Solid);
		ASSERT_EQ(Snapshot.Primitives.size(), 4u);
		EXPECT_EQ(Snapshot.PublishedGeometryElements, 0u);
		EXPECT_EQ(Snapshot.DynamicGeometryInputValidations, 4u);
		EXPECT_EQ(Snapshot.VisibleCandidates, 2u);
		EXPECT_EQ(Snapshot.PreparedLocalPrimitives, 2u);
		EXPECT_EQ(Snapshot.RejectedPrimitives, 0u);
		ASSERT_EQ(Snapshot.GetNumSections(), 4u);
		EXPECT_EQ(Snapshot.Opaque.size(), 2u);
		EXPECT_EQ(Snapshot.Masked.size(), 2u);
		EXPECT_EQ(Snapshot.Opaque[0].MaterialUniformIndex, Snapshot.Opaque[1].MaterialUniformIndex);
		EXPECT_EQ(Snapshot.Masked[0].MaterialUniformIndex, Snapshot.Masked[1].MaterialUniformIndex);
		for (uint32 Group = 0; Group < Snapshot.MaterialUniformGroups.size(); ++Group)
			EXPECT_EQ(Snapshot.GetDraw(Snapshot.MaterialUniformGroups[Group].RepresentativeDraw).MaterialUniformIndex, Group);
		EXPECT_GE(Snapshot.Opaque.front().Command->SectionIndex, uint64{1} << 48);
		EXPECT_GE(Snapshot.Primitives.front().BatchId, uint64{1} << 40);
		EXPECT_EQ(Snapshot.Masked.front().Command->Geometry.FirstElement, 3u);
		EXPECT_EQ(Snapshot.Masked.front().Command->Geometry.FirstInstance, 2u);
		EXPECT_EQ(Snapshot.Masked.front().Command->Geometry.InstanceCount, 2u);
		// An independent factory opts into the same persistent path without an asset.
		auto PublishedProxy = std::make_shared<FProceduralProxy>();
		PublishedProxy->SetFeatureLevel(Scene.GetFeatureLevel());
		PublishedProxy->Geometry = Geometries[1];
		PublishedProxy->Materials = {Opaque, Masked};
		PublishedProxy->bReverse = true;
		ASSERT_TRUE(PublishedProxy->PublishGeometry());
		// Retained sections share the proxy buffer. A transform update changes its contents before binding.
		struct FRetainedProxy final : FPrimitiveSceneProxy
		{
			FMeshGeometryRecord::FRef Record;
			Durin::FBox GetLocalBounds() const override { return Durin::FBox({-1,-1,0}, {1,1,1}); }
			void DrawStaticElements(FStaticPrimitiveDrawInterface* PDI) const override
			{
				FMeshBatch Batch;
				Batch.GeometryRecord = Record;
				Batch.FactoryKey = Record->GetBinding()->GetFactoryKey();
				Batch.SegmentIndex = 0;
				PDI->DrawMesh(Batch, 1.f);
			}
		};
		auto Retained = std::make_shared<FRetainedProxy>();
		Retained->Record = PublishedProxy->Publications.front();
		FPrimitiveSceneInfo RetainedInfo(FPrimitiveComponentId(102), Retained, FMatrix(1.0));
		RetainedInfo.AddStaticMeshes();
		const auto Initial = RetainedInfo.GetPrimitiveUniformBuffer();
		ASSERT_TRUE(Initial.Buffer);
		EXPECT_EQ(static_cast<FRHIUniformBuffer*>(Initial.Buffer)->GetLifetimeUsage(), ERHIBufferLifetimeUsage::MultiFrame);
		const auto BeforeMove = CommandList.WaitAndGetNumRecordedCommands();
		FMatrix Moved(1.0);
		Moved[3].x = 0.25;
		RetainedInfo.SetTransform(Moved);
		EXPECT_GT(CommandList.WaitAndGetNumRecordedCommands(), BeforeMove);
		const auto AfterMove = CommandList.WaitAndGetNumRecordedCommands();
		RetainedInfo.SetTransform(Moved);
		EXPECT_EQ(RetainedInfo.GetPrimitiveUniformBuffer().Buffer, Initial.Buffer);
		EXPECT_EQ(CommandList.WaitAndGetNumRecordedCommands(), AfterMove);
		FPrimitiveSceneInfo PublishedInfo(FPrimitiveComponentId(101), PublishedProxy, FMatrix(1.0));
		const std::array<const FPrimitiveSceneInfo*, 1> PublishedInfos{&PublishedInfo};
		const auto CapturedPublished = CollectStaticMeshView_RenderThread(CommandList, PublishedInfos, View, ERasterMode::Solid);
		const auto QueriesBeforeReplay = FQualificationFactory::SupportQueries.load(std::memory_order_relaxed);
		FStaticMeshPreparationCache FrozenCache;
		FMeshDrawDescriptionCache TemplateCache;
		TemplateCache.BeginSubmission();
		FrozenCache.Commands = &TemplateCache;
		FrozenInput = ResolveCollectedStaticMeshView_RenderThread(CommandList, CapturedPublished, &FrozenCache);
		const auto PublishedView = PrepareStaticMeshInputs(*FrozenInput);
		ASSERT_EQ(PublishedView.Primitives.size(), 2u);
		for (const auto& Batch : PublishedView.Primitives)
		{
			ASSERT_TRUE(Batch.PrimitiveUniform.ResourceOwner);
			EXPECT_EQ(static_cast<FRHIUniformBuffer*>(Batch.PrimitiveUniform.Buffer)->GetLifetimeUsage(), ERHIBufferLifetimeUsage::SingleFrame);
		}
		EXPECT_NE(PublishedView.Primitives.front().PrimitiveUniform.Buffer, PublishedView.Primitives.back().PrimitiveUniform.Buffer);
		FrozenExpected = PublishedView;
		EXPECT_EQ(FQualificationFactory::SupportQueries.load(std::memory_order_relaxed), QueriesBeforeReplay);
		ASSERT_GT(QueriesBeforeReplay, 0u);
		FrozenInput = ResolveCollectedStaticMeshView_RenderThread(CommandList,
			CollectStaticMeshView_RenderThread(CommandList, Visible.SceneInfos, View, ERasterMode::Solid), &FrozenCache);
		FrozenExpected = PrepareStaticMeshInputs(*FrozenInput);
		ASSERT_TRUE(IsTaskSchedulerRunning());
		const std::vector<const FPrimitiveSceneInfo*> RepeatedDynamic(64, Visible.SceneInfos.front());
		const auto DynamicCollected = CollectStaticMeshView_RenderThread(CommandList, RepeatedDynamic, View, ERasterMode::Solid);
		ASSERT_EQ(DynamicCollected->Primitives.size(), RepeatedDynamic.size());
		const auto& ReferenceBatches = FrozenInput->Collected->Primitives.front().Batches;
		for (const auto& Primitive : DynamicCollected->Primitives)
		{
			ASSERT_EQ(Primitive.Batches.size(), ReferenceBatches.size());
			for (size_t Index = 0; Index < Primitive.Batches.size(); ++Index)
			{
				const auto& Actual = Primitive.Batches[Index].Elements;
				const auto& Expected = ReferenceBatches[Index].Elements;
				ASSERT_EQ(Actual.size(), Expected.size());
				for (size_t Element = 0; Element < Actual.size(); ++Element)
				{
					EXPECT_EQ(Actual[Element].InputOutcome, Expected[Element].InputOutcome);
					EXPECT_EQ(Actual[Element].bSupportsPreparation, Expected[Element].bSupportsPreparation);
					EXPECT_EQ(Actual[Element].bSupportsGBuffer, Expected[Element].bSupportsGBuffer);
				}
			}
		}

		std::vector<FMeshViewPreparationInput> LODInputs;
		for (size_t Index = 0; Index < 1536; ++Index)
			LODInputs.push_back({Index % 5 == 0 ? FBox{} : Visible.SceneInfos.front()->GetWorldBounds(),
				Index % 3 == 0 ? std::optional<FMeshLODSelectionSnapshot>{}
					: FMeshLODSelectionSnapshot{{0.5f, false}, {0.25f, Index % 2 == 0}, {0.0f, true}}});
		for (auto Mode : {EViewLODMode::ForceLOD0, View.Settings.Mode.LODMode})
		{
			auto LODView = View;
			LODView.Settings.Mode.LODMode = Mode;
			const auto SerialFacts = PrepareMeshViewFacts(LODInputs, LODView, false);
			const auto WorkerFacts = PrepareMeshViewFacts(LODInputs, LODView);
			EXPECT_GT(WorkerFacts.TaskCount, 0u);
			EXPECT_LE(WorkerFacts.TaskCount, 8u);
			ASSERT_EQ(WorkerFacts.Primitives.size(), SerialFacts.Primitives.size());
			for (size_t Index = 0; Index < WorkerFacts.Primitives.size(); ++Index)
			{
				const auto& Actual = WorkerFacts.Primitives[Index];
				const auto& Expected = SerialFacts.Primitives[Index];
				EXPECT_EQ(Actual.Projected.Status, Expected.Projected.Status);
				EXPECT_FLOAT_EQ(Actual.Projected.NormalizedScreenSize, Expected.Projected.NormalizedScreenSize);
				ASSERT_EQ(Actual.LOD.has_value(), Expected.LOD.has_value());
				if (Actual.LOD)
				{
					EXPECT_EQ(Actual.LOD->Requested, Expected.LOD->Requested);
					EXPECT_EQ(Actual.LOD->Selected, Expected.LOD->Selected);
					if (Mode == EViewLODMode::ForceLOD0) EXPECT_EQ(Actual.LOD->Requested, 0u);
				}
			}
		}
		std::vector<FPrimitiveBounds> VisibilityInputs;
		std::vector<FPrimitiveFlagsCompact> VisibilityFlags;
		for (size_t Index = 0; Index < 6144; ++Index)
		{
			const auto Bounds = Index % 3 == 0 ? FBox{}
				: Index % 3 == 1 ? FBox(FVector3(1e9), FVector3(1e9 + 1))
				: Visible.SceneInfos.front()->GetWorldBounds();
			VisibilityInputs.push_back({FBoxSphereBounds(Bounds)});
			VisibilityFlags.push_back({Index % 4 != 0});
		}
		auto VisibilityView = View;
		VisibilityView.Settings.Mode.VisibilityMode = EViewVisibilityMode::Normal;
		const auto SerialVisibility = ClassifySceneVisibility(VisibilityInputs, VisibilityFlags, VisibilityView, false);
		const auto TaskVisibility = ClassifySceneVisibility(VisibilityInputs, VisibilityFlags, VisibilityView);
		EXPECT_GT(TaskVisibility.TaskCount, 0u);
		EXPECT_LE(TaskVisibility.TaskCount, 8u);
		EXPECT_EQ(TaskVisibility.Primitives, SerialVisibility.Primitives);
		EXPECT_EQ(TaskVisibility.Primitives.front(), EPrimitiveVisibilityClassification::Hidden);
		EXPECT_EQ(TaskVisibility.Primitives[3], EPrimitiveVisibilityClassification::VisibleInvalidBoundsFallback);
		auto InvalidVisibilityView = VisibilityView;
		InvalidVisibilityView.ViewProjectionMatrix = FMatrix(0.0);
		const auto InvalidVisibility = ClassifySceneVisibility(VisibilityInputs, VisibilityFlags, InvalidVisibilityView);
		EXPECT_EQ(InvalidVisibility.Primitives, ClassifySceneVisibility(VisibilityInputs, VisibilityFlags, InvalidVisibilityView, false).Primitives);
		EXPECT_EQ(InvalidVisibility.Primitives[1], EPrimitiveVisibilityClassification::VisibleInvalidViewFallback);
		EXPECT_EQ(ClassifySceneVisibility({}, {}, View).TaskCount, 0u);
		auto Small = FinishStaticMeshPreparation(StartStaticMeshPreparation(FrozenInput));
		ASSERT_TRUE(Small);
		EXPECT_EQ(Small->PreparationTaskCount, 0u);
		auto LargeCollected = std::make_shared<FCollectedStaticMeshView>(*FrozenInput->Collected);
		auto LargeInputs = std::make_shared<FStaticMeshPreparationInputs>(*FrozenInput);
		LargeCollected->Primitives.clear();
		LargeInputs->Primitives.clear();
		for (size_t Index = 0; Index < 1536; ++Index)
		{
			const size_t Source = Index % FrozenInput->Primitives.size();
			LargeCollected->Primitives.push_back(FrozenInput->Collected->Primitives[Source]);
			LargeCollected->Primitives.back().Id = FPrimitiveComponentId(10000 + Index);
			LargeInputs->Primitives.push_back(FrozenInput->Primitives[Source]);
		}
		LargeInputs->Collected = LargeCollected;
		const auto LargeExpected = PrepareStaticMeshInputs(*LargeInputs);
		auto Work = StartStaticMeshPreparation(LargeInputs);
		EXPECT_EQ(Work.Workers.size(), 8u);
		ASSERT_TRUE(Work.Completion.Wait());
		ASSERT_TRUE(Work.Completion.IsCompleted());
		ASSERT_TRUE(Work.Completion.GetResult());
		EXPECT_EQ(Work.Completion.GetResult()->PreparationTaskCount, 12u);
		auto Parallel = FinishStaticMeshPreparation(std::move(Work));
		ASSERT_TRUE(Parallel);
		EXPECT_EQ(Parallel->PreparationTaskCount, 12u);
		ASSERT_EQ(Parallel->GetNumSections(), LargeExpected.GetNumSections());
		EXPECT_EQ(Parallel->SubmissionOutcomes, LargeExpected.SubmissionOutcomes);
		EXPECT_EQ(Parallel->SelectedTriangles, LargeExpected.SelectedTriangles);
		for (uint32 Index = 0; Index < Parallel->GetNumSections(); ++Index)
		{
			EXPECT_EQ(Parallel->GetDraw(Index).SortKey, LargeExpected.GetDraw(Index).SortKey);
			EXPECT_EQ(Parallel->GetDraw(Index).PrimitiveIndex, LargeExpected.GetDraw(Index).PrimitiveIndex);
			EXPECT_EQ(Parallel->GetDraw(Index).ResolvedIndex, LargeExpected.GetDraw(Index).ResolvedIndex);
			EXPECT_EQ(Parallel->GetDraw(Index).MaterialUniformIndex, LargeExpected.GetDraw(Index).MaterialUniformIndex);
		}
		Tasks::FCancellationToken Cancellation;
		Cancellation.Cancel();
		for (auto Policy : {EStaticMeshPreparationPolicy::Inline, EStaticMeshPreparationPolicy::Tasks})
		{
			auto Canceled = FinishStaticMeshPreparation(StartStaticMeshPreparation(LargeInputs, Policy, [&Cancellation] { return Cancellation.IsCanceled(); }));
			ASSERT_FALSE(Canceled);
			EXPECT_EQ(Canceled.error().Code, EStaticMeshPreparationFailure::Canceled);
		}
		Tasks::FCancellationToken LateCancellation;
		auto CanceledWork = StartStaticMeshPreparation(LargeInputs, EStaticMeshPreparationPolicy::Tasks,
			[&LateCancellation] { return LateCancellation.IsCanceled(); });
		LateCancellation.Cancel();
		auto Canceled = FinishStaticMeshPreparation(std::move(CanceledWork));
		ASSERT_FALSE(Canceled);
		EXPECT_EQ(Canceled.error().Code, EStaticMeshPreparationFailure::Canceled);

		FStaticMeshPreparationWork FailedWork;
		FailedWork.Completion = Tasks::Launch("MeshPreparationFailure",
			[]() -> std::expected<FPreparedStaticMeshView, FStaticMeshPreparationError> {
				return std::unexpected(FStaticMeshPreparationError{.Code = EStaticMeshPreparationFailure::MissingChunk});
			});
		auto Failed = FinishStaticMeshPreparation(std::move(FailedWork));
		ASSERT_FALSE(Failed);
		EXPECT_EQ(Failed.error().Code, EStaticMeshPreparationFailure::MissingChunk);
		EXPECT_EQ(Failed.error().ChunkIndex, 0u);
		std::vector<Durin::Tasks::FTask> AbandonedWorkers;
		Durin::Tasks::FTask AbandonedCompletion;
		{
			auto Abandoned = StartStaticMeshPreparation(LargeInputs, EStaticMeshPreparationPolicy::Tasks);
			AbandonedWorkers = Abandoned.Workers;
			AbandonedCompletion = Abandoned.Completion;
		}
		ASSERT_EQ(AbandonedWorkers.size(), 8u);
		for (const auto& Worker : AbandonedWorkers) EXPECT_TRUE(Worker.IsCompleted());
		EXPECT_TRUE(AbandonedCompletion.IsCompleted());
		ASSERT_EQ(PublishedView.GetNumSections(), 2u);
		EXPECT_EQ(PublishedView.DynamicGeometryInputValidations, 0u);
		EXPECT_EQ(PublishedView.PublishedGeometryElements, 2u);
		for (uint32 I = 0; I < PublishedView.GetNumSections(); ++I)
		{
			const auto& Actual = PublishedView.GetDraw(I);
			const auto& Family = Actual.Command->Pass == EMeshBasePass::Opaque ? Snapshot.Opaque : Snapshot.Masked;
			const auto Expected = std::ranges::find_if(Family, [&](const auto& Draw) {
				return Snapshot.Primitives[Draw.PrimitiveIndex].PrimitiveId == FPrimitiveComponentId(101);
			});
			ASSERT_NE(Expected, Family.end());
			EXPECT_EQ(Actual.SortKey, Expected->SortKey);
			EXPECT_EQ(Actual.Command->PipelineKey, Expected->Command->PipelineKey);
			EXPECT_EQ(Actual.Command->Geometry.FirstInstance, Expected->Command->Geometry.FirstInstance);
			EXPECT_EQ(Actual.Command->Vertices.Buffer, Expected->Command->Vertices.Buffer);
		}
		const auto PublishedShadow = PrepareStaticMeshView_RenderThread(CommandList, PublishedInfos, View,
			ERasterMode::Solid, ERenderPreparationMode::ShadowDepth);
		EXPECT_EQ(PublishedShadow.GetNumSections(), 1u);
		EXPECT_EQ(PublishedShadow.DynamicGeometryInputValidations, 0u);
		const auto Shadow = PrepareStaticMeshView_RenderThread(CommandList, Visible.SceneInfos, View, ERasterMode::Solid, ERenderPreparationMode::ShadowDepth);
		EXPECT_EQ(Shadow.GetNumSections(), 2u);
		EXPECT_EQ(Shadow.SubmissionOutcomes[static_cast<size_t>(EGeometrySubmissionOutcome::Excluded)], 2u);
		auto Invalid = *Geometries[0].Binding;
		Invalid.Streams[0].Offset = Invalid.Streams[0].VertexBuffer->GetSize();
		EXPECT_EQ(Invalid.ValidateInputs(Snapshot.Opaque.front().Command->Geometry), EGeometrySubmissionOutcome::InvalidSubmission);
		Invalid = *Geometries[0].Binding;
		Invalid.DeclarationElements[0].Stride = 1;
		EXPECT_EQ(Invalid.ValidateInputs(Snapshot.Opaque.front().Command->Geometry), EGeometrySubmissionOutcome::InvalidSubmission);
		const auto MissingProxy = std::make_shared<FProceduralProxy>();
		MissingProxy->SetFeatureLevel(Scene.GetFeatureLevel());
		MissingProxy->Geometry = Geometries[0];
		MissingProxy->Geometry.Binding = std::make_shared<FProceduralBinding>(*Geometries[0].Binding);
		MissingProxy->Geometry.Binding->Streams.clear();
		MissingProxy->Materials = {Opaque, Masked};
		FPrimitiveSceneInfo MissingInfo(FPrimitiveComponentId(900), MissingProxy, FMatrix(1.0));
		const std::array<FPrimitiveSceneInfo*, 1> MissingInfos{&MissingInfo};
		const auto Missing = PrepareStaticMeshView_RenderThread(CommandList, MissingInfos, View, ERasterMode::Solid);
		EXPECT_TRUE(Missing.HasResourceFailure());
		EXPECT_EQ(Missing.GetNumSections(), 0u);
		EXPECT_EQ(Missing.SubmissionOutcomes[static_cast<size_t>(EGeometrySubmissionOutcome::ResourceFailure)], 2u);
	});
	FlushRenderingCommands();
	FSceneViewInitOptions InitialView;
	InitialView.UnconstrainedViewRect.Width = 192; InitialView.UnconstrainedViewRect.Height = 108;
	InitialView.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
	for (auto Mode : {ERenderMode::Unlit, ERenderMode::Lit})
	{
		InitialView.Settings.Mode.RenderMode = Mode;
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, Scene, InitialView,
			FRHITextureCreateDesc::Create2D("IndependentGeometryColor", 192, 108, EPixelFormat::SRGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)),
			ERenderViewResult::Success);
	}

	ASSERT_TRUE(FrozenInput);
	{
		// Both render-thread preparation caches are already gone.
		// Independent worker results own their scratch and share only const inputs.
		std::array<FPreparedStaticMeshView, 3> WorkerResults;
		std::array<std::jthread, 2> Workers;
		for (size_t Index = 0; Index < Workers.size(); ++Index)
			Workers[Index] = std::jthread([&, Index] { WorkerResults[Index] = PrepareStaticMeshInputs(*FrozenInput); });
		for (auto& Worker : Workers) Worker.join();
		ASSERT_GE(FrozenInput->Collected->Primitives.size(), 2u);
		std::vector<FStaticMeshPreparationChunk> Chunks(2);
		// Arrival order is deliberately the opposite of primitive order.
		Workers[0] = std::jthread([&] { Chunks[0] = PrepareStaticMeshInputChunk(FrozenInput, 1,
			FrozenInput->Collected->Primitives.size() - 1); });
		Workers[1] = std::jthread([&] { Chunks[1] = PrepareStaticMeshInputChunk(FrozenInput, 0, 1); });
		for (auto& Worker : Workers) Worker.join();
		auto Merged = MergeStaticMeshPreparationChunks(std::move(Chunks));
		ASSERT_TRUE(Merged);
		WorkerResults[2] = std::move(*Merged);
		auto FirstChunk = PrepareStaticMeshInputChunk(FrozenInput, 0, 1);
		const auto Missing = MergeStaticMeshPreparationChunks({FirstChunk});
		ASSERT_FALSE(Missing);
		EXPECT_EQ(Missing.error(), EStaticMeshPreparationMergeError::IncompleteCoverage);
		const auto Duplicate = MergeStaticMeshPreparationChunks({FirstChunk, FirstChunk});
		ASSERT_FALSE(Duplicate);
		EXPECT_EQ(Duplicate.error(), EStaticMeshPreparationMergeError::IncompleteCoverage);
		FirstChunk.Inputs = std::make_shared<FStaticMeshPreparationInputs>(*FrozenInput);
		const auto Mismatched = MergeStaticMeshPreparationChunks({FirstChunk, PrepareStaticMeshInputChunk(FrozenInput, 1, 1)});
		ASSERT_FALSE(Mismatched);
		EXPECT_EQ(Mismatched.error(), EStaticMeshPreparationMergeError::MismatchedInputs);
		const auto NoChunks = MergeStaticMeshPreparationChunks({});
		ASSERT_FALSE(NoChunks);
		EXPECT_EQ(NoChunks.error(), EStaticMeshPreparationMergeError::EmptyChunks);
		auto EmptyInputs = std::make_shared<FStaticMeshPreparationInputs>();
		EmptyInputs->Collected = std::make_shared<const FCollectedStaticMeshView>();
		const auto Empty = MergeStaticMeshPreparationChunks({PrepareStaticMeshInputChunk(EmptyInputs, 0, 0)});
		ASSERT_TRUE(Empty);
		EXPECT_EQ(Empty->GetNumSections(), 0u);
		for (const auto& Actual : WorkerResults)
		{
			ASSERT_EQ(Actual.GetNumSections(), FrozenExpected.GetNumSections());
			EXPECT_EQ(Actual.SubmissionOutcomes, FrozenExpected.SubmissionOutcomes);
			EXPECT_EQ(Actual.SelectedTriangles, FrozenExpected.SelectedTriangles);
			EXPECT_EQ(Actual.DrawDescriptionBuilds, FrozenExpected.DrawDescriptionBuilds);
			EXPECT_EQ(Actual.VisibleCandidates, FrozenExpected.VisibleCandidates);
			EXPECT_EQ(Actual.OpaqueInputStateGroups, FrozenExpected.OpaqueInputStateGroups);
			EXPECT_EQ(Actual.MaterialUniformGroups.size(), FrozenExpected.MaterialUniformGroups.size());
			for (uint32 Index = 0; Index < Actual.GetNumSections(); ++Index)
			{
				EXPECT_EQ(Actual.GetDraw(Index).SortKey, FrozenExpected.GetDraw(Index).SortKey);
				EXPECT_EQ(Actual.GetDraw(Index).PrimitiveIndex, FrozenExpected.GetDraw(Index).PrimitiveIndex);
				EXPECT_EQ(Actual.GetDraw(Index).ResolvedIndex, FrozenExpected.GetDraw(Index).ResolvedIndex);
				EXPECT_EQ(Actual.GetDraw(Index).Command, FrozenExpected.GetDraw(Index).Command);
				EXPECT_EQ(Actual.GetDraw(Index).MaterialUniformIndex, FrozenExpected.GetDraw(Index).MaterialUniformIndex);
			}
		}
	}
	FrozenInput.reset();
	FrozenExpected = {};

	// A local transform reference and an independently compiled factory must agree.
	FSceneTestOwner ReferenceOwner;
	FSceneTestOwner DeformedOwner;
	for (size_t I = 0; I < 2; ++I)
	{
		auto& PairScene = I == 0 ? *ReferenceOwner : *DeformedOwner;
		auto Proxy = std::make_unique<FProceduralProxy>();
		Proxy->Geometry = Geometries[I]; Proxy->Materials = {Masked, Opaque};
		FMatrix Transform(1.0);
		if (I == 0)
		{
			Transform[0][0] = Transform[1][1] = Transform[2][2] = 0.8;
			Transform[3][0] = 0.05;
		}
		FSceneInterfaceTestAccess::AddPrimitiveProxy(PairScene, FPrimitiveComponentId(200), std::move(Proxy), Transform);
		FDirectionalLightSceneData Light;
		Light.Intensity = 3.0f;
		ASSERT_NE(PublishLightForTest<FDirectionalLightSceneProxy>(PairScene, FLightComponentId(1), Light), nullptr);
	}
	FlushRenderingCommands();
	FSceneViewInitOptions View;
	View.UnconstrainedViewRect.Width = 1920; View.UnconstrainedViewRect.Height = 1080;
	View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
	View.Settings.DirectionalShadow.Candidate = EDirectionalShadowCandidate::SingleMap;
	for (auto Mode : {ERenderMode::Unlit, ERenderMode::Lit})
	{
		View.Settings.Mode.RenderMode = Mode;
		std::array<FByteBuffer, 2> Pixels;
		std::array<std::array<FByteBuffer, 5>, 2> Attachments;
		std::array<FByteBuffer, 2> ShadowPixels;
		for (size_t I = 0; I < 2; ++I)
		{
			Durin::Tests::FPassCapture Reads;
			if (Mode == ERenderMode::Lit)
			{
				CaptureFirstShadowCascade(Reads, ShadowPixels[I]);
				Reads.PostRenderBasePass = [&Pixels = Attachments[I]](FRDGBuilder& Graph, const FGBufferGraphOutput& Output) {
					AddGBufferReadbackPass(Graph, Output, {&Pixels[0], &Pixels[1], &Pixels[2], &Pixels[3]});
					AddDepthReadbackPass(Graph, Output.Depth, Pixels[4]);
				};
			}
			const auto Desc = FRHITextureCreateDesc::Create2D("GeometryParity", 1920, 1080, EPixelFormat::SRGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
			const auto Result = RenderPreparedGeometryView(Renderer, I == 0 ? *ReferenceOwner : *DeformedOwner,
				View, Desc, {}, [&](FRHICommandListImmediate& Commands, FRHITexture* Target) {
				ReadGeometryTexture(Commands, Target, Pixels[I]);
			}, {.Readbacks = &Reads});
			ASSERT_EQ(Result, ERenderViewResult::Success);
		}
		ASSERT_EQ(Pixels[0].size(), Pixels[1].size());
		ASSERT_EQ(Pixels[0].size(), 1920u * 1080u * 4u);
		size_t OutsideTolerance = 0;
		uint32 MaxError = 0;
		for (size_t Pixel = 0; Pixel < Pixels[0].size(); Pixel += 4)
		{
			uint32 Error = 0;
			for (size_t Channel = 0; Channel < 4; ++Channel)
				Error = std::max(Error, static_cast<uint32>(std::abs(std::to_integer<int>(Pixels[0][Pixel + Channel]) - std::to_integer<int>(Pixels[1][Pixel + Channel]))));
			MaxError = std::max(MaxError, Error); OutsideTolerance += Error > 2;
		}
		EXPECT_LE(MaxError, 8u);
		EXPECT_LE(OutsideTolerance, 1920u * 1080u / 1000u);
		if (Mode == ERenderMode::Lit)
		{
			for (size_t A = 0; A < 5; ++A)
			{
				ASSERT_EQ(Attachments[0][A].size(), 1920u * 1080u * (A == 3 ? 8u : 4u)) << A;
				ASSERT_EQ(Attachments[0][A].size(), Attachments[1][A].size()) << A;
			}
			size_t Covered = 0;
			for (size_t Offset = 0; Offset < Attachments[0][4].size(); Offset += sizeof(float))
			{
				float Depth[2];
				for (size_t I = 0; I < 2; ++I) std::memcpy(&Depth[I], Attachments[I][4].data() + Offset, sizeof(float));
				ASSERT_TRUE(std::isfinite(Depth[0]) && std::isfinite(Depth[1]));
				ASSERT_EQ(Depth[0] < 1.0f, Depth[1] < 1.0f) << Offset;
				if (Depth[0] >= 1.0f) continue;
				++Covered;
				ASSERT_NEAR(Depth[0], Depth[1], 1e-5f) << Offset;
				// These constant material values have identical quantized encodings;
				// exact comparison is stricter than the frozen float-channel allowance.
				for (size_t A = 0; A < 4; ++A)
					for (size_t Byte = 0; Byte < 4; ++Byte)
						ASSERT_EQ(Attachments[0][A][Offset + Byte], Attachments[1][A][Offset + Byte]) << A << ":" << Offset;
			}
			ASSERT_FALSE(ShadowPixels[0].empty());
			ASSERT_EQ(ShadowPixels[0].size(), ShadowPixels[1].size());
			size_t ShadowCovered = 0;
			for (size_t Offset = 0; Offset < ShadowPixels[0].size(); Offset += sizeof(float))
			{
				float Depth[2];
				for (size_t I = 0; I < 2; ++I) std::memcpy(&Depth[I], ShadowPixels[I].data() + Offset, sizeof(float));
				ASSERT_EQ(Depth[0] < 1.0f, Depth[1] < 1.0f) << Offset;
				ASSERT_NEAR(Depth[0], Depth[1], 1e-5f) << Offset;
				ShadowCovered += Depth[0] < 1.0f;
			}
			EXPECT_GT(ShadowCovered, 100u);
			EXPECT_GT(Covered, 1000u);
			EXPECT_LT(Covered, 1920u * 1080u / 2u);
		}
	}

	ReferenceOwner.Reset(); DeformedOwner.Reset();
	// A forward-only factory skips deferred opaque draws and still participates in translucency and shadows.
	FSceneTestOwner ForwardOwner;
	FProceduralGeometry ForwardGeometry;
	const auto Translucent = MakeMaterial(EMaterialBlendMode::Translucent, true);
	Durin::Testing::FMaterialTestState TranslucentData;
	EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
		ForwardGeometry = FProceduralGeometry::Create(Commands, 500, true);
		ForwardGeometry.Binding->bForwardOnly = true;
		TranslucentData = {.StaticProperties = Translucent->GetMaterialNoFallback(Translucent->GetFeatureLevel())->GetRenderingThreadProperties(), .ShaderMap = Translucent->GetMaterialNoFallback(Translucent->GetFeatureLevel())->GetRenderingThreadShaderMap()};
	});
	FlushRenderingCommands();
	FDirectionalLightSceneData ForwardLight;
	ForwardLight.Intensity = 3.0f;
	ASSERT_NE(PublishLightForTest<FDirectionalLightSceneProxy>(*ForwardOwner, FLightComponentId(2), ForwardLight), nullptr);
	struct FPassCase { bool LocalFactory; std::optional<EMeshCollectionPurpose> FailedPurpose; };
	for (const auto [LocalFactory, FailedPurpose] : {FPassCase{true, {}}, FPassCase{false, {}},
		FPassCase{false, EMeshCollectionPurpose::Shadow}, FPassCase{false, EMeshCollectionPurpose::Receiver}, FPassCase{false, {}}})
	{
		auto Proxy = std::make_unique<FProceduralProxy>();
		Proxy->Geometry = LocalFactory ? Geometries[0] : ForwardGeometry;
		Proxy->Materials = {Opaque, Translucent};
		Proxy->FailedPurpose = FailedPurpose;
		const bool FailShadow = FailedPurpose == EMeshCollectionPurpose::Shadow;
		ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*ForwardOwner, FPrimitiveComponentId(FailedPurpose ? 301 : 300), std::move(Proxy), FMatrix(1.0)));
		FlushRenderingCommands();
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
			FSceneView View;
			View.ViewRect.Width = 192; View.ViewRect.Height = 108;
			View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
			View.Settings.Mode.RenderMode = ERenderMode::Lit;
			View.Settings.DirectionalShadow.Candidate = EDirectionalShadowCandidate::SingleMap;
			ForwardOwner->UpdateAllPrimitiveSceneInfos();
			const auto Prepared = PrepareStaticMeshView_RenderThread(Commands, ForwardOwner->GetPrimitiveSceneInfos(), View, ERasterMode::Solid);
			EXPECT_EQ(Prepared.HasResourceFailure(), FailedPurpose == EMeshCollectionPurpose::Receiver);
			EXPECT_FALSE(Prepared.bPreparationFailed);
			ASSERT_EQ(Prepared.Opaque.size(), LocalFactory ? 1u : 0u);
			ASSERT_EQ(Prepared.Translucent.size(), FailedPurpose ? 2u : 1u);
			if (LocalFactory) EXPECT_TRUE(Prepared.Opaque[0].Command->bSupportsGBuffer);
			const auto GBufferQueries = FQualificationFactory::GBufferQueries.load(std::memory_order_relaxed);
			const auto Shadow = PrepareStaticMeshView_RenderThread(Commands, ForwardOwner->GetPrimitiveSceneInfos(), View, ERasterMode::Solid, ERenderPreparationMode::ShadowDepth);
			EXPECT_EQ(Shadow.HasResourceFailure(), FailShadow);
			EXPECT_EQ(FQualificationFactory::GBufferQueries.load(std::memory_order_relaxed), GBufferQueries);
		});
		FlushRenderingCommands();
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = 192; View.UnconstrainedViewRect.Height = 108;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		View.Settings.Mode.RenderMode = ERenderMode::Lit;
		View.Settings.DirectionalShadow.Candidate = EDirectionalShadowCandidate::SingleMap;
		static FViewRenderTelemetry Telemetry;
		Telemetry = {};
		FRDGCapture Graph;
		const auto TargetDesc = FRHITextureCreateDesc::Create2D("ForwardOnlyGeometry", 192, 108, EPixelFormat::SRGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource);
		const auto Result = RenderPreparedGeometryView(Renderer, *ForwardOwner, View, TargetDesc,
			[] {
				SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) { Telemetry = Value; });
			}, {}, {.OutGraph = FailedPurpose ? nullptr : &Graph});
		ASSERT_EQ(Result, ERenderViewResult::Success);
		if (FailedPurpose)
		{
			EXPECT_EQ(Telemetry.StaticMesh.WithheldPrimitives, FailShadow ? 0u : 1u);
			EXPECT_EQ(Telemetry.CombinedTranslucentGeometryDraws, 2u);
			EXPECT_EQ(Telemetry.StaticMesh.StaticMeshSuccessfulDraws, 2u);
			EXPECT_EQ(Telemetry.DirectionalShadow.ShadowSuccessfulDraws, FailShadow ? 1u : 2u);
			EXPECT_EQ(Telemetry.DirectionalShadow.ShadowCascades[0].WithheldPrimitives, FailShadow ? 1u : 0u);
			FSceneInterfaceTestAccess::RemovePrimitiveProxy(*ForwardOwner, FPrimitiveComponentId(301));
			continue;
		}
		EXPECT_EQ(std::ranges::find(Graph.Passes, "Scene.RetainedForward", &FRDGPassCapture::Name), Graph.Passes.end());
		EXPECT_EQ(Telemetry.GBuffer.GBufferSuccessfulDraws, LocalFactory ? 1u : 0u);
		EXPECT_EQ(Telemetry.CombinedTranslucentGeometryDraws, 1u);
		EXPECT_EQ(Telemetry.StaticMesh.NativeDrawSubmissions, LocalFactory ? 2u : 1u);
		EXPECT_EQ(Telemetry.DirectionalShadow.ShadowPreparationFailures, 0u);
		EXPECT_EQ(Telemetry.DirectionalShadow.ShadowSuccessfulDraws, 1u);
	}
	{
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = 192;
		View.UnconstrainedViewRect.Height = 108;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		View.Settings.Mode.RenderMode = ERenderMode::Unlit;
		const auto Desc = FRHITextureCreateDesc::Create2D("ExplicitForward", 192, 108, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource);
		static FViewRenderTelemetry Telemetry;
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *ForwardOwner, View, Desc, [] {
			SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) { Telemetry = Value; });
		}), ERenderViewResult::Success);
		EXPECT_EQ(Telemetry.StaticMesh.StaticMeshSuccessfulDraws, 2u);
		EXPECT_EQ(Telemetry.GBuffer.GBufferSuccessfulDraws, 0u);
	}
	auto* DefaultInstance = DMaterialInstanceDynamic::Create(DMaterial::GetDefaultMaterial());
	ASSERT_TRUE(DefaultInstance);
	const auto InstanceProxy = DefaultInstance->GetRenderProxy();
	enum class EPublication { Pending, MissingGBufferShader, MissingTranslucentShader, SharedDefault, Ready };
	for (const auto Publication : {EPublication::Pending, EPublication::MissingGBufferShader, EPublication::MissingTranslucentShader, EPublication::SharedDefault, EPublication::Ready})
	{
		auto Proxy = std::make_unique<FProceduralProxy>();
		Proxy->Geometry = Geometries[0];
		Proxy->Materials = {Opaque, Translucent};
		const bool bMissingTranslucent = Publication == EPublication::MissingTranslucentShader;
		auto Primary = bMissingTranslucent ? TranslucentData : Materials[0];
		Primary.bIsCompiling = Publication == EPublication::Pending;
		if (Publication == EPublication::MissingGBufferShader || bMissingTranslucent)
		{
			auto Map = std::make_shared<FMaterialShaderMap>(*Primary.ShaderMap);
			// Keep the required variants complete while making only this pass fail shader lookup.
			for (size_t Index = 0; Index < Map->CompilationOutput.Entries.size(); ++Index)
				if (Map->CompilationOutput.Entries[Index].Shader.ShaderType == (bMissingTranslucent ? "FSurfaceFragmentShader" : "FGBufferFragmentShader"))
					Map->CompiledShaders[Index].SourceEntryPoint = "MissingPassShader";
			ASSERT_TRUE(Map->IsComplete(Map->RequiredEntries));
			Primary.ShaderMap = std::move(Map);
		}
		if (Publication == EPublication::SharedDefault) Proxy->Materials[0] = InstanceProxy;
		else if (Publication != EPublication::Ready)
		{
			auto& Slot = Proxy->Materials[bMissingTranslucent ? 1 : 0];
			Slot = MakeRefCount<FMaterialRenderProxy>();
			if (Primary.bIsCompiling) Primary.ShaderMap.reset();
				Durin::Testing::QueueMaterialTestState(*Slot, std::move(Primary));
		}
		const auto Authored = Materials[0].ShaderMap;
		ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*ForwardOwner, FPrimitiveComponentId(300), std::move(Proxy), FMatrix(1.0)));
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = 192; View.UnconstrainedViewRect.Height = 108;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		View.Settings.Mode.RenderMode = ERenderMode::Lit;
		View.Settings.DirectionalShadow.Candidate = EDirectionalShadowCandidate::SingleMap;
		EnqueueRenderCommand("SelectMeshPassMaterial", [&](FRHICommandListImmediate& Commands) {
			ForwardOwner->UpdateAllPrimitiveSceneInfos();
			const auto Prepared = PrepareStaticMeshView_RenderThread(Commands, ForwardOwner->GetPrimitiveSceneInfos(), FSceneView(View), ERasterMode::Solid);
			ASSERT_EQ(Prepared.Opaque.size(), 1u);
			EXPECT_EQ(Prepared.Opaque.front().Command->Material->GetRenderingThreadShaderMap() == Authored, bMissingTranslucent || Publication == EPublication::Ready);
			EXPECT_EQ(Prepared.Translucent.size(), bMissingTranslucent ? 0u : 1u);
			if (Publication == EPublication::MissingGBufferShader || Publication == EPublication::SharedDefault)
			{
				const auto Shadow = PrepareStaticMeshView_RenderThread(Commands, ForwardOwner->GetPrimitiveSceneInfos(), FSceneView(View),
					ERasterMode::Solid, ERenderPreparationMode::ShadowDepth);
				ASSERT_EQ(Shadow.Opaque.size(), 1u);
				const auto* DefaultProxy = FMaterialRenderProxy::GetDefaultMaterial_RenderThread(FSceneInterface::GetDefaultFeatureLevel());
				ASSERT_TRUE(DefaultProxy);
				const auto* Default = DefaultProxy->GetMaterialNoFallback(DefaultProxy->GetFeatureLevel());
				ASSERT_NE(Default, nullptr);
				EXPECT_EQ(Shadow.Opaque.front().Command->Material->GetRenderingThreadShaderMap(), Default->GetRenderingThreadShaderMap());
				EXPECT_EQ(&Shadow.Opaque.front().Command->MaterialRenderProxy->GetUniformExpressionCache(), &DefaultProxy->GetUniformExpressionCache());
				EXPECT_EQ(Shadow.Opaque.front().Command->MaterialRenderProxy.GetReference(), DefaultProxy);
				if (Publication == EPublication::SharedDefault)
				{
					EXPECT_EQ(Prepared.Opaque.front().Command->Material.get(), Default);
					EXPECT_EQ(Prepared.Opaque.front().Command->MaterialRenderProxy.GetReference(), InstanceProxy.GetReference());
				}
				else EXPECT_EQ(Shadow.Opaque.front().Command->PipelineKey.Rasterizer.CullMode, ERHICullMode::None);
			}
		});
		FlushRenderingCommands();
		const auto Desc = FRHITextureCreateDesc::Create2D("MeshPassFallback", 192, 108, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource);
		static FViewRenderTelemetry Telemetry;
		Telemetry = {};
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *ForwardOwner, View, Desc,
			[&] {
				SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) { Telemetry = Value; });
			}), ERenderViewResult::Success);
		EXPECT_EQ(Telemetry.StaticMesh.WithheldPrimitives, 0u);
		EXPECT_EQ(Telemetry.CombinedTranslucentGeometryDraws, bMissingTranslucent ? 0u : 1u);
		EXPECT_EQ(Telemetry.GBuffer.GBufferSuccessfulDraws, 1u);
		EXPECT_EQ(Telemetry.StaticMesh.StaticMeshSuccessfulDraws, bMissingTranslucent ? 0u : 1u);
	}
	ForwardOwner.Reset();
	FlushRenderingCommands();
	ForwardGeometry = {};
	// Replacement and detach cannot invalidate retained frame bindings/resources.
	auto OldBuffer = Snapshot.Opaque.front().Command->Vertices.Buffer;
	for (uint64 Cycle = 0; Cycle < 100; ++Cycle)
	{
		const std::weak_ptr<const FVertexFactoryInputBinding> Retired = Geometries[0].Binding;
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& CommandList) {
			Geometries[0] = FProceduralGeometry::Create(CommandList, Cycle + 3, false);
		});
		FlushRenderingCommands();
		auto Proxy = std::make_unique<FProceduralProxy>();
		Proxy->Geometry = Geometries[0]; Proxy->Materials = {Masked, Opaque};
		ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(100), std::move(Proxy), FMatrix(1.0)));
		Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
		EXPECT_EQ(Scene.GetPrimitiveSceneInfos().size(), 2u);
		if (Cycle > 0) EXPECT_TRUE(Retired.expired()) << Cycle;
	}
	EXPECT_EQ(Snapshot.Opaque.front().Command->Vertices.Buffer, OldBuffer);
	EXPECT_NE(Geometries[0].Vertices.Buffer, OldBuffer);
	EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
		auto Collected = CollectStaticMeshView_RenderThread(Commands, Scene.GetPrimitiveSceneInfos(), MakeGeometryTestView(InitialView), ERasterMode::Solid);
		FrozenInput = ResolveCollectedStaticMeshView_RenderThread(Commands, std::move(Collected));
	});
	FlushRenderingCommands();
	ASSERT_TRUE(FrozenInput);
	ASSERT_EQ(FrozenInput->Collected->Primitives.size(), 2u);
	const auto Membership = FrozenInput->Collected->Primitives.front().SceneInfo;
	ASSERT_TRUE(Membership.IsSceneBound());
	const std::weak_ptr<const FVertexFactoryInputBinding> Binding = Geometries[0].Binding;
	Owner.Reset();
	FlushRenderingCommands();
	OldBuffer = {};
	Snapshot = {};
	Geometries = {};
	EXPECT_TRUE(Membership.GPUScene.expired());
	EXPECT_FALSE(Binding.expired());
	{
		auto Work = StartStaticMeshPreparation(std::move(FrozenInput), EStaticMeshPreparationPolicy::Tasks);
		ASSERT_EQ(Work.Workers.size(), 1u);
		auto Prepared = FinishStaticMeshPreparation(std::move(Work));
		ASSERT_TRUE(Prepared);
		ASSERT_EQ(Prepared->GetNumSections(), 4u);
		EXPECT_FALSE(Prepared->HasResourceFailure());
		EXPECT_TRUE(std::ranges::any_of(Prepared->Primitives, [&](const auto& Primitive) {
			return Primitive.CollectedBinding == Binding.lock() && Primitive.PrimitiveId == FPrimitiveComponentId(100);
		}));
	}
	EXPECT_TRUE(Binding.expired());
}

TEST(FMaterialAnimationVulkanTests, DynamicBatchesReflectResourceAndNumericUpdates)
{
	using namespace Durin;
	using namespace Durin::Tests;
	InitializeDObjectSystem();
	if (!FAssetCompilingManager::Get().IsAcceptingRequests())
		InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(InitializeAssetRuntime());
	ASSERT_TRUE(RefreshTestAssetRegistry());
	FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::InitializeTestRHI(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("EarlyMeshCommands");
	Lifecycle.Start(Renderer);
	FGeometryRendererCleanup Cleanup(Lifecycle);
	{
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Sample(
			NewObject<DMaterialExpressionTextureSampleParameter2D>());
		Sample->Id = FGuid::NewGuid();
		Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "EarlyCommandTexture"};
		TStrongObjectPtr<DMaterialExpressionScalarParameter> Brightness(
			NewObject<DMaterialExpressionScalarParameter>());
		Brightness->Id = FGuid::NewGuid();
		Brightness->Metadata = {.Id = FGuid::NewGuid(), .Name = "EarlyCommandBrightness"};
		Brightness->DefaultValue = 1.0f;
		TStrongObjectPtr<DMaterialExpressionMultiply> Product(NewObject<DMaterialExpressionMultiply>());
		Product->Id = FGuid::NewGuid();

		Product->A = {Sample.Get(), 1};
		Product->B = {Brightness.Get()};
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_BaseColor) = {Product.Get()};
		const std::array<DMaterialExpression*, 3> Expressions{Sample.Get(), Brightness.Get(), Product.Get()};
		ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
		FinishTestAssetCompilation(*Material);
		ASSERT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
		FSceneTestOwner Owner;
		FProceduralGeometry Geometry;
		std::array<FMeshGeometryRecord::FRef, 2> Publications;
		FTextureReference Reference;
		std::array<FTextureRHIRef, 2> Textures;
		const auto MaterialProxy = Material->GetRenderProxy();
		const FMaterialFieldKey TextureParameterKey(Sample->Metadata.Name.ToString());
		const FMaterialFieldKey BrightnessParameterKey(Brightness->Metadata.Name.ToString());
		TStrongObjectPtr<DMaterialInstanceDynamic> Bright(DMaterialInstanceDynamic::Create(Material.Get()));
		ASSERT_TRUE(Bright);
		const auto BrightProxy = Bright->GetRenderProxy();
		uint32 TextureIndex = 0, BrightnessIndex = 0;
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
			const std::array<std::array<uint8, 4>, 2> Colors{{{255, 0, 0, 255}, {0, 255, 0, 255}}};
			for (size_t Index = 0; Index < Textures.size(); ++Index)
			{
				Textures[Index] = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("EarlyCommandTexture", 1, 1, EPixelFormat::RGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::ShaderResource));
				ASSERT_TRUE(Textures[Index]);
				Commands.UpdateTexture2D(Textures[Index], 0, 0,
					{0, 0, 0, 0, 1, 1}, 4, std::as_bytes(std::span(Colors[Index])));
				Commands.Transition(std::array{Durin::FRHITransitionInfo{
					Textures[Index], {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
					Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead}});
			}
			Reference.SetReferencedTexture_RenderThread(Textures[0]);
			ASSERT_TRUE(MaterialProxy->EvaluateUniformExpressions_RenderThread());
			const auto& CurrentData = MaterialProxy->GetUniformExpressionCache();
			const auto& Fields = CurrentData.Representation.GetLayout().Fields;
			TextureIndex = static_cast<uint32>(std::ranges::find(Fields, TextureParameterKey, &FMaterialRenderField::ParameterId) - Fields.begin());
			BrightnessIndex = static_cast<uint32>(std::ranges::find(Fields, BrightnessParameterKey, &FMaterialRenderField::ParameterId) - Fields.begin());
			ASSERT_LT(TextureIndex, Fields.size());
			ASSERT_LT(BrightnessIndex, Fields.size());
			FMaterialTextureValue Texture;
			Texture.TextureReference = Reference.GetTextureReferenceRHI();
			MaterialProxy->UpdateParameter_RenderThread(TextureIndex, Texture);
			BrightProxy->UpdateParameter_RenderThread(TextureIndex, Texture);
			FProceduralProxy Proxy;
			Proxy.Geometry = FProceduralGeometry::Create(Commands, 1, false);
			Proxy.Materials = {MaterialProxy, MaterialProxy};
			ASSERT_TRUE(Proxy.PublishGeometry());
			Geometry = Proxy.Geometry;
			Publications = Proxy.Publications;
		});
		FlushRenderingCommands();
		FMatrix Transform(1.0);
		auto Publish = [&](const FMaterialRenderProxyRef& FirstSection) {
			auto Proxy = std::make_unique<FProceduralProxy>();
			Proxy->Geometry = Geometry;
			Proxy->Publications = Publications;
			Proxy->Materials = {FirstSection, MaterialProxy};
			EXPECT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Owner,
				FPrimitiveComponentId(410), std::move(Proxy), Transform, true));
			FlushRenderingCommands();
		};
		Publish(MaterialProxy);
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = 192; View.UnconstrainedViewRect.Height = 108;
		View.Settings.Mode.RenderMode = ERenderMode::Unlit;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		View.MaterialTimeSeconds = 0;
		// Initial command creation belongs to asynchronous loading. The observed
		// sequence starts warm, then mutates only bindings/values, never shader programs.
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Owner, View,
			FRHITextureCreateDesc::Create2D("EarlyCommandPreparation", 192, 108, EPixelFormat::SRGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)),
			ERenderViewResult::Success);
		std::array<FByteBuffer, 12> Pixels;

		const auto WarmPSOs = GDynamicRHI->RHIGetPipelineCacheStatistics().GraphicsPipelines.NativeCreations;
		static FViewRenderTelemetry Telemetry;
		for (size_t Frame = 0; Frame < Pixels.size(); ++Frame)
		{
			if (Frame == 5)
			{
				EnqueueRenderCommand("ChangeBrightness", [&](FRHICommandListImmediate&) {
					MaterialProxy->UpdateParameter_RenderThread(BrightnessIndex, 0.5f);
					MaterialProxy->UpdateParameter_RenderThread(BrightnessIndex, 0.25f);
				});
				FlushRenderingCommands();
				Publish(MaterialProxy);
			}
			if (Frame == 6) { Transform = Math::ScaleMatrix(FVector3(0.5)); Owner->UpdatePrimitiveTransform(FPrimitiveComponentId(410), Transform); }
			if (Frame == 8) Owner->UpdatePrimitiveVisibility(FPrimitiveComponentId(410), false);
			if (Frame == 9) Owner->UpdatePrimitiveVisibility(FPrimitiveComponentId(410), true);
			if (Frame == 10)
			{
				EnqueueRenderCommand("ChangeSampler", [&](FRHICommandListImmediate&) {
					FMaterialTextureValue Texture;
					Texture.TextureReference = Reference.GetTextureReferenceRHI();
					Texture.SamplerState.MagFilter = EMaterialSamplerMagFilter::Nearest;
					MaterialProxy->UpdateParameter_RenderThread(TextureIndex, Texture);
				});
				FlushRenderingCommands();
				Publish(MaterialProxy);
			}
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
				if (Frame == 2) Reference.SetReferencedTexture_RenderThread(Textures[1]);
				if (Frame == 4) Reference.Clear_RenderThread();
				View.MaterialTimeSeconds = Frame;
				const auto Target = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("EarlyCommandOutput", 192, 108, EPixelFormat::SRGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy));
				SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) { Telemetry = Value; });
				FGeometryQualificationFrame FrameScope(Commands);
				const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Durin::FSceneViewFamily(&*Owner, View), Target).Result;
				SetViewRenderTelemetrySink(nullptr);
				ASSERT_EQ(Result, ERenderViewResult::Success);
				ReadGeometryTexture(Commands, Target, Pixels[Frame]);
			});
			FlushRenderingCommands();
			ASSERT_EQ(Pixels[Frame].size(), 192u * 108u * 4u) << Frame;
			// The provider supplies geometry during collection, so each frame builds its own draws.
			EXPECT_EQ(Telemetry.StaticMesh.PersistentCommandHits, 0u) << Frame;
			if (Frame == 8)
			{
				EXPECT_EQ(Telemetry.StaticMesh.StaticMeshSuccessfulDraws, 0u);
				EXPECT_NE(Pixels[Frame], Pixels[Frame - 1]);
			}
			else if (Frame == 5)
			{
				// Replacing the primitive replaces the resource owner, even with the same component ID.
				EXPECT_NE(Pixels[Frame], Pixels[Frame - 1]);
			}
			else if (Frame == 2 || Frame == 4)
			{
				// Stable texture references resolve their new target/fallback while recording.
				EXPECT_NE(Pixels[Frame], Pixels[Frame - 1]);
			}
			else if (Frame == 6)
			{
				EXPECT_NE(Pixels[Frame], Pixels[Frame - 1]);
			}
			else if (Frame == 0 || Frame == 1 || Frame == 3 || Frame == 7 || Frame == 9 || Frame == 11)
			{
				EXPECT_EQ(Telemetry.StaticMesh.PrimitiveUniformUploads, 0u) << Frame;
				if (Frame != 0) EXPECT_EQ(Pixels[Frame], Pixels[Frame == 9 ? 7 : Frame - 1]) << Frame;
			}
			else
			{
				if (Frame == 10) EXPECT_EQ(Pixels[Frame], Pixels[Frame - 1]);
				else if (Frame != 0) EXPECT_NE(Pixels[Frame], Pixels[Frame - 1]) << Frame;
			}
			EXPECT_EQ(GDynamicRHI->RHIGetPipelineCacheStatistics().GraphicsPipelines.NativeCreations, WarmPSOs) << Frame;
			if (Frame == 6) EXPECT_EQ(Telemetry.StaticMesh.PrimitiveUniformUploads, 0u);
		}
		Transform = FMatrix(1.0);
		Publish(BrightProxy);
		FByteBuffer Mixed;
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Owner, View,
			FRHITextureCreateDesc::Create2D("MixedMaterialPublications", 192, 108, EPixelFormat::SRGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy),
			{}, [&](FRHICommandListImmediate& Commands, FRHITexture* Target) { ReadGeometryTexture(Commands, Target, Mixed); }),
			ERenderViewResult::Success);
		ASSERT_EQ(Mixed.size(), Pixels[4].size());
		auto Expected = Pixels[5];
		for (size_t Row = 0; Row < 108; ++Row)
			std::copy_n(Pixels[4].begin() + Row * 192 * 4, 96 * 4, Expected.begin() + Row * 192 * 4);
		EXPECT_NE(Expected, Pixels[4]);
		EXPECT_NE(Expected, Pixels[5]);
		EXPECT_TRUE(Mixed == Expected);
		Owner.Reset();
		FlushRenderingCommands();
	}

}

TEST(FMaterialAnimationVulkanTests, MaterialTimeChangesPixelsWithoutReplacingCachedCommands)
{
	using namespace Durin;
	using namespace Durin::Tests;
	InitializeDObjectSystem();
	if (!FAssetCompilingManager::Get().IsAcceptingRequests())
		InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(InitializeAssetRuntime());
	ASSERT_TRUE(RefreshTestAssetRegistry());
	FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::InitializeTestRHI(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness RendererLifecycle("MaterialTimeQualification");
	RendererLifecycle.Start(Renderer);
	FGeometryRendererCleanup Cleanup(RendererLifecycle);
	{
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		TStrongObjectPtr<DMaterialExpressionTime> Time(NewObject<DMaterialExpressionTime>());
		Time->Id = FGuid::NewGuid();
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_BaseColor) = {Time.Get()};
		const std::array<DMaterialExpression*, 1> Expressions{Time.Get()};
		ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
		FinishTestAssetCompilation(*Material);
		ASSERT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
		FSceneTestOwner Owner;
		auto Proxy = std::make_unique<FProceduralProxy>();
		const auto MaterialProxy = Material->GetRenderProxy();
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
			Proxy->Geometry = FProceduralGeometry::Create(Commands, 1, false);
			Proxy->Materials = {MaterialProxy, MaterialProxy};
			ASSERT_TRUE(Proxy->PublishGeometry());
		});
		FlushRenderingCommands();
		FSceneInterfaceTestAccess::AddPrimitiveProxy(*Owner,
			FPrimitiveComponentId(400), std::move(Proxy), FMatrix(1.0));
		FlushRenderingCommands();
		FSceneViewInitOptions PreparedView;
		PreparedView.UnconstrainedViewRect.Width = 192; PreparedView.UnconstrainedViewRect.Height = 108;
		PreparedView.Settings.Mode.RenderMode = ERenderMode::Unlit;
		PreparedView.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		PreparedView.MaterialTimeSeconds = 0.125;
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Owner, PreparedView,
			FRHITextureCreateDesc::Create2D("MaterialTimePreparation", 192, 108, EPixelFormat::SRGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)),
			ERenderViewResult::Success);
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
			FSceneViewInitOptions View;
			View.UnconstrainedViewRect.Width = 192; View.UnconstrainedViewRect.Height = 108;
			View.Settings.Mode.RenderMode = ERenderMode::Unlit;
			View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
			const auto Target = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("MaterialTime", 192, 108, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy));
			std::array<FByteBuffer, 3> Pixels;
			FPreparedStaticMeshView First;
			FMeshDrawDescriptionCache Templates;
			const std::array Times{0.125, 0.75, 0.125};
			for (size_t Frame = 0; Frame < Times.size(); ++Frame)
			{
				View.MaterialTimeSeconds = Times[Frame];
				FGeometryQualificationFrame FrameScope(Commands);
				Templates.BeginSubmission();
				FStaticMeshPreparationCache Cache;
				Cache.Commands = &Templates;
				Owner->UpdateAllPrimitiveSceneInfos();
				const auto Prepared = PrepareStaticMeshView_RenderThread(Commands,
					Owner->GetPrimitiveSceneInfos(), MakeGeometryTestView(View), ERasterMode::Solid, ERenderPreparationMode::Full, &Cache);
				Templates.EndSubmission();
				ASSERT_EQ(Prepared.Opaque.size(), 2u);
				if (Frame == 0) First = Prepared;
				else for (size_t Draw = 0; Draw < First.Opaque.size(); ++Draw)
					EXPECT_EQ(First.Opaque[Draw].Command, Prepared.Opaque[Draw].Command);
				ASSERT_EQ(Renderer.RenderViewFamily_RenderThread(Commands, Durin::FSceneViewFamily(&*Owner, View), Target).Result, ERenderViewResult::Success);
				ReadGeometryTexture(Commands, Target, Pixels[Frame]);
			}
			ASSERT_EQ(Pixels[0].size(), 192u * 108u * 4u);
			ASSERT_EQ(Pixels[0].size(), Pixels[1].size());
			EXPECT_EQ(Pixels[0], Pixels[2]);
			size_t BrighterPixels = 0;
			for (size_t Pixel = 0; Pixel < Pixels[0].size(); Pixel += 4)
				BrighterPixels += std::to_integer<int>(Pixels[1][Pixel])
					> std::to_integer<int>(Pixels[0][Pixel]) + 32;
			EXPECT_GT(BrighterPixels, 1000u);
		});
		FlushRenderingCommands();
		Owner.Reset();
	}

}

TEST(FStaticMeshRenderPreparationVulkanTests, FamilyPacksAllChannelVisibleLightsPerView)
{
	using namespace Durin;
	using namespace Durin::Tests;
	InitializeDObjectSystem();
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(InitializeAssetRuntime());
	ASSERT_TRUE(RefreshTestAssetRegistry());
	FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::InitializeTestRHI(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("FamilySortedLights");
	Lifecycle.Start(Renderer);
	FGeometryRendererCleanup Cleanup(Lifecycle);
	FSceneTestOwner Scene;
	const auto* SharedSun = PublishLightForTest<FDirectionalLightSceneProxy>(*Scene, FLightComponentId(50),
		FDirectionalLightSceneData{.Direction = {0, 0, -7}, .Intensity = 1, .ForwardShadingPriority = 1});
	const auto* AlternateSun = PublishLightForTest<FDirectionalLightSceneProxy>(*Scene, FLightComponentId(60),
		FDirectionalLightSceneData{.Direction = {0, -4, 0}, .Intensity = 8}, 3);
	ASSERT_NE(SharedSun, nullptr);
	ASSERT_NE(AlternateSun, nullptr);
	// Points 30 and 35 share the right frustum but use separate channels.
	for (const auto& [Id, X, Mask] : std::array<std::tuple<uint64, double, uint8>, 4>{{{40, 20.0, 3}, {35, 1.5, 1}, {30, 1.5, 2}, {10, 0.0, 1}}})
		ASSERT_NE(PublishLightForTest<FPointLightSceneProxy>(*Scene, FLightComponentId(Id),
			FPointLightSceneData{.Position = {X, 0, 0.5}, .Intensity = static_cast<float>(Id), .Range = 0.1f}, Mask), nullptr);
	for (const auto& [Id, Mask] : std::array<std::pair<uint64, uint8>, 2>{{{20, 1}, {25, 2}}})
		ASSERT_NE(PublishLightForTest<FSpotLightSceneProxy>(*Scene, FLightComponentId(Id),
			FSpotLightSceneData{.Position = {0.75, 0, 0.5}, .Direction = {0, 0, -4}, .Intensity = static_cast<float>(Id), .Range = 0.1f}, Mask), nullptr);
	// Its attenuation sphere touches the left frustum, but the cone points entirely into the right view.
	ASSERT_NE(PublishLightForTest<FSpotLightSceneProxy>(*Scene, FLightComponentId(45),
		FSpotLightSceneData{.Position = {1.15, 0, 0.5}, .Direction = {1, 0, 0}, .Intensity = 45,
			.Range = 0.2f, .InnerConeAngle = 10, .OuterConeAngle = 20}, 3), nullptr);
	FlushRenderingCommands();

	const auto TargetDesc = FRHITextureCreateDesc::Create2D("FamilySortedLights", 128, 64, EPixelFormat::SRGBA8_UNORM)
		.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource);
	FSceneViewInitOptions Warmup;
	Warmup.Settings.Mode.RenderMode = ERenderMode::Lit;
	ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, Warmup, TargetDesc), ERenderViewResult::Success);
	EnqueueRenderCommand("FamilySortedLights", [&](FRHICommandListImmediate& Commands) {
		const auto Target = GDynamicRHI->RHICreateTexture(Commands, TargetDesc);
		ASSERT_TRUE(Target);
		for (const uint8 RightMask : std::array<uint8, 3>{1, 2, 0})
		{
			FGeometryQualificationFrame Frame(Commands);
			FSceneViewFamily Family;
			Family.Options.DeferredDirectionalDebugMode = RightMask == 2
				? EDeferredDirectionalDebugMode::Environment : EDeferredDirectionalDebugMode::Final;
			Family.Scene = Scene.Get();
			Family.bCaptureGraph = true;
			Family.StatisticsScope = EViewStatisticsScope::AllViews;
			for (uint32 Eye = 0; Eye < 2; ++Eye)
			{
				FSceneViewInitOptions View(Family);
				View.Settings.Mode.RenderMode = ERenderMode::Lit;
				View.Settings.DirectionalShadow.Candidate = EDirectionalShadowCandidate::SingleMap;
				View.Settings.DirectionalShadow.Resolution = Eye == 0 ? 256u : 512u;
				View.ViewLightingChannelMask = Eye == 0 ? 1 : RightMask;
				View.UnconstrainedViewRect = {Eye * 64, 0, 64, 64};
				View.ViewLocation = {1.5 * Eye, 0, 0};
				View.ViewMatrix = Math::TranslationMatrix(-View.ViewLocation);
				AddSceneView(std::move(View));
			}
			const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
			ASSERT_EQ(Result.Result, ERenderViewResult::Success);
			ASSERT_TRUE(Result.GraphCapture);
			EXPECT_EQ(std::ranges::count(Result.GraphCapture->Passes, "View[0]/Scene.LightGridInjection", &FRDGPassCapture::Name), 0);
			EXPECT_EQ(std::ranges::count(Result.GraphCapture->Passes, "View[1]/Scene.LightGridInjection", &FRDGPassCapture::Name), 0);

			ASSERT_EQ(Result.PerViewStatistics.size(), 2u);
			for (const auto& Pass : Result.GraphCapture->Passes)
			{
				const bool bLight = Pass.Name.ends_with("/Scene.DeferredDirectionalLight")
					|| Pass.Name.ends_with("/Scene.IsolatedDirectionalLight");
				if (!bLight && !Pass.Name.ends_with("/Scene.ProductionDeferred")
					&& !Pass.Name.ends_with("/Scene.DeferredDirectionalLighting")) continue;
				const auto HasBinding = [&](std::string_view Name) {
					return std::ranges::any_of(Result.GraphCapture->Parameters, [&](const auto& Field) {
						return Field.PassDeclarationIndex == Pass.DeclarationIndex && Field.ShaderBindingName == Name;
					});
				};
				if (bLight)
				{
					const auto Binding = std::ranges::find_if(Result.GraphCapture->Parameters, [&](const auto& Field) {
						return Field.PassDeclarationIndex == Pass.DeclarationIndex && Field.ShaderBindingName == "DirectionalShadowTexture";
					});
					ASSERT_NE(Binding, Result.GraphCapture->Parameters.end());
					const auto Depth = std::ranges::find(Result.GraphCapture->Resources, Binding->ResourceId, &FRDGResourceCapture::ResourceId);
					ASSERT_NE(Depth, Result.GraphCapture->Resources.end());
					const int32 Size = Pass.Name.starts_with("View[0]/") ? 256 : 512;
					EXPECT_EQ(Depth->TextureExtent, (FIntPoint{Size, Size})) << Pass.Name;
					EXPECT_EQ(Depth->TextureArraySize, 1u);
				}
				EXPECT_FALSE(HasBinding("DirectionalLights")) << Pass.Name;
				for (const auto Name : {"DirectionalShadowTexture", "ContactVisibility", "VolumetricCloudVisibility"})
					EXPECT_EQ(HasBinding(Name), bLight) << Pass.Name << " " << Name;
				for (const auto Name : {"LocalLights", "EnvironmentIrradiance", "EnvironmentPrefiltered", "EnvironmentBrdfLut",
					"GroundTruthAmbientOcclusionResolved"})
					EXPECT_EQ(HasBinding(Name), !bLight) << Pass.Name << " " << Name;
				EXPECT_EQ(HasBinding("BasePassColor"), Pass.Name.ends_with("/Scene.DeferredDirectionalLighting"));
			}
			EXPECT_TRUE(std::ranges::none_of(Result.GraphCapture->Resources, [](const auto& Resource) {
				return Resource.Name.ends_with("Scene.DirectionalLights");
			}));
			for (uint32 Eye = 0; Eye < 2; ++Eye)
			{
				const auto Count = Result.PerViewStatistics[Eye].Lights.Directional;
				const auto PassCount = [&](std::string_view Pass) {
					return std::ranges::count(Result.GraphCapture->Passes, std::format("View[{}]/Scene.{}", Eye, Pass),
						&FRDGPassCapture::Name);
				};
				EXPECT_EQ(PassCount("ProductionDeferred"), 1);
				EXPECT_EQ(PassCount("DeferredDirectionalLight"), Count);
				EXPECT_EQ(PassCount("DeferredDirectionalLighting"), 1);
				EXPECT_EQ(PassCount("IsolatedDirectionalLight"),
					Family.Options.DeferredDirectionalDebugMode == EDeferredDirectionalDebugMode::Environment ? 0u : Count);
			}
			EXPECT_EQ(Result.PerViewStatistics[0].Lights.Directional, 2u);
			EXPECT_EQ(Result.PerViewStatistics[1].Lights.Directional, RightMask == 1 ? 2u : RightMask == 2 ? 1u : 0u);
			EXPECT_EQ(Result.PerViewStatistics[0].Lights.Point, 1u);
			EXPECT_EQ(Result.PerViewStatistics[0].Lights.Spot, 1u);
			EXPECT_EQ(Result.PerViewStatistics[1].Lights.Point, RightMask != 0 ? 1u : 0u);
			EXPECT_EQ(Result.PerViewStatistics[1].Lights.Spot, RightMask != 0 ? 2u : 0u);
		}
	});
	FlushRenderingCommands();
}

TEST(FMaterialCustomDataVulkanTests, StableInstancesMatchDynamicMaterialsAcrossPassesAndGPUGrouping)
{
	using namespace Durin;
	using namespace Durin::Tests;
	const char* Profile = std::getenv("DURIN_PROFILE_GBUFFER_TRANSLATION");
	const bool bTraceTranslation = Profile && std::string_view(Profile) == "trace";
	const bool bProfileGrouping = bTraceTranslation || (Profile && std::string_view(Profile) == "grouping");
	struct FScopedScheduler
	{
		bool Owned = false;
		~FScopedScheduler() { if (Owned) ShutdownTaskScheduler(); }
	} Scheduler;
	const bool bProfileReplay = Profile && std::string_view(Profile) == "replay";
	const bool bProfileDefault = bProfileReplay || (Profile && std::string_view(Profile) == "default");
	if ((bProfileGrouping || bProfileDefault) && !IsTaskSchedulerRunning())
	{
		ASSERT_TRUE(InitializeTaskScheduler(bProfileReplay ? 0 : 8));
		Scheduler.Owned = true;
	}
	if ((bProfileGrouping || bProfileDefault) && !bProfileReplay) ASSERT_EQ(GetTaskSchedulerWorkerCount(), 8u);
	InitializeDObjectSystem();
	if (!FAssetCompilingManager::Get().IsAcceptingRequests())
		InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(InitializeAssetRuntime());
	ASSERT_TRUE(RefreshTestAssetRegistry());
	FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::InitializeTestRHI(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("PrimitiveInstanceData");
	Lifecycle.Start(Renderer);
	FGeometryRendererCleanup Cleanup(Lifecycle);
	{
		TStrongObjectPtr<DMaterial> Custom(NewObject<DMaterial>()), Reference(NewObject<DMaterial>());
		TStrongObjectPtr<DMaterialExpressionInstanceCustomData> Color(NewObject<DMaterialExpressionInstanceCustomData>()),
			Mask(NewObject<DMaterialExpressionInstanceCustomData>()), Offset(NewObject<DMaterialExpressionInstanceCustomData>());
		TStrongObjectPtr<DMaterialExpressionPrimitiveCustomData> PrimitiveOffset(NewObject<DMaterialExpressionPrimitiveCustomData>());
		TStrongObjectPtr<DMaterialExpressionAdd> Sum(NewObject<DMaterialExpressionAdd>());
		Color->Id = FGuid::NewGuid(); Color->ComponentCount = 3; Color->DataIndex = 3;
		Mask->Id = FGuid::NewGuid(); Mask->DataIndex = 31;
		Offset->Id = FGuid::NewGuid(); Offset->ComponentCount = 3; Offset->DataIndex = 6;
		PrimitiveOffset->Id = FGuid::NewGuid(); PrimitiveOffset->ComponentCount = 3; PrimitiveOffset->DataIndex = 29;
		Sum->Id = FGuid::NewGuid();
		Sum->A = {Offset.Get()}; Sum->B = {PrimitiveOffset.Get()};
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_BaseColor) = {Color.Get()}; Outputs.Get(EMaterialProperty::MP_OpacityMask) = {Mask.Get()}; Outputs.Get(EMaterialProperty::MP_WorldPositionOffset) = {Sum.Get()};
		// Evaluate object-space data in the fragment stage too. A grouped draw must
		// fetch the selected instance instead of its representative primitive.
		TStrongObjectPtr<DMaterialExpressionObjectPosition> ObjectPosition(NewObject<DMaterialExpressionObjectPosition>());
		TStrongObjectPtr<DMaterialExpressionCameraPosition> CameraPosition(NewObject<DMaterialExpressionCameraPosition>());
		TStrongObjectPtr<DMaterialExpressionDistance> ObjectDistance(NewObject<DMaterialExpressionDistance>());
		TStrongObjectPtr<DMaterialExpressionMultiply> PixelColor(NewObject<DMaterialExpressionMultiply>());
		ObjectPosition->Id = FGuid::NewGuid(); CameraPosition->Id = FGuid::NewGuid();
		ObjectDistance->Id = FGuid::NewGuid(); ObjectDistance->A = {ObjectPosition.Get()}; ObjectDistance->B = {CameraPosition.Get()};
		PixelColor->Id = FGuid::NewGuid();
		PixelColor->A = {Color.Get()}; PixelColor->B = {ObjectDistance.Get()};
		Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {PixelColor.Get()};
		const std::array<DMaterialExpression*, 9> Expressions{Color.Get(), Mask.Get(), Offset.Get(), PrimitiveOffset.Get(), Sum.Get(), ObjectPosition.Get(), CameraPosition.Get(), ObjectDistance.Get(), PixelColor.Get()};
		FMaterialStaticProperties Properties; Properties.BlendMode = EMaterialBlendMode::Masked;
		Properties.GeometryUsage = 5; Properties.PassUsage = 7;
		Properties.bTwoSided = true; Properties.OpacityMaskThreshold = .5f;
		ASSERT_TRUE(Custom->SetStaticProperties(Properties));
		ASSERT_TRUE(Custom->SetMaterialExpressions(Expressions, Outputs));
		TStrongObjectPtr<DMaterialExpressionVector4Parameter> Tint(NewObject<DMaterialExpressionVector4Parameter>());
		TStrongObjectPtr<DMaterialExpressionComponentMask> ColorChannels(NewObject<DMaterialExpressionComponentMask>());
		TStrongObjectPtr<DMaterialExpressionVector4Parameter> DynamicOffset(NewObject<DMaterialExpressionVector4Parameter>());
		TStrongObjectPtr<DMaterialExpressionComponentMask> OffsetChannels(NewObject<DMaterialExpressionComponentMask>());
		Tint->Id = FGuid::NewGuid(); Tint->Metadata = {.Id = FGuid::NewGuid(), .Name = "InstanceTint"};
		ColorChannels->Id = FGuid::NewGuid(); ColorChannels->Input = {Tint.Get()}; ColorChannels->SetChannels({true, true, true, false});
		DynamicOffset->Id = FGuid::NewGuid(); DynamicOffset->Metadata = {.Id = FGuid::NewGuid(), .Name = "InstanceOffset"};
		OffsetChannels->Id = FGuid::NewGuid(); OffsetChannels->Input = {DynamicOffset.Get()}; OffsetChannels->SetChannels({true, true, true, false});
		FMaterialRootInputs ReferenceOutputs;
		ReferenceOutputs.Get(EMaterialProperty::MP_BaseColor) = {ColorChannels.Get()}; ReferenceOutputs.Get(EMaterialProperty::MP_OpacityMask).SetConstant({1.f});
		ReferenceOutputs.Get(EMaterialProperty::MP_WorldPositionOffset) = {OffsetChannels.Get()};
		TStrongObjectPtr<DMaterialExpressionMultiply> ReferencePixelColor(NewObject<DMaterialExpressionMultiply>());
		ReferencePixelColor->Id = FGuid::NewGuid();
		ReferencePixelColor->A = {ColorChannels.Get()}; ReferencePixelColor->B = {ObjectDistance.Get()};
		ReferenceOutputs.Get(EMaterialProperty::MP_EmissiveColor) = {ReferencePixelColor.Get()};
		const std::array<DMaterialExpression*, 8> ReferenceExpressions{Tint.Get(), ColorChannels.Get(), DynamicOffset.Get(), OffsetChannels.Get(), ObjectPosition.Get(), CameraPosition.Get(), ObjectDistance.Get(), ReferencePixelColor.Get()};
		ASSERT_TRUE(Reference->SetStaticProperties(Properties));
		ASSERT_TRUE(Reference->SetMaterialExpressions(ReferenceExpressions, ReferenceOutputs));
		FinishTestAssetCompilation(*Custom);
		FinishTestAssetCompilation(*Reference);
		if (Custom->GetMaterialCompileStatus().State != EMaterialCompileState::Ready)
			for (const auto& Diagnostic : Custom->GetMaterialCompileDiagnostics()) ADD_FAILURE() << Diagnostic.Message;
		ASSERT_EQ(Custom->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
		ASSERT_EQ(Reference->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
		const auto Program = Custom->GetGameThreadShaderMap();
		auto Geometry = MakeRenderData();
		Geometry->LODResources[0].Sections.resize(1);
		Geometry->RecalculateBounds();
		EnqueueRenderCommand("InitializePreparedStaticMeshResources", [&](FRHICommandListImmediate& Commands) {
			ASSERT_TRUE(Geometry->InitResources(Commands));
		});
		FlushRenderingCommands();
		std::vector<FStaticMeshRenderInstance> Instances;
		std::vector<TStrongObjectPtr<DMaterialInstance>> Dynamics;
		FSceneTestOwner Instanced, Dynamic;
		FPrimitiveCustomData PrimitiveData;
		ASSERT_TRUE(PrimitiveData.Set(29, std::array{0.f, 0.f, .02f}));
		for (uint32 Index = 0; Index < 64; ++Index)
		{
			FStaticMeshRenderInstance Instance{.Id = Index + 1};
			Instance.LocalToPrimitive[0][0] = Instance.LocalToPrimitive[1][1] = Instance.LocalToPrimitive[2][2] = .09;
			Instance.LocalToPrimitive[3] = FVector4(-.85 + .24 * (Index % 8), -.85 + .24 * (Index / 8), .2, 1.0);
			const float Strength = .4f + .009f * Index;
			const std::array<float, 3> Value = Index % 2 ? std::array{0.f, Strength, 0.f} : std::array{Strength, 0.f, 0.f};
			ASSERT_TRUE(Instance.CustomData.Set(3, Value));
			const std::array OffsetValues{Index % 2 ? .005f : -.005f, 0.f, .02f + .0002f * Index};
			ASSERT_TRUE(Instance.CustomData.Set(6, OffsetValues));
			ASSERT_TRUE(Instance.CustomData.Set(31, std::array{1.f}));
			Instances.push_back(Instance);
			Dynamics.emplace_back(DMaterialInstanceDynamic::Create(Reference.Get(), nullptr, NAME_None));
			ASSERT_TRUE(Dynamics.back()->SetVectorParameterValue("InstanceTint", FVector4(Value[0], Value[1], Value[2], 1.0)));
			const float CombinedZ = .02f + OffsetValues[2];
			ASSERT_TRUE(Dynamics.back()->SetVectorParameterValue("InstanceOffset", FVector4(OffsetValues[0], 0.0, CombinedZ, 0.0)));
			FSceneInterfaceTestAccess::AddPrimitiveProxy(*Dynamic, FPrimitiveComponentId(2000 + Index),
				std::make_unique<FStaticMeshSceneProxy>(Geometry.get(), std::vector{Dynamics.back()->GetRenderProxy()}), Instance.LocalToPrimitive);
		}
		auto Proxy = std::make_unique<FInstancedStaticMeshSceneProxy>(Geometry.get(), std::vector{Custom->GetRenderProxy()},
			std::make_shared<const std::vector<FStaticMeshRenderInstance>>(Instances));
		ASSERT_TRUE(Proxy->SetCustomPrimitiveData(PrimitiveData));
		FSceneInterfaceTestAccess::AddPrimitiveProxy(*Instanced, FPrimitiveComponentId(1000), std::move(Proxy), FMatrix(1.0));
		for (auto* Scene : {Instanced.Get(), Dynamic.Get()})
		{
			FDirectionalLightSceneData Light; Light.Intensity = 3.f;
			ASSERT_NE(PublishLightForTest<FDirectionalLightSceneProxy>(*Scene, FLightComponentId(1000), Light), nullptr);
		}
		FlushRenderingCommands();
		struct FObservation
		{
			size_t MaterialGroups = 0;
			FByteBuffer Pixels, Shadow;
			std::array<FByteBuffer, 5> GBuffer;
			FViewRenderTelemetry Telemetry;
			FGPUTimingQueryRHIRef RasterTime, CullTime, ShadowTime;
            uint64 WarmupNanoseconds = 0;
			uint64 RecordingNanoseconds = 0;
		};
		auto VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		bool bDynamicInstancing = true;
        bool bAsyncCompute = false;
        FVector3 ViewOrigin(0.0);
		bool bTimePasses = false;
		bool bCaptureOutputs = true;
		bool bObserveDrawStats = true;
		FSceneViewStatistics* RequestedStatistics = nullptr;
        auto ShadowCandidate = EDirectionalShadowCandidate::SingleMap;
		const bool bProfile = std::getenv("DURIN_PROFILE_MAIN_VIEW_CULLING") != nullptr;
		bool bFirstReadyControl = false;
		const bool bSampling = Profile || bProfile || std::getenv("DURIN_GPUSCENE_FAMILY_SAMPLE_FILE")
			|| std::getenv("DURIN_GPUSCENE_SAMPLE_FILE");
		enum class EReadback { All, NoShadow, ColorOnly };
		auto Render = [&](FScene* Scene, bool GPU, ERenderMode Mode, FObservation& Result, EReadback Readback = EReadback::All,
			FInstanceCullingCapture* OutCulling = nullptr, FRDGCapture* OutGraph = nullptr) {
			static FObservation* Sink = nullptr;
			FSceneViewInitOptions View; View.UnconstrainedViewRect.Width = 192; View.UnconstrainedViewRect.Height = 192;
			View.ViewLocation = ViewOrigin; View.ViewMatrix = Math::TranslationMatrix(-ViewOrigin);
            if (ShadowCandidate == EDirectionalShadowCandidate::ThreeCascades)
            {
                // Cascades require positive +X camera depths. Map the fixture's XY
                // planes onto that camera basis, with near/far distances 1 and 11.
                View.ViewLocation = FVector3(0.0, 0.0, -2.0);
                View.ViewMatrix = FMatrix(0.0);
                View.ViewMatrix[2][0] = 1.0;
                View.ViewMatrix[0][1] = 1.0;
                View.ViewMatrix[1][2] = 1.0;
                View.ViewMatrix[3][0] = 2.0;
                View.ViewMatrix[3][3] = 1.0;
                View.ProjectionMatrix = FMatrix(0.0);
                View.ProjectionMatrix[1][0] = 1.0;
                View.ProjectionMatrix[2][1] = -1.0;
                View.ProjectionMatrix[0][2] = 0.1;
                View.ProjectionMatrix[3][2] = -0.1;
                View.ProjectionMatrix[3][3] = 1.0;
            }
			View.Settings.Mode.RenderMode = Mode;
			View.Settings.Mode.VisibilityMode = VisibilityMode;
			View.Settings.DirectionalShadow.Candidate = ShadowCandidate;
			// Compare coverage on the 192 px fixture. Keep production resolution for profiling runs.
			if (!bSampling) View.Settings.DirectionalShadow.Resolution = FSceneViewDirectionalShadowSettings::MinimumResolution;
			FSceneViewRenderOptions Options; Options.bEnableGPUCulling = GPU; Options.bEnableDynamicInstancing = bDynamicInstancing; Options.bEnableAsyncCompute = bAsyncCompute;
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
				Scene->UpdateAllPrimitiveSceneInfos();
				Result.MaterialGroups = PrepareStaticMeshView_RenderThread(Commands, Scene->GetPrimitiveSceneInfos(),
					MakeGeometryTestView(View), ERasterMode::Solid).MaterialUniformGroups.size();
			});
			FlushRenderingCommands();
			Durin::Tests::FPassCapture Reads;
			if (bCaptureOutputs && Readback == EReadback::All)
			{
				CaptureFirstShadowCascade(Reads, Result.Shadow);
			}
			if (bCaptureOutputs && Readback != EReadback::ColorOnly)
			{
				Reads.PostRenderBasePass = [&Result](FRDGBuilder& Graph, const FGBufferGraphOutput& Output) {
					auto& Pixels = Result.GBuffer;
					AddGBufferReadbackPass(Graph, Output, {&Pixels[0], &Pixels[1], &Pixels[2], &Pixels[3]});
					AddDepthReadbackPass(Graph, Output.Depth, Pixels[4]);
				};
			}
			Sink = &Result;
			auto GBufferSampling = RendererSamples::GBuffer.Observe(bTimePasses ? +[](const FGPUTimingQueryRHIRef& Q) { Sink->RasterTime = Q; } : nullptr);
			auto GPUCullingSampling = RendererSamples::GPUCulling.Observe(bTimePasses ? +[](const FGPUTimingQueryRHIRef& Q) { Sink->CullTime = Q; } : nullptr);
			auto ShadowDepthSampling = RendererSamples::ShadowDepth.Observe(bTimePasses ? +[](const FGPUTimingQueryRHIRef& Q) { Sink->ShadowTime = Q; } : nullptr);
			const auto Outcome = RenderPreparedGeometryView(Renderer, *Scene, View,
				FRHITextureCreateDesc::Create2D("CustomNumericData", 192, 192, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy),
				[&] {
					if (bObserveDrawStats) SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) { Sink->Telemetry = Value; });
					else SetViewRenderTelemetrySink(nullptr);
				},
				[&](FRHICommandListImmediate& Commands, FRHITexture* Target) {
					if (bCaptureOutputs) ReadGeometryTexture(Commands, Target, Result.Pixels);
				},
				{.Options = Options,
				.WarmupNanoseconds = &Result.WarmupNanoseconds, .RecordingNanoseconds = &Result.RecordingNanoseconds,
				.Statistics = RequestedStatistics, .Readbacks = &Reads, .CullingCapture = OutCulling, .OutGraph = OutGraph,
				.bCaptureFirstReadyFrame = !bSampling || bFirstReadyControl});
			Sink = nullptr;
			EXPECT_EQ(Outcome, ERenderViewResult::Success);
		};
		const auto CheckIndirectDraw = [&](const FObservation& Frame, uint32 Visible) {
			ASSERT_TRUE(Frame.Telemetry.GBuffer.GPUCullingVisibility);
			const auto Args = FGPUCullingVisibilityQueryTestAccess::ReadSingleDraw(*Frame.Telemetry.GBuffer.GPUCullingVisibility);
			ASSERT_TRUE(Args);
			std::cout << "CULL_DRAW args=" << Args->IndexCount << ',' << Args->InstanceCount << ','
				<< Args->FirstIndex << ',' << Args->VertexOffset << ',' << Args->FirstInstance
				<< " color=" << FXxHash128::HashBuffer(Frame.Pixels).ToString() << " gbuffer=";
			for (const auto& Bytes : Frame.GBuffer)
				std::cout << FXxHash128::HashBuffer(Bytes).ToString() << ' ';
			std::cout << '\n';
			EXPECT_EQ(Args->IndexCount, Geometry->LODResources[0].Sections[0].IndexCount);
			EXPECT_EQ(Args->InstanceCount, Visible);
			EXPECT_EQ(Args->FirstIndex, Geometry->LODResources[0].Sections[0].FirstIndex);
			EXPECT_EQ(Args->VertexOffset, 0);
			EXPECT_EQ(Args->FirstInstance, 0u);
			EXPECT_EQ(Frame.Telemetry.GBuffer.GPUCullingIndirectDraws, 1u);
			EXPECT_EQ(Frame.Telemetry.GBuffer.GPUCullingDirectDraws, 0u);
		};
		FObservation Direct, Grouped, Baseline;
		for (const auto Mode : {ERenderMode::Unlit, ERenderMode::Lit})
		{
			bDynamicInstancing = false;
			FSceneViewStatistics DirectStats;
			RequestedStatistics = &DirectStats;
			Render(Instanced.Get(), false, Mode, Direct);
			RequestedStatistics = nullptr;
			if (Mode == ERenderMode::Unlit)
			{
				EnqueueRenderCommand("SplitViewGPUSceneUpload", [&](FRHICommandListImmediate& Commands) {
					FGeometryQualificationFrame Frame(Commands);
					FSceneViewFamily Family;
					Family.Scene = Instanced.Get();
					Family.StatisticsScope = EViewStatisticsScope::AllViews;
					for (uint32 Eye = 0; Eye < 2; ++Eye)
					{
						FSceneViewInitOptions Options(Family);
						Options.Settings.Mode.RenderMode = Mode;
						Options.UnconstrainedViewRect = {96 * Eye, 0, 96, 96};
						AddSceneView(std::move(Options));
					}
					auto Target = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D(
						"GPUScene.SplitView", 192, 96, EPixelFormat::SRGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource));
					ASSERT_TRUE(Target);
					auto& SceneData = *Instanced->GPUScene;
					SceneData.ReleaseRHI();
					for (bool Cold : {true, false})
					{
						const auto Before = SceneData.GetStatistics();
						const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
						ASSERT_EQ(Result.Result, ERenderViewResult::Success);
						ASSERT_EQ(Result.PerViewStatistics.size(), 2u);
						for (const auto& Stats : Result.PerViewStatistics) EXPECT_GT(Stats.Summary.DrawCalls, 0u);
						const auto After = SceneData.GetStatistics();
						EXPECT_EQ(After.UploadRanges - Before.UploadRanges, Cold ? 3u : 0u);
						EXPECT_EQ(After.UploadBytes - Before.UploadBytes, Cold ? After.CapacityBytes : 0u);
					}
				});
				FlushRenderingCommands();
			}
			// Force both policies on the same retained scene. Unlit exercises the
			// forward pass; Lit exercises GBuffer with nonzero custom instance data.
			FObservation SerialRecording, ParallelRecording;
			{
				FScopedMeshDrawRecordingPolicy Policy("serial");
				Render(Instanced.Get(), false, Mode, SerialRecording);
			}
			{
				FScopedMeshDrawRecordingPolicy Policy("parallel");
				Render(Instanced.Get(), false, Mode, ParallelRecording);
			}
			if (Mode == ERenderMode::Lit)
			{
				FScopedMeshDrawRecordingPolicy Policy("parallel");
				struct FSample { size_t Children, NativeChildren; uint64 Draws; double Microseconds; };
				static std::optional<FSample> Sample;
				auto Report = +[](FName Name, size_t Children, size_t NativeChildren, uint64 Draws, double Microseconds) {
					if (Name.ToString().ends_with("Scene.GBuffer")) Sample = {Children, NativeChildren, Draws, Microseconds};
				};
				std::array<std::vector<double>, 2> Timings;
				size_t ChildCount = 0;
				const bool bProfileTranslation = Profile && !bProfileDefault && !bTraceTranslation;
				const int Warmups = bProfileGrouping ? 3 : 1;
				const int Rounds = bProfileTranslation ? Warmups + 21 : 1;
				for (int Round = 0; Round < Rounds; ++Round)
				{
					for (int Order = 0; Order < 2; ++Order)
					{
						const int Variant = (Round + Order) % 2;
						const bool ForceSerial = !bProfileGrouping && Variant == 0;
						const int32 Budget = bProfileGrouping && Variant == 0 ? -1 : DefaultMaxCommandsPerTranslate;
						std::atomic<size_t> PrimaryLists = 0;
						const FRHIRenderPassTranslationProbe Probe{ForceSerial, Report, Budget,
							[&](size_t) { PrimaryLists.fetch_add(1, std::memory_order_relaxed); }};
						FObservation Frame;
						Sample.reset();
						{
							SetRenderPassTranslationProbe(&Probe);
							struct FResetProbe { ~FResetProbe() { SetRenderPassTranslationProbe(nullptr); } } Reset;
							Render(Instanced.Get(), false, Mode, Frame, EReadback::NoShadow);
						}
						ASSERT_TRUE(Sample);
						ASSERT_EQ(Sample->Draws, 64u);
						ASSERT_GE(Sample->Children, 2u);
						if (!ChildCount) ChildCount = Sample->Children;
						ASSERT_EQ(Sample->Children, ChildCount);
						if (ForceSerial) EXPECT_EQ(PrimaryLists.load(), 0u);
						if (bProfileGrouping)
						{
							ASSERT_EQ(ChildCount, 8u);
							// Prepared fullscreen passes must contribute ordinary primaries beyond
							// the two shadow lists. Scheduling overlap is measured separately.
							if (Round >= Warmups) EXPECT_GT(PrimaryLists.load(), 2u);
						}
						if (ForceSerial) ASSERT_EQ(Sample->NativeChildren, 0u);
						else if (Budget < 0) ASSERT_EQ(Sample->NativeChildren, ChildCount);
						else { ASSERT_GE(Sample->NativeChildren, 1u); ASSERT_LE(Sample->NativeChildren, ChildCount); }
						EXPECT_EQ(Frame.GBuffer, SerialRecording.GBuffer);
						EXPECT_EQ(Frame.Pixels, SerialRecording.Pixels);
						if (Round >= Warmups) Timings[Variant].push_back(Sample->Microseconds);
					}
				}
#if !DURIN_BUILD_SHIPPING
				if (bTraceTranslation)
				{
					const auto* Root = std::getenv("DURIN_RENDER_TRACE_DIR");
					ASSERT_NE(Root, nullptr);
					RenderTracing::FCapture Capture;
					std::ofstream Calls(std::filesystem::path(Root) / "calls.csv");
					std::ofstream Trace(std::filesystem::path(Root) / "render.drt", std::ios::binary);
					ASSERT_TRUE(Calls && Trace);
					Calls << "call,trial,run,round,variant,serial,budget,detail,ns,children,primary,pending,wait_ns,live,capacity,occupancy,allocations\n";
					using FClock = std::chrono::steady_clock;
					int Call = 0;
					for (const std::string_view Trial : {"noise", "overhead", "paired", "split", "firstReady"})
					for (int Run = 0; Run < (Trial == "split" ? 1 : 3); ++Run)
					for (int Round = -30; Round < (Trial == "split" ? 12 : 120); ++Round)
					for (int Order = 0; Order < 2; ++Order)
					{
						const int Variant = (Run + Round + 30 + Order) % 2;
						const bool Serial = Trial == "paired" && !Variant;
						const bool Detail = Trial == "paired" || Trial == "split" || Trial == "firstReady" || (Trial == "overhead" && Variant);
						bFirstReadyControl = Trial == "firstReady" && Variant;
						const int Budget = Trial == "split" && Variant ? -1 : DefaultMaxCommandsPerTranslate;
						std::atomic<size_t> Primary = 0;
						FRHIRenderPassTranslationProbe Probe{Serial, Report, Budget, [&](size_t) { ++Primary; }};
						FObservation Frame;
						Sample.reset();
						FClock::time_point Start, Stop;
						{
							if (Detail) ASSERT_TRUE(Capture.Start(Call));
							SetRenderPassTranslationProbe(&Probe);
							struct FReset
							{
								RenderTracing::FCapture& Capture;
								~FReset()
								{
									SetRenderPassTranslationProbe(nullptr);
									Capture.Stop();
								}
							} Reset{Capture};
							Start = FClock::now();
							Render(Instanced.Get(), false, Mode, Frame, EReadback::NoShadow);
							Stop = FClock::now();
						}
						ASSERT_TRUE(Sample);
						ASSERT_EQ(Sample->Draws, 64u);
						ASSERT_EQ(Sample->Children, 8u);
						ASSERT_EQ(Sample->NativeChildren == 0, Serial);
						ASSERT_EQ(Primary.load() == 0, Serial);
						ASSERT_EQ(Frame.GBuffer, SerialRecording.GBuffer);
						ASSERT_EQ(Frame.Pixels, SerialRecording.Pixels);
						if (Detail) EXPECT_EQ(Capture.Dropped(), 0u);
						if (Round < 0) continue;
						FRHIMemoryStatistics Memory;
						FRHIPipelineCacheStatistics Stats;
						GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
							Memory = GDynamicRHI->RHIGetMemoryStatistics();
							Stats = GDynamicRHI->RHIGetPipelineCacheStatistics();
						});
						uint64 Live = 0;
						for (const auto& Class : Memory.Classes) Live += Class.LiveBytes;
						Calls << Call << ',' << Trial << ',' << Run << ',' << Round << ',' << Variant << ','
							<< Serial << ',' << Budget << ',' << Detail << ','
							<< std::chrono::duration_cast<std::chrono::nanoseconds>(Stop - Start).count() << ','
							<< Sample->NativeChildren << ',' << Primary.load() << ','
							<< Memory.RetirementPendingCount << ',' << Memory.GPUWaitNanoseconds << ',' << Live << ','
							<< Stats.DescriptorValueCapacity << ',' << Stats.DescriptorValueOccupancy << ',' << Stats.DescriptorAllocations << '\n';
						if (Detail && Trial != "overhead") ASSERT_TRUE(Capture.Write(Trace));
						++Call;
					}
					// Keep snapshot construction and export out of the measured calls.
					bFirstReadyControl = true;
					FRDGCapture Graph;
					FObservation Audit;
					ASSERT_TRUE(Capture.Start(Call));
					Render(Instanced.Get(), false, Mode, Audit, EReadback::NoShadow, nullptr, &Graph);
					Capture.Stop();
					bFirstReadyControl = false;
					ASSERT_EQ(Audit.GBuffer, SerialRecording.GBuffer);
					ASSERT_EQ(Audit.Pixels, SerialRecording.Pixels);
					ASSERT_TRUE(Graph.bCompiled);
					ASSERT_EQ(Capture.Dropped(), 0u);
					std::ofstream StateTrace(std::filesystem::path(Root) / "states.drt", std::ios::binary);
					ASSERT_TRUE(Capture.Write(StateTrace));
					std::ofstream States(std::filesystem::path(Root) / "states.csv");
					States << "call,kind,pass,resource,name,aspects,mip,mips,layer,layers,before,after,discard\n";
					auto Write = [&](const char* Kind, uint32 Pass, uint32 Id, const FRHITextureSubresourceRange& Range,
						ERHIAccess Before, ERHIAccess After, bool Discard) {
						const auto& Resource = Graph.Resources.at(Id);
						EXPECT_EQ(Resource.ResourceId, Id);
						States << Call << ',' << Kind << ',' << Pass << ',' << Id << ',' << std::quoted(Resource.Name)
							<< ',' << static_cast<uint32>(Range.Aspects) << ',' << Range.FirstMip << ',' << Range.NumMips
							<< ',' << Range.FirstArrayLayer << ',' << Range.NumArrayLayers << ','
							<< static_cast<uint32>(Before) << ',' << static_cast<uint32>(After) << ',' << Discard << '\n';
					};
					for (const auto& Entry : Graph.Transitions)
						if (!Entry.bFinal && Entry.TextureRange.Aspects != ERHITextureAspect::None)
							Write("batch", Entry.PassIndex, Entry.ResourceId, Entry.TextureRange, Entry.Before, Entry.After, Entry.bDiscardContents);
					std::vector<uint32> Scheduled(Graph.Statistics.DeclaredPasses, UINT32_MAX);
					for (uint32 Index = 0; Index < Graph.Passes.size(); ++Index)
						Scheduled.at(Graph.Passes[Index].DeclarationIndex) = Index;
					for (const auto& Field : Graph.Parameters)
						if (Field.bPresent && Field.ResourceKind == ERDGResourceKind::Texture &&
							Scheduled.at(Field.PassDeclarationIndex) != UINT32_MAX)
							Write("use", Scheduled[Field.PassDeclarationIndex], Field.ResourceId, Field.TextureRange,
								Field.Access, Field.ResultAccess, Field.bDiscard);
					ASSERT_TRUE(States.flush() && StateTrace.flush());
					Calls.flush();
					Trace.flush();
					ASSERT_TRUE(Calls && Trace);
				}
#endif
				if (bProfileTranslation)
				{
					for (auto& Times : Timings) std::ranges::sort(Times);
					std::printf("GBuffer CPU translation: 64 draws, %zu children, 21 samples, "
						"%s median %.1f us p95 %.1f us, %s median %.1f us p95 %.1f us\n",
						ChildCount, bProfileGrouping ? "split each list" : "serial", Timings[0][10], Timings[0][19],
						bProfileGrouping ? "default budget" : "parallel", Timings[1][10], Timings[1][19]);
				}
			}
			EXPECT_EQ(ParallelRecording.Pixels, SerialRecording.Pixels);
			EXPECT_EQ(ParallelRecording.GBuffer, SerialRecording.GBuffer);
			EXPECT_EQ(ParallelRecording.Shadow, SerialRecording.Shadow);
			EXPECT_EQ(ParallelRecording.Telemetry.StaticMesh.NativeDrawSubmissions, SerialRecording.Telemetry.StaticMesh.NativeDrawSubmissions);
			EXPECT_EQ(ParallelRecording.Telemetry.GBuffer.GBufferSuccessfulDraws, SerialRecording.Telemetry.GBuffer.GBufferSuccessfulDraws);
			Render(Dynamic.Get(), true, Mode, Baseline);
			bDynamicInstancing = true;
			FSceneViewStatistics Exported;
			RequestedStatistics = &Exported;
			bObserveDrawStats = false;
			FObservation CPUMerged; Render(Instanced.Get(), false, Mode, CPUMerged);
			EXPECT_EQ(CPUMerged.Pixels, Direct.Pixels); EXPECT_EQ(CPUMerged.GBuffer, Direct.GBuffer); EXPECT_EQ(CPUMerged.Shadow, Direct.Shadow);
			EXPECT_EQ(DirectStats.StaticMesh.DrawCalls, 64u);
			EXPECT_EQ(Exported.StaticMesh.DrawCalls, 1u);
			// All 64 instances belong to one visible scene primitive.
			EXPECT_EQ(Exported.Visibility.SubmittedPrimitives, 1u);
			EXPECT_EQ(Exported.Visibility.VisiblePrimitives, 1u);
			RequestedStatistics = nullptr;
            FObservation Unobserved; Render(Instanced.Get(), false, Mode, Unobserved);
            EXPECT_EQ(Unobserved.Pixels, CPUMerged.Pixels); EXPECT_EQ(Unobserved.GBuffer, CPUMerged.GBuffer);
            EXPECT_EQ(Unobserved.Shadow, CPUMerged.Shadow);
            FObservation UnobservedGPU; Render(Instanced.Get(), true, Mode, UnobservedGPU);
            EXPECT_EQ(UnobservedGPU.Pixels, CPUMerged.Pixels); EXPECT_EQ(UnobservedGPU.GBuffer, CPUMerged.GBuffer);
            EXPECT_EQ(UnobservedGPU.Shadow, CPUMerged.Shadow);
			bObserveDrawStats = true;

			if (Mode == ERenderMode::Lit)
			{
				EXPECT_TRUE(Direct.Telemetry.GBuffer.bDetailedDrawStats);
				EXPECT_EQ(Exported.Shadow.DrawCalls, 1u);
				EXPECT_EQ(DirectStats.Shadow.DrawCalls, 64u);
			}
			Render(Instanced.Get(), true, Mode, Grouped);
			EXPECT_EQ(Grouped.Telemetry.StaticMesh.PersistentCommandHits, 0u);
			EXPECT_EQ(Direct.Pixels, Baseline.Pixels);
			EXPECT_EQ(Direct.Pixels, Grouped.Pixels);
			ASSERT_FALSE(Direct.Pixels.empty());
			std::array<size_t, 2> Dominant{};
			for (size_t Pixel = 0; Pixel + 3 < Direct.Pixels.size(); Pixel += 4)
			{
				const int Red = std::to_integer<int>(Direct.Pixels[Pixel]);
				const int Green = std::to_integer<int>(Direct.Pixels[Pixel + 1]);
				Dominant[0] += Red > 30 && Red > Green * 2;
				Dominant[1] += Green > 30 && Green > Red * 2;
			}
			EXPECT_GT(Dominant[0], 100u); EXPECT_GT(Dominant[1], 100u);
			if (Mode == ERenderMode::Lit)
			{
				EXPECT_EQ(Direct.GBuffer, Grouped.GBuffer); EXPECT_EQ(Direct.GBuffer, Baseline.GBuffer);
				ASSERT_FALSE(Direct.GBuffer[0].empty());
				EXPECT_EQ(Direct.Shadow, Grouped.Shadow); EXPECT_EQ(Direct.Shadow, Baseline.Shadow);
				ASSERT_FALSE(Direct.Shadow.empty());
				EXPECT_EQ(Grouped.Telemetry.GBuffer.GPUCullingGroups, 1u);
				EXPECT_EQ(Grouped.Telemetry.GBuffer.GPUCullingIndirectDraws, 1u);
				EXPECT_EQ(Grouped.Telemetry.GBuffer.GPUCullingCandidates, 64u);
				EXPECT_EQ(Baseline.Telemetry.GBuffer.GPUCullingIndirectDraws, 0u);
				EXPECT_EQ(Baseline.Telemetry.GBuffer.GBufferSuccessfulDraws, 64u);
				EXPECT_EQ(Direct.Telemetry.GBuffer.GBufferSuccessfulDraws, 64u);
				EXPECT_EQ(Grouped.MaterialGroups, 1u); EXPECT_EQ(Baseline.MaterialGroups, 64u);
				std::cout << "[CustomData] dynamic_draws=" << Baseline.Telemetry.GBuffer.GBufferSuccessfulDraws
					<< " direct_draws=" << Direct.Telemetry.GBuffer.GBufferSuccessfulDraws
					<< " grouped_indirect_draws=" << Grouped.Telemetry.GBuffer.GPUCullingIndirectDraws
					<< " fallback_uniform_abi_bytes=" << sizeof(RendererPrivate::FMeshFallbackPrimitiveUniform) << '\n';
			}
		}
		if (bProfileDefault)
		{
			FScopedMeshDrawRecordingPolicy Policy("auto");
			bDynamicInstancing = false;
			struct FSample { size_t Children, Contexts; uint64 Draws; double Microseconds; };
			static std::optional<FSample> Sample;
			auto Report = +[](FName Name, size_t Children, size_t Contexts, uint64 Draws, double Microseconds) {
				if (Name.ToString().ends_with("Scene.GBuffer")) Sample = {Children, Contexts, Draws, Microseconds};
			};
			for (const uint32 Count : {64u, 65u, 128u, 256u, 512u, 1024u})
			{
				if (Count == 65 && !bProfileReplay) continue;
				auto Layout = Instances;
				while (Layout.size() < Count)
				{
					auto Instance = Instances[Layout.size() % Instances.size()];
					Instance.Id = static_cast<uint32>(Layout.size()) + 1;
					Layout.push_back(Instance);
				}
				Instanced->UpdateInstancedStaticMeshInstances(FPrimitiveComponentId(1000),
					std::make_shared<const std::vector<FStaticMeshRenderInstance>>(std::move(Layout)));
				FObservation Reference;
				{
					FScopedMeshDrawRecordingPolicy Serial("serial");
					Render(Instanced.Get(), false, ERenderMode::Lit, Reference);
				}
				ASSERT_FALSE(Reference.GBuffer[0].empty());
				ASSERT_FALSE(Reference.Pixels.empty());
				const size_t Children = std::min({8u, GetTaskSchedulerWorkerCount(), (Count + 63) / 64});
				std::vector<int32> Budgets{DefaultMaxCommandsPerTranslate};
				if (Children > 1)
				{
					if (bProfileReplay) Budgets.push_back(DefaultMaxCommandsPerTranslate); // Force primary with identical inputs.
					else Budgets.insert(Budgets.end(), {-1, 0}); // One context per list, then one for the entire pass.
				}
				std::vector<size_t> NativeContexts(Budgets.size());
				std::vector<std::vector<uint64>> DescriptorCreations(Budgets.size());
				auto ReadDescriptorCreations = [] {
					uint64 Total = 0;
					GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
						Total = GDynamicRHI->RHIGetPipelineCacheStatistics().DescriptorSnapshots.NativeCreations;
					});
					return Total;
				};
				std::vector<std::vector<double>> Times(Budgets.size());
				for (size_t Round = 0; Round < (Children == 1 ? 1u : 24u); ++Round)
				{
					for (size_t Order = 0; Order < Budgets.size(); ++Order)
					{
						const size_t Variant = (Round + Order) % Budgets.size();
						const int32 Budget = Budgets[Variant];
						const bool ForcePrimary = bProfileReplay && Variant == 1;
						const auto Before = bProfileReplay ? ReadDescriptorCreations() : 0;
						const FRHIRenderPassTranslationProbe Probe{ForcePrimary, Report, Budget};
						FObservation Frame;
						Sample.reset();
						{
							SetRenderPassTranslationProbe(&Probe);
							struct FResetProbe { ~FResetProbe() { SetRenderPassTranslationProbe(nullptr); } } Reset;
							Render(Instanced.Get(), false, ERenderMode::Lit, Frame);
						}
						ASSERT_EQ(Frame.Telemetry.GBuffer.GBufferSuccessfulDraws, Count);
						ASSERT_EQ(Frame.GBuffer, Reference.GBuffer);
						ASSERT_EQ(Frame.Pixels, Reference.Pixels);
						if (Children == 1) { ASSERT_FALSE(Sample); continue; }
						ASSERT_TRUE(Sample);
						ASSERT_EQ(Sample->Draws, Count);
						ASSERT_EQ(Sample->Children, Children);
						NativeContexts[Variant] = Sample->Contexts;
						if (ForcePrimary) ASSERT_EQ(Sample->Contexts, 0u);
						else if (Budget < 0) ASSERT_EQ(Sample->Contexts, Children);
						else if (Budget == 0) ASSERT_EQ(Sample->Contexts, 1u);
						else { ASSERT_GE(Sample->Contexts, 1u); ASSERT_LE(Sample->Contexts, Children); }
						if (bProfileReplay && Round >= 3) DescriptorCreations[Variant].push_back(ReadDescriptorCreations() - Before);
						if (Round >= 3) Times[Variant].push_back(Sample->Microseconds);
					}
				}
				if (Children == 1) std::printf("GBuffer default: draws=%u inline primary\n", Count);
				for (size_t I = 0; I < Times.size(); ++I)
				{
					auto& T = Times[I];
					if (T.empty()) continue;
					std::ranges::sort(T);
					if (bProfileReplay)
					{
						auto& Sets = DescriptorCreations[I];
						std::ranges::sort(Sets);
						std::printf("GBuffer replay: draws=%u lists=%zu path=%s median_us=%.1f p95_us=%.1f frame_descriptor_creations=%llu\n",
							Count, Children, I ? "primary" : "secondary", T[10], T[19], static_cast<unsigned long long>(Sets[10]));
					}
					else std::printf("GBuffer default: draws=%u lists=%zu budget=%d contexts=%zu median_us=%.1f p95_us=%.1f\n",
						Count, Children, Budgets[I], NativeContexts[I], T[10], T[19]);
				}
			}
		}
		// Expanded ISM draws still use per-instance visibility for small groups.
		for (const uint32 Count : {3u, 65u})
		{
			auto Layout = Instances;
			if (Count < Layout.size()) Layout.resize(Count);
			else { auto Extra = Layout.back(); Extra.Id = 1001; Extra.LocalToPrimitive[3].x = 0.0; Layout.push_back(Extra); }
			Instanced->UpdateInstancedStaticMeshInstances(FPrimitiveComponentId(1000), std::make_shared<const std::vector<FStaticMeshRenderInstance>>(Layout));
			FObservation D, CPU, Policy;
			bDynamicInstancing = false; Render(Instanced.Get(), false, ERenderMode::Lit, D);
			bDynamicInstancing = true; Render(Instanced.Get(), false, ERenderMode::Lit, CPU);
			EXPECT_EQ(D.Pixels, CPU.Pixels); EXPECT_EQ(D.GBuffer, CPU.GBuffer); EXPECT_EQ(D.Shadow, CPU.Shadow);
			EXPECT_EQ(D.Telemetry.StaticMesh.NativeDrawSubmissions, Count);
			EXPECT_EQ(CPU.Telemetry.StaticMesh.NativeDrawSubmissions, 1u);
			if (Count == 3)
			{
				Render(Instanced.Get(), true, ERenderMode::Lit, Policy, EReadback::ColorOnly);
				EXPECT_EQ(Policy.Pixels, D.Pixels); EXPECT_EQ(Policy.Telemetry.StaticMesh.NativeDrawSubmissions, 1u);
				EXPECT_EQ(Policy.Telemetry.GBuffer.GPUCullingIndirectDraws, 1u);
				EXPECT_EQ(Policy.Telemetry.GBuffer.GPUCullingCandidates, Count);
				EXPECT_EQ(Policy.Telemetry.GBuffer.GPUCullingDispatchFailureViews, 0u);
				EXPECT_EQ(Policy.Telemetry.GBuffer.GPUCullingResourcesUnavailableViews, 0u);
			}
		}
		Instanced->UpdateInstancedStaticMeshInstances(FPrimitiveComponentId(1000), std::make_shared<const std::vector<FStaticMeshRenderInstance>>(Instances));
		// Independently created source descriptions with equal effective state
		// share GPU admission instead of partitioning by wrapper identity.
		{
			class FIndependentBindingProxy final : public FInstancedStaticMeshSceneProxy
			{
			public:
				using FInstancedStaticMeshSceneProxy::FInstancedStaticMeshSceneProxy;
				auto DrawStaticElements(FStaticPrimitiveDrawInterface*) const -> void override {}
                bool bDynamicSceneData = false;
				auto CollectMeshBatches(const FMeshCollectionContext& Context, FMeshBatchCollector& Collector) const -> void override
				{
					FMeshBatchCollector Collected(Context.Purpose);
					FInstancedStaticMeshSceneProxy::CollectMeshBatches(Context, Collected);
					for (auto Batch : Collected.GetBatches())
					{
						if (!Geometry)
						{
							const auto Record = Batch.GeometryRecord->WithBinding(std::make_unique<FStaticMeshBatchBinding>(
								static_cast<const FStaticMeshBatchBinding&>(*Batch.GeometryRecord->GetBinding())));
							ASSERT_TRUE(Record); Geometry = *Record;
						}
						Batch.GeometryRecord = Geometry; Batch.Binding = Geometry->GetBinding();
                        if (bDynamicSceneData) Batch.PrimitiveIdMode = EPrimitiveIdMode::PrimID_DynamicPrimitiveShaderData;
						EXPECT_EQ(Collector.Add(std::move(Batch)), EGeometrySubmissionOutcome::Submitted);
					}
				}
			private:
				mutable FMeshGeometryRecord::FRef Geometry;
			};
			{
				FSceneTestOwner CustomScene;
				auto Proxy = std::make_unique<FIndependentBindingProxy>(Geometry.get(), std::vector{Custom->GetRenderProxy()},
					std::make_shared<const std::vector<FStaticMeshRenderInstance>>(std::vector{FStaticMeshRenderInstance{.Id = 1}}));
				Proxy->bDynamicSceneData = true;
				FSceneInterfaceTestAccess::AddPrimitiveProxy(*CustomScene, FPrimitiveComponentId(1003), std::move(Proxy), FMatrix(1.0));
				EnqueueRenderCommand("CheckCustomMeshCollection", [&](FRHICommandListImmediate& Commands) {
					CustomScene->UpdateAllPrimitiveSceneInfos();
					const auto View = CollectStaticMeshView_RenderThread(Commands, CustomScene->GetPrimitiveSceneInfos(),
						FSceneView{}, ERasterMode::Solid);
					ASSERT_EQ(View->Primitives.size(), 1u);
					const auto& Primitive = View->Primitives.front();
					EXPECT_FALSE(Primitive.StaticMeshes);
					ASSERT_EQ(Primitive.Batches.size(), 1u);
					EXPECT_EQ(Primitive.Batches.front().GetBatch().PrimitiveIdMode, EPrimitiveIdMode::PrimID_DynamicPrimitiveShaderData);
				});
				FlushRenderingCommands();
			}
			auto Small = std::vector<FStaticMeshRenderInstance>(Instances.begin(), Instances.begin() + 3);
			for (size_t Index = 0; Index < Small.size(); ++Index)
			{
				auto& Transform = Small[Index].LocalToPrimitive;
				Transform[0][0] = Transform[1][1] = Transform[2][2] = .03;
				Transform[3] = FVector4(-.7 + .4 * Index, .96, .2, 1.0);
			}
			auto Extra = std::make_unique<FIndependentBindingProxy>(Geometry.get(), std::vector{Custom->GetRenderProxy()},
				std::make_shared<const std::vector<FStaticMeshRenderInstance>>(Small));
			ASSERT_TRUE(Extra->SetCustomPrimitiveData(PrimitiveData));
			FSceneInterfaceTestAccess::AddPrimitiveProxy(*Instanced, FPrimitiveComponentId(1001), std::move(Extra), FMatrix(1.0));
			FObservation D, CPU, Mixed;
			bDynamicInstancing = false; Render(Instanced.Get(), false, ERenderMode::Lit, D);
			bDynamicInstancing = true; Render(Instanced.Get(), false, ERenderMode::Lit, CPU);
			Render(Instanced.Get(), true, ERenderMode::Lit, Mixed);
			EXPECT_EQ(CPU.Pixels, D.Pixels); EXPECT_EQ(CPU.GBuffer, D.GBuffer); EXPECT_EQ(CPU.Shadow, D.Shadow);
			EXPECT_EQ(Mixed.Pixels, D.Pixels); EXPECT_EQ(Mixed.GBuffer, D.GBuffer); EXPECT_EQ(Mixed.Shadow, D.Shadow);
			EXPECT_EQ(D.Telemetry.StaticMesh.NativeDrawSubmissions, 67u);
			EXPECT_EQ(CPU.Telemetry.StaticMesh.NativeDrawSubmissions, 1u);
			EXPECT_EQ(Mixed.Telemetry.GBuffer.GPUCullingIndirectDraws, 1u);
			EXPECT_EQ(Mixed.Telemetry.GBuffer.GPUCullingCandidates, 67u);
			EXPECT_EQ(Mixed.Telemetry.GBuffer.GPUCullingDirectDraws, 0u);
			EXPECT_EQ(Mixed.Telemetry.StaticMesh.NativeDrawSubmissions, 1u);

			// GPU compaction is independent of CPU instancing.
			bDynamicInstancing = false;
			FObservation CompactGPU; Render(Instanced.Get(), true, ERenderMode::Lit, CompactGPU);
			EXPECT_EQ(CompactGPU.Pixels, D.Pixels); EXPECT_EQ(CompactGPU.GBuffer, D.GBuffer); EXPECT_EQ(CompactGPU.Shadow, D.Shadow);
			EXPECT_EQ(CompactGPU.Telemetry.StaticMesh.NativeDrawSubmissions, 1u);
			bDynamicInstancing = true;
			FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Instanced, FPrimitiveComponentId(1001));
			FObservation Removed; Render(Instanced.Get(), true, ERenderMode::Lit, Removed, EReadback::NoShadow);
			EXPECT_EQ(Removed.Pixels, Grouped.Pixels); EXPECT_EQ(Removed.GBuffer, Grouped.GBuffer);
			EXPECT_EQ(Removed.Telemetry.StaticMesh.NativeDrawSubmissions, 1u);
            auto DynamicInstances = Instances;
            for (auto& Instance : DynamicInstances) { Instance.LocalToPrimitive[3].x += .1; Instance.LocalToPrimitive[3].z = .1; }
            auto DynamicProxy = std::make_unique<FIndependentBindingProxy>(Geometry.get(), std::vector{Custom->GetRenderProxy()},
                std::make_shared<const std::vector<FStaticMeshRenderInstance>>(DynamicInstances));
            DynamicProxy->bDynamicSceneData = true;
            ASSERT_TRUE(DynamicProxy->SetCustomPrimitiveData(PrimitiveData));
            FSceneInterfaceTestAccess::AddPrimitiveProxy(*Instanced, FPrimitiveComponentId(1002), std::move(DynamicProxy), FMatrix(1.0));
            FObservation DualDirect, DualGPU;
            bDynamicInstancing = false; Render(Instanced.Get(), false, ERenderMode::Lit, DualDirect);
            FInstanceCullingCapture Capture;
            bDynamicInstancing = true; bAsyncCompute = true; Render(Instanced.Get(), true, ERenderMode::Lit, DualGPU, EReadback::All, &Capture);
            EXPECT_EQ(DualGPU.Pixels, DualDirect.Pixels); EXPECT_EQ(DualGPU.GBuffer, DualDirect.GBuffer); EXPECT_EQ(DualGPU.Shadow, DualDirect.Shadow);
            EXPECT_EQ(DualGPU.Telemetry.GBuffer.GPUCullingIndirectDraws, 1u);
            EXPECT_EQ(DualGPU.Telemetry.GBuffer.GPUCullingDispatchedViews, 1u);
            EXPECT_LE(DualGPU.Telemetry.GBuffer.GPUCullingBufferBytes, 2u * (sizeof(FInstanceCullingRun) + 16u) + 128u * sizeof(uint32) + sizeof(FRHIDrawIndexedIndirectArguments));
            EXPECT_GT(DualGPU.Telemetry.GBuffer.GPUCullingSceneCapacityBytes, 0u);
            EXPECT_EQ(DualGPU.Telemetry.GBuffer.GPUCullingStandaloneSceneCapacityBytes, 0u);
            const auto DualCounts = ReadVisibilityCounts(Capture); ASSERT_TRUE(DualCounts); EXPECT_EQ(DualCounts->Visible, 128u);
            bAsyncCompute = false;
            FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Instanced, FPrimitiveComponentId(1002));

			// Distinct materials force two indirect records. Group two starts at byte 256.
			auto SecondMaterial = std::make_unique<FInstancedStaticMeshSceneProxy>(Geometry.get(),
				std::vector{Dynamics.front()->GetRenderProxy()},
				std::make_shared<const std::vector<FStaticMeshRenderInstance>>(DynamicInstances));
			FSceneInterfaceTestAccess::AddPrimitiveProxy(*Instanced, FPrimitiveComponentId(1003), std::move(SecondMaterial), FMatrix(1.0));
			FObservation TwoDirect, TwoIndirect;
			bDynamicInstancing = false; Render(Instanced.Get(), false, ERenderMode::Lit, TwoDirect);
			bDynamicInstancing = true; Render(Instanced.Get(), true, ERenderMode::Lit, TwoIndirect);
			EXPECT_EQ(TwoIndirect.Telemetry.GBuffer.GPUCullingIndirectDraws, 2u);
			EXPECT_EQ(TwoIndirect.Telemetry.GBuffer.GPUCullingCandidates, 128u);
			EXPECT_NE(TwoDirect.GBuffer, Removed.GBuffer);
			EXPECT_EQ(TwoIndirect.Pixels, TwoDirect.Pixels);
			EXPECT_EQ(TwoIndirect.GBuffer, TwoDirect.GBuffer);
			EXPECT_EQ(TwoIndirect.Shadow, TwoDirect.Shadow);
			FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Instanced, FPrimitiveComponentId(1003));

		}
		// Keep a single aggregate primitive intersecting the frustum so the CPU broad
		// phase cannot remove its off-screen instances before indirect submission.
		for (const uint32 Outside : {0u, 32u})
		{
			auto Layout = Instances;
			for (size_t I = 0; I < Outside; ++I) Layout[I].LocalToPrimitive[3].x += 4.0;
			Instanced->UpdateInstancedStaticMeshInstances(FPrimitiveComponentId(1000),
				std::make_shared<const std::vector<FStaticMeshRenderInstance>>(std::move(Layout)));
			for (const bool Enabled : {false, true})
			{
				VisibilityMode = Enabled ? EViewVisibilityMode::Normal : EViewVisibilityMode::FrustumCullingDisabled;
				bTimePasses = Enabled && bProfile;
				const int Pairs = bTimePasses ? 12 : 1;
				for (int Pair = 0; Pair < Pairs; ++Pair)
				{
					FObservation D, G;
					FInstanceCullingCapture Culling;
					for (bool Indirect : {Pair % 2 == 0, Pair % 2 != 0})
						Render(Instanced.Get(), Indirect, ERenderMode::Lit, Indirect ? G : D, EReadback::NoShadow, Indirect ? &Culling : nullptr);
					EXPECT_EQ(D.Pixels, G.Pixels);
					EXPECT_EQ(D.GBuffer, G.GBuffer);
					EXPECT_EQ(D.Telemetry.GBuffer.GBufferSuccessfulDraws, 64u);
					EXPECT_EQ(G.Telemetry.GBuffer.GPUCullingIndirectDraws, 1u);
					EXPECT_EQ(G.Telemetry.GBuffer.GPUCullingDirectDraws, 0u);
					const auto Counts = ReadVisibilityCounts(Culling);
					ASSERT_TRUE(Counts);
					for (int Poll = 0; Poll < 60; ++Poll)
					{
						const auto Ready = [](const FGPUTimingQueryRHIRef& Q) {
							return Q && Q->GetResult().State == ERHIGPUTimingResultState::Ready;
						};
						if (!bTimePasses || (Ready(D.RasterTime) && Ready(G.RasterTime) && Ready(G.CullTime))) break;
						PollGeometryTimings();
					}
					EXPECT_EQ(Counts->Candidates, 64u);
					EXPECT_EQ(Counts->Culled, Enabled ? Outside : 0u);
					EXPECT_EQ(Counts->Visible, 64u - (Enabled ? Outside : 0u));
					CheckIndirectDraw(G, Counts->Visible);
					std::cout << "MAIN_VIEW_CULLING outside=" << Outside << " enabled=" << Enabled
						<< " pair=" << Pair << " direct_draws=" << D.Telemetry.GBuffer.GBufferSuccessfulDraws
						<< " indirect_draws=" << G.Telemetry.GBuffer.GPUCullingIndirectDraws
						<< " visible=" << Counts->Visible << " culled=" << Counts->Culled;
					if (bTimePasses)
					{
						for (const auto& Q : {D.RasterTime, G.RasterTime, G.CullTime})
						{
							ASSERT_TRUE(Q);
							ASSERT_EQ(Q->GetResult().State, ERHIGPUTimingResultState::Ready);
						}
						std::cout << " direct_raster_ns=" << D.RasterTime->GetResult().DurationNanoseconds
							<< " grouped_raster_ns=" << G.RasterTime->GetResult().DurationNanoseconds
							<< " compact_ns=" << G.CullTime->GetResult().DurationNanoseconds;
					}
					std::cout << '\n';
				}
			}
		}
		bTimePasses = false;
		VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		Instanced->UpdateInstancedStaticMeshInstances(FPrimitiveComponentId(1000),
			std::make_shared<const std::vector<FStaticMeshRenderInstance>>(Instances));
        {
            class FConservativeBoundsProxy final : public FInstancedStaticMeshSceneProxy
            {
            public:
                using FInstancedStaticMeshSceneProxy::FInstancedStaticMeshSceneProxy;
                auto GetLocalBounds() const -> FBox override { return FBox(FVector3(-10.0), FVector3(10.0)); }
            };
            auto Outside = Instances; for (auto& Instance : Outside) Instance.LocalToPrimitive[3].x += 4.0;
            FSceneTestOwner Zero;
            auto Proxy = std::make_unique<FConservativeBoundsProxy>(Geometry.get(), std::vector{Custom->GetRenderProxy()},
                std::make_shared<const std::vector<FStaticMeshRenderInstance>>(Outside));
            ASSERT_TRUE(Proxy->SetCustomPrimitiveData(PrimitiveData));
            FSceneInterfaceTestAccess::AddPrimitiveProxy(*Zero, FPrimitiveComponentId(5000), std::move(Proxy), FMatrix(1.0));
            VisibilityMode = EViewVisibilityMode::Normal;
            FObservation D, G;
            bDynamicInstancing = false; Render(Zero.Get(), false, ERenderMode::Lit, D, EReadback::NoShadow);
            FInstanceCullingCapture Capture;
            bDynamicInstancing = true; Render(Zero.Get(), true, ERenderMode::Lit, G, EReadback::NoShadow, &Capture);
            EXPECT_EQ(G.Pixels, D.Pixels); EXPECT_EQ(G.GBuffer, D.GBuffer);
            EXPECT_EQ(G.Telemetry.GBuffer.GPUCullingCandidates, 64u);
            const auto Counts = ReadVisibilityCounts(Capture); ASSERT_TRUE(Counts);
            EXPECT_EQ(Counts->Visible, 0u); EXPECT_EQ(Counts->Culled, 64u);
            CheckIndirectDraw(G, 0);
            Zero.Reset(); FlushRenderingCommands();
        }
        {
            // The conservative world-relative tolerance is 1e-9: move rejected
            // instances farther than that tolerance at the 1e12 world origin.
            auto Layout = Instances;
            for (size_t Index = 0; Index < 32; ++Index) Layout[Index].LocalToPrimitive[3].x += 4096.0;
            Instanced->UpdateInstancedStaticMeshInstances(FPrimitiveComponentId(1000), std::make_shared<const std::vector<FStaticMeshRenderInstance>>(Layout));
            ViewOrigin = FVector3(1099511627776.0, -1099511627776.0, 1099511627776.0);
            Instanced->UpdatePrimitiveTransform(FPrimitiveComponentId(1000), Math::TranslationMatrix(ViewOrigin));
            VisibilityMode = EViewVisibilityMode::Normal;
            for (const bool Async : {false, true})
            {
                bAsyncCompute = Async;
                FObservation D, G;
                bDynamicInstancing = false; Render(Instanced.Get(), false, ERenderMode::Lit, D, EReadback::NoShadow);
                FInstanceCullingCapture Capture;
                bDynamicInstancing = true; Render(Instanced.Get(), true, ERenderMode::Lit, G, EReadback::NoShadow, &Capture);
                EXPECT_EQ(G.Pixels, D.Pixels); EXPECT_EQ(G.GBuffer, D.GBuffer);
                const auto Counts = ReadVisibilityCounts(Capture); ASSERT_TRUE(Counts);
                EXPECT_EQ(Counts->Visible, 32u); EXPECT_EQ(Counts->Culled, 32u);
                EXPECT_EQ(G.Telemetry.GBuffer.GPUCullingAsyncComputeEligibleViews, Async ? 1u : 0u);
            }
            bAsyncCompute = false; ViewOrigin = FVector3(0.0); VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
            Instanced->UpdatePrimitiveTransform(FPrimitiveComponentId(1000), FMatrix(1.0));
            Instanced->UpdateInstancedStaticMeshInstances(FPrimitiveComponentId(1000), std::make_shared<const std::vector<FStaticMeshRenderInstance>>(Instances));
        }
        {
            const char* SampleFile = std::getenv("DURIN_GPUSCENE_FAMILY_SAMPLE_FILE");
#if !defined(NDEBUG) || DURIN_WITH_TRACY
            if (SampleFile) FAIL() << "View-family sampling requires Release with Tracy disabled.";
#endif
            constexpr uint32 Warmups = 30;
            constexpr uint32 Samples = 120;
            const uint32 TimedIterations = SampleFile ? Warmups + Samples : 0;
            const bool bSampleLargeISM = SampleFile && std::getenv("DURIN_GPUSCENE_FAMILY_1024");
            TStrongObjectPtr<DMaterial> Opaque(NewObject<DMaterial>());
            auto OpaqueProperties = Properties;
            OpaqueProperties.BlendMode = EMaterialBlendMode::Opaque;
            ASSERT_TRUE(Opaque->SetStaticProperties(OpaqueProperties));
            ASSERT_TRUE(Opaque->SetMaterialExpressions(Expressions, Outputs));
            FinishTestAssetCompilation(*Opaque);
            ASSERT_EQ(Opaque->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
            FSceneTestOwner OpaqueISM;
            auto Layout = Instances;
            if (bSampleLargeISM)
            {
                for (size_t Index = Layout.size(); Index < 1024; ++Index)
                {
                    auto Instance = Instances[Index % Instances.size()];
                    Instance.Id = static_cast<uint32>(Index) + 1;
                    Layout.push_back(Instance);
                }
            }
            auto OpaqueProxy = std::make_unique<FInstancedStaticMeshSceneProxy>(Geometry.get(), std::vector{Opaque->GetRenderProxy()},
                std::make_shared<const std::vector<FStaticMeshRenderInstance>>(std::move(Layout)));
            ASSERT_TRUE(OpaqueProxy->SetCustomPrimitiveData(PrimitiveData));
            FSceneInterfaceTestAccess::AddPrimitiveProxy(*OpaqueISM, FPrimitiveComponentId(1100), std::move(OpaqueProxy), FMatrix(1.0));
            FDirectionalLightSceneData FamilyLight;
            FamilyLight.Intensity = 3.f;
            ASSERT_NE(PublishLightForTest<FDirectionalLightSceneProxy>(*OpaqueISM, FLightComponentId(1100), FamilyLight), nullptr);
            std::string CSV = "sample,submit_ns,init_views_ns,indirect_view_0,indirect_view_1,source_batches_view_0,source_batches_view_1\n";
            FByteBuffer FamilyPixels;
            EnqueueRenderCommand("SampleGPUSceneViewFamily", [&](FRHICommandListImmediate& Commands) {
                auto Target = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D(
                    "GPUScene.FamilySample", 384, 192, EPixelFormat::SRGBA8_UNORM)
                    .SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy));
                ASSERT_TRUE(Target);
                static std::array<uint64, 2> IndirectDraws;
                static size_t SeenViews;
                static std::array<size_t, 2> SourceBatches;
                static uint64 InitViewsNanoseconds;
                auto InitViewsSampling = RendererSamples::SceneInitViews.Observe(SampleFile ? +[](uint64 Value) { InitViewsNanoseconds = Value; } : nullptr);
                for (uint32 Iteration = 0; Iteration <= TimedIterations; ++Iteration)
                {
                    FGeometryQualificationFrame Frame(Commands);
                    FSceneViewFamily Family;
                    const bool bVerifyBatch = Iteration == TimedIterations;
                    Family.Scene = OpaqueISM.Get();
                    Family.bCaptureGraph = bVerifyBatch;
                    Family.Options.bEnableGPUCulling = true;
                    Family.Options.bEnableDynamicInstancing = true;
                    Family.StatisticsScope = EViewStatisticsScope::AllViews;
                    for (uint32 Index = 0; Index < 2; ++Index)
                    {
                        FSceneViewInitOptions View(Family);
                        View.UnconstrainedViewRect = {192 * Index, 0, 192, 192};
                        View.ViewLocation = FVector3(.02 * Index, 0.0, 0.0);
                        View.ViewMatrix = Math::TranslationMatrix(-View.ViewLocation);
                        View.Settings.Mode.RenderMode = ERenderMode::Lit;
                        View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
                        AddSceneView(std::move(View));
                    }
                    SeenViews = 0;
                    SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) {
                        if (SeenViews < IndirectDraws.size())
                        {
                            IndirectDraws[SeenViews] = Value.GBuffer.GPUCullingIndirectDraws;
                            // This fixture has exactly one section per source batch.
                            SourceBatches[SeenViews] = Value.StaticMesh.PreparedStaticMeshSections;
                        }
                        ++SeenViews;
                    });
                    const auto Start = std::chrono::steady_clock::now();
                    const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
                    const auto SubmitNanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - Start).count();
                    ASSERT_EQ(Result.Result, ERenderViewResult::Success);
                    ASSERT_EQ(Result.PerViewStatistics.size(), 2u);
                    ASSERT_EQ(SeenViews, 2u);
                    ASSERT_EQ(IndirectDraws, (std::array<uint64, 2>{1, 1}));
                    if (bVerifyBatch)
                    {
                        const size_t ExpectedSources = bSampleLargeISM ? 1024 : Instances.size();
                        EXPECT_EQ(SourceBatches, (std::array<size_t, 2>{1, 1}));
                        EXPECT_EQ(OpaqueISM->GPUScene->GetStatistics().InstanceIdBufferCreates, 0u);
                        ReadGeometryTexture(Commands, Target, FamilyPixels);
                        {
                            Family.bCaptureGraph = false;
                            // Disable CPU merging so the ISM emits one source draw per instance.
                            Family.Options.bEnableDynamicInstancing = false;
                            SeenViews = 0;
                            const auto Expanded = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
                            ASSERT_EQ(Expanded.Result, ERenderViewResult::Success);
                            ASSERT_EQ(SeenViews, 2u);
                            EXPECT_EQ(SourceBatches, (std::array<size_t, 2>{ExpectedSources, ExpectedSources}));
                            EXPECT_EQ(IndirectDraws, (std::array<uint64, 2>{1, 1}));
                            EXPECT_EQ(OpaqueISM->GPUScene->GetStatistics().InstanceIdBufferCreates, 0u);
                            EXPECT_EQ(OpaqueISM->GPUScene->GetStatistics().InstanceIdUploadBytes, 0u);
                            FByteBuffer ExpandedPixels;
                            ReadGeometryTexture(Commands, Target, ExpandedPixels);
                            EXPECT_EQ(FamilyPixels, ExpandedPixels);
                            Family.Options.bEnableDynamicInstancing = true;
                            Family.Options.bEnableGPUCulling = false;
                            Family.bCaptureGraph = true;
                            SeenViews = 0;
                            const auto Direct = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
                            ASSERT_EQ(Direct.Result, ERenderViewResult::Success);
                            EXPECT_EQ(SeenViews, 2u);
                            EXPECT_EQ(IndirectDraws, (std::array<uint64, 2>{1, 1}));
                            EXPECT_EQ(SourceBatches, (std::array<size_t, 2>{1, 1}));
                            EXPECT_EQ(OpaqueISM->GPUScene->GetStatistics().InstanceIdUploadBytes, 0u);
                            ASSERT_TRUE(Direct.GraphCapture);
                            EXPECT_EQ(Direct.InstanceCulling.IndirectDraws, 1u);
                            EXPECT_FALSE(Direct.InstanceCulling.PollVisibility);
                            FByteBuffer DirectPixels;
                            ReadGeometryTexture(Commands, Target, DirectPixels);
                            EXPECT_EQ(FamilyPixels, DirectPixels);
                        }
                        ASSERT_TRUE(Result.GraphCapture);
                        const auto& Capture = *Result.GraphCapture;
                        EXPECT_EQ(std::ranges::count_if(Capture.Passes, [](const auto& Pass) {
                            return Pass.Name.ends_with("Scene.InstanceCulling.Deferred");
                        }), 1);
                        const auto Runs = std::ranges::find(Capture.Resources, "Scene.InstanceCulling.Runs", &FRDGResourceCapture::Name);
                        ASSERT_NE(Runs, Capture.Resources.end());
                        EXPECT_EQ(Runs->BufferSize, 2u * sizeof(FInstanceCullingRun));
                        const auto Groups = std::ranges::find(Capture.Resources, "Scene.InstanceCulling.Groups", &FRDGResourceCapture::Name);
                        ASSERT_NE(Groups, Capture.Resources.end());
                        EXPECT_EQ(Groups->BufferSize, 2u * ((ExpectedSources + 63) / 64) * 16u);
                        const auto Buffer = std::ranges::find(Capture.Resources, "Scene.InstanceCulling.IndirectArguments", &FRDGResourceCapture::Name);
                        ASSERT_NE(Buffer, Capture.Resources.end());
                        std::vector<uint64> ArgumentOffsets;
                        for (const auto& Use : Capture.Parameters)
                        {
                            if (Use.ResourceId == Buffer->ResourceId && Use.Access == ERHIAccess::IndirectArgumentRead)
                            {
                                EXPECT_EQ(Use.BufferSize, sizeof(FRHIDrawIndexedIndirectArguments));
                                ArgumentOffsets.push_back(Use.BufferOffset);
                            }
                        }
                        std::ranges::sort(ArgumentOffsets);
                        EXPECT_EQ(ArgumentOffsets, (std::vector<uint64>{0, sizeof(FRHIDrawIndexedIndirectArguments)}));
                    }
                    else if (Iteration >= Warmups)
                        CSV += std::format("{},{},{},{},{},{},{}\n", Iteration - Warmups, SubmitNanoseconds, InitViewsNanoseconds,
                            IndirectDraws[0], IndirectDraws[1], SourceBatches[0], SourceBatches[1]);
                }
            });
            FlushRenderingCommands();
            {
                std::vector<FStaticMeshRenderInstance> Mirrored;
                for (uint32 Index = 0; Index < 10; ++Index)
                {
                    auto Instance = Instances[Index % Instances.size()];
                    Instance.Id = Index + 10001;
                    if (Index % 2) Instance.LocalToPrimitive[0][0] *= -1.0;
                    Mirrored.push_back(Instance);
                }
                // Collection must follow stable-ID order in GPUScene even when
                // the proxy receives the instances out of order.
                std::ranges::reverse(Mirrored);
                OpaqueISM->UpdateInstancedStaticMeshInstances(FPrimitiveComponentId(1100),
                    std::make_shared<const std::vector<FStaticMeshRenderInstance>>(std::move(Mirrored)));
                // One ordinary draw must use the unculled tail of each view's shared output.
                FSceneInterfaceTestAccess::AddPrimitiveProxy(*OpaqueISM, FPrimitiveComponentId(1101),
                    std::make_unique<FStaticMeshSceneProxy>(Geometry.get(), std::vector{Dynamics.back()->GetRenderProxy()}),
                    Instances.back().LocalToPrimitive);
                EnqueueRenderCommand("VerifySparseISMInstanceRuns", [&](FRHICommandListImmediate& Commands) {
                    FGeometryQualificationFrame Frame(Commands);
                    auto Target = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D(
                        "GPUScene.SparseISMRuns", 384, 192, EPixelFormat::SRGBA8_UNORM)
                        .SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy));
                    ASSERT_TRUE(Target);
                    FSceneViewFamily Family;
                    Family.Scene = OpaqueISM.Get();
                    Family.Options.bEnableGPUCulling = true;
                    Family.bCaptureGraph = true;
                    for (uint32 Index = 0; Index < 2; ++Index)
                    {
                        FSceneViewInitOptions View(Family);
                        View.UnconstrainedViewRect = {192 * Index, 0, 192, 192};
                        View.Settings.Mode.RenderMode = ERenderMode::Lit;
                        View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
                        AddSceneView(std::move(View));
                    }
                    static std::array<size_t, 4> Observed;
                    SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Telemetry) {
                        const auto& G = Telemetry.GBuffer;
                        Observed = {Telemetry.StaticMesh.PreparedStaticMeshSections, G.GPUCullingCandidates,
                            G.GPUCullingDirectDraws, G.GPUCullingDispatchedViews};
                    });
                    const auto Before = OpaqueISM->GPUScene->GetStatistics().InstanceIdUploadBytes;
                    const auto Mixed = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
                    ASSERT_EQ(Mixed.Result, ERenderViewResult::Success);
                    EXPECT_EQ(Observed, (std::array<size_t, 4>{3, 10, 1, 1}));
                    EXPECT_EQ(OpaqueISM->GPUScene->GetStatistics().InstanceIdUploadBytes, Before);
                    ASSERT_TRUE(Mixed.GraphCapture);
                    const auto& Resources = Mixed.GraphCapture->Resources;
                    const auto Ids = std::ranges::find(Resources, "Scene.InstanceCulling.VisibleInstances", &FRDGResourceCapture::Name);
                    ASSERT_NE(Ids, Resources.end());
                    EXPECT_EQ(Ids->BufferSize, 2u * 11u * sizeof(uint32));
                    Family.bCaptureGraph = false;
                    FByteBuffer GroupedPixels;
                    ReadGeometryTexture(Commands, Target, GroupedPixels);
                    Family.Options.bEnableGPUCulling = false;
                    Observed = {};
                    ASSERT_EQ(Renderer.RenderViewFamily_RenderThread(Commands, Family, Target).Result, ERenderViewResult::Success);
                    EXPECT_EQ(Observed, (std::array<size_t, 4>{3, 0, 1, 1}));
                    EXPECT_EQ(OpaqueISM->GPUScene->GetStatistics().InstanceIdUploadBytes, Before);
                    FByteBuffer DirectPixels;
                    ReadGeometryTexture(Commands, Target, DirectPixels);
                    EXPECT_EQ(GroupedPixels, DirectPixels);
                });
                FlushRenderingCommands();
            }
            if (SampleFile)
            {
                std::ofstream Output(std::filesystem::path(SampleFile), std::ios::binary);
                Output.write(CSV.data(), CSV.size());
                Output.flush();
                ASSERT_TRUE(Output.good());
                ASSERT_EQ(FamilyPixels.size(), 384u * 192u * 4u);
                std::ofstream Pixels(std::string(SampleFile) + ".rgba", std::ios::binary);
                Pixels.write(reinterpret_cast<const char*>(FamilyPixels.data()), FamilyPixels.size());
                ASSERT_TRUE(Pixels.good());
            }
        }
        if (const char* SampleFile = std::getenv("DURIN_GPUSCENE_SAMPLE_FILE"))
        {
            const char* Profile = std::getenv("DURIN_GPUSCENE_SAMPLE_PROFILE");
            const bool bReleaseSampling = Profile && std::string_view(Profile) == "release";
            if (bReleaseSampling)
            {
#if !defined(NDEBUG) || DURIN_WITH_TRACY
                FAIL() << "Release GPUScene sampling requires Release with Tracy disabled.";
#endif
                FRHIDiagnosticAvailability Diagnostics;
                GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
                    Diagnostics = GDynamicRHI->RHIGetDiagnosticSnapshot().Availability;
                });
                ASSERT_FALSE(Diagnostics.bRequested);
                // Exclusive external GPU ownership is admitted by the operator;
                // neither this fixture nor a CTest resource lock can establish it.
            }
            const uint32 Warmups = bReleaseSampling ? 30 : 2;
            const uint32 Samples = bReleaseSampling ? 120 : 6;
			// Output parity is checked outside sampling. Readback would otherwise
			// turn the RenderView CPU span into a capture/synchronization measurement.
            bCaptureOutputs = false;
            std::string CSV = "scenario,sample,view,mode,update_ns,warmup_ns,gbuffer_ns,cull_ns,shadow_ns,attribute_upload_bytes,attribute_upload_ranges,buffer_rebuilds,scene_gpu_capacity_bytes,scene_mirror_capacity_bytes,native_draws,shadow_native_draws,persistent_hits,persistent_misses,culling_transient_bytes,shadow_cascades,shadow_target_backend_bytes,record_ns,instance_id_buffer_creates,instance_id_upload_bytes,cpu_primitive_update_visits,update_queue_capacity_bytes\n";
            auto Statistics = [&] {
                FGPUSceneStatistics Result;
                EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate&) { Result = Instanced->GPUScene->GetStatistics(); });
                WaitForRenderCommand(ERenderCommandFenceMode::RenderThread); return Result;
            };
            auto WaitTimings = [&](const FObservation& Observation) {
                for (uint32 Poll = 0; Poll < 128; ++Poll)
                {
                    const auto Ready = [](const FGPUTimingQueryRHIRef& Query) {
                        return !Query || Query->GetResult().State == ERHIGPUTimingResultState::Ready;
                    };
                    if (Ready(Observation.RasterTime) && Ready(Observation.CullTime) && Ready(Observation.ShadowTime)) break;
                    PollGeometryTimings();
                }
            };
            struct FWorkload { const char* Name; uint32 Count; bool Dynamic; uint32 Views; bool Cascades; };
            for (const auto Work : {FWorkload{"static-small", 3, false, 1, false}, FWorkload{"static-large", 256, false, 1, false},
                FWorkload{"dynamic-large", 256, true, 1, false}, FWorkload{"multi-view", 64, false, 2, false},
                FWorkload{"shadow-heavy", 64, false, 1, true}})
            {
                std::vector<FStaticMeshRenderInstance> Layout;
                for (uint32 Index = 0; Index < Work.Count; ++Index)
                {
                    auto Instance = Instances[Index % Instances.size()]; Instance.Id = Index + 1;
                    const uint32 Side = Work.Count > 64 ? 16 : 8;
                    const double Scale = Work.Count > 64 ? .04 : .09;
                    Instance.LocalToPrimitive = Math::ScaleMatrix(FVector3(Scale));
                    Instance.LocalToPrimitive[3] = FVector4(-.85 + 1.7 * (Index % Side) / (Side - 1), -.85 + 1.7 * (Index / Side) / (Side - 1), .2, 1.0);
                    Layout.push_back(Instance);
                }
                Instanced->UpdateInstancedStaticMeshInstances(FPrimitiveComponentId(1000), std::make_shared<const std::vector<FStaticMeshRenderInstance>>(Layout));
                ShadowCandidate = Work.Cascades ? EDirectionalShadowCandidate::ThreeCascades : EDirectionalShadowCandidate::SingleMap;
                VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled; bTimePasses = true;
                for (uint32 Iteration = 0; Iteration < Warmups + Samples; ++Iteration)
                {
                    uint64 UpdateNanoseconds = 0;
                    if (Work.Dynamic)
                    {
                        const auto UpdateStart = std::chrono::steady_clock::now();
                        Layout[0].LocalToPrimitive[3].z = .2 + .0001 * (Iteration + 1);
                        ASSERT_TRUE(Layout[0].CustomData.Set(3, std::array{.7f + .001f * Iteration, 0.f, 0.f}));
                        Instanced->UpdateInstancedStaticMeshInstances(FPrimitiveComponentId(1000), std::make_shared<const std::vector<FStaticMeshRenderInstance>>(Layout));
                        FlushRenderingCommands();
                        UpdateNanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - UpdateStart).count();
                    }
                    for (uint32 ViewIndex = 0; ViewIndex < Work.Views; ++ViewIndex)
                    {
                        ViewOrigin = FVector3(.02 * ViewIndex, 0.0, 0.0);
                        for (uint32 Order = 0; Order < 3; ++Order)
                        {
                            const uint32 Mode = Iteration % 2 ? 2 - Order : Order;
                            bDynamicInstancing = Mode != 0;
                            const auto Before = Statistics();
                            FObservation Observed; Render(Instanced.Get(), Mode == 2, ERenderMode::Lit, Observed);
                            const auto After = Statistics(); WaitTimings(Observed);
                            const auto Duration = [](const FGPUTimingQueryRHIRef& Query) -> uint64 {
                                if (!Query) return 0;
                                EXPECT_EQ(Query->GetResult().State, ERHIGPUTimingResultState::Ready);
                                return Query->GetResult().DurationNanoseconds;
                            };
                            ASSERT_TRUE(Observed.RasterTime); ASSERT_TRUE(Observed.ShadowTime);
                            EXPECT_EQ(Observed.Telemetry.DirectionalShadow.ShadowCascadeCount, Work.Cascades ? 3u : 1u);
                            EXPECT_EQ(Observed.Telemetry.StaticMesh.PrimitiveUniformUploads, 0u);
                            const auto Upload = After.UploadBytes - Before.UploadBytes;
                            if (Iteration >= Warmups)
                            {
                                if (!Work.Dynamic || Order != 0 || ViewIndex != 0) EXPECT_EQ(Upload, 0u);
                                else { EXPECT_GT(Upload, 0u); EXPECT_LE(Upload, sizeof(FPrimitiveSceneShaderData) + sizeof(FInstanceSceneShaderData) + sizeof(FPrimitiveCustomData)); }
								EXPECT_EQ(After.InstanceIdBufferCreates, Before.InstanceIdBufferCreates);
								EXPECT_EQ(After.InstanceIdUploadBytes, Before.InstanceIdUploadBytes);
                                CSV += std::format("{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}\n", Work.Name, Iteration - Warmups, ViewIndex, Mode,
                                    Order == 0 && ViewIndex == 0 ? UpdateNanoseconds : 0, Observed.WarmupNanoseconds, Duration(Observed.RasterTime), Duration(Observed.CullTime), Duration(Observed.ShadowTime),
                                    Upload, After.UploadRanges - Before.UploadRanges, After.BufferRebuilds - Before.BufferRebuilds,
                                    After.CapacityBytes, After.MirrorCapacityBytes, Observed.Telemetry.StaticMesh.NativeDrawSubmissions,
                                    Observed.Telemetry.DirectionalShadow.ShadowNativeDrawSubmissions, Observed.Telemetry.StaticMesh.PersistentCommandHits,
                                    Observed.Telemetry.StaticMesh.PersistentCommandMisses, Observed.Telemetry.GBuffer.GPUCullingBufferBytes, Observed.Telemetry.DirectionalShadow.ShadowCascadeCount, Observed.Telemetry.DirectionalShadow.ShadowTargetBackendBytes, Observed.RecordingNanoseconds,
                                    After.InstanceIdBufferCreates - Before.InstanceIdBufferCreates, After.InstanceIdUploadBytes - Before.InstanceIdUploadBytes,
                                    After.CPUPrimitiveUpdateVisits - Before.CPUPrimitiveUpdateVisits, After.UpdateQueueCapacityBytes);
                            }
                        }
                    }
                }
                std::ofstream Output(std::filesystem::path(SampleFile), std::ios::binary);
                Output.write(CSV.data(), CSV.size()); Output.flush(); ASSERT_TRUE(Output.good());
            }
            std::cout << "GPUScene " << (bReleaseSampling ? "Release" : "diagnostic")
                << " samples: " << SampleFile << " warmups=" << Warmups << " samples=" << Samples
                << " per mode/view; external quiet-lane admission required\n";
            bCaptureOutputs = true; bTimePasses = false; bDynamicInstancing = true; ViewOrigin = FVector3(0.0); ShadowCandidate = EDirectionalShadowCandidate::SingleMap;
            Instanced->UpdateInstancedStaticMeshInstances(FPrimitiveComponentId(1000), std::make_shared<const std::vector<FStaticMeshRenderInstance>>(Instances));
        }
		auto ExpectMissingStage = [&](std::string_view FactoryName, RendererPrivate::EMeshPipelinePass Pass) {
			using namespace RendererPrivate;
			const auto Selected = Custom->GetGameThreadShaderMap();
			ASSERT_TRUE(Selected);
			const auto Factory = FindMeshVertexFactory(FXxHash64::HashBuffer(FactoryName.data(), FactoryName.size()));
			ASSERT_TRUE(Factory);
			const auto& Properties = Selected->GetCompilationOutput().StaticProperties;
			EnqueueRenderCommand("CheckMissingMaterialStage", [&](FRHICommandListImmediate&) {
				const auto& Processor = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, Pass);
				const FMeshPassProcessorBatch Batch{Properties, *Factory, {}, FGraphicsPipelineStateInitializer::EPrimitiveTopology::TriangleList, {}};
				FMeshPassShaders Rejected;
				const auto Before = GetShaderBuildStats().Compilations;
				const auto Result = Processor.PrepareShaders(Batch, Selected, Rejected);
				EXPECT_FALSE(Result);
				EXPECT_FALSE(Rejected.MaterialShaders);
				EXPECT_EQ(GetShaderBuildStats().Compilations, Before);
			});
			FlushRenderingCommands();
		};
		// Local geometry uses the same entry for direct and GPU-selected instance IDs.
		EXPECT_EQ(Custom->GetGameThreadShaderMap(), Program);
		Properties.GeometryUsage = 1;
		ASSERT_TRUE(Custom->SetStaticProperties(Properties));
		FinishTestAssetCompilation(*Custom);
		// Independent factories also support local geometry. Count only the Local partition.
		auto CheckLocalStages = [&](size_t Expected) {
			const auto Selected = Custom->GetGameThreadShaderMap();
			ASSERT_TRUE(Selected);
			const auto* Local = FindMaterialShaderEntry("FStaticMeshVertexShader");
			ASSERT_TRUE(Local && Local->VertexFactory);
			FMaterialShaderTypes Query;
			const auto Factory = RendererPrivate::FindMeshVertexFactory(Local->VertexFactory()->GetStableKey());
			ASSERT_TRUE(Factory);
			Query.AddShaderType(Factory->GetShaderType(RendererPrivate::MaterialMeshPassForward));
			FMaterialShaders Stages;
			ASSERT_TRUE(Selected->TryGetShaders(Query, Local->VertexFactory(), Stages));
			const auto* Owner = Stages.GetShader(EShaderFrequency::Vertex)->GetShaderMap();
			ASSERT_NE(Owner->GetContent(Local->VertexFactory()), nullptr);
			EXPECT_EQ(Owner->GetContent(Local->VertexFactory())->GetNumShaders(), Expected);
		};
		CheckLocalStages(4);
		FObservation LocalOnly; Render(Instanced.Get(), true, ERenderMode::Lit, LocalOnly, EReadback::ColorOnly);
		EXPECT_EQ(LocalOnly.Pixels, Grouped.Pixels);
		EXPECT_EQ(LocalOnly.Telemetry.GBuffer.GPUCullingIndirectDraws, 1u);
		EXPECT_EQ(LocalOnly.Telemetry.GBuffer.GBufferSuccessfulDraws, 64u);
		ExpectMissingStage("SplineVertexFactory", RendererPrivate::EMeshPipelinePass::Forward);
		Properties.PassUsage = 1;
		ASSERT_TRUE(Custom->SetStaticProperties(Properties));
		FinishTestAssetCompilation(*Custom);
		CheckLocalStages(2);
		ExpectMissingStage("LocalVertexFactory", RendererPrivate::EMeshPipelinePass::ShadowDepth);
		Properties.GeometryUsage = 5; Properties.PassUsage = 7;
		ASSERT_TRUE(Custom->SetStaticProperties(Properties));
		FinishTestAssetCompilation(*Custom);
		const auto RestoredProgram = Custom->GetGameThreadShaderMap();
		ASSERT_TRUE(RestoredProgram);
		std::reverse(Instances.begin(), Instances.end());
		Instanced->UpdateInstancedStaticMeshInstances(FPrimitiveComponentId(1000), std::make_shared<const std::vector<FStaticMeshRenderInstance>>(Instances));
		FObservation Reordered; Render(Instanced.Get(), true, ERenderMode::Lit, Reordered, EReadback::ColorOnly);
		EXPECT_EQ(Reordered.Pixels, Grouped.Pixels);
		ASSERT_TRUE(PrimitiveData.Set(29, std::array{.04f, 0.f, .02f}));
		Instanced->UpdatePrimitiveCustomData(FPrimitiveComponentId(1000), PrimitiveData);
		FObservation Moved; Render(Instanced.Get(), true, ERenderMode::Lit, Moved);
		EXPECT_NE(Moved.Pixels, Reordered.Pixels);
		EXPECT_EQ(Moved.Telemetry.GBuffer.GPUCullingIndirectDraws, 1u);
		ASSERT_TRUE(Instances.front().CustomData.Set(31, std::array{0.f}));
		Instanced->UpdateInstancedStaticMeshInstances(FPrimitiveComponentId(1000), std::make_shared<const std::vector<FStaticMeshRenderInstance>>(Instances));
		FObservation Masked; Render(Instanced.Get(), true, ERenderMode::Lit, Masked);
		EXPECT_EQ(Masked.Telemetry.GBuffer.GPUCullingIndirectDraws, 1u);
		EXPECT_NE(Masked.GBuffer[4], Moved.GBuffer[4]);
		EXPECT_NE(Masked.Shadow, Moved.Shadow);
		Instances.pop_back();
		Instanced->UpdateInstancedStaticMeshInstances(FPrimitiveComponentId(1000), std::make_shared<const std::vector<FStaticMeshRenderInstance>>(Instances));
		FObservation Changed, Repeated;
		Render(Instanced.Get(), false, ERenderMode::Lit, Changed, EReadback::ColorOnly);
		Render(Instanced.Get(), false, ERenderMode::Lit, Repeated, EReadback::ColorOnly);
		EXPECT_NE(Changed.Pixels, Grouped.Pixels); EXPECT_EQ(Changed.Pixels, Repeated.Pixels);
		EXPECT_EQ(Changed.Telemetry.GBuffer.GBufferSuccessfulDraws, 63u);
		EXPECT_EQ(Custom->GetGameThreadShaderMap(), RestoredProgram);
		Instanced->UpdateInstancedStaticMeshInstances(FPrimitiveComponentId(1000), std::make_shared<const std::vector<FStaticMeshRenderInstance>>());
		FObservation Empty; Render(Instanced.Get(), false, ERenderMode::Unlit, Empty);
		EXPECT_EQ(Empty.Telemetry.StaticMesh.PreparedStaticMeshPrimitives, 0u);
		Instanced.Reset(); Dynamic.Reset();
		FlushRenderingCommands();
		EnqueueRenderCommand("InitializePreparedStaticMeshResources", [&](FRHICommandListImmediate&) { Geometry->ReleaseResources(); });
		FlushRenderingCommands();
	}

}

TEST(FMaterialParameterCollectionVulkanTests,
	WorldSnapshotsDriveForwardGBufferAndMaskedShadowValues)
{
	using namespace Durin;
	using namespace Durin::Tests;
	InitializeDObjectSystem();
	if (!FAssetCompilingManager::Get().IsAcceptingRequests())
		InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(InitializeAssetRuntime());
	ASSERT_TRUE(RefreshTestAssetRegistry());
	FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::InitializeTestRHI(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness RendererLifecycle("MaterialCollectionQualification");
	RendererLifecycle.Start(Renderer);
	FGeometryRendererCleanup Cleanup(RendererLifecycle);
	{
		TStrongObjectPtr<DMaterialParameterCollection> Collection(
			NewObject<DMaterialParameterCollection>());
		const FGuid ColorId = FGuid::NewGuid();
		const FGuid MaskId = FGuid::NewGuid();
		const std::array Declarations{
			FMaterialParameterCollectionDeclaration{.Id = ColorId,
				.Name = FName("Color"), .Type = EMaterialParameterType::Vector,
				.DefaultValue = FVector4(1.0, 0.0, 0.0, 0.0)},
			FMaterialParameterCollectionDeclaration{.Id = MaskId,
				.Name = FName("Mask"), .Type = EMaterialParameterType::Scalar,
				.DefaultValue = FVector4(1.0, 0.0, 0.0, 0.0)}};
		ASSERT_TRUE(Collection->SetDeclarations(Declarations));
		auto Layout = Collection->BuildLayout();
		ASSERT_TRUE(Layout);

		TStrongObjectPtr<DMaterial> Material(
			NewObject<DMaterial>());
		TStrongObjectPtr<DMaterialExpressionCollectionParameter> Color(
			NewObject<DMaterialExpressionCollectionParameter>());
		TStrongObjectPtr<DMaterialExpressionCollectionParameter> Mask(
			NewObject<DMaterialExpressionCollectionParameter>());
		Color->Id = FGuid::NewGuid(); Color->Collection = Collection.Get();
		Color->ParameterId = ColorId;
		Mask->Id = FGuid::NewGuid(); Mask->Collection = Collection.Get();
		Mask->ParameterId = MaskId;
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_BaseColor) = {Color.Get()};
		Outputs.Get(EMaterialProperty::MP_OpacityMask) = {Mask.Get()};
		const std::array<DMaterialExpression*, 2> Expressions{Color.Get(), Mask.Get()};
		FMaterialStaticProperties Properties;
		Properties.BlendMode = EMaterialBlendMode::Masked;
		Properties.OpacityMaskThreshold = 0.5f;
		Properties.bTwoSided = true;
		ASSERT_TRUE(Material->SetStaticProperties(Properties));
		ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
		FinishTestAssetCompilation(*Material);
		ASSERT_EQ(Material->GetMaterialCompileStatus().State,
			EMaterialCompileState::Ready);

		auto MakeSnapshot = [&](FVector4 ColorValue, float MaskValue, uint64 Version) {
			auto Snapshot = std::make_shared<FMaterialParameterCollectionSnapshot>();
			Snapshot->Layout = *Layout;
			Snapshot->Version = Version;
			Snapshot->Payload = Layout->DefaultPayload;
			auto Write = [&](FGuid Id, const FVector4& Value) {
				const auto Field = std::ranges::find(
					Layout->UniformLayout.Fields, Id,
					&FMaterialRenderField::ParameterId);
				if (Field == Layout->UniformLayout.Fields.end())
				{
					ADD_FAILURE() << "Missing collection field";
					return;
				}
				const std::array<float, 4> Components{
					static_cast<float>(Value.x), static_cast<float>(Value.y),
					static_cast<float>(Value.z), static_cast<float>(Value.w)};
				std::memcpy(Snapshot->Payload.data() + Field->Offset,
					Components.data(), Field->Size);
			};
			Write(ColorId, ColorValue);
			Write(MaskId, FVector4(MaskValue, 0.0, 0.0, 0.0));
			return Snapshot;
		};

		FSceneTestOwner RedWorld;
		FSceneTestOwner GreenWorld;
		RedWorld->UpdateMaterialParameterCollection(
			MakeSnapshot(FVector4(1.0, 0.0, 0.0, 0.0), 1.0f, 1));
		GreenWorld->UpdateMaterialParameterCollection(
			MakeSnapshot(FVector4(0.0, 1.0, 0.0, 0.0), 1.0f, 1));
		const auto MaterialProxy = Material->GetRenderProxy();
		FProceduralGeometry Geometry;
		EnqueueRenderCommand("CapturePreparedStaticMeshView",
			[&](FRHICommandListImmediate& Commands) {
				Geometry = FProceduralGeometry::Create(Commands, 901, false);
				const auto* Resolved = MaterialProxy->GetMaterialNoFallback(MaterialProxy->GetFeatureLevel());
				// Exercise proxy retirement and a second invalidation arriving during the drain.
				auto Pending = MakeRefCount<FMaterialRenderProxy>();
				Durin::Testing::ApplyMaterialTestState(*Pending, {.bIsCompiling = true});
				EXPECT_FALSE(Pending->EvaluateUniformExpressions_RenderThread());
				auto Deleted = MakeRefCount<FMaterialRenderProxy>();
				auto Resource = std::make_shared<FMaterialResource>(FMaterialCompilationConfiguration{});
				Resource->SetRenderingThreadShaderMap(Resolved->GetRenderingThreadShaderMap(), Resolved->GetRenderingThreadProperties(), false);
				Deleted->SetMaterial_RenderThread(Resource);
				ASSERT_TRUE(Deleted->EvaluateUniformExpressions_RenderThread());
			const auto* DeletedCache = &Deleted->GetUniformExpressionCache();
				Deleted = nullptr;
				auto* Cache = &Pending->GetUniformExpressionCache();
				uint32 Refreshes = 0;
				auto Drain = [&] {
					FMaterialRenderProxy::UpdateDeferredCachedUniformExpressions(Commands, [&](const FMaterial& Material, FUniformExpressionCache& Target) {
						EXPECT_NE(&Target, DeletedCache);
						if (&Target != Cache) return false;
						++Refreshes;
						const bool Updated = Target.UpdateUniformBuffer(Commands, Material.GetRenderingThreadShaderMap());
						if (Refreshes == 1) Pending->InvalidateUniformExpressionCache_RenderThread();
						return Updated;
					});
				};
				Drain();
				EXPECT_EQ(Refreshes, 0u);
				Pending->SetMaterial_RenderThread(Resource);
				Pending->InvalidateUniformExpressionCache_RenderThread();
				Drain();
				ASSERT_EQ(Refreshes, 1u);
				const auto First = Cache->GetRetainedUniformRange();
				ASSERT_TRUE(First.Buffer);
				Drain();
				Drain();
				EXPECT_EQ(Refreshes, 2u);
				EXPECT_EQ(Cache->GetRetainedUniformRange().Buffer, First.Buffer);

				Tasks::FTaskEvent Gate("Material.Record");
				FRHISubCommandList Child(std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, FName("MaterialReader")));
				auto Reader = FRDGBuilder::LaunchParallelRecording("Material.Reader", Commands, Child,
					[First](FRHISubCommandList& List) {
						EXPECT_TRUE(First.ResourceOwner);
						List.FinishRecording();
					}, Tasks::Prerequisites(Gate));
				EXPECT_FALSE(Reader.IsCompleted());
				Gate.Trigger();
				Pending->InvalidateUniformExpressionCache_RenderThread(true);
				EXPECT_TRUE(Reader.IsCompleted());
				Pending->InvalidateUniformExpressionCache_RenderThread();
				Drain();
				EXPECT_EQ(Refreshes, 3u);
				EXPECT_NE(Cache->GetRetainedUniformRange().Buffer, First.Buffer);
				for (FScene* Scene : {RedWorld.Get(), GreenWorld.Get()})
				{
					auto Proxy = std::make_unique<FProceduralProxy>();
					Proxy->Geometry = Geometry;
					Proxy->Materials = {MaterialProxy, MaterialProxy};
					ASSERT_TRUE(Proxy->PublishGeometry());
					FMatrix Transform(1.0);
					Transform[0][0] = Transform[1][1] = Transform[2][2] = 0.8;
					Transform[3][0] = 0.05;
					FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene,
						FPrimitiveComponentId(901), std::move(Proxy), Transform);
				}
			});
		FlushRenderingCommands();
		for (FScene* Scene : {RedWorld.Get(), GreenWorld.Get()})
		{
			FDirectionalLightSceneData Light;
			Light.Intensity = 3.0f;
			ASSERT_NE(PublishLightForTest<FDirectionalLightSceneProxy>(
				*Scene, FLightComponentId(901), Light), nullptr);
		}
		FlushRenderingCommands();
		// Exercise command reuse across equal-version
		// world snapshots, changed bindings, incompatible schemas and default fallback.
		std::unordered_set<FScene*> PreparedCollectionScenes;
		auto RenderCollection = [&](FScene* Scene, FByteBuffer& Pixels, FStaticMeshRenderTelemetry* OutMesh = nullptr) {
			FSceneViewInitOptions View;
			View.UnconstrainedViewRect.Width = 192; View.UnconstrainedViewRect.Height = 108;
			View.Settings.Mode.RenderMode = ERenderMode::Unlit;
			View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
			if (PreparedCollectionScenes.insert(Scene).second)
			{
				// Prime each scene's fixed program before observing collection-only mutations.
				const auto Outcome = RenderPreparedGeometryView(Renderer, *Scene, View,
					FRHITextureCreateDesc::Create2D("CollectionCachePreparation", 192, 108, EPixelFormat::SRGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy));
				EXPECT_EQ(Outcome, ERenderViewResult::Success);
				if (Outcome != ERenderViewResult::Success) return;
			}
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
				const auto Target = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("CollectionCacheCorrectness", 192, 108, EPixelFormat::SRGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy));
				ASSERT_TRUE(Target);
				static FStaticMeshRenderTelemetry* Sink = nullptr;
				if (OutMesh)
				{
					Sink = OutMesh;
					SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) { *Sink = Value.StaticMesh; });
				}
				FGeometryQualificationFrame FrameScope(Commands);
				const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Durin::FSceneViewFamily(Scene, View), Target).Result;
				if (OutMesh)
				{
					SetViewRenderTelemetrySink(nullptr);
					Sink = nullptr;
				}
				EXPECT_EQ(Result, ERenderViewResult::Success);
				if (Result == ERenderViewResult::Success) ReadGeometryTexture(Commands, Target, Pixels);
			});
			FlushRenderingCommands();
		};
		const auto MeasureCollection = [&](FScene* Scene, FByteBuffer& Pixels) {
			FStaticMeshRenderTelemetry Mesh;
			RenderCollection(Scene, Pixels, &Mesh);
			return Mesh;
		};
		// Share one material across persistent draws in two worlds and a default-only scene.
		{
			using namespace RendererPrivate;
			auto Mesh = MakeRenderData();
			Mesh->LODResources[0].Sections.resize(1);
			Mesh->RecalculateBounds();
			EnqueueRenderCommand("InitCollectionMesh", [&](FRHICommandListImmediate& Commands) {
				ASSERT_TRUE(Mesh->InitResources(Commands));
			});
			FlushRenderingCommands();
			FSceneTestOwner A, B, Defaults;
			A->UpdateMaterialParameterCollection(MakeSnapshot(FVector4(1,0,0,0), 1.0f, 1));
			B->UpdateMaterialParameterCollection(MakeSnapshot(FVector4(0,1,0,0), 1.0f, 1));
			for (auto* Scene : {A.Get(), B.Get(), Defaults.Get()})
				FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(951),
					std::make_unique<FStaticMeshSceneProxy>(Mesh.get(), std::vector{MaterialProxy}), FMatrix(1.0));
			FlushRenderingCommands();
			TRefCountPtr<FRHIUniformBuffer> MaterialBuffer;
			struct FBinding
			{
				FRHIUniformBufferRange Collection;
				uint64 Revision = 0;
				int32 Slot = INDEX_NONE;
			};
			auto Observe = [&](FScene* Scene, FByteBuffer& Pixels) {
				FBinding Binding;
				const auto Stats = MeasureCollection(Scene, Pixels);
				EXPECT_GT(Stats.PersistentCommandHits, 0u);
				EnqueueRenderCommand("InspectCollectionCommand", [&](FRHICommandListImmediate&) {
					const auto* Storage = Scene->FindCachedMeshDrawCommands();
					ASSERT_TRUE(Storage);
					ASSERT_EQ(Scene->GetPrimitiveSceneInfos().size(), 1u);
					const auto* Owner = Scene->GetPrimitiveSceneInfos().front();
					ASSERT_TRUE(Owner->GetStaticMeshes());
					const auto Info = Storage->SelectStaticCommand(*Owner, *Owner->GetStaticMeshes(), 0,
						EMeshPipelinePass::Forward).Source;
					const auto& MaterialData = MaterialProxy->GetUniformExpressionCache();
					ASSERT_TRUE(MaterialData.UniformBuffer);
					auto* Uniform = MaterialData.UniformBuffer->GetRHI();
					ASSERT_TRUE(Uniform);
					if (!MaterialBuffer) MaterialBuffer = Uniform;
					EXPECT_EQ(MaterialBuffer.GetReference(), Uniform);
					EXPECT_TRUE(Uniform->GetResourceTable().empty());
					const auto* Draw = Storage->GetCommand(Info);
					ASSERT_TRUE(Draw);
					Binding.Slot = Info.CommandIndex;
					Binding.Revision = Owner->GetStaticMeshCommandRevision();
					if (auto Override = Scene->GetParameterCollectionBuffer(*Layout))
					{
						ASSERT_TRUE(Override->ResourceOwner);
						Binding.Collection = std::move(*Override);
						EXPECT_TRUE(std::ranges::any_of(Draw->FragmentBindings.Parameters, [&](const auto& Parameter) {
							return Parameter.Resource == Binding.Collection.Buffer && Parameter.ResourceIndex == INDEX_NONE_U32;
						}));
					}
				});
				FlushRenderingCommands();
				return Binding;
			};
			FByteBuffer First, Second, Current;
			auto InitialA = Observe(A.Get(), First);
			const auto InitialB = Observe(B.Get(), Second);
			EXPECT_NE(InitialA.Collection.Buffer, InitialB.Collection.Buffer);
			Observe(Defaults.Get(), Current);
			EXPECT_EQ(Current, First);
			EXPECT_NE(First, Second);
			B->UpdateMaterialParameterCollection(MakeSnapshot(FVector4(0,0,1,0), 1.0f, 2));
			const auto Edited = Observe(B.Get(), Current);
			EXPECT_NE(Current, Second);
			EXPECT_EQ(Edited.Collection.Buffer, InitialB.Collection.Buffer);
			EXPECT_EQ(Edited.Slot, InitialB.Slot);
			EXPECT_EQ(Edited.Revision, InitialB.Revision);
			Observe(A.Get(), Current);
			EXPECT_EQ(Current, First);
			B->RemoveMaterialParameterCollection(Layout->CollectionId);
			const auto Fallback = Observe(B.Get(), Current);
			EXPECT_FALSE(Fallback.Collection.Buffer);
			EXPECT_GT(Fallback.Revision, Edited.Revision);
			EXPECT_EQ(Current, First);
			B->UpdateMaterialParameterCollection(MakeSnapshot(FVector4(0,1,0,0), 1.0f, 3));
			const auto Restored = Observe(B.Get(), Current);
			EXPECT_GT(Restored.Revision, Fallback.Revision);
			EXPECT_EQ(Current, Second);
			auto Invalid = MakeSnapshot(FVector4(0,1,0,0), 1.0f, 4);
			++Invalid->Layout.SchemaVersion;
			B->UpdateMaterialParameterCollection(Invalid);
			EXPECT_EQ(MeasureCollection(B.Get(), Current).StaticMeshSuccessfulDraws, 0u);
			B->UpdateMaterialParameterCollection(MakeSnapshot(FVector4(0,1,0,0), 1.0f, 5));
			Observe(B.Get(), Current);
			EXPECT_EQ(Current, Second);

			FHitProxyRenderRequest Picking;
			Picking.View.ViewRect.Width = Picking.View.ViewRect.Height = 64;
			Picking.View.ProjectionMatrix = FMatrix(1.0);
			Picking.View.ProjectionMatrix[3][2] = 0.5;
			Picking.View.ViewProjectionMatrix = Picking.View.ProjectionMatrix;
			Picking.Primitives = {{951, {17}}};
			Picking.Cache = std::make_shared<FHitProxyMapCache>();
			auto Pick = [&]() -> uint32 {
				std::shared_ptr<const FHitProxyMap> Map;
				const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
				do
				{
					EnqueueRenderCommand("PickCollectionMesh", [&](FRHICommandListImmediate& Commands) {
						FGeometryQualificationFrame Frame(Commands);
						Map = Renderer.RenderHitProxies(Commands, B.Get(), Picking);
					});
					FlushRenderingCommands();
				} while (!Map && std::chrono::steady_clock::now() < Deadline);
				FHitProxyPixel Pixel;
				if (!Map || !Map->ReadPixel(32, 32, Pixel)) return INDEX_NONE_U32;
				return Pixel.Id.Value;
			};
			EXPECT_EQ(Pick(), 17u);
			B->UpdateMaterialParameterCollection(MakeSnapshot(FVector4(0,1,0,0), 0.0f, 6));
			EXPECT_EQ(Pick(), 0u);

			for (auto* Scene : {A.Get(), B.Get(), Defaults.Get()}) PreparedCollectionScenes.erase(Scene);
			// A pending CPU reader keeps just the published range, never the scene map.
			std::atomic<bool> Released = false;
			std::jthread Reader([Range = std::move(InitialA.Collection), &Released] {
				Released.wait(false);
				ASSERT_TRUE(Range.ResourceOwner);
				EXPECT_EQ(Range.ResourceOwner.GetReference(), Range.Buffer);
				EXPECT_EQ(static_cast<FRHIUniformBuffer*>(Range.Buffer)->GetSize(), Range.Size);
			});
			A.Reset();
			FlushRenderingCommands();
			Released.store(true);
			Released.notify_one();
			Reader.join();
			B.Reset();
			Defaults.Reset();
			EnqueueRenderCommand("ReleaseCollectionMesh", [&](FRHICommandListImmediate&) { Mesh->ReleaseResources(); });
			FlushRenderingCommands();
		}
		FByteBuffer Red, Green, Repeated, Blue;
		RenderCollection(RedWorld.Get(), Red);
		RenderCollection(GreenWorld.Get(), Green);
		EXPECT_NE(Red, Green);
		for (auto* Scene : {RedWorld.Get(), GreenWorld.Get()})
		{
			const auto Stats = MeasureCollection(Scene, Repeated);
			EXPECT_EQ(Stats.StaticMeshSuccessfulDraws, 2u);
			EXPECT_EQ(Stats.PersistentCommandHits, 0u);
			EXPECT_EQ(Repeated, Scene == RedWorld.Get() ? Red : Green);
		}
		GreenWorld->UpdateMaterialParameterCollection(MakeSnapshot(FVector4(0,0,1,0), 1.0f, 2));
		EXPECT_EQ(MeasureCollection(GreenWorld.Get(), Blue).StaticMeshSuccessfulDraws, 2u);
		EXPECT_NE(Blue, Green);
		EXPECT_EQ(MeasureCollection(GreenWorld.Get(), Repeated).StaticMeshSuccessfulDraws, 2u);
		EXPECT_EQ(Repeated, Blue);
		RenderCollection(RedWorld.Get(), Repeated);
		EXPECT_EQ(Repeated, Red);
		auto Incompatible = MakeSnapshot(FVector4(0,1,0,0), 1.0f, 3);
		++Incompatible->Layout.SchemaVersion;
		GreenWorld->UpdateMaterialParameterCollection(Incompatible);
		const auto Rejected = MeasureCollection(GreenWorld.Get(), Repeated);
		EXPECT_EQ(Rejected.StaticMeshSuccessfulDraws, 0u);
		GreenWorld->RemoveMaterialParameterCollection(Layout->CollectionId);
		RenderCollection(GreenWorld.Get(), Repeated);
		EXPECT_EQ(Repeated, Red);
		GreenWorld->UpdateMaterialParameterCollection(MakeSnapshot(FVector4(0,1,0,0), 1.0f, 1));
		RenderCollection(GreenWorld.Get(), Repeated);
		EXPECT_EQ(Repeated, Green);

		FSceneViewInitOptions LitView;
		LitView.UnconstrainedViewRect.Width = 192; LitView.UnconstrainedViewRect.Height = 108;
		LitView.Settings.Mode.RenderMode = ERenderMode::Lit;
		LitView.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		LitView.Settings.DirectionalShadow.Candidate = EDirectionalShadowCandidate::SingleMap;
		for (auto* Scene : {RedWorld.Get(), GreenWorld.Get()})
			ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, LitView,
				FRHITextureCreateDesc::Create2D("CollectionLitPreparation", 192, 108, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)),
				ERenderViewResult::Success);
		EnqueueRenderCommand("CapturePreparedStaticMeshView",
			[&](FRHICommandListImmediate& Commands) {
				FSceneViewInitOptions View;
				View.UnconstrainedViewRect.Width = 192; View.UnconstrainedViewRect.Height = 108;
				View.Settings.Mode.VisibilityMode =
					EViewVisibilityMode::FrustumCullingDisabled;
				View.Settings.DirectionalShadow.Candidate =
					EDirectionalShadowCandidate::SingleMap;
				std::array<FByteBuffer, 2> ForwardPixels;
				for (size_t I = 0; I < 2; ++I)
				{
					View.Settings.Mode.RenderMode = ERenderMode::Unlit;
					const auto Target = GDynamicRHI->RHICreateTexture(Commands,
						FRHITextureCreateDesc::Create2D("CollectionForward", 192, 108,
							EPixelFormat::SRGBA8_UNORM).SetFlags(
								ETextureCreateFlags::RenderTargetable
								| ETextureCreateFlags::ShaderResource
								| ETextureCreateFlags::SourceCopy));
					FGeometryQualificationFrame FrameScope(Commands);
					ASSERT_EQ(Renderer.RenderViewFamily_RenderThread(Commands, Durin::FSceneViewFamily(I == 0 ? RedWorld.Get() : GreenWorld.Get(), View), Target).Result, ERenderViewResult::Success);
					ReadGeometryTexture(Commands, Target, ForwardPixels[I]);
				}
				size_t RedDominant = 0, GreenDominant = 0;
				for (size_t Pixel = 0; Pixel < ForwardPixels[0].size(); Pixel += 4)
				{
					RedDominant += std::to_integer<int>(ForwardPixels[0][Pixel])
						> std::to_integer<int>(ForwardPixels[0][Pixel + 1]) + 32;
					GreenDominant += std::to_integer<int>(ForwardPixels[1][Pixel + 1])
						> std::to_integer<int>(ForwardPixels[1][Pixel]) + 32;
				}
				EXPECT_GT(RedDominant, 1000u);
				EXPECT_GT(GreenDominant, 1000u);

				std::array<FByteBuffer, 2> GBufferMaterial;
				std::array<FByteBuffer, 2> ShadowDepth;
				View.Settings.Mode.RenderMode = ERenderMode::Lit;
				for (size_t I = 0; I < 2; ++I)
				{
					const auto Target = GDynamicRHI->RHICreateTexture(Commands,
						FRHITextureCreateDesc::Create2D("CollectionDeferred", 192, 108,
							EPixelFormat::SRGBA8_UNORM).SetFlags(
								ETextureCreateFlags::RenderTargetable
								| ETextureCreateFlags::ShaderResource
								| ETextureCreateFlags::SourceCopy));
					Durin::Tests::FPassCapture Reads;
					Reads.PostRenderBasePass = [&Pixels = GBufferMaterial[I]](FRDGBuilder& Graph, const FGBufferGraphOutput& Output) {
						AddEnqueueCopyPass(Graph, RDG_EVENT_NAME("Test.ReadCollectionMaterial"),
							{Output.Textures->Colors[0], {ERHITextureAspect::Color, 0, 1, 0, 1}},
							[&Pixels](FRHICommandListImmediate& LocalCommands, FRHITexture* Material, FRHITextureSubresourceRange) {
								Durin::Tests::ReadCopySourcePixels(LocalCommands, Material, Pixels);
							});
					};
					CaptureFirstShadowCascade(Reads, ShadowDepth[I]);
					FGeometryQualificationFrame FrameScope(Commands);
					FSceneViewFamily Family(I == 0 ? RedWorld.Get() : GreenWorld.Get(), View);
					Reads.AttachTo(Family);
					Family.StatisticsScope = EViewStatisticsScope::PrimaryView;
					const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
					ASSERT_EQ(Result.Result, ERenderViewResult::Success);
					ASSERT_EQ(Result.PerViewStatistics.size(), 1u);
					EXPECT_GT(Result.PerViewStatistics.front().Shadow.DrawCalls, 0u);
				}
				for (const auto& Pixels : GBufferMaterial)
					ASSERT_EQ(Pixels.size(), 192u * 108u * 4u);
				EXPECT_NE(GBufferMaterial[0], GBufferMaterial[1]);
				auto Covered = [](const FByteBuffer& Pixels) {
					size_t Count = 0;
					for (size_t Offset = 0; Offset < Pixels.size(); Offset += sizeof(float))
					{
						float Depth = 1.0f;
						std::memcpy(&Depth, Pixels.data() + Offset, sizeof(float));
						Count += Depth < 1.0f;
					}
					return Count;
				};
				EXPECT_GT(Covered(ShadowDepth[0]), 100u);
				EXPECT_GT(Covered(ShadowDepth[1]), 100u);
			});
		FlushRenderingCommands();

		GreenWorld->UpdateMaterialParameterCollection(
			MakeSnapshot(FVector4(0.0, 1.0, 0.0, 0.0), 0.0f, 2));
		FlushRenderingCommands();
		EnqueueRenderCommand("CapturePreparedStaticMeshView",
			[&](FRHICommandListImmediate& Commands) {
				FSceneViewInitOptions View;
				View.UnconstrainedViewRect.Width = 192; View.UnconstrainedViewRect.Height = 108;
				View.Settings.Mode.RenderMode = ERenderMode::Lit;
				View.Settings.Mode.VisibilityMode =
					EViewVisibilityMode::FrustumCullingDisabled;
				View.Settings.DirectionalShadow.Candidate =
					EDirectionalShadowCandidate::SingleMap;
				const auto Target = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("CollectionMaskedOut", 192, 108,
						EPixelFormat::SRGBA8_UNORM).SetFlags(
							ETextureCreateFlags::RenderTargetable
							| ETextureCreateFlags::ShaderResource
							| ETextureCreateFlags::SourceCopy));
				FByteBuffer MaskedShadow;
				Durin::Tests::FPassCapture Reads;
				CaptureFirstShadowCascade(Reads, MaskedShadow);
				FSceneViewFamily Family(GreenWorld.Get(), View);
				Reads.AttachTo(Family);
				FGeometryQualificationFrame FrameScope(Commands);
				ASSERT_EQ(Renderer.RenderViewFamily_RenderThread(Commands, Family, Target).Result, ERenderViewResult::Success);
				ASSERT_FALSE(MaskedShadow.empty());
				size_t Covered = 0;
				for (size_t Offset = 0; Offset < MaskedShadow.size(); Offset += sizeof(float))
				{
					float Depth = 1.0f;
					std::memcpy(&Depth, MaskedShadow.data() + Offset, sizeof(float));
					Covered += Depth < 1.0f;
				}
				EXPECT_EQ(Covered, 0u);
			});
		FlushRenderingCommands();
		// Identical local layouts must not merge different Collection contracts.
		TStrongObjectPtr<DMaterialParameterCollection> OtherCollection(NewObject<DMaterialParameterCollection>());
		auto OtherDeclarations = Declarations;
		OtherDeclarations[0].DefaultValue = FVector4(0,0,1,0);
		ASSERT_TRUE(OtherCollection->SetDeclarations(OtherDeclarations));
		const auto OtherLayout = OtherCollection->BuildLayout();
		ASSERT_TRUE(OtherLayout);
		TStrongObjectPtr<DMaterial> OtherMaterial(NewObject<DMaterial>());
		Color->Collection = OtherCollection.Get(); Mask->Collection = OtherCollection.Get();
		ASSERT_TRUE(OtherMaterial->SetStaticProperties(Properties));
		ASSERT_TRUE(OtherMaterial->SetMaterialExpressions(Expressions, Outputs));
		FinishTestAssetCompilation(*OtherMaterial);
		ASSERT_TRUE(OtherMaterial->GetGameThreadShaderMap());
		const auto OtherProxy = OtherMaterial->GetRenderProxy();
		FSceneTestOwner MixedWorld;
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate&) {
			auto Proxy = std::make_unique<FProceduralProxy>();
			Proxy->Geometry = Geometry;
			Proxy->Materials = {MaterialProxy, OtherProxy};
			for (const auto& Slot : Proxy->Materials) ASSERT_TRUE(Slot->EvaluateUniformExpressions_RenderThread());
			EXPECT_EQ(Proxy->Materials[0]->GetUniformExpressionCache().Representation.GetLayout(), Proxy->Materials[1]->GetUniformExpressionCache().Representation.GetLayout());
			ASSERT_TRUE(Proxy->PublishGeometry());
			FSceneInterfaceTestAccess::AddPrimitiveProxy(*MixedWorld, FPrimitiveComponentId(902), std::move(Proxy), FMatrix(1.0));
		});
		FByteBuffer MixedPixels;
		RenderCollection(MixedWorld.Get(), MixedPixels);
		auto CountDominant = [](const FByteBuffer& Pixels, size_t Channel) {
			size_t Count = 0;
			for (size_t Offset = 0; Offset < Pixels.size(); Offset += 4)
				Count += std::to_integer<int>(Pixels[Offset + Channel]) > 100
					&& std::to_integer<int>(Pixels[Offset + (Channel + 1) % 3]) < 50
					&& std::to_integer<int>(Pixels[Offset + (Channel + 2) % 3]) < 50;
			return Count;
		};
		EXPECT_GT(CountDominant(MixedPixels, 0), 100u);
		EXPECT_GT(CountDominant(MixedPixels, 2), 100u);
		auto Broken = MakeSnapshot(FVector4(0,1,0,0), 1.0f, 4);
		++Broken->Layout.SchemaVersion;
		MixedWorld->UpdateMaterialParameterCollection(Broken);
		const auto Partial = MeasureCollection(MixedWorld.Get(), Repeated);
		EXPECT_EQ(Partial.StaticMeshSuccessfulDraws, 1u);
		EXPECT_EQ(Partial.StaticMeshResourceAttemptedDraws, 2u);
		EXPECT_EQ(Partial.StaticMeshResourceSuccessfulDraws, 1u);
		EXPECT_EQ(Partial.StaticMeshResourceRejectedDraws, 1u);
		EXPECT_EQ(CountDominant(Repeated, 0), 0u);
		EXPECT_GT(CountDominant(Repeated, 2), 100u);
		FSceneTestOwner PartialWorld;
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate&) {
			for (uint32 Index = 0; Index < 2; ++Index)
			{
				auto Proxy = std::make_unique<FProceduralProxy>(); Proxy->Geometry = Geometry;
				Proxy->Materials = Index == 0
					? std::array<FMaterialRenderProxyRef, 2>{MaterialProxy, MaterialProxy}
					: std::array<FMaterialRenderProxyRef, 2>{OtherProxy, OtherProxy};
				ASSERT_TRUE(Proxy->PublishGeometry());
				FSceneInterfaceTestAccess::AddPrimitiveProxy(*PartialWorld, FPrimitiveComponentId(920 + Index), std::move(Proxy), FMatrix(1.0));
			}
		});
		RenderCollection(PartialWorld.Get(), Repeated);
		PartialWorld->UpdateMaterialParameterCollection(Broken);
		const auto OtherComponent = MeasureCollection(PartialWorld.Get(), Repeated);
		EXPECT_EQ(OtherComponent.StaticMeshSuccessfulDraws, 2u);
		EXPECT_EQ(OtherComponent.StaticMeshResourceAttemptedDraws, 4u);
		EXPECT_EQ(OtherComponent.StaticMeshResourceSuccessfulDraws, 2u);
		EXPECT_EQ(OtherComponent.StaticMeshResourceRejectedDraws, 2u);
		MixedWorld->RemoveMaterialParameterCollection(Layout->CollectionId);
		RenderCollection(MixedWorld.Get(), Repeated);
		EXPECT_EQ(MeasureCollection(MixedWorld.Get(), Repeated).StaticMeshSuccessfulDraws, 2u);
		EXPECT_EQ(Repeated, MixedPixels);
		auto OtherSnapshot = MakeSnapshot(FVector4(0,1,0,0), 1.0f, 1);
		OtherSnapshot->Layout = *OtherLayout;
		MixedWorld->UpdateMaterialParameterCollection(OtherSnapshot);
		EXPECT_EQ(MeasureCollection(MixedWorld.Get(), Repeated).StaticMeshSuccessfulDraws, 2u);
		EXPECT_GT(CountDominant(Repeated, 0), 100u);
		EXPECT_GT(CountDominant(Repeated, 1), 100u);
		EXPECT_EQ(CountDominant(Repeated, 2), 0u);
		// An authored default edit affects existing bindings after the world override is removed.
		ASSERT_TRUE(OtherCollection->SetDefaultValue(ColorId, FVector4(1,0,0,0)));
		FlushRenderingCommands();
		EXPECT_EQ(MeasureCollection(MixedWorld.Get(), Repeated).StaticMeshSuccessfulDraws, 2u);
		EXPECT_GT(CountDominant(Repeated, 1), 100u);
		MixedWorld->RemoveMaterialParameterCollection(OtherLayout->CollectionId);
		EXPECT_EQ(MeasureCollection(MixedWorld.Get(), Repeated).StaticMeshSuccessfulDraws, 2u);
		EXPECT_GT(CountDominant(Repeated, 0), 100u);
		EXPECT_EQ(CountDominant(Repeated, 1), 0u);
		EXPECT_EQ(CountDominant(Repeated, 2), 0u);
		MixedWorld.Reset();
		RedWorld.Reset();
		GreenWorld.Reset();
	}

}

TEST(FStaticMeshRenderPreparationVulkanTests, ReplacementRetiresOldResourcesAndInitializesNewResources)
{
	using namespace Durin;
	if (!GIsGameThreadIdInitialized)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
	}
	InitializeDObjectSystem();
	auto* Mesh = NewObject<DStaticMesh>();
	FStaticMeshTestAccess::SetMaterialSlots(Mesh, {
		{.Name = FName("Section0"), .SourceMaterialIndex = 0},
		{.Name = FName("Section1"), .SourceMaterialIndex = 1},
		{.Name = FName("Section2"), .SourceMaterialIndex = 2},
		{.Name = FName("Section3"), .SourceMaterialIndex = 3}});
	ASSERT_TRUE(PublishStaticMeshRenderData(*Mesh, MakeRenderData()));
	FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::InitializeTestRHI(Tests::GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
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
	ShutdownRenderingThread();
	Durin::Testing::ExitTestRHI();
}

TEST(FStaticMeshRenderPreparationVulkanTests, SplineMirrorsMatchStaticTransformsInPixelsAndNormalMapping)
{
	using namespace Durin;
	using namespace Durin::Tests;
	GGameThreadId = FPlatformLTS::GetCurrentThreadId();
	GIsGameThreadIdInitialized = true;
	InitializeDObjectSystem();
	if (!FAssetCompilingManager::Get().IsAcceptingRequests())
		InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(InitializeAssetRuntime());
	ASSERT_TRUE(RefreshTestAssetRegistry());
	FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::InitializeTestRHI(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("SplineMirrorGpuRegression");
	Lifecycle.Start(Renderer);
	{
		TStrongObjectPtr<DMaterial> SingleSided(NewObject<DMaterial>());
		TStrongObjectPtr<DMaterial> TwoSided(NewObject<DMaterial>());
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_BaseColor).SetConstant({0.8f, 0.2f, 0.1f});
		// A nonzero tangent-space Y makes an incorrect bitangent sign visible
		// in the captured GBuffer, independently of the lighting direction.
		for (auto* Material : {SingleSided.Get(), TwoSided.Get()})
		{
			FMaterialStaticProperties Properties;
			Properties.bTwoSided = Material == TwoSided.Get();
			ASSERT_TRUE(Material->SetStaticProperties(Properties));
			TStrongObjectPtr<DMaterialExpressionVector3Constant> Normal(NewObject<DMaterialExpressionVector3Constant>(Material, NAME_None));
			Normal->Id = FGuid::NewGuid();
			Normal->Value = FVector3(.3f, .6f, .74f);
			Normal->bTangentSpaceNormal = true;
			Outputs.Get(EMaterialProperty::MP_Normal).Connection = {Normal.Get()};
			ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Normal.Get()}, Outputs));
			FinishTestAssetCompilation(*Material);
			ASSERT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
		}
		auto Data = MakeRenderData();
		Data->LODResources[0].Sections.resize(1);
		Data->RecalculateBounds();
		EnqueueRenderCommand("InitializePreparedStaticMeshResources", [&](FRHICommandListImmediate& Commands) {
			ASSERT_TRUE(Data->InitResources(Commands));
		});
		FlushRenderingCommands();
		FSceneTestOwner Reference, Spline;
		struct FObservation
		{
			FByteBuffer Pixels, Normals, Depth;
		};
		auto Render = [&](FScene* Scene, ERenderMode Mode, FObservation& Observation) {
			FSceneViewInitOptions View;
			View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = 96;
			View.Settings.Mode.RenderMode = Mode;
			View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
			Durin::Tests::FPassCapture Reads;
			if (Mode == ERenderMode::Lit)
			{
				Reads.PostRenderBasePass = [&Observation](FRDGBuilder& Graph, const FGBufferGraphOutput& Output) {
					AddEnqueueCopyPass(Graph, RDG_EVENT_NAME("Test.ReadSplineNormals"),
						{Output.Textures->Colors[1], {ERHITextureAspect::Color, 0, 1, 0, 1}},
						[&Observation](FRHICommandListImmediate& Commands, FRHITexture* Normals, FRHITextureSubresourceRange) {
							Durin::Tests::ReadCopySourcePixels(Commands, Normals, Observation.Normals);
						});
					AddDepthReadbackPass(Graph, Output.Depth, Observation.Depth);
				};
			}
			const auto Result = RenderPreparedGeometryView(Renderer, *Scene, View,
				FRHITextureCreateDesc::Create2D("SplineMirrorRegression", 96, 96, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy),
				{}, [&](FRHICommandListImmediate& Commands, FRHITexture* Target) {
					ReadGeometryTexture(Commands, Target, Observation.Pixels);
				}, {.Readbacks = &Reads, .bCaptureFirstReadyFrame = true});
			EXPECT_EQ(Result, ERenderViewResult::Success);
		};
		for (const bool bTwoSided : {false, true})
			for (const double WorldSide : {1.0, -1.0})
				for (const FVector2 Scale : {FVector2(1.0, 1.0), FVector2(-1.0, 1.0),
					FVector2(1.0, -1.0), FVector2(-1.0, -1.0)})
				{
					SCOPED_TRACE(std::format("two-sided={} world-side={} spline-scale=({}, {})", bTwoSided, WorldSide, Scale.x, Scale.y));
					const auto Material = (bTwoSided ? TwoSided : SingleSided)->GetRenderProxy();
					FMatrix World = Math::ScaleMatrix(FVector3(0.75, 0.75 * WorldSide, 0.75));
					World[3][2] = 0.5;
					const FMatrix StaticTransform = World * Math::ScaleMatrix(FVector3(1.0, Scale.x, Scale.y));
					FSplineMeshRenderDynamicData Dynamic;
					Dynamic.Params.StartPosition = {-1.0, 0.0, 0.0};
					Dynamic.Params.EndPosition = {1.0, 0.0, 0.0};
					Dynamic.Params.StartTangent = Dynamic.Params.EndTangent = {2.0, 0.0, 0.0};
					Dynamic.Params.SourceForwardMin = -1.0;
					Dynamic.Params.SourceForwardMax = 1.0;
					Dynamic.Params.StartScale = Dynamic.Params.EndScale = Scale;
					Dynamic.LocalBounds = Data->LocalBounds;
					ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Reference, FPrimitiveComponentId(601),
						std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector{Material}), StaticTransform));
					ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Spline, FPrimitiveComponentId(602),
						std::make_unique<FSplineMeshSceneProxy>(Data.get(), std::vector{Material}, Dynamic), World));
					FlushRenderingCommands();
					// Exercise the same orientation policy used by base and shadow passes.
					EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
						for (const auto Mode : {ERenderPreparationMode::Full, ERenderPreparationMode::ShadowDepth})
						{
							FSceneView View;
							Reference->UpdateAllPrimitiveSceneInfos();
							Spline->UpdateAllPrimitiveSceneInfos();
							const auto A = PrepareStaticMeshView_RenderThread(Commands, Reference->GetPrimitiveSceneInfos(), View, ERasterMode::Solid, Mode);
							const auto B = PrepareStaticMeshView_RenderThread(Commands, Spline->GetPrimitiveSceneInfos(), View, ERasterMode::Solid, Mode);
							ASSERT_EQ(A.Opaque.size(), 1u);
							ASSERT_EQ(B.Opaque.size(), 1u);
							EXPECT_EQ(A.Opaque[0].Command->PipelineKey.Rasterizer.FrontFace, B.Opaque[0].Command->PipelineKey.Rasterizer.FrontFace);
							EXPECT_EQ(A.Opaque[0].Command->PipelineKey.Rasterizer.CullMode, B.Opaque[0].Command->PipelineKey.Rasterizer.CullMode);
							for (const auto* Prepared : {&A, &B})
							{
								const auto* Primitive = Prepared->GetPrimitive(Prepared->Opaque[0]);
								ASSERT_NE(Primitive, nullptr);
								const auto& Binding = Primitive->CollectedBinding;
								ASSERT_TRUE(Binding && Binding->Declaration);
								const auto Factory = RendererPrivate::FindMeshVertexFactory(Binding->GetFactoryKey());
								ASSERT_TRUE(Factory);
								const FPSOPrecacheVertexFactoryData Precache(&Factory->GetType());
								EXPECT_TRUE(Precache.MatchesVertexElements(Binding->DeclarationElements));
								EXPECT_TRUE(Precache.MatchesVertexElements(Binding->Declaration->GetElements()));
							}
						}
					});
					FlushRenderingCommands();
					for (const auto Mode : {ERenderMode::Unlit, ERenderMode::Lit})
					{
						FObservation A, B;
						Render(Reference.Get(), Mode, A);
						Render(Spline.Get(), Mode, B);
						ASSERT_EQ(A.Pixels.size(), 96u * 96u * 4u);
						EXPECT_EQ(A.Pixels, B.Pixels);
						if (Mode != ERenderMode::Lit) continue;
						ASSERT_EQ(A.Depth.size(), 96u * 96u * sizeof(float));
						EXPECT_EQ(A.Depth, B.Depth);
						ASSERT_EQ(A.Normals.size(), 96u * 96u * 4u);
						EXPECT_EQ(A.Normals, B.Normals);
						size_t Covered = 0;
						for (size_t Offset = 0; Offset < A.Depth.size(); Offset += sizeof(float))
						{
							float Depth;
							std::memcpy(&Depth, A.Depth.data() + Offset, sizeof(float));
							Covered += Depth < 1.0f;
						}
						// Two-sided captures always contain geometry; single-sided
						// mirrors also test the reference's intentionally culled side.
						if (bTwoSided || Scale.y > 0.0) EXPECT_GT(Covered, 1000u);
						else EXPECT_EQ(Covered, 0u);
					}
				}
		// A segment that changes orientation needs both faces in a single draw.
		// Raster coverage matches both materials. Only the two-sided shader flips back-face normals.
		size_t FlippedNormalPixels = 0;
		for (const auto Interpolation : {ESplineMeshInterpolation::Linear, ESplineMeshInterpolation::SmoothStep})
			for (const auto EndScale : {FVector2(2.0, 1.0), FVector2(-1.0, -1.0), FVector2(0.0, 1.0)})
			{
				FSplineMeshRenderDynamicData Dynamic;
				Dynamic.Params.StartPosition = {-1.0, 0.0, 0.0};
				Dynamic.Params.EndPosition = {1.0, 0.0, 0.0};
				Dynamic.Params.StartTangent = Dynamic.Params.EndTangent = {2.0, 0.0, 0.0};
				Dynamic.Params.SourceForwardMin = -1.0;
				Dynamic.Params.SourceForwardMax = 1.0;
				Dynamic.Params.StartScale = {-1.0, 1.0};
				Dynamic.Params.EndScale = EndScale;
				Dynamic.Params.Interpolation = Interpolation;
				Dynamic.LocalBounds = Data->LocalBounds;
				FMatrix World = Math::ScaleMatrix(FVector3(0.4));
				World[3][2] = 0.5;
				ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Reference, FPrimitiveComponentId(601),
					std::make_unique<FSplineMeshSceneProxy>(Data.get(), std::vector{TwoSided->GetRenderProxy()}, Dynamic), World));
				ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Spline, FPrimitiveComponentId(602),
					std::make_unique<FSplineMeshSceneProxy>(Data.get(), std::vector{SingleSided->GetRenderProxy()}, Dynamic), World));
				FlushRenderingCommands();
				EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
					for (const auto Mode : {ERenderPreparationMode::Full, ERenderPreparationMode::ShadowDepth})
					{
						Spline->UpdateAllPrimitiveSceneInfos();
						const auto Prepared = PrepareStaticMeshView_RenderThread(Commands, Spline->GetPrimitiveSceneInfos(),
							FSceneView{}, ERasterMode::Solid, Mode);
						ASSERT_EQ(Prepared.Opaque.size(), 1u);
						EXPECT_EQ(Prepared.Opaque[0].Command->PipelineKey.Rasterizer.CullMode, ERHICullMode::None);
					}
				});
				FlushRenderingCommands();
				FObservation A, B;
				Render(Reference.Get(), ERenderMode::Lit, A);
				Render(Spline.Get(), ERenderMode::Lit, B);
				ASSERT_EQ(A.Pixels.size(), 96u * 96u * 4u);
				EXPECT_EQ(A.Pixels, B.Pixels);
				EXPECT_EQ(A.Depth, B.Depth);
				ASSERT_EQ(A.Normals.size(), A.Depth.size());
				ASSERT_EQ(B.Normals.size(), A.Normals.size());
				ASSERT_EQ(A.Depth.size(), 96u * 96u * sizeof(float));
				size_t Covered = 0;
				for (size_t Offset = 0; Offset < A.Depth.size(); Offset += sizeof(float))
				{
					float Depth;
					std::memcpy(&Depth, A.Depth.data() + Offset, sizeof(float));
					if (Depth >= 1.0f) continue;
					++Covered;
					if (std::equal(A.Normals.begin() + Offset, A.Normals.begin() + Offset + 4, B.Normals.begin() + Offset)) continue;
					const auto Decode = [&](const FByteBuffer& Normals, size_t Channel) {
						return GBufferContract::DecodeOctahedralNormal({
							std::to_integer<uint8>(Normals[Offset + Channel]) / 255.f,
							std::to_integer<uint8>(Normals[Offset + Channel + 1]) / 255.f});
					};
					for (size_t Channel : {0u, 2u})
						ASSERT_LT(Math::Dot(Decode(A.Normals, Channel), Decode(B.Normals, Channel)), -0.99f);
					++FlippedNormalPixels;
				}
				EXPECT_GT(Covered, 100u);
			}
		EXPECT_GT(FlippedNormalPixels, 0u);
		Reference.Reset();
		Spline.Reset();
		EnqueueRenderCommand("InitializePreparedStaticMeshResources", [&](FRHICommandListImmediate&) { Data->ReleaseResources(); });
		FlushRenderingCommands();
	}
	Lifecycle.Shutdown();
	ShutdownRenderingThread();
	Durin::Testing::ExitTestRHI();
}

TEST(FStaticMeshRenderPreparationVulkanTests, MaterialPSOPrecacheSharesNativeWorkAndRetiresChangedOwnersAndComponents)
{
	Durin::Tests::FScopedComponentPSOPrecacheMode PrecacheMode(Durin::EComponentPSOPrecacheMode::Enabled);
	using namespace Durin;
	using namespace Durin::Tests;
	GGameThreadId = FPlatformLTS::GetCurrentThreadId(); GIsGameThreadIdInitialized = true;
	InitializeDObjectSystem();
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(InitializeAssetRuntime());
	ASSERT_TRUE(RefreshTestAssetRegistry());
	FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::InitializeTestRHI(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("MaterialPSOPrecacheIntegration");
	Lifecycle.Start(Renderer);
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
		FinishTestAssetCompilation(*Material);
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
				EXPECT_TRUE(Id.GetProgress().bRequiredReady); EXPECT_EQ(Id.GetProgress().Pipelines, GDynamicRHI->RHIGetCapabilities()->bSupportsNonSolidFill ? 30u : 18u);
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
		Component->MarkRenderStateDirty(EPrimitiveRenderStateDirtyFlags::MaterialBinding);
		EXPECT_TRUE(Component->GetPSOPrecacheComponentData().IsPSOPrecacheCalled());
		EXPECT_TRUE(Component->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequestIDs().empty());
		EXPECT_EQ(Root[0].GetProgress().State, EMaterialPSOPrecacheState::Ready);
		// Invalidate collected coverage even if the resource and its shader map stay the same.
		auto Pending = FMaterialPSOPrecacheParams::FromMaterial(*Material, FSceneInterface::GetDefaultFeatureLevel());
		ASSERT_TRUE(Pending);
		Pending->VertexFactoryData = Factories.front();
		Pending->PrecachePSOParams.bReversedZ = !Options.bReversedZ;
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
		FinishTestAssetCompilation(*Material);
		ASSERT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
		ASSERT_TRUE(Material->PrecachePSOs(Renderer, FSceneInterface::GetDefaultFeatureLevel(), Factories, Options, EPSOPrecachePriority::Medium, SurvivingRequests));
		EXPECT_NE(SurvivingRequests[0].GetValue(), Root[0].GetValue());
		PumpUntilFinished(SurvivingRequests);
	}
	Lifecycle.Shutdown();
	for (const auto& Request : SurvivingRequests) EXPECT_EQ(Request.GetProgress().State, EMaterialPSOPrecacheState::Stale);
	ShutdownRenderingThread(); Durin::Testing::ExitTestRHI();
}

TEST(FStaticMeshRenderPreparationVulkanTests, ComponentsAutomaticallyPrecacheAndGateCurrentProxyBatch)
{
	Durin::Tests::FScopedComponentPSOPrecacheMode PrecacheMode(Durin::EComponentPSOPrecacheMode::Enabled);
	using namespace Durin; using namespace Durin::Tests;
	GGameThreadId = FPlatformLTS::GetCurrentThreadId(); GIsGameThreadIdInitialized = true;
	InitializeDObjectSystem();
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints()); ASSERT_TRUE(InitializeAssetRuntime()); ASSERT_TRUE(RefreshTestAssetRegistry());
	FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::InitializeTestRHI(GetVulkanEngineTestInitializationContext()); ASSERT_NE(GDynamicRHI, nullptr); InitRenderingThread();
	FRendererModule Renderer; FModuleTestHarness Lifecycle("ComponentPSOPrecacheIntegration"); Lifecycle.Start(Renderer);
	struct FRendererCleanup
	{
		FModuleTestHarness& Lifecycle;
		~FRendererCleanup() { Lifecycle.Shutdown(); ShutdownRenderingThread(); Durin::Testing::ExitTestRHI(); }
	} RendererCleanup{Lifecycle};
	ASSERT_TRUE(DMaterial::InitDefaultMaterials());
	struct FDefaultMaterialCleanup
	{
		~FDefaultMaterialCleanup() { DMaterial::ShutdownDefaultMaterials(); }
	} DefaultMaterialCleanup;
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
		FinishTestAssetCompilation(*Material);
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
		auto SceneOwner = Renderer.CreateScene(); auto& Scene = *static_cast<FScene*>(SceneOwner.get());
		TStrongObjectPtr<DWorld> World(NewObject<DWorld>());
		struct FCleanup
		{
			DWorld* World; FScenePtr& Scene;
			~FCleanup() { World->CleanupWorld(); World->SetRenderScene(nullptr); Scene->Release(); Scene.reset(); FlushRenderingCommands(); }
		} Cleanup{World.Get(), SceneOwner};
		ASSERT_TRUE(World->InitWorld());
		auto* Level = World->InitializePersistentLevel();
		ASSERT_TRUE(World->ActivatePersistentLevel()); World->SetRenderScene(&Scene);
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
		ASSERT_TRUE(Component->SetMaterial(0, Child.Get()));
		Pump(1);
		TStrongObjectPtr<DMaterial> OtherParent(NewObject<DMaterial>());
		ASSERT_TRUE(OtherParent->SetStaticProperties(Properties));
		ASSERT_TRUE(OtherParent->SetMaterialExpressions(Expressions, Outputs));
		FinishTestAssetCompilation(*OtherParent);
		ASSERT_TRUE(OtherParent->GetGameThreadShaderMap());
		ASSERT_TRUE(Child->SetParentEditorOnly(OtherParent.Get()));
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
		// An already published proxy can draw the default while its authored material compiles.
		const auto MaterialProxy = Material->GetRenderProxy(Scene.GetFeatureLevel());
		const auto Accepted = Durin::Testing::CaptureMaterialTestState(*Material);
		Durin::Testing::FMaterialTestState Compiling;
		Compiling.bIsCompiling = true;
		Durin::Testing::QueueMaterialTestState(*MaterialProxy, Compiling);
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
			const auto Level = MaterialProxy->GetFeatureLevel();
			EXPECT_EQ(MaterialProxy->GetMaterialNoFallback(Level), nullptr);
			EXPECT_FALSE(MaterialProxy->EvaluateUniformExpressions_RenderThread());
			const auto* DefaultMaterial = DefaultMaterialProxy->GetMaterialNoFallback(Level);
			ASSERT_NE(DefaultMaterial, nullptr);
			const FMaterialRenderProxy* Selected = nullptr;
			EXPECT_EQ(&MaterialProxy->GetMaterialWithFallback(Level, Selected), DefaultMaterial);
			ASSERT_EQ(Selected, DefaultMaterialProxy.GetReference());
			FRenderResourceAttemptState Attempt;
			FRenderPipelinePreparationScope Scope(Attempt, {});
			FSceneView View;
			View.ViewRect.Width = View.ViewRect.Height = 64;
			const auto Prepared = PrepareStaticMeshView_RenderThread(Commands, Scene.GetPrimitiveSceneInfos(), View,
				ERasterMode::Solid, ERenderPreparationMode::Full);
			EXPECT_FALSE(Scope.HasPending());
			ASSERT_FALSE(Prepared.Opaque.empty());
			EXPECT_EQ(&Prepared.Opaque.front().Command->MaterialRenderProxy->GetUniformExpressionCache(), &Selected->GetUniformExpressionCache());
			EXPECT_FALSE(Prepared.HasResourceFailure());
		});
		auto CheckDraws = [&](const Durin::Testing::FMaterialTestState& State, bool bUseDefault, ERenderMode Mode = ERenderMode::Lit) {
			Durin::Testing::QueueMaterialTestState(*MaterialProxy, State);
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&, bUseDefault, Mode](FRHICommandListImmediate& Commands) {
				FRenderResourceAttemptState Attempt;
				FRenderPipelinePreparationScope Scope(Attempt, {});
				FSceneView View;
				View.Settings.Mode.RenderMode = Mode;
				View.ViewRect.Width = View.ViewRect.Height = 64;
				const auto Prepared = PrepareStaticMeshView_RenderThread(Commands, Scene.GetPrimitiveSceneInfos(), View,
					ERasterMode::Solid, ERenderPreparationMode::Full);
				ASSERT_FALSE(Prepared.Opaque.empty());
				const auto& ExpectedProxy = bUseDefault ? DefaultMaterialProxy : MaterialProxy;
				const auto* Expected = ExpectedProxy->GetMaterialNoFallback(ExpectedProxy->GetFeatureLevel());
				ASSERT_NE(Expected, nullptr);
				EXPECT_EQ(Prepared.Opaque.front().Command->Material->GetRenderingThreadShaderMap(), Expected->GetRenderingThreadShaderMap());
				EXPECT_EQ(&Prepared.Opaque.front().Command->MaterialRenderProxy->GetUniformExpressionCache(), &ExpectedProxy->GetUniformExpressionCache());
				EXPECT_FALSE(Scope.HasPending());
			});
		};
		CheckDraws({}, true);
		// A broken publication must not supply any pass, even if its forward stage survived.
		auto MissingGBuffer = Accepted;
		auto PartialMap = std::make_shared<FMaterialShaderMap>(*Accepted.ShaderMap);
		const auto Entry = std::ranges::find_if(PartialMap->CompilationOutput.Entries, [](const auto& Candidate) {
			return Candidate.Shader.ShaderType == "FGBufferFragmentShader";
		});
		ASSERT_NE(Entry, PartialMap->CompilationOutput.Entries.end());
		Entry->Shader.ShaderType = "MissingGBufferShader";
		MissingGBuffer.ShaderMap = std::move(PartialMap);
		CheckDraws(MissingGBuffer, true);
		CheckDraws(MissingGBuffer, true, ERenderMode::Unlit);
		CheckDraws(Accepted, false, ERenderMode::Unlit);
		CheckDraws(Accepted, false);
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
		FinishTestAssetCompilation(*Material);
		ASSERT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
		Pump(1);
		TStrongObjectPtr<DMaterial> AddedMaterial(NewObject<DMaterial>());
		ASSERT_TRUE(Component->SetMaterial(0, AddedMaterial.Get()));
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
		FinishTestAssetCompilation(*AddedMaterial);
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

TEST(FStaticMeshRenderPreparationVulkanTests, HitProxyIdsRespectDepthBackgroundAndCacheInvalidation)
{
	using namespace Durin;
	if (!GIsGameThreadIdInitialized)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
	}
	InitializeDObjectSystem();
	ASSERT_EQ(GDynamicRHI, nullptr);
	FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::InitializeTestRHI(Tests::GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("HitProxyGpuTest");
	Lifecycle.Start(Renderer);
	auto Data = MakeMultiLODRenderData();
	const auto Material = MakeMaterial(EMaterialBlendMode::Opaque, true);
	FSceneTestOwner Owner;
	auto& Scene = *Owner;
	EnqueueRenderCommand("InitializePreparedStaticMeshResources", [&](FRHICommandListImmediate& Commands) {
		ASSERT_TRUE(Data->InitResources(Commands));
	});
	FlushRenderingCommands();
	FSceneInterfaceTestAccess::AddPrimitiveProxy(Scene, FPrimitiveComponentId(501),
		std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxyRef>{Material}), FMatrix(1.0));
	FMatrix FarTransform(1.0);
	FarTransform[3][0] = 2.0;
	FSceneInterfaceTestAccess::AddPrimitiveProxy(Scene, FPrimitiveComponentId(502),
		std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxyRef>{Material}), FarTransform);
	FHitProxyRenderRequest Request;
	Request.View.ProjectionMatrix = FMatrix(0.0);
	Request.View.ProjectionMatrix[1][0] = 0.5;
	Request.View.ProjectionMatrix[2][1] = -0.5;
	Request.View.ProjectionMatrix[0][2] = 0.1;
	Request.View.ProjectionMatrix[3][2] = -0.1;
	Request.View.ProjectionMatrix[3][3] = 1.0;
	Request.View.ViewProjectionMatrix = Request.View.ProjectionMatrix;
	Request.View.ViewRect.Width = Request.View.ViewRect.Height = 64;
	Request.View.Settings.Mode.LODMode = EViewLODMode::ForceLOD0;
	Request.Primitives = {{501, {0xabcdef12}}, {502, {17}}};
	Request.Cache = std::make_shared<FHitProxyMapCache>();
	float CenterDistance = 0.0f;
	bool bSubmitDuplicate = true;
	std::shared_ptr<const FHitProxyMap> LastMap, DuplicateMap, SameFrameMap;
	const auto CaptureCenter = [&]() -> uint32 {
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		do
		{
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
				++GRenderFrameCounterRenderThread;
				Commands.GetExecutor().SubmitBeginFrame();
				LastMap = Renderer.RenderHitProxies(Commands, &Scene, Request);
				if (bSubmitDuplicate)
				{
					if (LastMap)
					{
						auto Invalid = Request;
						Invalid.Overlays.emplace_back().Id = FHitProxyId{};
						const auto Published = Request.Cache->GetStatistics().RenderCount;
						EXPECT_FALSE(Renderer.RenderHitProxies(Commands, &Scene, Invalid));
						EXPECT_EQ(Request.Cache->GetStatistics().RenderCount, Published);
					}
					DuplicateMap = Renderer.RenderHitProxies(Commands, &Scene, Request);
					auto Uncached = Request;
					Uncached.Cache.reset();
					SameFrameMap = Renderer.RenderHitProxies(Commands, &Scene, Uncached);
				}

				Commands.GetExecutor().SubmitEndFrame();
			});
			FlushRenderingCommands();
			if (LastMap && (!bSubmitDuplicate || (DuplicateMap && SameFrameMap))) break;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		} while (std::chrono::steady_clock::now() < Deadline);
		if (!LastMap) { ADD_FAILURE() << "Hit proxy preparation or readback timed out"; return 0; }
		FHitProxyPixel Center;
		if (!LastMap->ReadPixel(Request.View.ViewRect.X + Request.View.ViewRect.Width / 2,
			Request.View.ViewRect.Y + Request.View.ViewRect.Height / 2, Center)) { ADD_FAILURE(); return 0; }
		CenterDistance = Center.Distance;
		EXPECT_TRUE(std::isfinite(CenterDistance));
		FHitProxyPixel Background;
		EXPECT_TRUE(LastMap->ReadPixel(0, 0, Background));
		EXPECT_EQ(Background.Id.Value, 0u);
		return Center.Id.Value;
	};
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	bSubmitDuplicate = false;
	const auto InitialMap = LastMap;
	ASSERT_TRUE(DuplicateMap);
	EXPECT_EQ(DuplicateMap, InitialMap);
	ASSERT_TRUE(SameFrameMap); // Further GPU work in this frame remains valid after the blocking readback.
	EXPECT_NE(SameFrameMap, InitialMap);
	FHitProxyPixel SameFramePixel;
	ASSERT_TRUE(SameFrameMap->ReadPixel(32, 32, SameFramePixel));
	EXPECT_EQ(SameFramePixel.Id.Value, 0xabcdef12u);
	const auto ReuseCount = Request.Cache->GetStatistics().ReuseCount;
	const auto RenderCount = Request.Cache->GetStatistics().RenderCount;
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	EXPECT_EQ(LastMap, InitialMap);
	EXPECT_EQ(Request.Cache->GetStatistics().RenderCount, RenderCount);
	EXPECT_EQ(Request.Cache->GetStatistics().ReuseCount, ReuseCount + 1);
	// An unrelated texture publication must not invalidate this scene's picking map.
	const auto BeforeTexturePublication = LastMap;
	EnqueueRenderCommand("InitializePreparedStaticMeshResources", [](FRHICommandListImmediate&) {
		FTextureReference Reference;
		const auto Texture = RHICreateTexture(FRHITextureCreateDesc::Create2D("HitProxyEpoch", 1, 1, EPixelFormat::RG32_UINT)
			.SetFlags(ETextureCreateFlags::ShaderResource));
		ASSERT_TRUE(Texture);
		Reference.SetReferencedTexture_RenderThread(Texture);
	});
	FlushRenderingCommands();
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	EXPECT_EQ(LastMap, BeforeTexturePublication);
	const auto UnrelatedMaterial = MakeMaterial(EMaterialBlendMode::Opaque);
	FlushRenderingCommands();
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	EXPECT_EQ(LastMap, BeforeTexturePublication);
	EnqueueRenderCommand("RepublishIdenticalHitProxyMaterial", [&](FRHICommandListImmediate&) {
		auto Resource = std::make_shared<FMaterialResource>(FMaterialCompilationConfiguration{});
		const auto* Current = Material->GetMaterialNoFallback(Material->GetFeatureLevel());
		Resource->SetRenderingThreadShaderMap(Current->GetRenderingThreadShaderMap(), Current->GetRenderingThreadProperties(), false);
		Material->SetMaterial_RenderThread(std::move(Resource));
	});
	FlushRenderingCommands();
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	EXPECT_EQ(LastMap, BeforeTexturePublication);
	EnqueueRenderCommand("RepublishUsedHitProxyMaterial", [&](FRHICommandListImmediate&) {
		Durin::Testing::FMaterialTestState Layer;
		Layer.ShaderMap = Material->GetMaterialNoFallback(Material->GetFeatureLevel())->GetRenderingThreadShaderMap();
		FMaterialStaticProperties Properties;
		Properties.bTwoSided = true;
		// Change published uniform content explicitly; two-sided was already true.
		Properties.OpacityMaskThreshold = 0.25f;
		Layer.StaticProperties = Properties;
		Durin::Testing::ApplyMaterialTestState(*Material, std::move(Layer));
	});
	FlushRenderingCommands();
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	EXPECT_NE(LastMap, BeforeTexturePublication);
	Request.View.ViewRect.Width = Request.View.ViewRect.Height = 32;
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	EXPECT_NE(LastMap, InitialMap);
	EXPECT_EQ(Request.Cache->GetStatistics().RenderCount, RenderCount + 2);
	Request.View.ViewRect.Width = Request.View.ViewRect.Height = 64;
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	const float OriginDistance = CenterDistance;
	const auto BeforeVisibilityChange = LastMap;
	Scene.UpdatePrimitiveVisibility(FPrimitiveComponentId(501), false);
	EXPECT_EQ(CaptureCenter(), 17u);
	EXPECT_NE(LastMap, BeforeVisibilityChange);
	FHitProxyPixel PreviousPixel;
	ASSERT_TRUE(BeforeVisibilityChange->ReadPixel(32, 32, PreviousPixel));
	EXPECT_EQ(PreviousPixel.Id.Value, 0xabcdef12u);
	Scene.UpdatePrimitiveVisibility(FPrimitiveComponentId(501), true);
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	// Two visible draws with the same material share one view cache, but never their request IDs.
	FMatrix SideTransform = FarTransform;
	SideTransform[3][1] = 2.0;
	FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(502),
		std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxyRef>{Material}), SideTransform);
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	FHitProxyPixel SidePixel;
	ASSERT_TRUE(LastMap->ReadPixel(56, 32, SidePixel));
	EXPECT_EQ(SidePixel.Id.Value, 17u);
	FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(502),
		std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxyRef>{Material}), FarTransform);
	const FVector3 LargeOrigin{1099511627776.0, -1099511627776.0, 1099511627776.0};
	const FMatrix LargeTranslation = Math::TranslationMatrix(LargeOrigin);
	FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(501),
		std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxyRef>{Material}), LargeTranslation);
	FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(502),
		std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxyRef>{Material}), LargeTranslation * FarTransform);
	Request.View.ViewLocation = LargeOrigin;
	Request.View.ViewMatrix = Math::TranslationMatrix(-LargeOrigin);
	Request.View.ViewProjectionMatrix = Request.View.ProjectionMatrix * Request.View.ViewMatrix;
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	EXPECT_NEAR(CenterDistance, OriginDistance, 1.0e-4f);
	// Restore the origin for the existing depth, mask, spline, and invalid-output cases.
	FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(501),
		std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxyRef>{Material}), FMatrix(1.0));
	FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(502),
		std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxyRef>{Material}), FarTransform);
	Request.View.ViewLocation = FVector3(0.0);
	Request.View.ViewMatrix = FMatrix(1.0);
	Request.View.ViewProjectionMatrix = Request.View.ProjectionMatrix;

	FHitProxyOverlay Handle;
	Handle.Id = FHitProxyId{91};
	const std::array<FVector4f, 4> Corners{FVector4f(-.2f,-.2f,.8f,1.f), FVector4f(.2f,-.2f,.8f,1.f),
		FVector4f(.2f,.2f,.8f,1.f), FVector4f(-.2f,.2f,.8f,1.f)};
	constexpr uint32 Indices[]{0,1,2,0,2,3};
	for (uint32 I=0; I<6; ++I) Handle.Vertices[I] = {Corners[Indices[I]], 9.f};
	Request.Overlays = {Handle};
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u); // A depth-tested handle behind the mesh is occluded.
	Request.Overlays.front().bForeground = true;
	EXPECT_EQ(CaptureCenter(), 91u); // Foreground handles bypass scene depth.
	Request.Overlays.front().Priority = 100;
	Handle.bForeground = true;
	Handle.Id = FHitProxyId{92};
	Request.Overlays.push_back(Handle);
	EXPECT_EQ(CaptureCenter(), 91u); // Priority, not submission order, chooses the front handle.
	Request.Overlays.clear();
	Request.Primitives.erase(Request.Primitives.begin());
	EXPECT_EQ(CaptureCenter(), 0u); // Unselectable foreground geometry still occludes.
	Request.Primitives.insert(Request.Primitives.begin(), {501, {0xabcdef12}});

	Request.View.DepthConvention = ESceneDepthConvention::ReversedZ;
	Request.View.ProjectionMatrix[0][2] = -.1;
	Request.View.ProjectionMatrix[3][2] = 1.1;
	Request.View.ViewProjectionMatrix = Request.View.ProjectionMatrix;
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	auto* Masked = NewObject<DMaterial>();
	auto* Mask = NewObject<DMaterialExpressionScalarConstant>(Masked, "Mask");
	Mask->Id = FGuid::NewGuid();
	Mask->Value = 0.f;
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_OpacityMask) = {Mask};
	const std::array<DMaterialExpression*, 1> Expressions{Mask};
	EXPECT_TRUE(Masked->SetMaterialExpressions(Expressions, Outputs));
	FMaterialStaticProperties Properties;
	Properties.BlendMode = EMaterialBlendMode::Masked;
	Properties.bTwoSided = true;
	EXPECT_TRUE(Masked->SetStaticProperties(Properties));
	FinishTestAssetCompilation(*Masked);
	FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(501),
		std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxyRef>{Masked->GetRenderProxy()}), FMatrix(1.0));
	EXPECT_EQ(CaptureCenter(), 17u); // Masked-out fragments reveal the far surface.
	FSplineMeshRenderDynamicData Spline;
	Spline.Params.SourceForwardMax = 5.0;
	Spline.LocalBounds = Data->LocalBounds;
	FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(501),
		std::make_unique<FSplineMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxyRef>{Material}, Spline), FMatrix(1.0));
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	const auto BeforeInvalidOutput = Request.Cache->GetStatistics().RenderCount;
	const auto BeforeInvalidMap = LastMap;
	Request.View.ViewRect.Width = 0;
	EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
		LastMap = Renderer.RenderHitProxies(Commands, &Scene, Request);
	});
	FlushRenderingCommands();
	EXPECT_FALSE(LastMap);
	EXPECT_EQ(Request.Cache->GetStatistics().RenderCount, BeforeInvalidOutput);
	Request.View.ViewRect.Width = 64;
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	EXPECT_EQ(LastMap, BeforeInvalidMap);
	EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate&) {
		Request.Cache->Invalidate_RenderThread();
	});
	FlushRenderingCommands();
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	EXPECT_NE(LastMap, BeforeInvalidMap);
	EXPECT_EQ(Request.Cache->GetStatistics().RenderCount, BeforeInvalidOutput + 1);
	FHitProxyPixel RetiredPixel;
	ASSERT_TRUE(BeforeInvalidMap->ReadPixel(32, 32, RetiredPixel));
	EXPECT_EQ(RetiredPixel.Id.Value, 0xabcdef12u);
	Owner.Reset();
	EnqueueRenderCommand("InitializePreparedStaticMeshResources", [&](FRHICommandListImmediate&) { Data->ReleaseResources(); });
	FlushRenderingCommands();
	Lifecycle.Shutdown();
	FlushRenderingCommands();
	ShutdownRenderingThread();
	FRHICommandListImmediate::Get().SwitchPipeline(ERHIPipeline::None);
	Durin::Testing::ExitTestRHI();
}

TEST(FStaticMeshRenderPreparationVulkanTests, MaterialCacheRejectsUnselectedPublication)
{
	using namespace Durin;
	FStaticMeshPreparationCache Cache;
	EXPECT_FALSE(Cache.ResolveMaterial(nullptr));
	EXPECT_TRUE(Cache.MaterialIndices.empty());
}

TEST(FStaticMeshRenderPreparationVulkanTests, SharedFactsRejectChangedTransformsAndMaterialResources)
{
	using namespace Durin;
	FStaticMeshPreparationCache Cache;
	const FPrimitiveComponentId Id(1);
	const FMatrix Transform = Math::ScaleMatrix(FVector3(-2.0, 3.0, 4.0));
	EXPECT_TRUE(Cache.Admission.ResolveTransform(Id, 1, Transform).bValid);
	EXPECT_LT(Cache.Admission.ResolveTransform(Id, 1, Transform).Determinant, 0.0);
	EXPECT_EQ(Cache.Admission.GetTransformBuilds(), 1u);
	EXPECT_TRUE(Cache.Admission.ResolveTransform(Id, 2, FMatrix(1.0)).bValid);
	EXPECT_EQ(Cache.Admission.GetTransformBuilds(), 2u);
	EXPECT_FALSE(Cache.Admission.ResolveTransform(Id, 1, Math::ScaleMatrix(FVector3(0.0))).bValid);
	EXPECT_TRUE(Cache.Admission.ResolveTransform(Id, 1, Transform).bValid);
	EXPECT_EQ(Cache.Admission.GetTransformBuilds(), 4u);
	const auto& WideInverse = Cache.Admission.ResolveTransform(Id, 1, Math::ScaleMatrix(FVector3(1e-40, 1e40, 1.0)));
	EXPECT_TRUE(WideInverse.bAdmissible);
	EXPECT_FALSE(WideInverse.bValid);

	const FGuid Scalar = FGuid::NewGuid();
	const FGuid Texture = FGuid::NewGuid();
	const std::array Declarations{
		FMaterialCompilerParameterDeclaration{Scalar, EMaterialParameterType::Scalar},
		FMaterialCompilerParameterDeclaration{Texture, EMaterialParameterType::Texture}};
	const auto Layout = CompileMaterialLayout(Declarations);
	ASSERT_TRUE(Layout);
	FMaterialRenderRepresentationBuilder Builder(Layout.Layout);
	ASSERT_TRUE(Builder.SetScalar(Scalar, 1.0f));
	ASSERT_TRUE(Builder.SetTexture(Texture, {}, {}, EMaterialTextureFallback::White));
	FMaterialRenderRepresentation First;
	FMaterialRenderValidationDiagnostic Diagnostic;
	ASSERT_TRUE(Builder.Build(First, Diagnostic));
	const FMaterialUniformSortKey FirstSortKey{First};
	const auto FirstProxy = MakeRefCount<FMaterialRenderProxy>();
	const auto OtherProxy = MakeRefCount<FMaterialRenderProxy>();
	const auto FirstIndex = Cache.ResolveMaterial(FirstProxy.GetReference());
	ASSERT_TRUE(FirstIndex);
	const auto Copy = FirstProxy;
	EXPECT_EQ(Cache.ResolveMaterial(Copy.GetReference()), FirstIndex);
	ASSERT_TRUE(Builder.SetTexture(Texture, {}, {}, EMaterialTextureFallback::Black));
	FMaterialRenderRepresentation Other;
	ASSERT_TRUE(Builder.Build(Other, Diagnostic));
	const FMaterialUniformSortKey EqualUniformKey{Other};
	EXPECT_NE(FirstSortKey.Representation.GetRecordId(), EqualUniformKey.Representation.GetRecordId());
	EXPECT_EQ(FirstSortKey, EqualUniformKey);
	const auto OtherIndex = Cache.ResolveMaterial(OtherProxy.GetReference());
	ASSERT_TRUE(OtherIndex);
	EXPECT_NE(OtherIndex, FirstIndex);
	ASSERT_TRUE(Builder.SetScalar(Scalar, 2.0f));
	ASSERT_TRUE(Builder.Build(Other, Diagnostic));
	const FMaterialUniformSortKey ChangedSortKey{Other};
	EXPECT_NE(FirstSortKey, ChangedSortKey);
	EXPECT_EQ(FirstSortKey, EqualUniformKey);
	const auto ChangedIndex = Cache.ResolveMaterial(OtherProxy.GetReference());
	ASSERT_TRUE(ChangedIndex);
	EXPECT_EQ(ChangedIndex, OtherIndex);
	EXPECT_NE(ChangedIndex, FirstIndex);
}

TEST(FStaticMeshRenderPreparationVulkanTests, RepeatedVulkanInitializationPreservesDiagnostics)
{
	using namespace Durin;
	FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::FScopedTestTaskScheduler Scheduler;
	std::optional<bool> ValidationActive;
	for (uint32 Cycle = 0; Cycle < 8; ++Cycle)
	{
		SCOPED_TRACE(Cycle);
		ASSERT_EQ(GDynamicRHI, nullptr);
		Durin::Testing::InitializeTestRHI(Tests::GetVulkanEngineTestInitializationContext());
		ASSERT_NE(GDynamicRHI, nullptr);
		bool Active = false;
		GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
			Active = GDynamicRHI->RHIGetDiagnosticSnapshot().Availability.bValidationLayerActive;
		});
		if (ValidationActive) EXPECT_EQ(Active, *ValidationActive);
		else ValidationActive = Active;
		Durin::Testing::ExitTestRHI();
		EXPECT_EQ(GDynamicRHI, nullptr);
	}
}

TEST(FStaticMeshRenderPreparationVulkanTests, AuthoredLODsInitializeAllResourcesAndCollisionSelectionPreservesGeometryRecords)
{
	using namespace Durin;
	InitializeDObjectSystem();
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
	ASSERT_EQ(GDynamicRHI, nullptr);
	FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::InitializeTestRHI(Tests::GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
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
	ShutdownRenderingThread();
	Durin::Testing::ExitTestRHI();
}

namespace
{
	using Durin::RendererPrivate::FMeshPassDrawListContext;
	using Durin::RendererPrivate::FMeshDrawCommand;
	using Durin::RendererPrivate::FDynamicPassMeshDrawListContext;
	class FObservedCommandList final : public FDynamicPassMeshDrawListContext
	{
	public:
		using FDynamicPassMeshDrawListContext::FDynamicPassMeshDrawListContext;
		auto AddCommand(FMeshDrawCommand& Initializer) -> FMeshDrawCommand& override
		{ ++Added; auto& Command = FDynamicPassMeshDrawListContext::AddCommand(Initializer);
		  EXPECT_NE(&Command, &Initializer); LastAdded = &Command; return Command; }
		auto FinalizeCommand(const Durin::RendererPrivate::FMeshDrawCommandBuildInput& Input, FMeshDrawCommand& Command) -> void override
		{ ++Finalized; EXPECT_EQ(&Command, LastAdded); EXPECT_FALSE(Command.bFinalized);
		  FDynamicPassMeshDrawListContext::FinalizeCommand(Input, Command); EXPECT_TRUE(Command.bFinalized); }
		uint32 Added = 0, Finalized = 0;
		const FMeshDrawCommand* LastAdded = nullptr;
	};
}

TEST(FStaticMeshRenderPreparationVulkanTests, HiddenStaticMeshPublishesReadyLODsBeforeVisibility)
{
	using namespace Durin;
	Durin::Testing::FScopedTestTaskScheduler Scheduler;
	Tests::FScopedComponentPSOPrecacheMode PrecacheMode(EComponentPSOPrecacheMode::Disabled);
	GGameThreadId = FPlatformLTS::GetCurrentThreadId(); GIsGameThreadIdInitialized = true;
	InitializeDObjectSystem();
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(InitializeAssetRuntime());
	ASSERT_TRUE(RefreshTestAssetRegistry());
	FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::InitializeTestRHI(Tests::GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("HiddenStaticMeshCommands");
	Lifecycle.Start(Renderer);
	FGeometryRendererCleanup RendererCleanup(Lifecycle);
	ASSERT_TRUE(DMaterial::InitDefaultMaterials());
	struct FDefaultCleanup { ~FDefaultCleanup() { DMaterial::ShutdownDefaultMaterials(); } } DefaultCleanup;
	TStrongObjectPtr<DMaterial> Single(NewObject<DMaterial>()), Double(NewObject<DMaterial>());
	for (auto* Source : {Single.Get(), Double.Get()})
	{
		FMaterialStaticProperties Properties;
		Properties.bTwoSided = Source == Double.Get();
		ASSERT_TRUE(Source->SetStaticProperties(Properties));
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_BaseColor).SetConstant({0.7f, 0.4f, 0.2f});
		ASSERT_TRUE(Source->SetMaterialExpressions({}, Outputs));
		FinishTestAssetCompilation(*Source);
		ASSERT_EQ(Source->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
	}
	auto Data = MakeMultiLODRenderData();
	FReleaseMesh ReleaseMesh{*Data};
	FSceneTestOwner Scene;
	const FMaterialRenderProxyRef Material = Single->GetRenderProxy();
	EnqueueRenderCommand("InitializePreparedStaticMeshResources", [&](FRHICommandListImmediate& Commands) {
		ASSERT_TRUE(Data->InitResources(Commands));
		Data->SetLODReady_RenderThread(2, false);
	});
	FlushRenderingCommands();
	struct FCountingProxy final : FStaticMeshSceneProxy
	{
		using FStaticMeshSceneProxy::FStaticMeshSceneProxy;
		mutable size_t Submissions = 0;
		bool bSubmitShadowOnly = false;
		auto DrawStaticElements(FStaticPrimitiveDrawInterface* PDI) const -> void override
		{
			++Submissions;
			if (!bSubmitShadowOnly) return FStaticMeshSceneProxy::DrawStaticElements(PDI);
			struct FShadowOnlySubmission final : FStaticPrimitiveDrawInterface
			{
				explicit FShadowOnlySubmission(FStaticPrimitiveDrawInterface& InTarget) : Target(InTarget) {}
				FStaticPrimitiveDrawInterface& Target;
				auto DrawMesh(const FMeshBatch& Mesh, float ScreenSize) -> void override
				{
					FMeshBatch Shadow = Mesh;
					Shadow.bUseForMaterial = false;
					Target.DrawMesh(Shadow, ScreenSize);
				}
			} ShadowOnly(*PDI);
			FStaticMeshSceneProxy::DrawStaticElements(&ShadowOnly);
		}
	};
	auto Proxy = std::make_unique<FCountingProxy>(Data.get(), std::vector{Material});
	auto* ObservedProxy = Proxy.get();
	size_t ExpectedSubmissions = 1;
	FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(831), std::move(Proxy), FMatrix(1.0), false);
	FlushRenderingCommands();
	FSceneViewInitOptions View;
	View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = 32;
	View.Settings.Mode.RenderMode = ERenderMode::Unlit;
	const auto Target = FRHITextureCreateDesc::Create2D("HiddenStaticMesh", 32, 32, EPixelFormat::SRGBA8_UNORM)
		.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource);
	const auto RenderHidden = [&](size_t ExpectedCommands) -> size_t {
		size_t Count = 0;
		const auto Result = RenderPreparedGeometryView(Renderer, *Scene, View, Target, {},
			[&](FRHICommandListImmediate& Commands, FRHITexture*) {
				EXPECT_FALSE(Scene->GetPrimitiveSceneInfos().front()->IsVisible());
				EXPECT_EQ(ObservedProxy->Submissions, ExpectedSubmissions);
				Count = Scene->GetCachedMeshDrawCommands(Commands, Renderer.GetResourceInvalidationSnapshot_RenderThread().Generation).Num();
				EXPECT_EQ(Count, ExpectedCommands);
				EXPECT_TRUE(Scene->UpdateStaticMeshes().empty());
			});
		EXPECT_EQ(Result, ERenderViewResult::Success);
		return Count;
	};
	const auto SetLastLODReady = [&](bool bReady, bool bShadowOnly = false) {
		++ExpectedSubmissions;
		EnqueueRenderCommand("InitializePreparedStaticMeshResources", [&](FRHICommandListImmediate& Commands) {
			ObservedProxy->bSubmitShadowOnly = bShadowOnly;
			Data->SetLODReady_RenderThread(2, bReady);
			EXPECT_EQ(Scene->GetCachedMeshDrawCommands(Commands, Renderer.GetResourceInvalidationSnapshot_RenderThread().Generation).Num(), 0u);
		});
		FlushRenderingCommands();
	};
	// A complete generated map publishes all hidden LODs in the first update.
	const size_t PerLOD = GDynamicRHI->RHIGetCapabilities()->MaxColorAttachments >= 5 ? 7u : 5u;
	const size_t TwoLODs = 2 * PerLOD;
	// Inspect one family before the normal helper can retry pending view resources.
	EnqueueRenderCommand("InspectColdHiddenLODs", [&](FRHICommandListImmediate& Commands) {
		FGeometryQualificationFrame Frame(Commands);
		auto Output = GDynamicRHI->RHICreateTexture(Commands, Target);
		ASSERT_TRUE(Output);
		FSceneViewFamily Family(&*Scene, View);
		const auto Result = Tests::WarmupView(Renderer, Commands, Family, Output);
		ASSERT_TRUE(Result == ERenderViewResult::Success || Result == ERenderViewResult::RendererResourcesPending);
		ASSERT_EQ(Scene->GetPrimitiveSceneInfos().size(), 1u);
		EXPECT_FALSE(Scene->GetPrimitiveSceneInfos().front()->IsVisible());
		EXPECT_EQ(ObservedProxy->Submissions, 1u);
		const auto& List = *Scene->GetPrimitiveSceneInfos().front()->GetStaticMeshes();
		ASSERT_EQ(List.Sections.size(), 2u);
		for (uint32 LOD = 0; LOD < 2; ++LOD)
		{
			EXPECT_EQ(List.Sections[LOD].LOD, LOD);
			EXPECT_EQ(List.Sections[LOD].First, LOD);
			EXPECT_EQ(List.Sections[LOD].Count, 1u);
			EXPECT_EQ(List.Meshes[LOD].GPUSceneInstanceCount, 1u);
		}
		const auto* Storage = Scene->FindCachedMeshDrawCommands();
		ASSERT_TRUE(Storage);
		EXPECT_EQ(Storage->Num(), TwoLODs);
		EXPECT_TRUE(Scene->UpdateStaticMeshes().empty());
	});
	FlushRenderingCommands();
	EXPECT_EQ(RenderHidden(TwoLODs), TwoLODs);
	const auto Config = Renderer.GetSceneRenderPreparationConfig(Scene->GetFeatureLevel());
	const auto Ready = Durin::Testing::CaptureMaterialTestState(*Single);
	ASSERT_TRUE(Ready.ShaderMap);
	EnqueueRenderCommand("DelayStaticMeshPublication", [&](FRHICommandListImmediate&) {
		auto& Storage = *Scene->FindCachedMeshDrawCommands();
		auto* Owner = Scene->GetPrimitiveSceneInfos().front();
		Owner->BeginDeferredUpdateStaticMeshes();
		FRDGBuilder Graph;
		Tasks::FTaskEvent Gate("StaticMesh.FirstReader");
		const auto Task = Storage.CacheMeshDrawCommands(Graph, *Scene, Scene->UpdateStaticMeshes(), Config, Tasks::Prerequisites(Gate));
		EXPECT_TRUE(Task.IsValid());
		EXPECT_FALSE(Task.IsCompleted());
		RendererPrivate::FParallelMeshDrawCommandPass Pass(RendererPrivate::EMeshPipelinePass::Forward);
		const auto Reader = Graph.AddSetupTask([&Storage, TwoLODs, Owner, &Pass] {
			EXPECT_EQ(Storage.Num(), TwoLODs);
			const auto Selected = Storage.SelectStaticCommand(*Owner, *Owner->GetStaticMeshes(), 0,
				RendererPrivate::EMeshPipelinePass::Forward);
			ASSERT_TRUE(Selected.Command);
			Pass.AddCachedMeshDrawCommand(*Selected.Command, std::nullopt, INDEX_NONE_U32, 0);
		}, Tasks::Prerequisites(Task));
		EXPECT_FALSE(Reader.IsCompleted());
		// Visibility and retained batch collection do not require command slots.
		EXPECT_FALSE(Owner->IsVisible());
		EXPECT_EQ(Owner->GetStaticMeshes()->Meshes.size(), 2u);
		EXPECT_EQ(Storage.Num(), 0u);
		const auto Missing = Storage.SelectStaticCommand(*Owner, *Owner->GetStaticMeshes(), 0, RendererPrivate::EMeshPipelinePass::Forward);
		EXPECT_FALSE(Missing.Command);
		EXPECT_FALSE(Missing.bExcluded);
		Gate.Trigger();
		// The first pass reader reaches published commands through its prerequisite alone.
		ASSERT_TRUE(Reader.Wait());
		EXPECT_TRUE(Task.IsCompleted());
		EXPECT_EQ(Pass.GetMeshDrawCommands().size(), 1u);
		EXPECT_EQ(Scene->FindCachedMeshDrawCommands()->Num(), TwoLODs);
		EXPECT_FALSE(Storage.CacheMeshDrawCommands(Graph, *Scene, Scene->UpdateStaticMeshes(), Config).IsValid());

		Owner->BeginDeferredUpdateStaticMeshes();
		Tasks::FTask Abandoned;
		{
			FRDGBuilder AbortedFamily;
			Tasks::FTaskEvent AbortGate("StaticMesh.Abort");
			Abandoned = Storage.CacheMeshDrawCommands(AbortedFamily, *Scene, Scene->UpdateStaticMeshes(), Config,
				Tasks::Prerequisites(AbortGate));
			EXPECT_FALSE(Abandoned.IsCompleted());
			AbortGate.Trigger();
		}
		EXPECT_TRUE(Abandoned.IsCompleted());
		EXPECT_EQ(Storage.Num(), TwoLODs);
		Owner->BeginDeferredUpdateStaticMeshes();
		Tasks::FTaskEvent ResetGate("StaticMesh.Reset");
		const auto ResetTask = Storage.CacheMeshDrawCommands(Graph, *Scene, Scene->UpdateStaticMeshes(), Config,
			Tasks::Prerequisites(ResetGate));
		EXPECT_FALSE(ResetTask.IsCompleted());
		ResetGate.Trigger();
		Storage.Reset();
		EXPECT_TRUE(ResetTask.IsCompleted());
		EXPECT_EQ(Storage.Num(), 0u);

		Durin::Testing::ApplyMaterialTestState(*Material, {.bIsCompiling = true});
		const auto Pending = Scene->UpdateStaticMeshes();
		ASSERT_EQ(Pending.size(), 1u);
		ASSERT_EQ(Pending.front(), Owner);
		Tasks::FTaskEvent PendingGate("StaticMesh.MaterialPublication");
		const auto Previous = Storage.CacheMeshDrawCommands(Graph, *Scene, Pending, Config, Tasks::Prerequisites(PendingGate));
		EXPECT_TRUE(Previous.IsValid());
		EXPECT_FALSE(Previous.IsCompleted());
		PendingGate.Trigger();
		Durin::Testing::ApplyMaterialTestState(*Material, Ready);
		EXPECT_TRUE(Previous.IsCompleted());
		EXPECT_EQ(Storage.Num(), 0u);
		// The next family must service exactly one newer request.
	});
	FlushRenderingCommands();
	ExpectedSubmissions += 2;
	EXPECT_EQ(RenderHidden(TwoLODs), TwoLODs);
	EXPECT_EQ(RenderHidden(TwoLODs), TwoLODs);
	SetLastLODReady(true);
	const auto ThreeLODs = RenderHidden(3 * PerLOD);
	ASSERT_EQ(ThreeLODs, 3 * PerLOD);
	SetLastLODReady(false);
	const auto Restored = RenderHidden(TwoLODs);
	EXPECT_EQ(Restored * 3, ThreeLODs * 2);
	auto Settings = Renderer.GetSceneRenderPreparationConfig(Scene->GetFeatureLevel()).Settings;
	const auto OriginalSettings = Settings;
	Settings.bHybrid = false;
	ASSERT_TRUE(Renderer.SetPreparationSettings(Settings));
	const auto ForwardOnly = RenderHidden(6);
	EXPECT_EQ(ForwardOnly, 6u);
	EXPECT_LT(ForwardOnly, Restored);
	ASSERT_TRUE(Renderer.SetPreparationSettings(OriginalSettings));
	EXPECT_EQ(RenderHidden(Restored), Restored);
	SetLastLODReady(true, true);
	EXPECT_EQ(RenderHidden(3), 3u); // One shadow command per LOD, with every receiver pass rejecting the same batches.

	// Reproduce the Stage 0 bulk update across range boundaries with two materials
	// and both transform signs. Each source retains both depth variants.
	const FMaterialRenderProxyRef TwoSided = Double->GetRenderProxy();
	for (uint32 Index = 0; Index < 8; ++Index)
	{
		FMatrix Transform(1.0);
		if (Index & 1) Transform[0][0] = -1.0;
		FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(850 + Index),
			std::make_unique<FCountingProxy>(Data.get(), std::vector{Index & 2 ? TwoSided : Material}), Transform, false);
	}
	FlushRenderingCommands();
	const size_t Bulk = 3 + 8 * 3 * PerLOD;
	ASSERT_EQ(RenderHidden(Bulk), Bulk);
	EXPECT_EQ(RenderHidden(Bulk), Bulk);
	EnqueueRenderCommand("VerifyStaticCommandVariants", [&](FRHICommandListImmediate&) {
		using namespace RendererPrivate;
		const auto& Storage = *Scene->FindCachedMeshDrawCommands();
		for (auto* Owner : Scene->GetPrimitiveSceneInfos())
		{
			if (Owner->GetId().Value == 831)
			{
				const auto Rejected = Storage.SelectStaticCommand(*Owner, *Owner->GetStaticMeshes(), 0, EMeshPipelinePass::Forward);
				EXPECT_FALSE(Rejected.Command);
				EXPECT_TRUE(Rejected.bExcluded);
				continue;
			}
			const auto& List = *Owner->GetStaticMeshes();
			ASSERT_EQ(List.Meshes.size(), 3u);
			for (uint32 Mesh = 0; Mesh < 3; ++Mesh)
			{
				const auto Check = [&](EMeshPipelinePass Pass, ERHIDepthCompareOp Depth, uint8 Targets) {
					const FStaticMeshCommandVariant Variant{Pass, Depth == ERHIDepthCompareOp::GreaterOrEqual, Targets == 5};
					const auto Selected = Storage.SelectStaticCommand(*Owner, List, Mesh, Variant);
					ASSERT_TRUE(Selected.Command);
					EXPECT_EQ(Selected.Source.MeshPass, Pass);
					const auto Info = Selected.Source;
					const auto* Command = Storage.GetCommand(Info);
					ASSERT_TRUE(Command && Command->bFinalized && Command->bCached);
					EXPECT_EQ(Command->CachedPipelineId->DepthStencilState->GetInitializer().CompareOp, Depth);
				};
				Check(EMeshPipelinePass::ShadowDepth, ERHIDepthCompareOp::Less, 0);
				for (const auto Depth : {ERHIDepthCompareOp::Less, ERHIDepthCompareOp::GreaterOrEqual})
				{
					Check(EMeshPipelinePass::Forward, Depth, 1);
					Check(EMeshPipelinePass::GBuffer, Depth, 4);
					if (PerLOD == 7) Check(EMeshPipelinePass::GBuffer, Depth, 5);
				}
			}
		}
	});
	FlushRenderingCommands();
	using FDeferred = RendererPrivate::FCachedPassMeshDrawListContextDeferred;
	FDeferred::FContexts Delayed;
	FRenderResourceGeneration Generation;
	EnqueueRenderCommand("ProbePrimitiveRanges", [&](FRHICommandListImmediate&) {
		using namespace RendererPrivate;
		const auto& Owners = Scene->GetPrimitiveSceneInfos();
		ASSERT_EQ(Owners.size(), 9u);
		Generation = Scene->FindCachedMeshDrawCommands()->Generation;
		const auto Single = std::span(Owners).first(1);
		auto One = FDeferred::Capture(*Scene, Single, Config, Generation);
		ASSERT_EQ(One.size(), 1u);
		std::jthread SingleWorker([&] { EXPECT_EQ(One.front().Build(), 3u); });
		SingleWorker.join();
		FCachedMeshDrawCommandStorage Stale;
		Stale.Generation = Generation;
		++Stale.Generation.Device;
		FDeferred::DeferredFinalizeMeshDrawCommands(One, Stale);
		EXPECT_EQ(Stale.Num(), 0u);

		auto Ranges = FDeferred::Capture(*Scene, Owners, Config, Generation);
		ASSERT_EQ(Ranges.size(), Owners.size());
		FCachedMeshDrawCommandStorage Published;
		Published.Generation = Generation;
		size_t Commands = 0;
		std::jthread Worker([&] {
			for (auto It = Ranges.rbegin(); It != Ranges.rend(); ++It) Commands += It->Build();
		});
		Worker.join();
		EXPECT_EQ(Commands, Bulk);
		EXPECT_EQ(Published.Num(), 0u);
		FDeferred::DeferredFinalizeMeshDrawCommands(Ranges, Published);
		ASSERT_EQ(Published.Num(), Bulk);
		int32 First = 0;
		for (auto* Owner : Owners)
		{
			const bool ShadowOnly = Owner->GetId().Value == 831;
			const auto Pass = ShadowOnly ? EMeshPipelinePass::ShadowDepth : EMeshPipelinePass::Forward;
			const auto Slot = Published.SelectStaticCommand(*Owner, *Owner->GetStaticMeshes(), 0,
				Pass).Source;
			EXPECT_EQ(Slot.CommandIndex, First);
			First += ShadowOnly ? 3 : 3 * static_cast<int32>(PerLOD);
		}
		auto Replaced = FDeferred::Capture(*Scene, Single, Config, Generation);
		Owners.front()->AddStaticMeshes();
		std::jthread Late([&] { EXPECT_EQ(Replaced.front().Build(), 3u); });
		Late.join();
		Stale.Generation = Generation;
		FDeferred::DeferredFinalizeMeshDrawCommands(Replaced, Stale);
		EXPECT_EQ(Stale.Num(), 0u);
		Delayed = FDeferred::Capture(*Scene, Owners, Config, Generation);
	});
	FlushRenderingCommands();
	Scene.Reset();
	FlushRenderingCommands();
	std::jthread AfterTeardown([&] {
		size_t Count = 0;
		for (auto& Range : Delayed) Count += Range.Build();
		EXPECT_EQ(Count, Bulk);
	});
	AfterTeardown.join();
	EnqueueRenderCommand("RejectDetachedCommands", [&](FRHICommandListImmediate&) {
		RendererPrivate::FCachedMeshDrawCommandStorage Detached;
		Detached.Generation = Generation;
		FDeferred::DeferredFinalizeMeshDrawCommands(Delayed, Detached);
		EXPECT_EQ(Detached.Num(), 0u);
	});
	FlushRenderingCommands();
}

TEST(FStaticMeshRenderPreparationVulkanTests, ColdShaderPublicationSurvivesMapReplacementAndRecording)
{
	using namespace Durin;
	using namespace Durin::Tests;
	Durin::Testing::FScopedTestTaskScheduler Scheduler;
	FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::InitializeTestRHI(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	struct FCleanup {
		~FCleanup() { ShutdownRenderingThread(); Durin::Testing::ExitTestRHI(); }
	} Cleanup;

	const std::array<const FShaderType*, 2> Types{&FDepthCaptureVertexShader::StaticType(), &FDepthCaptureFragmentShader::StaticType()};
	auto Map = std::make_shared<FShaderMapBase>();
	ASSERT_TRUE(Map->Initialize(Types, GeometryDepthCaptureOutput));
	auto Replacement = std::make_shared<FShaderMapBase>();
	ASSERT_TRUE(Replacement->Initialize(Types, GeometryDepthCaptureOutput));
	ASSERT_EQ(Map->GetResource(), Replacement->GetResource());
	std::weak_ptr<FShaderMapBase> Previous = Map;
	constexpr size_t Count = 8;
	std::barrier Start(Count + 1);
	std::array<std::optional<FRHICommandList>, Count> Lists;
	std::array<FShaderRHIRef, Count> Results;
	std::atomic<size_t> Executed{0};
	std::array<std::jthread, Count> Workers;
	for (size_t Index = 0; Index < Count; ++Index)
	{
		Workers[Index] = std::jthread([&, Index, Owner = Map] {
			Start.arrive_and_wait();
			auto* Vertex = Owner->GetShader(Types[0]);
			Results[Index] = Vertex->GetOrCreateRHIShader();
			EXPECT_EQ(Vertex->GetOrCreateRHIShader(), Results[Index].GetReference());
			auto& List = Lists[Index].emplace();
			List.EnqueueLambda([Shader = Results[Index], &Executed] {
				EXPECT_NE(Shader.GetReference(), nullptr);
				++Executed;
			}, 0);
			List.FinishRecording();
		});
	}
	Map = std::move(Replacement);
	Start.arrive_and_wait();
	for (auto& Worker : Workers) Worker.join();
	EXPECT_TRUE(Previous.expired());
	ASSERT_NE(Results.front().GetReference(), nullptr);
	for (const auto& Result : Results) EXPECT_EQ(Result.GetReference(), Results.front().GetReference());
	for (size_t Index = 1; Index < Count; ++Index) Results[Index] = nullptr;
	EXPECT_EQ(Map->GetShader(Types[0])->GetOrCreateRHIShader(), Results.front().GetReference());
	EXPECT_EQ(Results.front()->GetRefCount(), Count + 2);
	EnqueueRenderCommand("ReplayDelayedShaderReferences", [&](FRHICommandListImmediate& Cmd) {
		for (auto& List : Lists) Cmd.QueueCommandList(std::move(*List));
		Cmd.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
	});
	FlushRenderingCommands();
	EXPECT_EQ(Executed.load(), Count);
	EXPECT_EQ(Results.front()->GetRefCount(), 2u);
	EnqueueRenderCommand("ReleaseLiveShaderMap", [](FRHICommandListImmediate&) {
		ReleaseShaderMapDeviceResources();
	});
	FlushRenderingCommands();
	EXPECT_EQ(Results.front()->GetRefCount(), 1u);
}

TEST(FStaticMeshRenderPreparationVulkanTests, SceneFeatureLevelMatchesComponentMaterialAndPSOSelection)
{
	Durin::Tests::FScopedComponentPSOPrecacheMode PrecacheMode(Durin::EComponentPSOPrecacheMode::Enabled);
	using namespace Durin; using namespace Durin::Tests;
	GGameThreadId = FPlatformLTS::GetCurrentThreadId(); GIsGameThreadIdInitialized = true;
	InitializeDObjectSystem();
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints()); ASSERT_TRUE(InitializeAssetRuntime()); ASSERT_TRUE(RefreshTestAssetRegistry());
	FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::InitializeTestRHI(GetVulkanEngineTestInitializationContext()); ASSERT_NE(GDynamicRHI, nullptr); InitRenderingThread();
	FRendererModule Renderer; FModuleTestHarness Lifecycle("SceneFeatureLevelIntegration"); Lifecycle.Start(Renderer);
	struct FRendererCleanup {
		FModuleTestHarness& Lifecycle;
		~FRendererCleanup() { Lifecycle.Shutdown(); ShutdownRenderingThread(); Durin::Testing::ExitTestRHI(); }
	} RendererCleanup{Lifecycle};
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialExpressionScalarParameter> Low(NewObject<DMaterialExpressionScalarParameter>());
	TStrongObjectPtr<DMaterialExpressionScalarParameter> High(NewObject<DMaterialExpressionScalarParameter>());
	TStrongObjectPtr<DMaterialExpressionFeatureLevelSwitch> Select(NewObject<DMaterialExpressionFeatureLevelSwitch>());
	Low->Id = FGuid::NewGuid(); Low->Metadata = {.Id = FGuid::NewGuid(), .Name = "LowSceneValue"}; Low->DefaultValue = 0.25f;
	High->Id = FGuid::NewGuid(); High->Metadata = {.Id = FGuid::NewGuid(), .Name = "HighSceneValue"}; High->DefaultValue = 0.75f;
	Select->Id = FGuid::NewGuid(); Select->DefaultValue.Connection = {Low.Get()}; Select->SM5 = {High.Get()}; Select->SM6 = {High.Get()};
	FMaterialRootInputs Outputs; Outputs.Get(EMaterialProperty::MP_Roughness) = {Select.Get()};
	const std::array<DMaterialExpression*, 3> Expressions{Low.Get(), High.Get(), Select.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	FinishTestAssetCompilation(*Material);
	const auto DefaultProgram = Material->GetGameThreadShaderMap(); ASSERT_TRUE(DefaultProgram);
	auto HighScene = Renderer.CreateScene();
	auto LowScene = Renderer.CreateScene(ERHIFeatureLevel::ES3_1);
	ASSERT_TRUE(HighScene && LowScene);
	EXPECT_EQ(HighScene->GetFeatureLevel(), GDynamicRHI->RHIGetCapabilities()->FeatureLevel);
	EXPECT_EQ(LowScene->GetFeatureLevel(), ERHIFeatureLevel::ES3_1);
	EXPECT_FALSE(Renderer.CreateScene(static_cast<ERHIFeatureLevel>(255)));
	TStrongObjectPtr<DWorld> HighWorld(NewObject<DWorld>()), LowWorld(NewObject<DWorld>());
	auto* Mesh = NewObject<DStaticMesh>();
	struct FSceneCleanup {
		DWorld* High; DWorld* Low; FScenePtr& HighScene; FScenePtr& LowScene; DStaticMesh* Mesh;
		~FSceneCleanup() {
			High->CleanupWorld();
			Low->CleanupWorld();
			HighScene->Release(); LowScene->Release(); HighScene.reset(); LowScene.reset(); FlushRenderingCommands();
			auto* Data = FStaticMeshTestAccess::GetMutableRenderData(Mesh);
			if (Data) EnqueueRenderCommand("CapturePreparedStaticMeshView", [Data](FRHICommandListImmediate&) { Data->ReleaseResources(); });
			FlushRenderingCommands(); MarkAsGarbage(Mesh); CollectGarbage(Durin::EObjectFlags::Standalone); FlushRenderingCommands();
		}
	} Cleanup{HighWorld.Get(), LowWorld.Get(), HighScene, LowScene, Mesh};
	std::vector<FMeshMaterialSlotDefinition> Slots;
	for (uint32 Slot = 0; Slot < 4; ++Slot) Slots.push_back({.Name = FName(std::format("FeatureSlot{}", Slot)), .SourceMaterialIndex = Slot, .DefaultMaterial = Material.Get()});
	auto RenderData = MakeRenderData();
	for (size_t Index = 0; Index < Slots.size(); ++Index)
		RenderData->MaterialSlots[Index].Name = Slots[Index].Name.ToString();
	FStaticMeshTestAccess::SetMaterialSlots(Mesh, std::move(Slots));
	ASSERT_TRUE(PublishStaticMeshRenderData(*Mesh, std::move(RenderData)));
	auto AddComponent = [&](DWorld& World, FSceneInterface& Scene) -> DStaticMeshComponent* {
		World.InitWorld();
		auto* Level = World.InitializePersistentLevel();
		if (!World.ActivatePersistentLevel()) return nullptr;
		World.SetRenderScene(&Scene);
		auto* Actor = Level->SpawnActor<AActor>();
		auto* Component = Cast<DStaticMeshComponent>(Actor->AddInstanceComponent(DStaticMeshComponent::StaticClass()));
		Component->SetStaticMesh(Mesh);
		return Component;
	};
	auto* HighComponent = AddComponent(*HighWorld, *HighScene);
	auto* LowComponent = AddComponent(*LowWorld, *LowScene);
	ASSERT_TRUE(HighComponent && LowComponent);
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
	bool Ready = false;
	while (!Ready && std::chrono::steady_clock::now() < Deadline) {
		FAssetCompilingManager::Get().ProcessAsyncTasks();
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
			++GRenderFrameCounterRenderThread; Renderer.BeginFrame_RenderThread(Commands);
		});
		FlushRenderingCommands(); DPrimitiveComponent::ProcessPSOPrecacheRequests(HighWorld.Get()); DPrimitiveComponent::ProcessPSOPrecacheRequests(LowWorld.Get());
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate&) {
			static_cast<FScene*>(HighScene.get())->UpdateAllPrimitiveSceneInfos();
			static_cast<FScene*>(LowScene.get())->UpdateAllPrimitiveSceneInfos();
			Ready = static_cast<FScene*>(HighScene.get())->GetPrimitiveSceneInfos().size() == 1
				&& static_cast<FScene*>(LowScene.get())->GetPrimitiveSceneInfos().size() == 1;
		});
		FlushRenderingCommands(); if (!Ready) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_TRUE(Ready) << HighComponent->GetPSOPrecacheDiagnostic() << "; " << LowComponent->GetPSOPrecacheDiagnostic();
	const auto HighResource = Durin::Testing::CaptureMaterialTestState(*Material, HighScene->GetFeatureLevel());
	const auto LowResource = Durin::Testing::CaptureMaterialTestState(*Material, LowScene->GetFeatureLevel());
	ASSERT_TRUE(HighResource.HasValidGameThreadShaderMap() && LowResource.HasValidGameThreadShaderMap());
	EXPECT_EQ(Material->GetGameThreadShaderMap(), DefaultProgram);
	EXPECT_EQ(LowResource.ShaderMap->CompilationOutput.FeatureLevel, ERHIFeatureLevel::ES3_1);
	if (HighScene->GetFeatureLevel() != ERHIFeatureLevel::ES3_1)
		EXPECT_NE(HighResource.ShaderMap->ShaderMapId, LowResource.ShaderMap->ShaderMapId);
	const auto Factory = RendererPrivate::FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey()); ASSERT_TRUE(Factory);
	const std::array Factories{FPSOPrecacheVertexFactoryData(&Factory->GetType())};
	std::vector<FMaterialPSOPrecacheRequestID> Repeated;
	ASSERT_TRUE(Material->PrecachePSOs(Renderer, ERHIFeatureLevel::ES3_1, Factories, {}, EPSOPrecachePriority::Medium, Repeated));
	ASSERT_EQ(Repeated.size(), 1u);
	ASSERT_EQ(LowComponent->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequestIDs().size(), 1u);
	EXPECT_EQ(Repeated[0].GetValue(), LowComponent->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequestIDs()[0].GetValue());
	{
		class FPrecacheHost final : public DEngine
		{
		public:
			explicit FPrecacheHost(IRendererModule& Module) : DEngine(FObjectInitializer::Get()) { RendererModule = &Module; }
		} Host(Renderer);
		auto* PreviousEngine = std::exchange(GEngine, &Host);
		struct FRestoreHost { DEngine* Previous; ~FRestoreHost() { GEngine = Previous; } } RestoreHost{PreviousEngine};
		std::vector<FMaterialPSOPrecacheRequestID> ViaHost;
		ASSERT_TRUE(Material->PrecachePSOs(ERHIFeatureLevel::ES3_1, Factories, {}, EPSOPrecachePriority::Medium, ViaHost));
		ASSERT_EQ(ViaHost.size(), 1u);
		EXPECT_EQ(ViaHost[0].GetValue(), Repeated[0].GetValue());
		if (HighScene->GetFeatureLevel() != ERHIFeatureLevel::ES3_1)
		{
			const auto HighRequests = HighComponent->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequestIDs();
			ASSERT_EQ(HighRequests.size(), 1u);
			EXPECT_NE(ViaHost[0].GetValue(), HighRequests[0].GetValue());
		}
		// Rejection must preserve the caller's existing observations.
		GEngine = nullptr;
		EXPECT_FALSE(Material->PrecachePSOs(ERHIFeatureLevel::ES3_1, Factories, {}, EPSOPrecachePriority::Medium, ViaHost));
		ASSERT_EQ(ViaHost.size(), 1u);
		EXPECT_EQ(ViaHost[0].GetValue(), Repeated[0].GetValue());
		EXPECT_TRUE(ViaHost[0].IsCurrent());
		EXPECT_FALSE(Material->PrecachePSOs(Renderer, static_cast<ERHIFeatureLevel>(255), Factories, {}, EPSOPrecachePriority::Medium, ViaHost));
		ASSERT_EQ(ViaHost.size(), 1u);
		EXPECT_EQ(ViaHost[0].GetValue(), Repeated[0].GetValue());
		EXPECT_TRUE(ViaHost[0].IsCurrent());
	}
	EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
		for (auto* Scene : {static_cast<FScene*>(HighScene.get()), static_cast<FScene*>(LowScene.get())}) {
			FSceneView View; View.ViewRect.Width = View.ViewRect.Height = 64; View.FeatureLevel = Scene->GetFeatureLevel();
			const auto Prepared = PrepareStaticMeshView_RenderThread(Commands, Scene->GetPrimitiveSceneInfos(), View, ERasterMode::Solid);
			ASSERT_GT(Prepared.GetNumSections(), 0u);
			for (const auto& Draw : Prepared.Opaque) {
				ASSERT_TRUE(Draw.Command->Material->GetRenderingThreadShaderMap());
				EXPECT_EQ(Draw.Command->Material->GetRenderingThreadShaderMap()->CompilationOutput.FeatureLevel, Scene->GetFeatureLevel());
			}
		}
	});
	FlushRenderingCommands();
	const auto InitialConfig = Renderer.GetSceneRenderPreparationConfig(LowScene->GetFeatureLevel());
	ASSERT_NE(InitialConfig.Version, 0u);
	EXPECT_EQ(InitialConfig.FeatureLevel, LowScene->GetFeatureLevel());
	EXPECT_EQ(InitialConfig.bSupportsWireframe, GDynamicRHI->RHIGetCapabilities()->bSupportsNonSolidFill);
	ASSERT_TRUE(Renderer.SetPreparationSettings(InitialConfig.Settings));
	EXPECT_EQ(Renderer.GetSceneRenderPreparationConfig(LowScene->GetFeatureLevel()), InitialConfig);
	std::unique_ptr<RendererPrivate::FMeshPassProcessor> DirectCollector;
	auto Captured = FMaterialPSOPrecacheParams::FromMaterial(*Material, InitialConfig.FeatureLevel);
	ASSERT_TRUE(Captured);
	auto& DirectParams = *Captured;
	DirectParams.VertexFactoryData = Factories.front();
	DirectParams.PreparationConfig = InitialConfig;
	DirectParams.Priority = EPSOPrecachePriority::High;
	FRenderResourceAttemptState DirectCommandRequests;
	FGraphicsPipelineStateRef ExpectedCommandPipeline;
	FPSOPrecacheDataArray DirectInitializers;
	DirectInitializers.emplace_back(); // The append interface must preserve its prefix.
	struct FDirectCollectorCleanup {
		std::unique_ptr<RendererPrivate::FMeshPassProcessor>& Processor;
		FPSOPrecacheDataArray& Initializers;
		FRenderResourceAttemptState& Requests;
		FGraphicsPipelineStateRef& Expected;
		~FDirectCollectorCleanup() {
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [this](FRHICommandListImmediate&) { Initializers.clear(); Processor.reset(); Requests.Reset(); Expected.reset(); });
			FlushRenderingCommands();
		}
	} DirectCleanup{DirectCollector, DirectInitializers, DirectCommandRequests, ExpectedCommandPipeline};
	DirectCollector = RendererPrivate::FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, RendererPrivate::EMeshPipelinePass::Forward);
	ASSERT_TRUE(DirectCollector);
	const auto Collected = DirectCollector->CollectPSOInitializers(DirectParams, DirectInitializers);
	ASSERT_TRUE(Collected) << Collected.error();
	ASSERT_GT(DirectInitializers.size(), 1u);
	bool CommandReady = false, BindingContextsValidated = false;
	const auto DirectDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
	do {
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
			FGeometryQualificationFrame Frame(Commands);
			const auto Draws = Commands.WaitAndGetNumRecordedDrawCommands();
			{
				using namespace RendererPrivate;
				const auto Properties = LowResource.GetStaticProperties();
				auto Identity = Properties;
				const auto Raster = DirectCollector->GetPSOPrecacheVariants(InitialConfig, {}).front().Raster;
				FMeshPassProcessorBatch Batch{Identity, *Factory, MakeMeshPipelineState(Identity, Raster),
					EGeometryTopology::TriangleList, {}, true, Raster.bReversedZ};
				FMeshPassShaders Shaders;
				const auto Generation = Renderer.GetResourceInvalidationSnapshot_RenderThread().Generation;
				const auto ShaderContext = DirectCollector->PrepareShaders(Batch, LowResource.ShaderMap, Shaders);
				ASSERT_TRUE(ShaderContext) << ShaderContext.error();
				auto* Pixel = Shaders.MaterialShaders.GetShader(EShaderFrequency::Fragment);
				ASSERT_NE(Pixel, nullptr);
				EXPECT_EQ(Pixel->GetType()->GetCategory(), EShaderTypeCategory::MeshMaterial);
				EXPECT_TRUE(Pixel->GetMaterialBindingLayout().IsValid());
				const auto* Spline = FindMaterialShaderEntry("FSplineMeshVertexShader");
				ASSERT_TRUE(Spline && Spline->VertexFactory);
				FMaterialShaderTypes SplineQuery;
				SplineQuery.AddShaderType(Pixel->GetType());
				FMaterialShaders SplineStages;
				ASSERT_TRUE(LowResource.ShaderMap->TryGetShaders(SplineQuery, Spline->VertexFactory(), SplineStages));
				auto* SplinePixel = SplineStages.GetShader(EShaderFrequency::Fragment);
				ASSERT_NE(SplinePixel, nullptr);
				EXPECT_NE(Pixel, SplinePixel);
				EXPECT_EQ(Pixel->GetShaderMap(), SplinePixel->GetShaderMap());
				EXPECT_EQ(Pixel->GetResourceIndex(), SplinePixel->GetResourceIndex());
				ASSERT_NE(Pixel->GetOrCreateRHIShader(), nullptr);
				EXPECT_EQ(Pixel->GetOrCreateRHIShader(), SplinePixel->GetOrCreateRHIShader());
				const auto& Initializer = DirectInitializers[1].GetGraphicsInitializer();
				if (!ExpectedCommandPipeline) {
					const auto Request = PipelineStateCache::PrecacheGraphicsPipelineState(Initializer, "ExpectedPrecachedMeshCommand");
					ASSERT_TRUE(Request); ExpectedCommandPipeline = Request;
				}
				FRenderPipelinePreparationScope Requests(DirectCommandRequests, Generation);
				FMeshPassShaderBindings Command;
				const auto DrawContext = DirectCollector->PreparePipeline(Batch, Shaders, Initializer.VertexDeclaration, Command);
				CommandReady = static_cast<bool>(DrawContext);
				if (CommandReady) {
					ASSERT_TRUE(Command.GetState().IsBound());
					auto DrawInitializer = Command.GetState().AsGraphicsPipelineStateInitializer();
					EXPECT_EQ(DrawInitializer.RenderTargetLayout.NumColorRenderTargets, 0u);
					DrawInitializer.SetRenderTargets(Initializer.RenderTargetLayout);
					EXPECT_EQ(PipelineStateCache::GetAndOrCreateGraphicsPipelineState(
						Commands, DrawInitializer), ExpectedCommandPipeline);
					EXPECT_EQ(Command.GetState().VertexShader, Initializer.BoundShaders.VertexShader);
					EXPECT_EQ(Command.GetState().FragmentShader, Initializer.BoundShaders.FragmentShader);
					EXPECT_EQ(Command.GetState().VertexDeclaration, Initializer.VertexDeclaration);
				}
				else EXPECT_TRUE(Requests.HasPending()) << DrawContext.Error;
				FGraphicsPipelineStateInitializer Rejected;
				Identity.BlendMode = EMaterialBlendMode::Translucent;
				FMeshPassShaders WrongMaterial;
				EXPECT_FALSE(DirectCollector->PrepareShaders(Batch, LowResource.ShaderMap, WrongMaterial));
				EXPECT_FALSE(WrongMaterial.MaterialShaders);
				Identity.BlendMode = Properties.BlendMode;
				auto WrongStages = Shaders;
				WrongStages.MaterialShaders = SplineStages;
				EXPECT_EQ(DirectCollector->BuildPSOInitializer(Batch, WrongStages, Initializer.VertexDeclaration, Rejected).Status,
					EShaderBuildStatus::Error);
                const auto PublishedPipeline = Command;
                const auto RejectedPipeline = DirectCollector->PreparePipeline(Batch, WrongStages, Initializer.VertexDeclaration, Command);
                EXPECT_EQ(RejectedPipeline.Status, EShaderBuildStatus::Error);
                EXPECT_EQ(Command.GetDrawKey(), PublishedPipeline.GetDrawKey()); // Failed preparation never replaces an immutable publication.
				EXPECT_EQ(Rejected.BoundShaders.VertexShader, nullptr);
				EXPECT_EQ(Commands.WaitAndGetNumRecordedDrawCommands(), Draws);
				if (CommandReady && !BindingContextsValidated) {
#if PSO_PRECACHING_VALIDATE
					PSOPrecacheValidation::SetEnabled(true);
					struct FValidationCleanup { ~FValidationCleanup() { PSOPrecacheValidation::SetEnabled(false); } } ValidationCleanup;
#endif
					FSceneView BindingView; BindingView.ViewRect.Width = BindingView.ViewRect.Height = 64;
					BindingView.FeatureLevel = LowScene->GetFeatureLevel();
					const auto Prepared = PrepareStaticMeshView_RenderThread(Commands, static_cast<FScene*>(LowScene.get())->GetPrimitiveSceneInfos(), BindingView, ERasterMode::Solid, ERenderPreparationMode::ShadowDepth);
					ASSERT_FALSE(Prepared.Opaque.empty());
					auto BindingDraw = Prepared.Opaque.front();
					const auto* Primitive = Prepared.GetPrimitive(BindingDraw); ASSERT_TRUE(Primitive && Primitive->CollectedBinding);
					auto PassProcessorInstance = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::ShadowDepth); auto& PassProcessor = *PassProcessorInstance;
					const FMeshPassProcessorBatch ShadowBatch{BindingDraw.Command->Material->GetRenderingThreadProperties(), *Factory,
						{BindingDraw.Command->PipelineKey.Rasterizer, BindingDraw.Command->PipelineKey.Depth, BindingDraw.Command->PipelineKey.ColorBlend},
						BindingDraw.Command->PipelineKey.Topology, {}, BindingDraw.Command->bSupportsGBuffer};
					FMeshPassShaders ShadowShaders;
					const auto ShaderContext = PassProcessor.PrepareShaders(ShadowBatch, LowResource.ShaderMap, ShadowShaders);
					ASSERT_TRUE(ShaderContext) << ShaderContext.error();
					const auto& ShadowStages = ShadowShaders.MaterialShaders;
					ASSERT_NE(ShadowStages.GetShader(EShaderFrequency::Vertex), nullptr);
					ASSERT_NE(ShadowStages.GetShader(EShaderFrequency::Fragment), nullptr);
					EXPECT_EQ(ShadowStages.GetShader(EShaderFrequency::Compute), nullptr);
					FMaterialShaderTypes WrongPermutation;
					WrongPermutation.AddShaderType(ShadowStages.GetShader(EShaderFrequency::Vertex)->GetType(),
						Factory->GetShaderPermutationId(ShadowShaders.VertexFactoryPass));
					WrongPermutation.AddShaderType(ShadowStages.GetShader(EShaderFrequency::Fragment)->GetType(),
						PassProcessor.GetFragmentShader(ShadowBatch.Material.BlendMode).PermutationId ^ 1u);
					EXPECT_FALSE(ShadowStages.MatchesShaderTypes(WrongPermutation));
					FMeshPassShaderBindings Pipeline;
					const auto PipelineContext = PassProcessor.PreparePipeline(ShadowBatch, ShadowShaders, Primitive->CollectedBinding->Declaration, Pipeline);
					if (!PipelineContext && Requests.HasPending()) { CommandReady = false; return; }
					ASSERT_TRUE(PipelineContext) << PipelineContext.Error;
					EXPECT_EQ(ShadowStages.GetShader(EShaderFrequency::Vertex)->GetOrCreateRHIShader(), Pipeline.GetState().VertexShader.GetReference());
					EXPECT_EQ(ShadowStages.GetShader(EShaderFrequency::Fragment)->GetOrCreateRHIShader(), Pipeline.GetState().FragmentShader.GetReference());
#if PSO_PRECACHING_VALIDATE
					EXPECT_EQ(PSOPrecacheValidation::GetStatistics().Missed, 0u);
					EXPECT_EQ(PSOPrecacheValidation::GetStatistics().TooLate, 0u);
#endif
					FGraphicsPipelineStateInitializer ValidationInitializer;
					ASSERT_TRUE(PassProcessor.BuildPSOInitializer(ShadowBatch, ShadowShaders, Pipeline.GetState().VertexDeclaration, ValidationInitializer));
#if PSO_PRECACHING_VALIDATE
					FPSOPrecacheData ValidationData(ValidationInitializer);
					ValidationData.PSOCollectorIndex = FPSOCollectorCreateManager::GetIndex(EShadingPath::Deferred, "ShadowDepth");
					ValidationData.VertexFactoryType = &Factory->GetType();
#endif
					const auto ValidationNative = PipelineStateCache::PrecacheGraphicsPipelineState(ValidationInitializer, "MeshSubmissionValidation");
					ASSERT_TRUE(ValidationNative);
					ASSERT_EQ(ValidationNative->GetState(), ERHIPipelineState::Ready);
#if PSO_PRECACHING_VALIDATE
					PSOPrecacheValidation::Observe(PSOPrecacheValidation::Track(ValidationData), ValidationNative->GetStateObservation());
#endif

					auto* Proxy = BindingDraw.Command->MaterialRenderProxy.GetReference();
				ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
				FResolvedStaticMeshView::FMaterialUniform PassMaterial;
				auto* Cache = &Proxy->GetUniformExpressionCache();
				FMaterialRenderProxy::UpdateDeferredCachedUniformExpressions(Commands, [&](const FMaterial& Material, FUniformExpressionCache& Target) {
					return &Target == Cache && Target.UpdateUniformBuffer(Commands, Material.GetRenderingThreadShaderMap());
				});
				ASSERT_TRUE(Cache->IsUpToDate(BindingDraw.Command->Material->GetRenderingThreadShaderMap().get()));
					PassMaterial.Uniform = Cache->GetRetainedUniformRange();
					FViewUniformShaderParameters ViewParameters;
					ViewParameters.MaterialView.Viewport = FVector4f(0, 0, 64, 64);
					FMeshDrawCommandBuildInput Input{*Primitive, BindingDraw, Pipeline, PassMaterial};
					FRendererResourceCoordinator UploadCoordinator;
                    FRendererRDGAllocator UploadAllocator(UploadCoordinator);
                    FGPUSceneDynamicContext SceneContext;
                    std::vector<uint32> DirectIds;
                    const auto SceneData = FGPUScenePrimitiveCollector::Collect(Prepared, SceneContext, &DirectIds);
					ASSERT_EQ(SceneData.Records.size(), Prepared.Primitives.size());
					ASSERT_TRUE(SceneData.Context);
					Input.InstanceIdOffset = SceneData.Records[BindingDraw.PrimitiveIndex].InstanceIdOffset;
					const FMeshDrawCommand* Cached = nullptr;
					const auto Source = Primitive->SceneInfo.Resolve(); ASSERT_TRUE(Source);
					const FMeshDrawCommand *DynamicA = nullptr, *DynamicB = nullptr;
					FCachedMeshDrawCommandStorage Persistent;
					FParallelMeshDrawCommandPass PassA(EMeshPipelinePass::ShadowDepth), PassB(EMeshPipelinePass::ShadowDepth);
					using FDeferred = FCachedPassMeshDrawListContextDeferred;
					auto ShadowConfig = InitialConfig;
					ShadowConfig.Settings.bForward = ShadowConfig.Settings.bHybrid = false;
					auto& Low = *static_cast<FScene*>(LowScene.get());
					Persistent.Generation = Generation;
					auto Deferred = FDeferred::Capture(Low, Low.GetPrimitiveSceneInfos(), ShadowConfig, Generation);
					ASSERT_FALSE(Deferred.empty());
					for (auto& Range : Deferred) Range.Build();
					FDeferred::DeferredFinalizeMeshDrawCommands(Deferred, Persistent);
					if (!Persistent.Num()) { CommandReady = false; return; }
					ASSERT_EQ(Persistent.Num(), 1u);
					const auto Selection = Persistent.SelectStaticCommand(*Source, *Primitive->StaticMeshes, BindingDraw.StaticMeshIndex,
						Pipeline.GetDrawKey().Selection.Variant, Primitive->CollectedBinding.get());
					const auto Info = Selection.Source;
					ASSERT_TRUE(Info);
					ASSERT_TRUE(Selection.MatchesMaterial(BindingDraw.Command->MaterialRenderProxy.GetReference(), Input.Material.Uniform.Buffer));
					Cached = Selection.Command;
					ASSERT_EQ(Cached, Persistent.GetCommand(Info));
					ASSERT_TRUE(Cached);
					EXPECT_EQ(Cached->CachedPipelineId->DepthStencilState, Pipeline.GetState().DepthStencilState);
					EXPECT_EQ(Cached->CachedPipelineId->RasterizerState, Pipeline.GetState().RasterizerState);
					ASSERT_TRUE(Cached && Cached->bCached); EXPECT_EQ(Info.MeshPass, EMeshPipelinePass::ShadowDepth);
#if MESH_DRAW_COMMAND_DEBUG_DATA
					EXPECT_EQ(Cached->DebugData.VertexFactoryType, &Factory->GetType());
					EXPECT_EQ(Cached->DebugData.PSOCollectorIndex, PassProcessor.PSOCollectorIndex);
#endif
					ASSERT_TRUE(Cached->bFinalized);
					EXPECT_EQ(Cached->VertexStreams.size(), Primitive->CollectedBinding->Streams.size());
					EXPECT_EQ(Cached->IndexBuffer, BindingDraw.Command->Indices.Buffer);
					EXPECT_EQ(std::get<FRHIDrawIndexedArguments>(Cached->DrawParameters), BindingDraw.Command->Geometry.GetIndexedDrawArguments());
					BindingDraw.RasterBias = {1.0f, 2.0f, 0.0f};
					FDynamicPassMeshDrawListContext DynamicContextA(PassA); PassProcessor.SetDrawListContext(&DynamicContextA); const auto DynamicContextAResult = PassProcessor.BuildMeshDrawCommands(ShadowBatch, Input);
					ASSERT_TRUE(DynamicContextAResult) << DynamicContextAResult.Error; DynamicA = PassA.GetMeshDrawCommands().back().Command;
					EXPECT_EQ(Persistent.Num(), 1u);
					ASSERT_TRUE(DynamicA && !DynamicA->bCached);
                    const auto VisibleA = PassA.GetMeshDrawCommands();
                    ASSERT_EQ(VisibleA.size(), 1u);
                    ASSERT_TRUE(VisibleA[0].Command->VertexBindings);
					EXPECT_EQ(DynamicA->VertexBindings, Cached->VertexBindings);
					EXPECT_EQ(DynamicA->VertexStreams.size(), Cached->VertexStreams.size());
					EXPECT_EQ(DynamicA->IndexBuffer, Cached->IndexBuffer);
					EXPECT_EQ(DynamicA->DepthBias, *BindingDraw.RasterBias);
					EXPECT_NE(Cached->DepthBias, DynamicA->DepthBias);
					BindingDraw.RasterBias = {3.0f, 4.0f, 0.0f};

					FObservedCommandList DynamicContextB(PassB);
					PassProcessor.SetDrawListContext(&DynamicContextB); const auto DynamicContextBResult = PassProcessor.BuildMeshDrawCommands(ShadowBatch, Input);
					ASSERT_TRUE(DynamicContextBResult) << DynamicContextBResult.Error; DynamicB = PassB.GetMeshDrawCommands().back().Command;
					EXPECT_EQ(DynamicContextB.Added, 1u); EXPECT_EQ(DynamicContextB.Finalized, 1u);
					EXPECT_EQ(DynamicB->VertexBindings, Cached->VertexBindings);
					auto VisibleB = PassB.GetMeshDrawCommands().front();
					EXPECT_EQ(DynamicB->VertexBindings, DynamicA->VertexBindings);
					EXPECT_EQ(DynamicB->DepthBias, *BindingDraw.RasterBias);
					EXPECT_NE(DynamicA->DepthBias, DynamicB->DepthBias);
					const auto Original = DynamicB;
					FParallelMeshDrawCommandPass Async(EMeshPipelinePass::ShadowDepth);
					// The source order differs from mask order. Element 1 must not reach geometry binding.
					{
						std::array Elements{BindingDraw, BindingDraw, BindingDraw};
						Elements[0].BatchElementIndex = 63;
						Elements[1].BatchElementIndex = 1;
						Elements[2].BatchElementIndex = 3;
						for (uint32 I = 0; I < Elements.size(); ++I) Elements[I].ResolvedIndex = I;
						Elements[2].RasterBias = {7.0f, 8.0f, 0.0f};
						auto Invalid = std::make_shared<FMeshDrawDescription>(*BindingDraw.Command);
						Invalid->Vertices = {};
						Elements[1].Command = Invalid;
						const uint64 Mask = (uint64(1) << 63) | (uint64(1) << 3);
						FDynamicMeshCommandBuildRequest Request{*Primitive, {Elements.data(), 1}, Elements[0].GetBatchElementBit(),
							ShadowBatch, LowResource.ShaderMap, Input.Material};
						Elements[1].BatchElementIndex = 65;
						EXPECT_FALSE(Request.TryAppend(Elements[1]));
						Elements[1].BatchElementIndex = 1;
						++Elements[1].MaterialUniformIndex;
						EXPECT_FALSE(Request.TryAppend(Elements[1]));
						--Elements[1].MaterialUniformIndex;
						ASSERT_TRUE(Request.TryAppend(Elements[1]));
						ASSERT_TRUE(Request.TryAppend(Elements[2]));
						EXPECT_EQ(Request.BatchElementMask, Mask | 2);
						FParallelMeshDrawCommandPass Masked(EMeshPipelinePass::ShadowDepth);
						FObservedCommandList Context(Masked);
						PassProcessor.SetDrawListContext(&Context);
						ASSERT_TRUE(PassProcessor.BuildMeshDrawCommands(ShadowBatch, Input, Elements, 0));
						EXPECT_EQ(Context.Added, 0u);
						ASSERT_TRUE(PassProcessor.BuildMeshDrawCommands(ShadowBatch, Input, Elements, Mask));
						const auto Visible = Masked.GetMeshDrawCommands();
						ASSERT_EQ(Visible.size(), 2u);
						EXPECT_EQ(Visible[0].SourceDrawIndex, 0u);
						EXPECT_EQ(Visible[1].SourceDrawIndex, 2u);
						EXPECT_EQ(Visible[0].Command->VertexBindings, Visible[1].Command->VertexBindings);
						EXPECT_EQ(Visible[1].Command->DepthBias, *Elements[2].RasterBias);
						EXPECT_NE(Visible[0].Command->DepthBias, Visible[1].Command->DepthBias);
						PassProcessor.SetDrawListContext(&DynamicContextB);

						Request.BatchElementMask = Elements[0].GetBatchElementBit();
						auto SecondRequest = Request;
						SecondRequest.BatchElementMask = Elements[2].GetBatchElementBit();
						Async.DispatchDynamicMeshDrawCommands({Request, SecondRequest});
						EXPECT_TRUE(Async.GetSetupTask().IsValid());
						const auto Built = Async.GetMeshDrawCommands();
						ASSERT_EQ(Built.size(), Visible.size());
						for (size_t I = 0; I < Built.size(); ++I)
						{
							EXPECT_EQ(Built[I].SourceDrawIndex, Visible[I].SourceDrawIndex);
							EXPECT_EQ(Built[I].Command->CachedPipelineId, Built.front().Command->CachedPipelineId);
							EXPECT_NE(Built[I].Command->CachedPipelineId, Visible[I].Command->CachedPipelineId);
							EXPECT_TRUE(Built[I].Command->MatchesForDynamicInstancing(*Visible[I].Command));
							EXPECT_EQ(Built[I].Command->GetDynamicInstancingHash(), Visible[I].Command->GetDynamicInstancingHash());
							EXPECT_EQ(Built[I].Command->VertexBindings, Visible[I].Command->VertexBindings);
							EXPECT_EQ(Built[I].Command->FragmentBindings, Visible[I].Command->FragmentBindings);
						}

						FPreparedStaticMeshView Failed;
						Failed.Primitives.push_back(*Primitive);
						Failed.Opaque.assign(Elements.begin(), Elements.end());
						FResolvedStaticMeshView Resolved;
						Resolved.Draws.resize(3);
						for (auto& Draw : Failed.Opaque)
						{
							Draw.PrimitiveIndex = 0;
							auto& Record = Resolved.Draws[Draw.ResolvedIndex];
							Record.bReady = true;
							Record.AddPass(EMeshPipelinePass::ShadowDepth);
						}
						Resolved.Observations.ResourcePreparationSuccessfulDraws = 3;
						auto& FailedPass = Resolved.GetMeshDrawCommandPass(EMeshPipelinePass::ShadowDepth);
						FailedPass.DispatchDynamicMeshDrawCommands({{*Primitive, Failed.Opaque, Mask | 2, ShadowBatch, LowResource.ShaderMap, Input.Material}});
						EXPECT_TRUE(FailedPass.GetSetupTask().IsValid());
						EXPECT_EQ(AdmitStaticMeshDraws(Failed, Resolved), 1u);
						EXPECT_TRUE(Failed.Opaque.empty());
						EXPECT_TRUE(FailedPass.GetMeshDrawCommands().empty());
						EXPECT_EQ(Resolved.Observations.ResourcePreparationRejectedDraws, 3u);
					}
					auto ExpectRejected = [&]() {
                        const auto Count = PassB.GetMeshDrawCommands().size();
                        const auto ContextResult = PassProcessor.BuildMeshDrawCommands(ShadowBatch, Input);
                        EXPECT_EQ(ContextResult.Status, EShaderBuildStatus::Error);
                        EXPECT_EQ(DynamicContextB.Finalized, 1u);
                        EXPECT_EQ(PassB.GetMeshDrawCommands().size(), Count);
                        EXPECT_EQ(PassB.GetMeshDrawCommands().back().Command, Original);
					};
					// A matching shader/factory/pass is insufficient if the native PSO was built for another state.
					auto WrongInitializer = Pipeline.GetState();
					WrongInitializer.PrimitiveTopology = FGraphicsPipelineStateInitializer::EPrimitiveTopology::LineList;
					const auto ValidBindings = Pipeline;
					Pipeline = FMeshPassShaderBindings(Pipeline.GetPass(), std::move(WrongInitializer), ShadowShaders);
					ExpectRejected(); Pipeline = ValidBindings;
                    // Geometry failure occurs after command construction starts; it must not publish
                    // or affect the next successful batch in this same build scope.
                    const auto OriginalDescription = BindingDraw.Command;
                    auto InvalidGeometry = std::make_shared<FMeshDrawDescription>(*OriginalDescription);
                    InvalidGeometry->Vertices = {};
                    BindingDraw.Command = InvalidGeometry;
                    ExpectRejected();
                    BindingDraw.Command = OriginalDescription;
                    const auto OriginalSourceIndex = BindingDraw.ResolvedIndex;
                    BindingDraw.ResolvedIndex = 123;
                    EXPECT_EQ(Pipeline.MaterialShaders.GetShader(EShaderFrequency::Vertex),
                        ShadowStages.GetShader(EShaderFrequency::Vertex));
                    ASSERT_TRUE(PassProcessor.BuildMeshDrawCommands(ShadowBatch, Input));
                    ASSERT_EQ(PassB.GetMeshDrawCommands().size(), 2u);
                    EXPECT_EQ(DynamicContextB.Finalized, 2u);
                    EXPECT_EQ(PassB.GetMeshDrawCommands().back().SourceDrawIndex, 123u);
                    EXPECT_EQ(PassB.GetMeshDrawCommands().back().Command->VertexBindings, Original->VertexBindings);
                    EXPECT_NE(PassB.GetMeshDrawCommands().back().Command, Original);
                    EXPECT_EQ(PassB.GetMeshDrawCommands().back().PrimitiveIdBufferOffset, VisibleB.PrimitiveIdBufferOffset);
                    EXPECT_EQ(Original->DepthBias, *BindingDraw.RasterBias);
                    BindingDraw.ResolvedIndex = OriginalSourceIndex;
					EXPECT_EQ(Commands.WaitAndGetNumRecordedDrawCommands(), Draws);
					// Submission consumes captured geometry, not the source view or description.
					auto Detached = *DynamicB;
					auto NonIndexedDescription = std::make_shared<FMeshDrawDescription>(*BindingDraw.Command);
					NonIndexedDescription->Geometry.bIndexed = false;
					NonIndexedDescription->Geometry.FirstElement = 0;
					NonIndexedDescription->Geometry.VertexOffset = 0;
					NonIndexedDescription->Geometry.ElementCount = 3;
					auto NonIndexedDraw = BindingDraw; NonIndexedDraw.Command = NonIndexedDescription;
                    FParallelMeshDrawCommandPass NonIndexedPass(EMeshPipelinePass::ShadowDepth);
                    FDynamicPassMeshDrawListContext NonIndexedContext(NonIndexedPass);
                    auto& NonIndexed = NonIndexedContext.AddCommand(Detached);
                    ASSERT_TRUE(NonIndexed.SetDrawParameters(*Primitive, NonIndexedDraw));
                    EXPECT_FALSE(NonIndexed.bFinalized);
                    NonIndexedContext.FinalizeCommand(Input, NonIndexed);
                    EXPECT_TRUE(NonIndexed.bFinalized);
					EXPECT_FALSE(NonIndexed.IndexBuffer);
					EXPECT_EQ(std::get<FRHIDrawArguments>(NonIndexed.DrawParameters).VertexCount, 3u);
					const auto DepthTarget = GDynamicRHI->RHICreateTexture(Commands,
						FRHITextureCreateDesc::Create2D("MeshCommandSubmission", 8, 8, EPixelFormat::D32)
						.SetFlags(ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::ShaderResource));
					ASSERT_TRUE(DepthTarget);
					FRDGBuilder Graph;
					ASSERT_TRUE(SceneContext.Upload(Graph));
					FResolvedStaticMeshView Meshes;
					Meshes.GPUScenePrimitives.Context = SceneData.Context;
					Meshes.DirectInstanceIds = SceneContext.UploadInstanceIds(Graph, DirectIds);
					FSceneUniformBuffer Uniforms;
					Uniforms.Set(SceneContext.GetGPUScene());
					const auto Depth = Graph.RegisterExternalTexture(DepthTarget, "MeshCommandSubmission",
						ERHIAccess::Discard, ERHIAccess::DepthStencilReadWrite);
					auto Parameters = Graph.AllocParameters<FDirectionalShadowPassResources>();
					Parameters->View = Graph.CreateUniformBuffer(ViewParameters);
					Parameters->InstanceCulling = Meshes.GetInstanceCullingDrawParams(Graph, Uniforms.GetBuffer(Graph));
					Parameters->RenderTargets.DepthStencil = {Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
					Graph.AddRasterPass(RDG_EVENT_NAME("MeshCommandSubmission"), Parameters,
						[&](FRHICommandListImmediate& Cmd, const FDirectionalShadowPassResources& Params) {
						const auto* ViewBuffer = Params.View.GetRHI();
						ASSERT_NE(ViewBuffer, nullptr);
						EXPECT_EQ(Cmd.GetStaticUniformBuffer(ERHIUniformBufferStaticSlot::View).Uniform.GetReference(), ViewBuffer);
						Cmd.SetViewport(0, 0, 0, 8, 8, 1);
						FMeshDrawCommandStateCache SubmitCache;
						VisibleB.Command = &Detached;
						EXPECT_TRUE(VisibleB.SubmitDraw(Cmd, &SubmitCache, {.PassParameters = &Params.InstanceCulling}));
						EXPECT_TRUE(NonIndexedPass.GetMeshDrawCommands().front().SubmitDraw(Cmd, &SubmitCache, {.PassParameters = &Params.InstanceCulling}));
						EXPECT_TRUE(VisibleA[0].SubmitDraw(Cmd, &SubmitCache, {.PassParameters = &Params.InstanceCulling}));
						const auto BeforeRepeat = Cmd.WaitAndGetNumRecordedCommands();
						// A pass-local identity for the same effective state must not force another PSO bind.
						auto EquivalentDraw = *DynamicA;
						EquivalentDraw.CachedPipelineId = Async.GetMeshDrawCommands().front().Command->CachedPipelineId;
						ASSERT_NE(EquivalentDraw.CachedPipelineId, DynamicA->CachedPipelineId);
						auto EquivalentVisible = VisibleA[0];
						EquivalentVisible.Command = &EquivalentDraw;
						EXPECT_TRUE(EquivalentVisible.SubmitDraw(Cmd, &SubmitCache, {.PassParameters = &Params.InstanceCulling}));
						// Reusing the PSO still records a static-slot parameter batch for each consuming shader.
						const auto& Identity = *EquivalentDraw.CachedPipelineId;
						const auto StaticSlotBatches = std::ranges::count_if(
							std::array{Identity.VertexShader.GetReference(), Identity.FragmentShader.GetReference()}, [](const FRHIShader* Shader) {
								return Shader && Shader->GetStaticSlotLayout().Slot != ERHIUniformBufferStaticSlot::Count;
							});
						EXPECT_EQ(Cmd.WaitAndGetNumRecordedCommands(), BeforeRepeat + StaticSlotBatches + 1);
						EXPECT_EQ(SubmitCache.PipelineId, DynamicA->CachedPipelineId);
						EXPECT_EQ(Cmd.GetStaticUniformBuffer(ERHIUniformBufferStaticSlot::View).Uniform.GetReference(), ViewBuffer);
					});
					Graph.Execute(Commands, &UploadAllocator);
					ASSERT_TRUE(SceneContext.RegisterGraphUse(Graph));
					EXPECT_EQ(Commands.WaitAndGetNumRecordedDrawCommands(), Draws + 4);
#if PSO_PRECACHING_VALIDATE
					EXPECT_EQ(PSOPrecacheValidation::GetStatistics().Hit, 1u); // Four draws, one full PSO identity.
					EXPECT_EQ(PSOPrecacheValidation::GetStatistics().Missed, 0u);
#endif

					BindingContextsValidated = true;
				}
			}
		});
		FlushRenderingCommands();
		if (!CommandReady) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	} while (!CommandReady && std::chrono::steady_clock::now() < DirectDeadline);
	ASSERT_TRUE(CommandReady);
	ASSERT_TRUE(BindingContextsValidated);
	ASSERT_EQ(DirectInitializers.size(), 1u + (InitialConfig.bSupportsWireframe ? 8u : 4u));
	const auto DirectEntries = std::span(DirectInitializers).subspan(1);
	EXPECT_EQ(std::ranges::count_if(DirectEntries, [](const auto& Entry) { return Entry.bRequired; }), 2);
	EXPECT_TRUE(std::ranges::any_of(DirectEntries, [](const auto& Entry) { return !Entry.bRequired; }));

	FTextureRHIRef ConfigTarget;
	struct FConfigTargetCleanup {
		FTextureRHIRef& Target;
		~FConfigTargetCleanup() {
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&Target = Target](FRHICommandListImmediate&) { Target = {}; });
			FlushRenderingCommands();
		}
	} TargetCleanup{ConfigTarget};
	FSceneViewInitOptions ConfigView;
	ConfigView.UnconstrainedViewRect.Width = ConfigView.UnconstrainedViewRect.Height = 64;
	auto Warmup = ERenderViewResult::RendererResourcesPending;
	const auto PrepareDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
	do {
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
			FGeometryQualificationFrame Frame(Commands);
			Renderer.BeginFrame_RenderThread(Commands);
			if (!ConfigTarget) ConfigTarget = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("PreparationConfigCoverage", 64, 64, EPixelFormat::SRGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy));
			ASSERT_TRUE(ConfigTarget);
			Warmup = Durin::Tests::WarmupView(Renderer, Commands, Durin::FSceneViewFamily(LowScene.get(), ConfigView), ConfigTarget);
		});
		FlushRenderingCommands();
		if (Warmup != ERenderViewResult::RendererResourcesPending) break;
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	} while (std::chrono::steady_clock::now() < PrepareDeadline);
	ASSERT_EQ(Warmup, ERenderViewResult::Success);
	ASSERT_TRUE(Renderer.SetPreparationSettings(InitialConfig.Settings));
	FlushRenderingCommands();
	std::shared_ptr<const FHitProxyMap> SceneLessPicking;
	FHitProxyRenderRequest SceneLessRequest;
	SceneLessRequest.View = MakeGeometryTestView(ConfigView);
	SceneLessRequest.bSceneGeometry = false;
	const auto PickingDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	do {
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
			FGeometryQualificationFrame Frame(Commands);
			SceneLessPicking = Renderer.RenderHitProxies(Commands, nullptr, SceneLessRequest);
		});
		FlushRenderingCommands();
		if (!SceneLessPicking) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	} while (!SceneLessPicking && std::chrono::steady_clock::now() < PickingDeadline);
	ASSERT_TRUE(SceneLessPicking);
	std::vector<FMaterialPSOPrecacheRequestID> UpdatedRequests;
	FScopedRenderThreadBlocker ConfigUpdateBlocker;
	struct FConfigUpdateDrain {
		FScopedRenderThreadBlocker& Blocker;
		~FConfigUpdateDrain() { Blocker.Release(); FlushRenderingCommands(); }
	} ConfigUpdateDrain{ConfigUpdateBlocker};
	// This frame is queued before the policy update but sees the future admission.
	EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
		FGeometryQualificationFrame Frame(Commands);
		Renderer.BeginFrame_RenderThread(Commands);
		ASSERT_EQ(UpdatedRequests.size(), 1u);
		EXPECT_TRUE(UpdatedRequests[0].IsCurrent());
		EXPECT_GT(UpdatedRequests[0].GetProgress().Pipelines, 0u);
	});
	auto Settings = InitialConfig.Settings;
	Settings.bHybrid = false;
	ASSERT_TRUE(Renderer.SetPreparationSettings(Settings));
	Settings.bHitProxy = false;
	ASSERT_TRUE(Renderer.SetPreparationSettings(Settings));
	EXPECT_FALSE(Repeated[0].IsCurrent());
	EXPECT_FALSE(Repeated[0].GetProgress().bRequiredReady);
	const auto Updated = Renderer.GetSceneRenderPreparationConfig(LowScene->GetFeatureLevel());
	EXPECT_GT(Updated.Version, InitialConfig.Version);
	// Admit before the queued render-thread update: it must survive old-work retirement.
	ASSERT_TRUE(Material->PrecachePSOs(Renderer, LowScene->GetFeatureLevel(), Factories, {}, EPSOPrecachePriority::Medium, UpdatedRequests));
	ASSERT_EQ(UpdatedRequests.size(), 1u);
	EXPECT_NE(UpdatedRequests[0].GetValue(), Repeated[0].GetValue());
	// Collection and cache submission finish even while the old RT config is installed.
	EXPECT_EQ(UpdatedRequests[0].GetProgress().Pipelines, DirectEntries.size() + 2u);
	ConfigUpdateBlocker.Release();
	FlushRenderingCommands();
	EXPECT_TRUE(UpdatedRequests[0].IsCurrent());
	const auto UpdatedDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
	while (!UpdatedRequests[0].GetProgress().bRequiredReady && std::chrono::steady_clock::now() < UpdatedDeadline) {
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
			FGeometryQualificationFrame Frame(Commands);
			Renderer.BeginFrame_RenderThread(Commands);
		});
		FlushRenderingCommands();
		DPrimitiveComponent::ProcessPSOPrecacheRequests(LowWorld.Get());
		DPrimitiveComponent::ProcessPSOPrecacheRequests(HighWorld.Get());
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_TRUE(UpdatedRequests[0].GetProgress().bRequiredReady) << UpdatedRequests[0].GetDiagnostic();
	Settings.bForward = false;
	ASSERT_TRUE(Renderer.SetPreparationSettings(Settings));
	EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
		FGeometryQualificationFrame Frame(Commands);
		EXPECT_EQ(Renderer.RenderViewFamily_RenderThread(Commands, Durin::FSceneViewFamily(LowScene.get(), ConfigView), ConfigTarget).Result, ERenderViewResult::RendererResourcesUnavailable);
		FHitProxyRenderRequest Picking;
		Picking.View = MakeGeometryTestView(ConfigView);
		EXPECT_FALSE(Renderer.RenderHitProxies(Commands, LowScene.get(), Picking));
	});
	FlushRenderingCommands();
}


TEST(FStaticMeshRenderPreparationVulkanTests, CubeMaterialFacesMipsInstanceReplacementAndFallbacks)
{
	using namespace Durin;
	using namespace Durin::Tests;
	GGameThreadId = FPlatformLTS::GetCurrentThreadId(); GIsGameThreadIdInitialized = true;
	InitializeDObjectSystem();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(InitializeAssetRuntime());
	ASSERT_TRUE(RefreshTestAssetRegistry());
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	Durin::Testing::InitializeTestRHI(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("CubeMaterialContract"); Lifecycle.Start(Renderer);
	FGeometryRendererCleanup Cleanup(Lifecycle);
	{
		constexpr std::array<std::array<uint8,3>, 6> FaceColors{{{255,0,0},{0,255,0},{0,0,255},{255,255,0},{255,0,255},{0,255,255}}};
		const std::array<FVector4,6> Directions{FVector4(1,0,0,0), FVector4(-1,0,0,0), FVector4(0,1,0,0), FVector4(0,-1,0,0), FVector4(0,0,1,0), FVector4(0,0,-1,0)};
		std::array<TStrongObjectPtr<DTextureCube>, 3> Cubes;
		for (uint32 Variant = 0; Variant < Cubes.size(); ++Variant)
		{
			Cubes[Variant] = TStrongObjectPtr<DTextureCube>(NewObject<DTextureCube>());
			auto Platform = std::make_unique<FTextureCubePlatformData>();
			Platform->PixelFormat = EPixelFormat::RGBA8_UNORM;
			for (uint32 Face = 0; Face < 6; ++Face)
			{
				auto& Data = Platform->Faces[Face]; Data.PixelFormat = Platform->PixelFormat;
				for (uint32 Mip = 0; Mip < 2; ++Mip)
				{
					const uint32 Size = 2u >> Mip;
					FByteBuffer Pixels(Size * Size * 4);
					for (uint32 Pixel = 0; Pixel < Size * Size; ++Pixel)
					{
						for (uint32 C = 0; C < 3; ++C)
							Pixels[Pixel*4+C] = std::byte(Variant == 2 ? FaceColors[Pixel][C]
								: (Variant ^ Mip) ? 255-FaceColors[Face][C] : FaceColors[Face][C]);
						Pixels[Pixel*4+3] = std::byte{255};
					}
					Data.Mips.push_back({FSharedByteBuffer::Take(std::move(Pixels)), Size, Size, Size*4});
				}
			}
			ASSERT_TRUE(Platform->IsValid());
			Cubes[Variant]->SetPlatformData(std::move(Platform));
			Cubes[Variant]->UpdateResource();
		}
		FlushRenderingCommands();
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		TStrongObjectPtr<DMaterialExpressionTextureSampleParameterCube> Sample(NewObject<DMaterialExpressionTextureSampleParameterCube>());
		Sample->Id = FGuid::NewGuid(); Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "Cube"};
		Sample->DefaultValue = FMaterialParameterValue::MakeTextureCube(Cubes[0].Get()).GetTexture();
		Sample->DefaultValue.SamplerState.MinFilter = EMaterialSamplerMinFilter::NearestMipmapNearest;
		Sample->DefaultValue.SamplerState.MagFilter = EMaterialSamplerMagFilter::Nearest;
		Sample->ReadMode = EMaterialTextureReadMode::Level;
		TStrongObjectPtr<DMaterialExpressionVector4Parameter> Direction(NewObject<DMaterialExpressionVector4Parameter>());
		Direction->Id = FGuid::NewGuid(); Direction->Metadata = {.Id = FGuid::NewGuid(), .Name = "Direction"}; Direction->DefaultValue = Directions[0];
		TStrongObjectPtr<DMaterialExpressionComponentMask> XYZ(NewObject<DMaterialExpressionComponentMask>());
		XYZ->Id = FGuid::NewGuid(); XYZ->Input = {Direction.Get()}; XYZ->SetChannels({true, true, true, false}); Sample->Direction = {XYZ.Get()};
		TStrongObjectPtr<DMaterialExpressionScalarParameter> Mip(NewObject<DMaterialExpressionScalarParameter>());
		Mip->Id = FGuid::NewGuid(); Mip->Metadata = {.Id = FGuid::NewGuid(), .Name = "Mip"}; Sample->MipValue = {Mip.Get()};
		FMaterialRootInputs Outputs; Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {Sample.Get(),1};
		FMaterialStaticProperties Properties; Properties.ShadingModel = EMaterialShadingModel::Unlit; Properties.bTwoSided = true;
		ASSERT_TRUE(Material->SetStaticProperties(Properties));
		ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*,4>{Sample.Get(),Direction.Get(),XYZ.Get(),Mip.Get()}, Outputs));
		ASSERT_TRUE(RequestMaterialRecompile(*Material));
		FinishTestAssetCompilation(*Material);
		ASSERT_TRUE(Material->GetGameThreadShaderMap());
		const auto Program = Material->GetGameThreadShaderMap();
		TStrongObjectPtr<DMaterialInstance> Instance(DMaterialInstanceDynamic::Create(Material.Get()));
		ASSERT_TRUE(Instance);
		FSceneTestOwner Scene;
		FProceduralGeometry Geometry;
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) { Geometry = FProceduralGeometry::Create(Commands,1,false); });
		FlushRenderingCommands();
		FSceneViewInitOptions View; View.UnconstrainedViewRect.Width = 96; View.UnconstrainedViewRect.Height = 96;
		View.Settings.Mode.RenderMode = ERenderMode::Unlit;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		using namespace RendererPrivate;
		auto Mesh = MakeRenderData();
		FReleaseMesh ReleaseMesh{*Mesh};
		Mesh->LODResources[0].Sections.resize(1);
		Mesh->RecalculateBounds();
		EnqueueRenderCommand("InitCubeMaterialMesh", [&](FRHICommandListImmediate& Commands) {
			ASSERT_TRUE(Mesh->InitResources(Commands));
		});
		FSceneTestOwner Persistent;
		const auto InstanceProxy = Instance->GetRenderProxy();
		FSceneInterfaceTestAccess::AddPrimitiveProxy(*Persistent, FPrimitiveComponentId(8002),
			std::make_unique<FStaticMeshSceneProxy>(Mesh.get(), std::vector{InstanceProxy}), FMatrix(1.0));
		TRefCountPtr<FRHIUniformBuffer> Held;
		int32 Slot = INDEX_NONE;
		uint64 Revision = 0;
		const auto Capture = [&](const std::array<uint8,3>& Expected, DMaterialInterface* PreviewInstance = nullptr,
			bool bExpectCached = true) {
			FlushRenderingCommands();
			const auto ProxyRef = PreviewInstance
				? PreviewInstance->GetRenderProxy(Scene->GetFeatureLevel(), EMaterialQualityLevel::High)
				: Instance->GetRenderProxy();
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate&) {
				auto Proxy = std::make_unique<FProceduralProxy>(); Proxy->Geometry = Geometry;
				Proxy->Materials = {ProxyRef,ProxyRef};
				ASSERT_TRUE(Proxy->Materials[0]->EvaluateUniformExpressions_RenderThread());
				if (PreviewInstance) EXPECT_EQ(Proxy->Materials[0]->GetMaterialNoFallback(Proxy->Materials[0]->GetFeatureLevel())->GetRenderingThreadShaderMap(), Program);
				ASSERT_TRUE(Proxy->PublishGeometry());
				ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(8001), std::move(Proxy), FMatrix(1.0)));
			});
			FlushRenderingCommands();
			FByteBuffer Pixels;
			FSceneViewStatistics Statistics;
			const auto TargetDesc = FRHITextureCreateDesc::Create2D("CubeMaterialPixel", 96, 96, EPixelFormat::SRGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
			const auto CheckPixel = [&](uint32 X) {
				ASSERT_EQ(Pixels.size(), 96u * 96u * 4u);
				const uint32 Pixel = (48 * 96 + X) * 4;
				for (uint32 C = 0; C < 3; ++C)
				{
					if (Expected[C]) { EXPECT_GT(std::to_integer<int>(Pixels[Pixel+C]), 100) << C; }
					else { EXPECT_LT(std::to_integer<int>(Pixels[Pixel+C]), 20) << C; }
				}
			};
			const auto Read = [&](FRHICommandListImmediate& Commands, FRHITexture* Target) {
				ReadGeometryTexture(Commands, Target, Pixels);
			};
			ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View, TargetDesc, {}, Read, {.Statistics = &Statistics}),
				ERenderViewResult::Success);
			EXPECT_EQ(Statistics.StaticMesh.DrawCalls, 2u);
			CheckPixel(26);
			EXPECT_EQ(Material->GetGameThreadShaderMap(), Program);
			if (PreviewInstance) return;

			Pixels.clear();
			static uint64 Hits, Misses;
			Hits = Misses = 0;
			const auto Result = RenderPreparedGeometryView(Renderer, *Persistent, View, TargetDesc, [] {
				SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) {
					Hits = Value.StaticMesh.PersistentCommandHits;
					Misses = Value.StaticMesh.PersistentCommandMisses;
				});
			}, Read);
			EnqueueRenderCommand("InspectCubeMaterialCommand", [&](FRHICommandListImmediate&) {
				SetViewRenderTelemetrySink(nullptr);
				const auto* Storage = Persistent->FindCachedMeshDrawCommands();
				ASSERT_TRUE(Storage);
				ASSERT_EQ(Persistent->GetPrimitiveSceneInfos().size(), 1u);
				const auto* Owner = Persistent->GetPrimitiveSceneInfos().front();
				ASSERT_TRUE(Owner->GetStaticMeshes());
				const auto Info = Storage->SelectStaticCommand(*Owner, *Owner->GetStaticMeshes(), 0,
					EMeshPipelinePass::Forward).Source;
				if (!bExpectCached)
				{
					EXPECT_EQ(Info.CommandIndex, INDEX_NONE);
					EXPECT_EQ(Storage->Num(), 0u);
					return;
				}
				const auto* Draw = Storage->GetCommand(Info);
				ASSERT_TRUE(Draw);
				const auto& Data = InstanceProxy->GetUniformExpressionCache();
				ASSERT_TRUE(Data.UniformBuffer);
				auto* Uniform = Data.UniformBuffer->GetRHI();
				ASSERT_TRUE(Uniform);
				if (!Held)
				{
					Held = Uniform;
					Slot = Info.CommandIndex;
					Revision = Owner->GetStaticMeshCommandRevision();
				}
				EXPECT_EQ(Held.GetReference(), Uniform);
				EXPECT_EQ(Slot, Info.CommandIndex);
				EXPECT_EQ(Revision, Owner->GetStaticMeshCommandRevision());
				EXPECT_TRUE(std::ranges::any_of(Draw->FragmentBindings.Parameters, [&](const auto& Parameter) {
					return Parameter.Resource == Uniform && Parameter.ResourceIndex != INDEX_NONE_U32;
				}));
			});
			FlushRenderingCommands();
			ASSERT_EQ(Result, ERenderViewResult::Success);
			if (bExpectCached) { EXPECT_GT(Hits, 0u); }
			else
			{
				EXPECT_EQ(Hits, 0u);
				EXPECT_GT(Misses, 0u);
			}
			CheckPixel(48);
		};
		TStrongObjectPtr<DMaterialInstanceConstant> PreviewInstance(NewObject<DMaterialInstanceConstant>());
		ASSERT_TRUE(PreviewInstance->SetParentEditorOnly(Material.Get()));
		ASSERT_TRUE(PreviewInstance->SetTextureParameterValue("Cube", Cubes[1].Get()));
		const auto Low = PreviewInstance->RequestPreviewProgramCompile(EMaterialQualityLevel::Low, Scene->GetFeatureLevel());
		ASSERT_TRUE(Low);
		ASSERT_EQ(Low->GetCompileStatus().State, EMaterialCompileState::Running);
		Low->CancelCompilation();
		ASSERT_EQ(Low->GetCompileStatus().State, EMaterialCompileState::Canceled);
		ASSERT_EQ(PreviewInstance->GetMaterialResource(), Material->GetMaterialResource());
		ASSERT_NO_FATAL_FAILURE(Capture(FaceColors[5], PreviewInstance.Get()));

		for (uint32 Face = 0; Face < 6; ++Face)
			for (uint32 Level = 0; Level < 2; ++Level)
			{
				SCOPED_TRACE(std::format("face {} mip {}", Face, Level));
				ASSERT_TRUE(Instance->SetParameterValueByInfo({.Name = Direction->Metadata.Name}, FMaterialParameterValue::MakeVector4(Directions[Face])));
				ASSERT_TRUE(Instance->SetScalarParameterValue("Mip", float(Level)));
				auto Expected = FaceColors[Face]; if (Level) for (auto& C : Expected) C = 255-C;
				Capture(Expected);
			}
		ASSERT_TRUE(Instance->SetTextureParameterValue("Cube",Cubes[1].Get()));
		Capture(FaceColors[5]); // Replacing the resource inverts mip 1 again.
		ASSERT_TRUE(Instance->SetTextureParameterValue("Cube",Cubes[2].Get()));
		ASSERT_TRUE(Instance->SetScalarParameterValue("Mip", 0.f));
		// Independent cube projection inverse: sc/tc identify texel centers at
		// (u,v)=(.25/.75,.25/.75). Uniform face colors cannot detect these flips.
		for (uint32 Face = 0; Face < 6; ++Face)
		for (uint32 Corner = 0; Corner < 4; ++Corner)
		{
			SCOPED_TRACE(std::format("face {} corner {}", Face, Corner));
			const double S = (Corner & 1) ? .5 : -.5;
			const double T = (Corner & 2) ? .5 : -.5;
			const std::array<FVector4,6> CornerDirections{
				FVector4(1,-T,-S,0), FVector4(-1,-T,S,0),
				FVector4(S,1,T,0), FVector4(S,-1,-T,0),
				FVector4(S,-T,1,0), FVector4(-S,-T,-1,0)};
			ASSERT_TRUE(Instance->SetParameterValueByInfo({.Name = Direction->Metadata.Name},
				FMaterialParameterValue::MakeVector4(CornerDirections[Face])));
			Capture(FaceColors[Corner]);
		}
		ASSERT_FALSE(Instance->SetTextureParameterValue("Cube", NewObject<DTexture2D>()));
		ASSERT_TRUE(Instance->SetTextureParameterValue("Cube", nullptr));
		Capture({255,255,255});

		// Evict after readback without invalidating the primitive. A view miss must
		// draw this frame and leave the next scene update idle.
		EnqueueRenderCommand("EvictVisibleStaticCommands", [&](FRHICommandListImmediate&) {
			Persistent->GetPrimitiveSceneInfos().front()->RemoveCachedMeshDrawCommands();
		});
		ASSERT_NO_FATAL_FAILURE(Capture({255,255,255}, nullptr, false));
		ASSERT_NO_FATAL_FAILURE(Capture({255,255,255}, nullptr, false));
		EnqueueRenderCommand("InvalidateVisibleStaticCommands", [&](FRHICommandListImmediate&) {
			EXPECT_TRUE(Persistent->UpdateStaticMeshes().empty());
			Persistent->GetPrimitiveSceneInfos().front()->BeginDeferredUpdateStaticMeshes();
		});
		Held = nullptr;
		ASSERT_NO_FATAL_FAILURE(Capture({255,255,255}));

		FResolvedMaterialParameter Resolved; ASSERT_TRUE(Instance->ResolveParameterValueByInfo({.Name = Sample->Metadata.Name}, Resolved));
		Resolved.Value.GetTexture().TextureFallback = EMaterialTextureFallback::Black;
		ASSERT_TRUE(Instance->SetParameterValueByInfo({.Name = Sample->Metadata.Name},Resolved.Value));
		Capture({0,0,0});
		Resolved.Value.GetTexture().TextureFallback = EMaterialTextureFallback::FlatRGNormal;
		EXPECT_FALSE(Instance->SetParameterValueByInfo({.Name = Sample->Metadata.Name},Resolved.Value));
		Scene.Reset(); FlushRenderingCommands();
		for (auto& Cube : Cubes) Cube->ReleaseResource();
		FlushRenderingCommands();
	}
	CollectGarbage(EObjectFlags::Standalone); FlushRenderingCommands();
}

TEST(FStaticMeshRenderPreparationVulkanTests, ExplicitTextureLODVertexDisplacementMatchesNumericalDepth)
{
	using namespace Durin;
	using namespace Durin::Tests;
	GGameThreadId = FPlatformLTS::GetCurrentThreadId(); GIsGameThreadIdInitialized = true;
	InitializeDObjectSystem();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(InitializeAssetRuntime());
	ASSERT_TRUE(RefreshTestAssetRegistry());
	Durin::Testing::InitializeTestRHI(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("TextureLODVertexContract"); Lifecycle.Start(Renderer);
	FGeometryRendererCleanup Cleanup(Lifecycle);
	{
		// The identity view/projection maps world z directly to device depth.
		// Mip 0 supplies (0,0,1), mip 1 supplies zero, independently of UV/face.
		const auto MakePlatform = [] {
			auto Platform = std::make_unique<FTexturePlatformData>();
			Platform->PixelFormat = EPixelFormat::RGBA8_UNORM;
			for (uint32 Mip = 0; Mip < 2; ++Mip)
			{
				const uint32 Size = 2u >> Mip;
				FByteBuffer Pixels(Size * Size * 4);
				for (uint32 Pixel = 0; Pixel < Size * Size; ++Pixel)
				{
					Pixels[Pixel*4+2] = std::byte(Mip ? 0 : 255);
					Pixels[Pixel*4+3] = std::byte{255};
				}
				Platform->Mips.push_back({FSharedByteBuffer::Take(std::move(Pixels)), Size, Size, Size*4});
			}
			return Platform;
		};
		TStrongObjectPtr<DTexture2D> Texture(NewObject<DTexture2D>());
		Texture->SetPlatformData(MakePlatform()); Texture->UpdateResource();
		TStrongObjectPtr<DTextureCube> Cube(NewObject<DTextureCube>());
		auto CubePlatform = std::make_unique<FTextureCubePlatformData>();
		CubePlatform->PixelFormat = EPixelFormat::RGBA8_UNORM;
		for (auto& Face : CubePlatform->Faces) Face = std::move(*MakePlatform());
		ASSERT_TRUE(CubePlatform->IsValid());
		Cube->SetPlatformData(std::move(CubePlatform)); Cube->UpdateResource();
		FlushRenderingCommands();
		for (const bool bCube : {false, true})
		{
			SCOPED_TRACE(bCube ? "Cube" : "Texture2D");
			TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
			Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
			TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Sample2D(NewObject<DMaterialExpressionTextureSampleParameter2D>());
			TStrongObjectPtr<DMaterialExpressionTextureSampleParameterCube> SampleCube(NewObject<DMaterialExpressionTextureSampleParameterCube>());
			DMaterialExpressionTextureParameter* Sample = bCube
				? static_cast<DMaterialExpressionTextureParameter*>(SampleCube.Get()) : Sample2D.Get();
			Sample->Id = FGuid::NewGuid(); Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "Displacement"};
			Sample->DefaultValue = (bCube ? FMaterialParameterValue::MakeTextureCube(Cube.Get())
				: FMaterialParameterValue::MakeTexture(Texture.Get())).GetTexture();
			Sample->DefaultValue.SamplerState.MinFilter = EMaterialSamplerMinFilter::NearestMipmapNearest;
			Sample->DefaultValue.SamplerState.MagFilter = EMaterialSamplerMagFilter::Nearest;
			TStrongObjectPtr<DMaterialExpressionScalarParameter> Mip(NewObject<DMaterialExpressionScalarParameter>());
			Mip->Id = FGuid::NewGuid(); Mip->Metadata = {.Id = FGuid::NewGuid(), .Name = "Mip"};
			Sample2D->ReadMode = SampleCube->ReadMode = EMaterialTextureReadMode::Level;
			if (bCube) SampleCube->MipValue = {Mip.Get()};
			else Sample2D->MipValue = {Mip.Get()};
			TStrongObjectPtr<DMaterialExpressionTime> Time(NewObject<DMaterialExpressionTime>());
			Time->Id = FGuid::NewGuid();
			TStrongObjectPtr<DMaterialExpressionMultiply> Animated(NewObject<DMaterialExpressionMultiply>());
			Animated->Id = FGuid::NewGuid();
			Animated->A = {Sample,1}; Animated->B = {Time.Get()};
			TStrongObjectPtr<DMaterialExpressionMultiply> Offset(NewObject<DMaterialExpressionMultiply>());
			Offset->Id = FGuid::NewGuid();
			Offset->A = {Animated.Get()}; Offset->ConstB = .25f;
			FMaterialRootInputs Outputs;
			Outputs.Get(EMaterialProperty::MP_WorldPositionOffset) = {Offset.Get()};
			FMaterialStaticProperties Properties; Properties.bTwoSided = true;
			ASSERT_TRUE(Material->SetStaticProperties(Properties));
			ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*,5>{Sample,Mip.Get(),Time.Get(),Animated.Get(),Offset.Get()}, Outputs));
			ASSERT_TRUE(RequestMaterialRecompile(*Material));
			FinishTestAssetCompilation(*Material);
			for (const auto& Diagnostic : Material->GetMaterialCompileDiagnostics()) ADD_FAILURE() << Diagnostic.Message;
			ASSERT_TRUE(Material->GetGameThreadShaderMap());
			const auto Program = Material->GetGameThreadShaderMap();
			TStrongObjectPtr<DMaterialInstance> Instance(DMaterialInstanceDynamic::Create(Material.Get()));
			ASSERT_TRUE(Instance);
			FSceneTestOwner Scene;
			FProceduralGeometry Geometry;
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
				Geometry = FProceduralGeometry::Create(Commands,1,false);
			});
			FlushRenderingCommands();
			for (const uint32 Level : {0u,1u})
			for (const double T : {0.,1.})
			{
				SCOPED_TRACE(std::format("mip {} time {}", Level, T));
				ASSERT_TRUE(Instance->SetScalarParameterValue("Mip", float(Level)));
				FlushRenderingCommands();
				const auto ProxyRef = Instance->GetRenderProxy();
				EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate&) {
					auto Proxy = std::make_unique<FProceduralProxy>(); Proxy->Geometry = Geometry;
					Proxy->Materials = {ProxyRef,ProxyRef};
					ASSERT_TRUE(Proxy->Materials[0]->EvaluateUniformExpressions_RenderThread());
					EXPECT_EQ(Proxy->Materials[0]->GetMaterialNoFallback(Proxy->Materials[0]->GetFeatureLevel())->GetRenderingThreadShaderMap(),Program);
					ASSERT_TRUE(Proxy->PublishGeometry());
					ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene,FPrimitiveComponentId(8002),std::move(Proxy),FMatrix(1.0)));
				});
				FlushRenderingCommands();
				FSceneViewInitOptions View; View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = 96;
				View.Settings.Mode.RenderMode = ERenderMode::Lit;
				View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
				View.MaterialTimeSeconds = T;
				FByteBuffer Depth;
				Durin::Tests::FPassCapture Reads;
				Reads.PostRenderBasePass = [&Depth](FRDGBuilder& Graph, const FGBufferGraphOutput& Output) {
					AddDepthReadbackPass(Graph, Output.Depth, Depth);
				};
				const auto Result = RenderPreparedGeometryView(Renderer,*Scene,View,
					FRHITextureCreateDesc::Create2D("VertexTextureDepth",96,96,EPixelFormat::SRGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable|ETextureCreateFlags::ShaderResource|ETextureCreateFlags::SourceCopy), {}, {}, {.Readbacks = &Reads});
				ASSERT_EQ(Result,ERenderViewResult::Success);
				ASSERT_EQ(Depth.size(),96u*96u*sizeof(float));
				if (const auto* Directory = std::getenv("DURIN_MATERIAL_STAGE3_EVIDENCE_DIR"))
					ASSERT_TRUE(FFileHelper::SaveArrayToFile(Depth, std::filesystem::path(Directory)
						/ std::format("vertex-lod-{}-mip{}-t{}.r32", bCube ? "cube" : "2d", Level, uint32(T))));
				const float Expected = .5f + (Level == 0 ? .25f * float(T) : 0.f);
				// Interior samples of both indexed and non-indexed triangles.
				for (const uint32 X : {24u,26u,68u,70u})
				{
					float Z; std::memcpy(&Z,Depth.data()+(48*96+X)*sizeof(float),sizeof(Z));
					EXPECT_NEAR(Z,Expected,1e-4f) << "pixel " << X;
				}
				EXPECT_EQ(Material->GetGameThreadShaderMap(),Program);
			}
			Scene.Reset(); FlushRenderingCommands();
		}
		Texture->ReleaseResource(); Cube->ReleaseResource(); FlushRenderingCommands();
	}
	CollectGarbage(EObjectFlags::Standalone); FlushRenderingCommands();
}

TEST(FStaticMeshRenderPreparationVulkanTests, DefaultLitSpecularMatchesForwardDeferredDirectAndEnvironmentReferences)
{
    using namespace Durin;
    using namespace Durin::Tests;
    GGameThreadId = FPlatformLTS::GetCurrentThreadId(); GIsGameThreadIdInitialized = true;
    InitializeDObjectSystem();
    ASSERT_TRUE(FMountPaths::InitDefaultMountPoints()); ASSERT_TRUE(InitializeAssetRuntime()); ASSERT_TRUE(RefreshTestAssetRegistry());
    Durin::Testing::InitializeTestRHI(GetVulkanEngineTestInitializationContext()); ASSERT_NE(GDynamicRHI,nullptr); InitRenderingThread();
    FRendererModule Renderer; FModuleTestHarness Lifecycle("DefaultLitSpecular"); Lifecycle.Start(Renderer);
    FGeometryRendererCleanup Cleanup(Lifecycle);
    {
        std::array<TStrongObjectPtr<DMaterial>,3> Materials;
        for (uint32 Variant=0; Variant<Materials.size(); ++Variant)
        {
            auto& Material=Materials[Variant]; Material=TStrongObjectPtr<DMaterial>(NewObject<DMaterial>());
            Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
            FMaterialStaticProperties Properties; Properties.bTwoSided=true;
            if (Variant==1) Properties.BlendMode=EMaterialBlendMode::Translucent; // Solid forward draw with alpha one.
            ASSERT_TRUE(Material->SetStaticProperties(Properties));
            FMaterialRootInputs Root; Root.Get(EMaterialProperty::MP_BaseColor).SetConstant({.2f,.4f,.6f});
            Root.Get(EMaterialProperty::MP_Roughness).SetConstant({.6f});
            std::vector<DMaterialExpression*> Expressions;
            TStrongObjectPtr<DMaterialExpressionScalarParameter> Specular(NewObject<DMaterialExpressionScalarParameter>());
            TStrongObjectPtr<DMaterialExpressionScalarParameter> Metallic(NewObject<DMaterialExpressionScalarParameter>());
            if (Variant!=2)
            {
                Specular->Id=FGuid::NewGuid(); Specular->Metadata={.Id=FGuid::NewGuid(),.Name="Specular"}; Specular->DefaultValue=.5f;
                Metallic->Id=FGuid::NewGuid(); Metallic->Metadata={.Id=FGuid::NewGuid(),.Name="Metallic"};
                Root.Get(EMaterialProperty::MP_Specular)={Specular.Get()}; Root.Get(EMaterialProperty::MP_Metallic)={Metallic.Get()};
                Expressions={Specular.Get(),Metallic.Get()};
            }
            ASSERT_TRUE(Material->SetMaterialExpressions(Expressions,Root)); ASSERT_TRUE(RequestMaterialRecompile(*Material));
            FinishTestAssetCompilation(*Material);
            for (const auto& Diagnostic:Material->GetMaterialCompileDiagnostics()) ADD_FAILURE()<<Diagnostic.Message;
            ASSERT_TRUE(Material->GetGameThreadShaderMap());
            EXPECT_EQ(Durin::GenerateMaterialProgramSlang(*Material->GetGameThreadShaderMap()).Source.find("#define DURIN_MATERIAL_AUTHORED_SPECULAR 1")!=std::string::npos,Variant!=2);
        }
        std::array<TStrongObjectPtr<DMaterialInstance>,2> Instances{
            TStrongObjectPtr<DMaterialInstance>(DMaterialInstanceDynamic::Create(Materials[0].Get())),
            TStrongObjectPtr<DMaterialInstance>(DMaterialInstanceDynamic::Create(Materials[1].Get()))};
        FSceneTestOwner Scene;
        TStrongObjectPtr<DWorld> World(NewObject<DWorld>(Durin::GetTransientPackage(),"SpecularWorld"));
        World->InitWorld(); World->SetRenderScene(&*Scene);
        struct FWorldCleanup { DWorld* World; ~FWorldCleanup() { World->DeactivatePersistentLevel(); World->SetRenderScene(nullptr); World->CleanupWorld(); } } WorldCleanup{World.Get()};
        ASSERT_TRUE(World->ActivatePersistentLevel());
        auto* SkyLight=World->SpawnActor<ASkyLightActor>("SpecularSky")->GetSkyLightComponent();
        SkyLight->SetEnabled(false); SkyLight->SetRefreshPolicy(false,60.f);
        TStrongObjectPtr<DTextureCube> Sky(NewObject<DTextureCube>());
        auto SkyData=std::make_unique<FTextureCubePlatformData>(); SkyData->PixelFormat=EPixelFormat::RGBA32_FLOAT;
        for(auto& Face:SkyData->Faces)
        {
            Face.PixelFormat=SkyData->PixelFormat;
            const std::array<float,4> Color{.25f,.25f,.25f,1.f};
            FByteBuffer Bytes(sizeof(Color)); std::memcpy(Bytes.data(),Color.data(),sizeof(Color));
            Face.Mips.push_back({FSharedByteBuffer::Take(std::move(Bytes)),1,1,16});
        }
        Sky->SetPlatformData(std::move(SkyData)); Sky->UpdateResource(); FlushRenderingCommands();
        SkyLight->SetSource(ESkyLightSourceMode::SpecifiedCube,Sky.Get());
        FProceduralGeometry Geometry;
        EnqueueRenderCommand("SpecularGeometry",[&](FRHICommandListImmediate& C) { Geometry=FProceduralGeometry::Create(C,1,false); }); FlushRenderingCommands();
        FSceneViewInitOptions View; View.UnconstrainedViewRect.Width=View.UnconstrainedViewRect.Height=96; View.ViewLocation={0,0,2};
        View.Settings.Mode.RenderMode=ERenderMode::Lit; View.Settings.Mode.bEnableSpecularAA=false;
        View.Settings.Mode.VisibilityMode=EViewVisibilityMode::FrustumCullingDisabled;
        View.Settings.AmbientOcclusion.bEnabled=false;
        struct FObservation { FByteBuffer HDR,Surface; FViewRenderTelemetry Telemetry; };
        const auto Render=[&](FMaterialRenderProxyRef Left,FMaterialRenderProxyRef Right,FObservation& Observation) {
            FlushRenderingCommands();
            EnqueueRenderCommand("SpecularProxy",[&](FRHICommandListImmediate&) {
                auto Proxy=std::make_unique<FProceduralProxy>(); Proxy->Geometry=Geometry;
                Proxy->Materials={Left,Right};
                ASSERT_TRUE(Proxy->PublishGeometry());
                ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene,FPrimitiveComponentId(8010),std::move(Proxy),FMatrix(1.0)));
            }); FlushRenderingCommands();
            Durin::Tests::FPassCapture Reads;
            Reads.PostRenderBasePass = [&Observation](FRDGBuilder& Graph, const FGBufferGraphOutput& Output) {
                AddEnqueueCopyPass(Graph, RDG_EVENT_NAME("Test.ReadSurface"),
                    {Output.Textures->Colors[2], {ERHITextureAspect::Color, 0, 1, 0, 1}},
                    [&Observation](FRHICommandListImmediate& Commands, FRHITexture* Surface, FRHITextureSubresourceRange) {
                        Durin::Tests::ReadCopySourcePixels(Commands, Surface, Observation.Surface);
                    });
            };
            Reads.PreDisplay = [&Observation](auto& Graph, const auto& Inputs) {
                return AddPreDisplayReadbackPass(Graph, Inputs, &Observation.HDR);
            };
            static FObservation* Sink=nullptr;
            const auto Result=RenderPreparedGeometryView(Renderer,*Scene,View,
                FRHITextureCreateDesc::Create2D("SpecularOutput",96,96,EPixelFormat::SRGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable|ETextureCreateFlags::ShaderResource|ETextureCreateFlags::SourceCopy),
                [&] {
                    Sink=&Observation;
                    SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& T) { Sink->Telemetry=T; });
                }, {}, {.Readbacks = &Reads, .bCaptureFirstReadyFrame = true});
            Sink=nullptr; EXPECT_EQ(Result,ERenderViewResult::Success);
            ASSERT_EQ(Observation.HDR.size(),96u*96u*8u);
        };
        const auto Half=[](const FByteBuffer& Bytes,size_t Index) {
            uint16 Bits; std::memcpy(&Bits,Bytes.data()+Index*2,2); return glm::unpackHalf2x16(uint32(Bits)).x;
        };
        FDirectionalLightSceneData Sun; Sun.Direction={0,0,-1}; Sun.Intensity=1; Sun.bCastShadows=false;
        auto* SunToken=PublishLightForTest<FDirectionalLightSceneProxy>(*Scene,FLightComponentId(8011),Sun); ASSERT_NE(SunToken,nullptr);
        FlushRenderingCommands();
        FObservation DefaultOnly; Render(Materials[2]->GetRenderProxy(),Materials[2]->GetRenderProxy(),DefaultOnly);
        ASSERT_EQ(DefaultOnly.HDR.size(),96u*96u*8u);
		EXPECT_EQ(DefaultOnly.Telemetry.GBuffer.GBufferAttachmentBytes, 96u * 96u * 12u);
		FObservation Mixed; Render(Materials[2]->GetRenderProxy(),Instances[0]->GetRenderProxy(),Mixed);
        ASSERT_EQ(Mixed.HDR.size(),96u*96u*8u);
		EXPECT_EQ(Mixed.Telemetry.GBuffer.GBufferAttachmentBytes, 96u * 96u * 12u);
		for (uint32 Y=0;Y<96;++Y) for(uint32 X=0;X<48;++X) for(uint32 C=0;C<4;++C)
            EXPECT_EQ(Half(DefaultOnly.HDR,(Y*96+X)*4+C),Half(Mixed.HDR,(Y*96+X)*4+C));
        std::string Numerical="environment,metallic,specular,path,channel,expected,actual,error\n";
        if(const auto* Directory=std::getenv("DURIN_MATERIAL_SPECULAR_EVIDENCE_DIR")) {
            ASSERT_TRUE(FFileHelper::SaveArrayToFile(DefaultOnly.HDR,std::filesystem::path(Directory)/"default-only.rgba16f"));
            ASSERT_TRUE(FFileHelper::SaveArrayToFile(Mixed.HDR,std::filesystem::path(Directory)/"mixed.rgba16f"));
        }
        for (const bool Environment : {false,true})
        {
            if(Environment)
            {
                ASSERT_TRUE(FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene,SunToken)); SkyLight->SetEnabled(true); FlushRenderingCommands();
                const auto Deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30); bool Ready=false;
                do { FObservation Warm; Render(Materials[2]->GetRenderProxy(),Materials[2]->GetRenderProxy(),Warm);
                    EnqueueRenderCommand("SpecularSkyReady",[&](FRHICommandListImmediate&) { Ready=bool(Scene->SkyLighting->Published); }); FlushRenderingCommands();
                } while(!Ready && std::chrono::steady_clock::now()<Deadline);
                ASSERT_TRUE(Ready);
            }
            FByteBuffer Lut,Irradiance,Prefiltered; uint32 LutWidth=0,LutHeight=0;
            if(Environment) { EnqueueRenderCommand("SpecularEnvironmentReference",[&](FRHICommandListImmediate& C) {
                const auto& G=*Scene->SkyLighting->Published; LutWidth=G.BrdfLut->GetSizeX(); LutHeight=G.BrdfLut->GetSizeY();
                ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(C,G.BrdfLut,0,0,Lut));
                ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(C,G.Irradiance,0,4,Irradiance));
                ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(C,G.Prefiltered,0,4,Prefiltered));
            }); FlushRenderingCommands(); }
            for(const float Metal:{0.f,1.f}) for(const float Spec:{-1.f,0.f,.25f,.5f,1.f,2.f})
            {
                SCOPED_TRACE(std::format("environment {} metallic {} specular {}",Environment,Metal,Spec));
                std::array<FObservation,2> Observations;
                for(uint32 Path=0;Path<2;++Path)
                {
                    ASSERT_TRUE(Instances[Path]->SetScalarParameterValue("Specular",Spec)); ASSERT_TRUE(Instances[Path]->SetScalarParameterValue("Metallic",Metal));
                    Render(Instances[Path]->GetRenderProxy(),Instances[Path]->GetRenderProxy(),Observations[Path]);
                    ASSERT_EQ(Observations[Path].HDR.size(),96u*96u*8u);
                    const auto Proxy=Instances[Path]->GetRenderProxy(); const auto Accepted=Materials[Path]->GetGameThreadShaderMap();
                    EnqueueRenderCommand("SpecularProgramReuse",[&](FRHICommandListImmediate&) { EXPECT_EQ(Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel())->GetRenderingThreadShaderMap(),Accepted); }); FlushRenderingCommands();
                    if(Path==0) {
                        ASSERT_EQ(Observations[Path].Surface.size(),96u*96u*4u);
                        const float Encoded=float(std::to_integer<uint8>(Observations[Path].Surface[(48*96+26)*4+1]))/255.f;
                        EXPECT_LE(std::abs(Encoded-std::clamp(Spec,0.f,1.f)),1.f/510.f+1e-7f);
                        EXPECT_LE(.08f*std::abs(Encoded-std::clamp(Spec,0.f,1.f)),.08f/510.f+1e-8f);
                    }
                    const FVector3f Position{(26.5f/48.f)-1.f,1.f-(48.5f/48.f),.5f};
                    const FVector3f ToView=Math::Normalize(FVector3f(0,0,2)-Position);
                    FVector3f Expected;
                    if(!Environment) {
                        FPBRDirectLightingInput Input; Input.BaseColor={.2f,.4f,.6f}; Input.Metallic=Metal; Input.Specular=Spec; Input.Roughness=.6f; Input.ToView=ToView;
                        Expected=EvaluatePBRDirectLighting(Input);
                    } else {
                        FPBREnvironmentLightingInput Input; Input.BaseColor={.2f,.4f,.6f}; Input.Metallic=Metal; Input.Specular=Spec; Input.Roughness=.6f; Input.NoV=ToView.z;
                        for(uint32 C=0;C<3;++C) { Input.Irradiance[C]=Half(Irradiance,C); Input.PrefilteredRadiance[C]=Half(Prefiltered,C); }
                        const float X=std::clamp(Input.NoV*LutWidth-.5f,0.f,float(LutWidth-1)); const float Y=std::clamp(.6f*LutHeight-.5f,0.f,float(LutHeight-1));
                        const uint32 X0=uint32(X),Y0=uint32(Y),X1=std::min(X0+1,LutWidth-1),Y1=std::min(Y0+1,LutHeight-1);
                        for(uint32 C=0;C<2;++C) { const auto Texel=[&](uint32 A,uint32 B) { return Half(Lut,(B*LutWidth+A)*4+C); };
                            Input.BrdfLut[C]=std::lerp(std::lerp(Texel(X0,Y0),Texel(X1,Y0),X-X0),std::lerp(Texel(X0,Y1),Texel(X1,Y1),X-X0),Y-Y0); }
                        Expected=EvaluatePBREnvironmentLighting(Input);
                    }
                    for(uint32 C=0;C<3;++C) {
                        const float Actual=Half(Observations[Path].HDR,(48*96+26)*4+C);
                        Numerical+=std::format("{},{},{},{},{},{},{},{}\n",Environment,Metal,Spec,Path,C,Expected[C],Actual,std::abs(Actual-Expected[C]));
                        EXPECT_NEAR(Actual,Expected[C],std::max(.005f,.01f*std::abs(Expected[C]))) << "path "<<Path<<" channel "<<C;
                    }
                    if(const auto* Directory=std::getenv("DURIN_MATERIAL_SPECULAR_EVIDENCE_DIR"))
                        ASSERT_TRUE(FFileHelper::SaveArrayToFile(Observations[Path].HDR,std::filesystem::path(Directory)/std::format("{}-metal{}-spec{}-{}.rgba16f",Environment?"ibl":"direct",uint32(Metal),Spec,Path?"forward":"deferred")));
                }
                for(uint32 C=0;C<3;++C) EXPECT_NEAR(Half(Observations[0].HDR,(48*96+26)*4+C),Half(Observations[1].HDR,(48*96+26)*4+C),.005f);
            }
        }
        if(const auto* Directory=std::getenv("DURIN_MATERIAL_SPECULAR_EVIDENCE_DIR"))
            ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Numerical)),std::filesystem::path(Directory)/"numerical.csv"));
        Sky->ReleaseResource(); FlushRenderingCommands();
    }
    CollectGarbage(EObjectFlags::Standalone); FlushRenderingCommands();
}

TEST(FStaticMeshRenderPreparationVulkanTests, EmissiveSeedsSceneColorOnceAcrossLightingMaskTransparencyDebugAndResize)
{
	using namespace Durin;
	using namespace Durin::Tests;
	GGameThreadId = FPlatformLTS::GetCurrentThreadId();
	GIsGameThreadIdInitialized = true;
	InitializeDObjectSystem();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(InitializeAssetRuntime());
	ASSERT_TRUE(RefreshTestAssetRegistry());
	Durin::Testing::InitializeTestRHI(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("EmissiveSceneColor");
	Lifecycle.Start(Renderer);
	FGeometryRendererCleanup Cleanup(Lifecycle);
	{
		std::array<TStrongObjectPtr<DMaterial>, 4> Materials;
		std::array<TStrongObjectPtr<DMaterialInstance>, 4> Instances;
		for (uint32 V = 0; V < 4; ++V)
		{
			Materials[V] = TStrongObjectPtr<DMaterial>(NewObject<DMaterial>());
			auto& M = *Materials[V];
			M.SetEditCompileMode(EMaterialEditCompileMode::Manual);
			FMaterialStaticProperties Properties;
			Properties.bTwoSided = true;
			if (V == 1) Properties.BlendMode = EMaterialBlendMode::Masked;
			if (V >= 2) Properties.ShadingModel = EMaterialShadingModel::Unlit;
			if (V == 3) Properties.BlendMode = EMaterialBlendMode::Translucent;
			ASSERT_TRUE(M.SetStaticProperties(Properties));
			TStrongObjectPtr<DMaterialExpressionVector4Parameter> Emission(NewObject<DMaterialExpressionVector4Parameter>());
			Emission->Id = FGuid::NewGuid();
			Emission->Metadata = {.Id = FGuid::NewGuid(), .Name = "Emission"};
			TStrongObjectPtr<DMaterialExpressionComponentMask> ColorChannels(NewObject<DMaterialExpressionComponentMask>());
			ColorChannels->Id = FGuid::NewGuid();
			ColorChannels->Input = {Emission.Get()};
			ColorChannels->SetChannels({true, true, true, false});
			TStrongObjectPtr<DMaterialExpressionScalarParameter> Mask(NewObject<DMaterialExpressionScalarParameter>());
			Mask->Id = FGuid::NewGuid();
			Mask->Metadata = {.Id = FGuid::NewGuid(), .Name = "Mask"};
			Mask->DefaultValue = 1;
			FMaterialRootInputs Root;
			Root.Get(EMaterialProperty::MP_BaseColor).SetConstant({.2f, .4f, .6f});
			Root.Get(EMaterialProperty::MP_EmissiveColor) = {ColorChannels.Get()};
			Root.Get(EMaterialProperty::MP_Roughness).SetConstant({.6f});
			if (V == 1) Root.Get(EMaterialProperty::MP_OpacityMask) = {Mask.Get()};
			if (V == 3) Root.Get(EMaterialProperty::MP_Opacity).SetConstant({.25f});
			ASSERT_TRUE(M.SetMaterialExpressions(std::array<DMaterialExpression*, 3>{Emission.Get(), ColorChannels.Get(), Mask.Get()}, Root));
			ASSERT_TRUE(RequestMaterialRecompile(M));
			FinishTestAssetCompilation(M);
			ASSERT_TRUE(M.GetGameThreadShaderMap());
			Instances[V] = TStrongObjectPtr<DMaterialInstance>(DMaterialInstanceDynamic::Create(&M));
			ASSERT_TRUE(Instances[V]);
		}
		FSceneTestOwner Scene;
		FProceduralGeometry Geometry;
		EnqueueRenderCommand("EmissiveGeometry", [&](FRHICommandListImmediate& C) { Geometry = FProceduralGeometry::Create(C, 1, false); });
		FlushRenderingCommands();
		const FVector4 Emission(2.3, .37, 7.125, 1);
		const FVector4 Overlay(1.25, 3.5, .125, 1);
		const auto SetEmission = [&](uint32 V, const FVector4& Value) { EXPECT_TRUE(Instances[V]->SetParameterValueByInfo({.Name = "Emission"}, FMaterialParameterValue::MakeVector4(Value))); };
		const auto Publish = [&](uint32 V, bool bOverlay = false) {
			FlushRenderingCommands();
			const auto Proxy = Instances[V]->GetRenderProxy();
			const auto Top = Instances[3]->GetRenderProxy();
			EnqueueRenderCommand("EmissivePublish", [&](FRHICommandListImmediate&) {
				auto P = std::make_unique<FProceduralProxy>();
				P->Geometry = Geometry;
				P->Materials = {Proxy, Proxy};
				ASSERT_TRUE(P->PublishGeometry());
				ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(8020), std::move(P), FMatrix(1.0)));
				FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(8021));
				if (bOverlay)
				{
					auto P = std::make_unique<FProceduralProxy>();
					P->Geometry = Geometry;
					P->Materials = {Top, Top};
					ASSERT_TRUE(P->PublishGeometry());
					FMatrix Transform(1.0);
					Transform[3][2] = -.25;
					ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(8021), std::move(P), Transform));
				}
			});
			FlushRenderingCommands();
		};
		struct FCapture
		{
			FByteBuffer HDR, Input, Seed;
			FRDGCapture Graph;
			FViewRenderTelemetry Telemetry;
		};
		const auto Half = [](const FByteBuffer& Bytes, size_t Index) { uint16 B; std::memcpy(&B,Bytes.data()+Index*2,2); return glm::unpackHalf2x16(uint32(B)).x; };
		const auto Render = [&](uint32 Extent, float EV, bool bDebug, FCapture& Out, EGBufferDebugMode DebugMode = EGBufferDebugMode::Emissive) {
			FSceneViewInitOptions View;
			View.UnconstrainedViewRect.X = 8;
			View.UnconstrainedViewRect.Y = 4;
			View.UnconstrainedViewRect.Width = Extent - 16;
			View.UnconstrainedViewRect.Height = Extent - 8;
			View.ViewLocation = {0, 0, 2};
			View.ClearColor = {.07f, .11f, .13f, .3f};
			View.Settings.Mode.RenderMode = ERenderMode::Lit;
			View.Settings.Mode.bEnableSpecularAA = false;
			View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
			View.Settings.AmbientOcclusion.bEnabled = false;
			View.Settings.PostProcess.ExposureEV = EV;
			FSceneViewRenderOptions Options;
			if (bDebug) Options.GBufferDebugMode = DebugMode;
			Durin::Tests::FPassCapture Reads;
			Reads.PostRenderBasePass = [&Out](FRDGBuilder& Graph, const FGBufferGraphOutput& Output) {
				AddEnqueueCopyPass(Graph, RDG_EVENT_NAME("Test.ReadEmissiveSeed"),
					{Output.BasePassColor, {ERHITextureAspect::Color, 0, 1, 0, 1}},
					[&Out](FRHICommandListImmediate& Commands, FRHITexture* Seed, FRHITextureSubresourceRange) {
						EXPECT_EQ(Seed->GetFormat(), EPixelFormat::RGBA16_FLOAT);
						Durin::Tests::ReadCopySourcePixels(Commands, Seed, Out.Seed);
					});
			};
			static FCapture* Sink = nullptr;
			Reads.PreDisplay = [&Out](auto& Graph, const auto& Inputs) {
				return AddPreDisplayReadbackPass(Graph, Inputs, &Out.HDR, &Out.Input);
			};
			const auto Result = RenderPreparedGeometryView(Renderer, *Scene, View, FRHITextureCreateDesc::Create2D("EmissiveSceneColor", Extent, Extent, EPixelFormat::SRGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy), [&] {
                    Sink=&Out;
				SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& T) { Sink->Telemetry=T; });
			}, {}, {.Options = Options, .Readbacks = &Reads, .OutGraph = &Out.Graph});
			Sink = nullptr;
			EXPECT_EQ(Result, ERenderViewResult::Success);
			ASSERT_EQ(Out.HDR.size(), size_t(Extent) * Extent * 8);
			EXPECT_EQ(std::ranges::find(Out.Graph.Resources, "Scene.GBuffer.Emissive", &FRDGResourceCapture::Name), Out.Graph.Resources.end());
			EXPECT_EQ(std::ranges::count_if(Out.Graph.Resources, [](const auto& R) { return R.Name.starts_with("Scene.GBuffer."); }), 3);
			EXPECT_EQ(Out.Telemetry.GBuffer.GBufferAttachmentBytes, size_t(Extent) * Extent * 12);
			EXPECT_EQ(std::ranges::any_of(Out.Graph.Passes, [](const auto& P) { return P.Name == "View[0]/Scene.BasePassDebug"; }), bDebug);
		};
		std::string Measurements = "extent,variant,ev,channel,expected,actual\n";
		for (const uint32 Extent : {64u, 96u})
		{
			const uint32 X = 8 + uint32(float(Extent - 16) * .275f), Y = Extent / 2;
			const size_t Pixel = (Y * Extent + X) * 4;
			for (const uint32 V : {0u, 1u, 2u})
			{
				SetEmission(V, Emission);
				Publish(V);
				for (const float EV : {-2.f, 0.f, 2.f})
				{
					SCOPED_TRACE(std::format("extent {} variant {} EV {}", Extent, V, EV));
					FCapture Out;
					Render(Extent, EV, false, Out);
					ASSERT_EQ(Out.HDR.size(), size_t(Extent) * Extent * 8);
					for (uint32 C = 0; C < 3; ++C)
					{
						const float Value = Half(Out.HDR, Pixel + C);
						EXPECT_NEAR(Value, float(Emission[C]), .005f);
						Measurements += std::format("{},{},{},{},{},{}\n", Extent, V, EV, C, Emission[C], Value);
					}
					EXPECT_FLOAT_EQ(Half(Out.HDR, Pixel + 3), 1.f);
					EXPECT_NEAR(Half(Out.HDR, 3), .3f, .001f); // Outside the view rectangle stays the clear value.
					if (V < 2)
					{
						ASSERT_EQ(Out.Seed.size(), Out.HDR.size());
						for (uint32 C = 0; C < 4; ++C)
							EXPECT_FLOAT_EQ(Half(Out.HDR, Pixel + C), Half(Out.Seed, Pixel + C));
					}
				}
			}
			SetEmission(0, Emission);
			Publish(0);
			FCapture Debug;
			Render(Extent, 0, true, Debug);
			ASSERT_EQ(Debug.Input.size(), Debug.HDR.size());
			for (uint32 C = 0; C < 3; ++C)
				EXPECT_NEAR(Half(Debug.Input, Pixel + C), float(Emission[C]), .005f);
			FCapture MaterialInputs;
			Render(Extent, 0, true, MaterialInputs, EGBufferDebugMode::MaterialInputs);
			for (uint32 C = 0; C < 3; ++C)
				EXPECT_NEAR(Half(MaterialInputs.Input, Pixel + C), float(Emission[C]) + float(C+1)*.2f, .005f);
			ASSERT_TRUE(Instances[1]->SetScalarParameterValue("Mask", 0));
			Publish(1);
			FCapture Masked;
			Render(Extent, 0, false, Masked);
			const FVector4 Clear(.07, .11, .13, .3);
			for (uint32 C = 0; C < 4; ++C)
				EXPECT_NEAR(Half(Masked.HDR, Pixel + C), float(Clear[C]), .001f);
			ASSERT_TRUE(Instances[1]->SetScalarParameterValue("Mask", 1));
			// The procedural draw has two coincident instances: apply alpha .25 twice.
			SetEmission(3, Overlay);
			Publish(0, true);
			FCapture Transparent;
			Render(Extent, 0, false, Transparent);
			for (uint32 C = 0; C < 3; ++C)
				EXPECT_NEAR(Half(Transparent.HDR, Pixel + C), float(Emission[C] * .5625 + Overlay[C] * .4375), .005f);
			EXPECT_FLOAT_EQ(Half(Transparent.HDR, Pixel + 3), 1.f);
			FDirectionalLightSceneData Sun;
			Sun.Direction = {0, 0, -1};
			Sun.Intensity = 1;
			Sun.bCastShadows = false;
			auto* Light = PublishLightForTest<FDirectionalLightSceneProxy>(*Scene, FLightComponentId(8022), Sun);
			ASSERT_NE(Light, nullptr);
			SetEmission(0, FVector4(0));
			Publish(0);
			FCapture Lit;
			Render(Extent, 0, false, Lit);
			SetEmission(0, Emission);
			Publish(0);
			FCapture Combined;
			Render(Extent, 0, false, Combined);
			EXPECT_GT(Half(Lit.HDR, Pixel), .01f);
			for (uint32 C = 0; C < 3; ++C)
				EXPECT_NEAR(Half(Combined.HDR, Pixel + C), Half(Lit.HDR, Pixel + C) + float(Emission[C]), .01f);
			FCapture LitDebug;
			Render(Extent, 0, true, LitDebug);
			for (uint32 C = 0; C < 3; ++C)
				EXPECT_NEAR(Half(LitDebug.Input, Pixel + C), float(Emission[C]), .005f);
			ASSERT_TRUE(FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene, Light));
			FlushRenderingCommands();
			if (const auto* Directory = std::getenv("DURIN_MATERIAL_EMISSIVE_EVIDENCE_DIR"))
			{
				ASSERT_TRUE(FFileHelper::SaveArrayToFile(Combined.HDR, std::filesystem::path(Directory) / std::format("combined-{}.rgba16f", Extent)));
				ASSERT_TRUE(FFileHelper::SaveArrayToFile(LitDebug.Input, std::filesystem::path(Directory) / std::format("debug-{}.rgba16f", Extent)));
			}
		}
		if (const auto* Directory = std::getenv("DURIN_MATERIAL_EMISSIVE_EVIDENCE_DIR")) ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Measurements)), std::filesystem::path(Directory) / "emissive.csv"));
		Scene.Reset();
		FlushRenderingCommands();
	}
	CollectGarbage(EObjectFlags::Standalone);
	FlushRenderingCommands();
}

TEST(FStaticMeshRenderPreparationVulkanTests, ClearCoatMatchesForwardDeferredDirectAndEnvironmentReferences)
{
	using namespace Durin;
	using namespace Durin::Tests;
	GGameThreadId = FPlatformLTS::GetCurrentThreadId();
	GIsGameThreadIdInitialized = true;
	InitializeDObjectSystem();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(InitializeAssetRuntime());
	ASSERT_TRUE(RefreshTestAssetRegistry());
	Durin::Testing::InitializeTestRHI(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("ClearCoatLayer");
	Lifecycle.Start(Renderer);
	FGeometryRendererCleanup Cleanup(Lifecycle);
	{
		std::array<TStrongObjectPtr<DMaterial>, 3> Materials;
		for (uint32 Variant = 0; Variant < Materials.size(); ++Variant)
		{
			auto& Material = Materials[Variant];
			Material = TStrongObjectPtr<DMaterial>(NewObject<DMaterial>());
			Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
			FMaterialStaticProperties Properties;
			Properties.bTwoSided = true;
			if (Variant != 2) Properties.ShadingModel = EMaterialShadingModel::ClearCoat;
			if (Variant == 1) Properties.BlendMode = EMaterialBlendMode::Masked;
			ASSERT_TRUE(Material->SetStaticProperties(Properties));
			FMaterialRootInputs Root;
			Root.Get(EMaterialProperty::MP_BaseColor).SetConstant({.2f, .4f, .6f});
			Root.Get(EMaterialProperty::MP_Roughness).SetConstant({.6f});
			std::vector<DMaterialExpression*> Expressions;
			TStrongObjectPtr<DMaterialExpressionScalarParameter> Specular(NewObject<DMaterialExpressionScalarParameter>());
			TStrongObjectPtr<DMaterialExpressionScalarParameter> CoatRoughness(NewObject<DMaterialExpressionScalarParameter>());
			TStrongObjectPtr<DMaterialExpressionScalarParameter> Metallic(NewObject<DMaterialExpressionScalarParameter>());
			if (Variant != 2)
			{
				Specular->Id = FGuid::NewGuid();
				Specular->Metadata = {.Id = FGuid::NewGuid(), .Name = "Coat"};
				Specular->DefaultValue = .5f;
				Metallic->Id = FGuid::NewGuid();
				Metallic->Metadata = {.Id = FGuid::NewGuid(), .Name = "Metallic"};
				Root.Get(EMaterialProperty::MP_ClearCoat) = {Specular.Get()};
				Root.Get(EMaterialProperty::MP_Metallic) = {Metallic.Get()};
				CoatRoughness->Id = FGuid::NewGuid();
				CoatRoughness->Metadata = {.Id = FGuid::NewGuid(), .Name = "CoatRoughness"};
				CoatRoughness->DefaultValue = .1f;
				Root.Get(EMaterialProperty::MP_ClearCoatRoughness) = {CoatRoughness.Get()};
				Expressions = {Specular.Get(), Metallic.Get(), CoatRoughness.Get()};
			}
			ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Root));
			ASSERT_TRUE(RequestMaterialRecompile(*Material));
			FinishTestAssetCompilation(*Material);
			for (const auto& Diagnostic : Material->GetMaterialCompileDiagnostics())
				ADD_FAILURE() << Diagnostic.Message;
			ASSERT_TRUE(Material->GetGameThreadShaderMap());
			EXPECT_EQ(Durin::GenerateMaterialProgramSlang(*Material->GetGameThreadShaderMap()).Source.find("#define DURIN_MATERIAL_AUTHORED_SPECULAR 1") != std::string::npos, false);
		}
		std::array<TStrongObjectPtr<DMaterialInstance>, 2> Instances{
			TStrongObjectPtr<DMaterialInstance>(DMaterialInstanceDynamic::Create(Materials[0].Get())),
			TStrongObjectPtr<DMaterialInstance>(DMaterialInstanceDynamic::Create(Materials[1].Get()))
		};
		FSceneTestOwner Scene;
		TStrongObjectPtr<DWorld> World(NewObject<DWorld>(Durin::GetTransientPackage(), "SpecularWorld"));
		World->InitWorld();
		World->SetRenderScene(&*Scene);
		struct FWorldCleanup
		{
			DWorld* World;
			~FWorldCleanup()
			{
				World->DeactivatePersistentLevel();
				World->SetRenderScene(nullptr);
				World->CleanupWorld();
			}
		} WorldCleanup{World.Get()};
		ASSERT_TRUE(World->ActivatePersistentLevel());
		auto* SkyLight = World->SpawnActor<ASkyLightActor>("SpecularSky")->GetSkyLightComponent();
		SkyLight->SetEnabled(false);
		SkyLight->SetRefreshPolicy(false, 60.f);
		TStrongObjectPtr<DTextureCube> Sky(NewObject<DTextureCube>());
		auto SkyData = std::make_unique<FTextureCubePlatformData>();
		SkyData->PixelFormat = EPixelFormat::RGBA32_FLOAT;
		for (auto& Face : SkyData->Faces)
		{
			Face.PixelFormat = SkyData->PixelFormat;
			const std::array<float, 4> Color{.25f, .25f, .25f, 1.f};
			FByteBuffer Bytes(sizeof(Color));
			std::memcpy(Bytes.data(), Color.data(), sizeof(Color));
			Face.Mips.push_back({FSharedByteBuffer::Take(std::move(Bytes)), 1, 1, 16});
		}
		Sky->SetPlatformData(std::move(SkyData));
		Sky->UpdateResource();
		FlushRenderingCommands();
		struct FSkyResourceScope
		{
			DTextureCube* Texture;
			~FSkyResourceScope()
			{
				Texture->ReleaseResource();
				FlushRenderingCommands();
			}
		} SkyResourceScope{Sky.Get()};
		SkyLight->SetSource(ESkyLightSourceMode::SpecifiedCube, Sky.Get());
		FProceduralGeometry Geometry;
		EnqueueRenderCommand("SpecularGeometry", [&](FRHICommandListImmediate& C) { Geometry = FProceduralGeometry::Create(C, 1, false); });
		FlushRenderingCommands();
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = 96;
		View.ViewLocation = {0, 0, 2};
		View.Settings.Mode.RenderMode = ERenderMode::Lit;
		View.Settings.Mode.bEnableSpecularAA = false;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		View.Settings.AmbientOcclusion.bEnabled = false;
		struct FObservation
		{
			FByteBuffer HDR, Surface, Normals, ModelData, DebugInput;
			FViewRenderTelemetry Telemetry;
			std::optional<FRDGCapture> ModelDataOnlyGraph;
		};
		const auto Render = [&](FMaterialRenderProxyRef Left, FMaterialRenderProxyRef Right, FObservation& Observation, bool bForward = false, EGBufferDebugMode DebugMode = EGBufferDebugMode::Disabled, bool bModelDataOnly = false) {
			FlushRenderingCommands();
			EnqueueRenderCommand("SpecularProxy", [&](FRHICommandListImmediate&) {
				auto Proxy = std::make_unique<FProceduralProxy>();
				Proxy->Geometry = Geometry;
				Proxy->Materials = {Left, Right};
				ASSERT_TRUE(Proxy->PublishGeometry());
				ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(8010), std::move(Proxy), FMatrix(1.0)));
			});
			FlushRenderingCommands();
			static FObservation* Sink = nullptr;
			auto DrawView = View;
			Durin::Tests::FPassCapture Reads;
			Reads.PostRenderBasePass = [&Observation, bModelDataOnly](FRDGBuilder& Graph, const FGBufferGraphOutput& Output) {
				const FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
				if (!bModelDataOnly)
				{
					const std::array<TRDGTextureAccess<ERHIAccess::TransferRead>, 2> Sources{{
						{Output.Textures->Colors[1], ColorRange}, {Output.Textures->Colors[2], ColorRange}}};
					AddEnqueueCopyPass(Graph, RDG_EVENT_NAME("Test.ReadNormalsAndSurface"), Sources,
						[&Observation](FRHICommandListImmediate& Commands, const auto& Resolved) {
							const auto& [Normals, Surface] = Resolved;
							Durin::Tests::ReadCopySourcePixels(Commands, Normals.Texture, Observation.Normals);
							Durin::Tests::ReadCopySourcePixels(Commands, Surface.Texture, Observation.Surface);
						});
				}
				if (const auto ModelData = Output.Textures->ModelData)
					AddEnqueueCopyPass(Graph, RDG_EVENT_NAME("Test.ReadModelData"),
						{ModelData, ColorRange},
						[&Observation](FRHICommandListImmediate& Commands, FRHITexture* Texture, FRHITextureSubresourceRange) {
							Durin::Tests::ReadCopySourcePixels(Commands, Texture, Observation.ModelData);
						});
			};
			if (bForward) DrawView.Settings.Mode.RasterMode = ERasterMode::Wireframe;
			FSceneViewRenderOptions Options;
			Options.GBufferDebugMode = DebugMode;
			Reads.PreDisplay = [&Observation](auto& Graph, const auto& Inputs) {
				return AddPreDisplayReadbackPass(Graph, Inputs, &Observation.HDR, Inputs.DisplayInput != Inputs.SceneColor ? &Observation.DebugInput : nullptr);
			};
			const auto Result = RenderPreparedGeometryView(Renderer, *Scene, DrawView, FRHITextureCreateDesc::Create2D("SpecularOutput", 96, 96, EPixelFormat::SRGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy), [&] {
				Sink = &Observation;
				SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& T) { Sink->Telemetry = T; });
			}, {},
				{.Options = Options, .Readbacks = &Reads, .OutGraph = bModelDataOnly ? &Observation.ModelDataOnlyGraph.emplace() : nullptr, .bCaptureFirstReadyFrame = true});
			Sink = nullptr;
			EXPECT_EQ(Result, ERenderViewResult::Success);
			ASSERT_EQ(Observation.HDR.size(), 96u * 96u * 8u);
		};
		const auto Half = [](const FByteBuffer& Bytes, size_t Index) {
			uint16 Bits;
			std::memcpy(&Bits, Bytes.data() + Index * 2, 2);
			return glm::unpackHalf2x16(uint32(Bits)).x;
		};
		FDirectionalLightSceneData Sun;
		Sun.Direction = {0, 0, -1};
		Sun.Intensity = 1;
		Sun.bCastShadows = false;
		auto* SunToken = PublishLightForTest<FDirectionalLightSceneProxy>(*Scene, FLightComponentId(8011), Sun);
		ASSERT_NE(SunToken, nullptr);
		FlushRenderingCommands();
		FObservation DefaultOnly;
		Render(Materials[2]->GetRenderProxy(), Materials[2]->GetRenderProxy(), DefaultOnly);
		ASSERT_EQ(DefaultOnly.HDR.size(), 96u * 96u * 8u);
		EXPECT_EQ(DefaultOnly.Telemetry.GBuffer.GBufferAttachmentBytes, 96u * 96u * 12u);
		const auto DefaultProxy = Materials[2]->GetRenderProxy();
		const auto CoatProxy = Instances[0]->GetRenderProxy();
		ASSERT_TRUE(DMaterial::InitDefaultMaterials());
		struct FDefaultCleanup { ~FDefaultCleanup() { DMaterial::ShutdownDefaultMaterials(); } } DefaultCleanup;
		EnqueueRenderCommand("CheckPerViewGBufferLayouts", [&](FRHICommandListImmediate& Commands) {
			const FPrimitiveComponentId CoatId(8099);
			constexpr double CoatX = 8.0;
			const auto PublishCoat = [&](bool bPending) {
				auto Proxy = std::make_unique<FProceduralProxy>();
				Proxy->Geometry = Geometry;
				Proxy->Materials = {DefaultProxy, CoatProxy};
				if (bPending)
				{
					Proxy->Materials[1] = MakeRefCount<FMaterialRenderProxy>();
					Durin::Testing::ApplyMaterialTestState(*Proxy->Materials[1], {.bIsCompiling = true});
				}
				ASSERT_TRUE(Proxy->PublishGeometry());
				ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, CoatId, std::move(Proxy),
					Math::TranslationMatrix(FVector3(CoatX, 0, 0))));
			};
			enum class ELayoutCase { Lit, MaterialPending, ForwardDebug };
			const auto CheckLayouts = [&](std::initializer_list<double> CameraPositions, ELayoutCase Case = ELayoutCase::Lit) {
				FSceneViewFamily Family;
				Family.Scene = &*Scene;
				Family.bCaptureGraph = true;
				if (Case == ELayoutCase::ForwardDebug) Family.Options.GBufferDebugMode = EGBufferDebugMode::MaterialInputs;
				uint32 Width = 0;
				for (const double X : CameraPositions)
				{
					auto Eye = View;
					Eye.ViewFamily = &Family;
					if (Case == ELayoutCase::ForwardDebug) Eye.Settings.Mode.RasterMode = ERasterMode::Wireframe;
					Eye.UnconstrainedViewRect.X = Width;
					Width += Eye.UnconstrainedViewRect.Width;
					Eye.ViewLocation.x = X;
					Eye.ViewMatrix = Math::TranslationMatrix(FVector3(-X, 0, 0));
					Eye.Settings.Mode.VisibilityMode = EViewVisibilityMode::Normal;
					AddSceneView(std::move(Eye));
				}
				const auto Target = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("GBufferLayoutOutput", Width, 96, EPixelFormat::SRGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource));
				ASSERT_TRUE(Target);
				ASSERT_TRUE(Tests::PrepareQualificationView(Renderer, Commands, Family, Target));
				FGeometryQualificationFrame Frame(Commands);
				Renderer.BeginFrame_RenderThread(Commands);
				static std::vector<FViewRenderTelemetry> Observed;
				Observed.clear();
				SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) { Observed.push_back(Value); });
				const auto Outcome = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
				ASSERT_EQ(Outcome.Result, ERenderViewResult::Success);
				ASSERT_TRUE(Outcome.GraphCapture);
				const auto& Graph = *Outcome.GraphCapture;
				ASSERT_EQ(Observed.size(), CameraPositions.size());
				size_t Index = 0;
				for (const double X : CameraPositions)
				{
					const bool bModelData = X == CoatX && Case != ELayoutCase::MaterialPending;
					const auto Name = CameraPositions.size() == 1 ? "Scene.GBuffer" : std::format("View[{}]/Scene.GBuffer", Index);
					SCOPED_TRACE(Name);
					EXPECT_EQ(Observed[Index].StaticMesh.WithheldPrimitives, 0u);
					EXPECT_EQ(Observed[Index].GBuffer.GBufferRejectedDraws, 0u);
					const auto Pass = std::ranges::find(Graph.Passes, Name, &FRDGPassCapture::Name);
					if (Case == ELayoutCase::ForwardDebug)
					{
						// Missing material inputs produce a clear-only debug target. Neither eye consumes the forward output.
						const auto Forward = std::ranges::find(Graph.CullingDecisions, std::format("View[{}]/Scene.Forward", Index),
							&FRDGCullingDecision::Name);
						ASSERT_NE(Forward, Graph.CullingDecisions.end());
						EXPECT_TRUE(Forward->bCulled);
						EXPECT_EQ(Observed[Index].StaticMesh.StaticMeshSuccessfulDraws, 0u);
						EXPECT_EQ(Observed[Index].GBuffer.GBufferSuccessfulDraws, 0u);
						EXPECT_EQ(Observed[Index].GBuffer.GBufferAttachmentBytes, 0u);
						EXPECT_EQ(Pass, Graph.Passes.end());
						++Index;
						continue;
					}
					EXPECT_GT(Observed[Index].GBuffer.GBufferSuccessfulDraws, 0u);
					ASSERT_NE(Pass, Graph.Passes.end());
					constexpr std::array ShaderOutputs{"Scene.GBuffer.Material", "Scene.GBuffer.Normals",
						"Scene.GBuffer.Surface", "Scene.Color", "Scene.GBuffer.ModelData"};
					uint32 ColorCount = 0;
					bool bBoundModelData = false;
					for (const auto& Use : Graph.Parameters)
					{
						if (!Use.bPresent || Use.PassDeclarationIndex != Pass->DeclarationIndex || Use.Access != ERHIAccess::ColorAttachmentReadWrite) continue;
						++ColorCount;
						const auto Resource = std::ranges::find(Graph.Resources, Use.ResourceId, &FRDGResourceCapture::ResourceId);
						ASSERT_NE(Resource, Graph.Resources.end());
						const auto Slot = std::ranges::find_if(ShaderOutputs, [&](const char* Output) { return Resource->Name.ends_with(Output); });
						ASSERT_NE(Slot, ShaderOutputs.end());
						EXPECT_TRUE(Use.FieldPath.ends_with(std::format(".RenderTargets.Output[{}]", Slot - ShaderOutputs.begin())));
						if (Resource->Name.ends_with("Scene.GBuffer.ModelData"))
						{
							bBoundModelData = true;
							EXPECT_TRUE(Use.bDiscard);
						}
					}
					EXPECT_EQ(ColorCount, bModelData ? 5u : 4u);
					EXPECT_EQ(bBoundModelData, bModelData);
					++Index;
				}
			};
			PublishCoat(true);
			CheckLayouts({CoatX}, ELayoutCase::MaterialPending);
			PublishCoat(false);
			CheckLayouts({0.0, CoatX});
			CheckLayouts({CoatX, 0.0});
			CheckLayouts({CoatX, 0.0}, ELayoutCase::ForwardDebug);
			FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, CoatId);
		});
		FlushRenderingCommands();
		FObservation DefaultForward;
		Render(Materials[2]->GetRenderProxy(), Materials[2]->GetRenderProxy(), DefaultForward, true);
		constexpr size_t DebugPixel = (48 * 96 + 26) * 4;
		FObservation CoatDebug;
		Render(CoatProxy, CoatProxy, CoatDebug, false, EGBufferDebugMode::ModelData, true);
		ASSERT_TRUE(CoatDebug.ModelDataOnlyGraph);
		const auto& CaptureGraph = *CoatDebug.ModelDataOnlyGraph;
		const auto CapturePass = std::ranges::find(CaptureGraph.Passes, "Test.ReadModelData", &FRDGPassCapture::Name);
		ASSERT_NE(CapturePass, CaptureGraph.Passes.end());
		const auto ModelData = std::ranges::find(CaptureGraph.Resources, "Scene.GBuffer.ModelData", &FRDGResourceCapture::Name);
		ASSERT_NE(ModelData, CaptureGraph.Resources.end());
		uint32 PresentFields = 0;
		for (const auto& Field : CaptureGraph.Parameters)
		{
			if (!Field.bPresent || Field.PassDeclarationIndex != CapturePass->DeclarationIndex) continue;
			EXPECT_EQ(Field.ResourceId, ModelData->ResourceId);
			EXPECT_EQ(Field.Access, ERHIAccess::TransferRead);
			++PresentFields;
		}
		EXPECT_EQ(PresentFields, 1u);
		const auto PassIndex = static_cast<uint32>(CapturePass - CaptureGraph.Passes.begin());
		for (const auto& Barrier : CaptureGraph.Transitions)
			if (Barrier.PassIndex == PassIndex && Barrier.After == ERHIAccess::TransferRead)
				EXPECT_EQ(Barrier.ResourceId, ModelData->ResourceId);
		ASSERT_EQ(CoatDebug.DebugInput.size(), 96u * 96u * 8u);
		ASSERT_EQ(CoatDebug.ModelData.size(), 96u * 96u * 4u);
		EXPECT_NE(CoatDebug.ModelData[DebugPixel + 1], std::byte{0});
		for (uint32 C = 0; C < 3; ++C)
			EXPECT_NEAR(Half(CoatDebug.DebugInput, DebugPixel + C), std::to_integer<uint8>(CoatDebug.ModelData[DebugPixel + C]) / 255.f, .001f);
		for (const bool bForward : {false, true})
		{
			FObservation Missing;
			Render(DefaultProxy, DefaultProxy, Missing, bForward, EGBufferDebugMode::ModelData);
			ASSERT_EQ(Missing.DebugInput.size(), 96u * 96u * 8u);
			EXPECT_EQ(Half(Missing.DebugInput, DebugPixel), 1.f);
			EXPECT_EQ(Half(Missing.DebugInput, DebugPixel + 1), 0.f);
			EXPECT_EQ(Half(Missing.DebugInput, DebugPixel + 2), 1.f);
			if (bForward)
			{
				EXPECT_EQ(Missing.Telemetry.GBuffer.GBufferSuccessfulDraws, 0u);
				EXPECT_EQ(Missing.Telemetry.StaticMesh.StaticMeshSuccessfulDraws, DefaultForward.Telemetry.StaticMesh.StaticMeshSuccessfulDraws);
			}
		}
		FObservation ForwardDepth;
		Render(DefaultProxy, DefaultProxy, ForwardDepth, true, EGBufferDebugMode::Depth);
		ASSERT_EQ(ForwardDepth.DebugInput.size(), 96u * 96u * 8u);
		EXPECT_EQ(ForwardDepth.Telemetry.GBuffer.GBufferSuccessfulDraws, 0u);
		bool bFoundGeometryDepth = false;
		for (size_t Pixel = 0; Pixel < 96 * 96; ++Pixel)
		{
			const float Depth = Half(ForwardDepth.DebugInput, Pixel * 4);
			if (Depth > 0.f && Depth < 1.f && Half(ForwardDepth.DebugInput, Pixel * 4 + 1) == Depth
				&& Half(ForwardDepth.DebugInput, Pixel * 4 + 2) == Depth)
			{
				bFoundGeometryDepth = true;
				break;
			}
		}
		EXPECT_TRUE(bFoundGeometryDepth);
		FObservation Mixed;
		Render(Materials[2]->GetRenderProxy(), Instances[0]->GetRenderProxy(), Mixed);
		ASSERT_EQ(Mixed.HDR.size(), 96u * 96u * 8u);
		EXPECT_EQ(Mixed.Telemetry.GBuffer.GBufferAttachmentBytes, 96u * 96u * 16u);
		for (uint32 Y = 0; Y < 96; ++Y)
			for (uint32 X = 0; X < 48; ++X)
				for (uint32 C = 0; C < 4; ++C)
					EXPECT_EQ(Half(DefaultOnly.HDR, (Y * 96 + X) * 4 + C), Half(Mixed.HDR, (Y * 96 + X) * 4 + C));
		FObservation OpaqueCoat, MaskedCoat;
		Render(Instances[0]->GetRenderProxy(), Instances[0]->GetRenderProxy(), OpaqueCoat);
		Render(Instances[1]->GetRenderProxy(), Instances[1]->GetRenderProxy(), MaskedCoat);
		EXPECT_EQ(OpaqueCoat.HDR, MaskedCoat.HDR);
		// Pick a fragment covered by the left triangle in both raster modes.
		constexpr uint32 SampleY = 48;
		uint32 SampleX = 0;
		for (; SampleX < 48; ++SampleX)
		{
			const auto Offset = (SampleY * 96 + SampleX) * 4;
			if (Half(DefaultOnly.HDR, Offset) > 0.f && Half(DefaultForward.HDR, Offset) > 0.f) break;
		}
		ASSERT_LT(SampleX, 48u);
		const size_t SampleOffset = (SampleY * 96 + SampleX) * 4;
		std::string Numerical = "lighting,metallic,weight,roughness,path,channel,expected,actual,error\n";
		if (const auto* Directory = std::getenv("DURIN_MATERIAL_CLEARCOAT_EVIDENCE_DIR"))
		{
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(DefaultOnly.HDR, std::filesystem::path(Directory) / "default-only.rgba16f"));
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(Mixed.HDR, std::filesystem::path(Directory) / "mixed.rgba16f"));
		}
		FLightSceneProxy* LocalToken = nullptr;
		for (uint32 LightMode = 0; LightMode < 4; ++LightMode)
		{
			const bool Environment = LightMode == 3;
			const char* ModeName = std::array{"directional", "point", "spot", "ibl"}[LightMode];
			if (LightMode == 1)
			{
				ASSERT_TRUE(FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene, SunToken));
				FPointLightSceneData Point;
				Point.Position = {0, 0, 2};
				Point.Range = 8;
				Point.Intensity = 5;
				LocalToken = PublishLightForTest<FPointLightSceneProxy>(*Scene, FLightComponentId(8030), Point);
				ASSERT_NE(LocalToken, nullptr);
			}
			if (LightMode == 2)
			{
				ASSERT_TRUE(FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene, LocalToken));
				FSpotLightSceneData Spot;
				Spot.Position = {0, 0, 2};
				Spot.Direction = {0, 0, -1};
				Spot.Range = 8;
				Spot.Intensity = 5;
				Spot.InnerConeAngle = 10;
				Spot.OuterConeAngle = 45;
				LocalToken = PublishLightForTest<FSpotLightSceneProxy>(*Scene, FLightComponentId(8031), Spot);
				ASSERT_NE(LocalToken, nullptr);
			}
			if (Environment)
			{
				ASSERT_TRUE(FSceneInterfaceTestAccess::TryRemoveLightProxy(*Scene, LocalToken));
				SkyLight->SetEnabled(true);
				FlushRenderingCommands();
				const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
				bool Ready = false;
				do
				{
					FObservation Warm;
					Render(Materials[2]->GetRenderProxy(), Materials[2]->GetRenderProxy(), Warm);
					EnqueueRenderCommand("SpecularSkyReady", [&](FRHICommandListImmediate&) { Ready = bool(Scene->SkyLighting->Published); });
					FlushRenderingCommands();
				} while (!Ready && std::chrono::steady_clock::now() < Deadline);
				ASSERT_TRUE(Ready);
			}
			FByteBuffer Lut, Irradiance, Prefiltered;
			uint32 LutWidth = 0, LutHeight = 0;
			if (Environment)
			{
				EnqueueRenderCommand("SpecularEnvironmentReference", [&](FRHICommandListImmediate& C) {
					const auto& G = *Scene->SkyLighting->Published;
					LutWidth = G.BrdfLut->GetSizeX();
					LutHeight = G.BrdfLut->GetSizeY();
					ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(C, G.BrdfLut, 0, 0, Lut));
					ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(C, G.Irradiance, 0, 4, Irradiance));
					ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(C, G.Prefiltered, 0, 4, Prefiltered));
				});
				FlushRenderingCommands();
			}
			for (const float Metal : {0.f, 1.f})
				for (const float Spec : {0.f, .5f, 1.f})
					for (const float CoatR : {.045f, .1f, .4f, 1.f})
					{
						SCOPED_TRACE(std::format("lighting {} metallic {} coat {} roughness {}", ModeName, Metal, Spec, CoatR));
						std::array<FObservation, 2> Observations;
						std::array<FVector3f, 2> References;
						for (uint32 Path = 0; Path < 2; ++Path)
						{
							ASSERT_TRUE(Instances[Path]->SetScalarParameterValue("Coat", Spec));
							ASSERT_TRUE(Instances[Path]->SetScalarParameterValue("Metallic", Metal));
							ASSERT_TRUE(Instances[Path]->SetScalarParameterValue("CoatRoughness", CoatR));
							Render(Instances[Path]->GetRenderProxy(), Instances[Path]->GetRenderProxy(), Observations[Path], Path == 1);
							EXPECT_EQ(Observations[Path].Telemetry.GBuffer.GBufferAttachmentBytes, Path ? 0u : 96u * 96u * 16u);
							if (LightMode == 0 && Metal == 0 && Spec == 0) EXPECT_EQ(Observations[Path].HDR, Path ? DefaultForward.HDR : DefaultOnly.HDR);
							ASSERT_EQ(Observations[Path].HDR.size(), 96u * 96u * 8u);
							const auto Proxy = Instances[Path]->GetRenderProxy();
							const auto Accepted = Materials[Path]->GetGameThreadShaderMap();
							EnqueueRenderCommand("SpecularProgramReuse", [&](FRHICommandListImmediate&) { EXPECT_EQ(Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel())->GetRenderingThreadShaderMap(), Accepted); });
							FlushRenderingCommands();
							if (Path == 0)
							{
								ASSERT_EQ(Observations[Path].Surface.size(), 96u * 96u * 4u);
								ASSERT_EQ(Observations[Path].ModelData.size(), 96u * 96u * 4u);
								const size_t P = SampleOffset;
								const float Weight = float(std::to_integer<uint8>(Observations[Path].ModelData[P])) / 255.f;
								const float Rough = float(std::to_integer<uint8>(Observations[Path].ModelData[P + 1])) / 255.f;
								EXPECT_LE(std::abs(Weight - Spec), 1.f / 510.f + 1e-7f);
								EXPECT_LE(std::abs(Rough - CoatR), 1.f / 510.f + 1e-7f);
								EXPECT_EQ(std::to_integer<uint8>(Observations[Path].Surface[P + 3]), 2u);
								EXPECT_EQ(Observations[Path].ModelData[P + 2], std::byte{0});
								EXPECT_EQ(Observations[Path].ModelData[P + 3], std::byte{0});
							}
							const FVector3f Position{((SampleX + .5f) / 48.f) - 1.f, 1.f - ((SampleY + .5f) / 48.f), .5f};
							const FVector3f ToView = Math::Normalize(FVector3f(0, 0, 2) - Position);
							float ResolvedWeight = Spec, ResolvedRough = CoatR;
							FVector3f ResolvedNormal{0, 0, 1};
							if (Path == 0)
							{
								const size_t P = SampleOffset;
								const auto UNorm = [](std::byte B) { return float(std::to_integer<uint8>(B)) / 255.f; };
								const auto& N = Observations[Path].Normals;
								ResolvedNormal = GBufferContract::DecodeOctahedralNormal({UNorm(N[P]), UNorm(N[P + 1])});
								const float Angle = std::acos(std::clamp(ResolvedNormal.z, -1.f, 1.f)) * 180.f / 3.14159265358979323846f;
								EXPECT_LE(Angle, 1.f);
								ResolvedWeight = UNorm(Observations[Path].ModelData[P]);
								ResolvedRough = std::clamp(UNorm(Observations[Path].ModelData[P + 1]), .045f, 1.f);
							}
							FVector3f Expected;
							if (!Environment)
							{
								FPBRDirectLightingInput Input;
								Input.BaseColor = {.2f, .4f, .6f};
								Input.Metallic = Metal;
								Input.Specular = .5f;
								Input.ClearCoat = ResolvedWeight;
								Input.Roughness = .6f;
								Input.ToView = ToView;
								Input.Normal = ResolvedNormal;
								Input.ClearCoatRoughness = ResolvedRough;
								if (LightMode == 1 || LightMode == 2)
								{
									const FVector3f Delta = FVector3f(0, 0, 2) - Position;
									const float DistanceSquared = Math::Dot(Delta, Delta);
									Input.ToLight = Math::Normalize(Delta);
									float Attenuation = EvaluatePointLightAttenuation(DistanceSquared, 8.f);
									if (LightMode == 2) Attenuation *= EvaluateSpotLightConeAttenuation(Input.ToLight.z, std::cos(10.f * 3.14159265358979323846f / 180.f), std::cos(45.f * 3.14159265358979323846f / 180.f));
									Input.LightRadiance = FVector3f(5.f * Attenuation);
								}
								Expected = EvaluatePBRDirectLighting(Input);
							}
							else
							{
								FPBREnvironmentLightingInput Input;
								Input.BaseColor = {.2f, .4f, .6f};
								Input.Metallic = Metal;
								Input.Specular = .5f;
								Input.ClearCoat = ResolvedWeight;
								Input.Roughness = .6f;
								Input.NoV = std::clamp(Math::Dot(ResolvedNormal, ToView), 0.f, 1.f);
								for (uint32 C = 0; C < 3; ++C)
								{
									Input.Irradiance[C] = Half(Irradiance, C);
									Input.PrefilteredRadiance[C] = Half(Prefiltered, C);
								}
								const float X = std::clamp(Input.NoV * LutWidth - .5f, 0.f, float(LutWidth - 1));
								const float Y = std::clamp(.6f * LutHeight - .5f, 0.f, float(LutHeight - 1));
								const uint32 X0 = uint32(X), Y0 = uint32(Y), X1 = std::min(X0 + 1, LutWidth - 1), Y1 = std::min(Y0 + 1, LutHeight - 1);
								for (uint32 C = 0; C < 2; ++C)
								{
									const auto Texel = [&](uint32 A, uint32 B) { return Half(Lut, (B * LutWidth + A) * 4 + C); };
									Input.BrdfLut[C] = std::lerp(std::lerp(Texel(X0, Y0), Texel(X1, Y0), X - X0), std::lerp(Texel(X0, Y1), Texel(X1, Y1), X - X0), Y - Y0);
								}
								Input.CoatPrefilteredRadiance = Input.PrefilteredRadiance;
								const float CY = std::clamp(ResolvedRough * LutHeight - .5f, 0.f, float(LutHeight - 1));
								const uint32 CY0 = uint32(CY), CY1 = std::min(CY0 + 1, LutHeight - 1);
								for (uint32 C = 0; C < 2; ++C)
								{
									const auto Texel = [&](uint32 A, uint32 B) { return Half(Lut, (B * LutWidth + A) * 4 + C); };
									Input.CoatBrdfLut[C] = std::lerp(std::lerp(Texel(X0, CY0), Texel(X1, CY0), X - X0), std::lerp(Texel(X0, CY1), Texel(X1, CY1), X - X0), CY - CY0);
								}
								Expected = EvaluatePBREnvironmentLighting(Input);
							}
							References[Path] = Expected;
							for (uint32 C = 0; C < 3; ++C)
							{
								const float Actual = Half(Observations[Path].HDR, SampleOffset + C);
								Numerical += std::format("{},{},{},{},{},{},{},{},{}\n", LightMode, Metal, Spec, CoatR, Path, C, Expected[C], Actual, std::abs(Actual - Expected[C]));
								EXPECT_NEAR(Actual, Expected[C], std::max(.005f, .01f * std::abs(Expected[C]))) << "path " << Path << " channel " << C;
							}
							if (const auto* Directory = std::getenv("DURIN_MATERIAL_CLEARCOAT_EVIDENCE_DIR"))
							{
								ASSERT_TRUE(FFileHelper::SaveArrayToFile(Observations[Path].HDR, std::filesystem::path(Directory) / std::format("{}-metal{}-coat{}-rough{}-{}.rgba16f", ModeName, uint32(Metal), Spec, CoatR, Path ? "forward" : "deferred")));
								if (Path == 0)
								{
									const auto Stem = std::format("{}-metal{}-coat{}-rough{}", ModeName, uint32(Metal), Spec, CoatR);
									ASSERT_TRUE(FFileHelper::SaveArrayToFile(Observations[Path].ModelData, std::filesystem::path(Directory) / (Stem + "-model.rgba8")));
									ASSERT_TRUE(FFileHelper::SaveArrayToFile(Observations[Path].Normals, std::filesystem::path(Directory) / (Stem + "-normals.rgba8")));
									ASSERT_TRUE(FFileHelper::SaveArrayToFile(Observations[Path].Surface, std::filesystem::path(Directory) / (Stem + "-surface.rgba8")));
								}
							}
						}
						for (uint32 C = 0; C < 3; ++C)
							EXPECT_NEAR(Half(Observations[0].HDR, SampleOffset + C) - Half(Observations[1].HDR, SampleOffset + C), References[0][C] - References[1][C], .005f);
					}
		}
		if (const auto* Directory = std::getenv("DURIN_MATERIAL_CLEARCOAT_EVIDENCE_DIR"))
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Numerical)), std::filesystem::path(Directory) / "clearcoat.csv"));
	}
	CollectGarbage(EObjectFlags::Standalone);
	FlushRenderingCommands();
}

TEST(FStaticMeshRenderPreparationVulkanTests, PostProcessMaterialsRunBeforeDisplayMappingAndBypassFailedOrDiagnosticSlots)
{
	using namespace Durin;
	using namespace Durin::Tests;
	GGameThreadId = FPlatformLTS::GetCurrentThreadId(); GIsGameThreadIdInitialized = true;
	InitializeDObjectSystem();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints()); ASSERT_TRUE(InitializeAssetRuntime()); ASSERT_TRUE(RefreshTestAssetRegistry());
	Durin::Testing::InitializeTestRHI(GetVulkanEngineTestInitializationContext()); ASSERT_NE(GDynamicRHI, nullptr); InitRenderingThread();
	FRendererModule Renderer; FModuleTestHarness Lifecycle("PostProcessMaterials"); Lifecycle.Start(Renderer);
	FGeometryRendererCleanup Cleanup(Lifecycle);
	{
		std::array<std::shared_ptr<const FMaterialShaderMap>, 3> Programs;
		for (uint32 Mode = 0; Mode < 3; ++Mode)
		{
			using Type = EMaterialProgramValueType;
			MIR::FCompilerInput Input; Input.IR.Domain = EMaterialDomain::PostProcess;
			Input.StaticProperties.ShadingModel = EMaterialShadingModel::Unlit;
			ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
			Input.IR.Nodes = {
				{.Instruction=MIR::EExternal::ScreenPosition, .ResultType=Type::Float2, .LegalStages=EMaterialEvaluationStage::Pixel},
				{.Instruction=MIR::FSceneTextureRead{
						Mode == 2 ? EMaterialSceneTextureId::SceneDepth : EMaterialSceneTextureId::PostProcessInput0,
						Mode == 2 ? EMaterialSceneTextureFilter::Point : EMaterialSceneTextureFilter::Linear, Mode == 2 ? MIR::ESceneTexture::SceneDepth : MIR::ESceneTexture::SceneTexture}, .ResultType=Mode == 2 ? Type::Float3 : Type::Float4,
					.LegalStages=EMaterialEvaluationStage::Pixel, .Inputs={0}}};
			uint32 Color = 1;
			if (Mode < 2)
			{
				Color = 2; Input.IR.Nodes.push_back({.Instruction=MIR::FSwizzle{3,{0,1,2}}, .ResultType=Type::Float3,
					.LegalStages=EMaterialEvaluationStage::Pixel, .Inputs={1}});
				if (Mode == 1)
				{
					Input.IR.Nodes.push_back({.Instruction=MIR::FConstant{FMaterialProgramLiteral{.5f,1.f,2.f}}, .ResultType=Type::Float3});
					Color=4; Input.IR.Nodes.push_back({.Instruction=MIR::FOperator{MIR::EOperator::Multiply}, .ResultType=Type::Float3, .LegalStages=EMaterialEvaluationStage::Pixel, .Inputs={2,3}});
				}
			}
			auto& Root=Input.IR.GetAttribute(EMaterialProperty::MP_EmissiveColor); Root.bExpression=true; Root.ExpressionIndex=Color;
			const auto Compiled=Testing::CompileMaterial(Input); ASSERT_TRUE(Compiled);
			Programs[Mode] = Compiled;
			EXPECT_FALSE(Programs[Mode]->GetCompilationOutput().Entries[0].Mesh);
		}
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		FMaterialStaticProperties Properties; Properties.ShadingModel=EMaterialShadingModel::Unlit; Properties.bTwoSided=true;
		ASSERT_TRUE(Material->SetStaticProperties(Properties));
		FMaterialRootInputs Root; Root.Get(EMaterialProperty::MP_EmissiveColor).SetConstant({.25f,.5f,1.f});
		ASSERT_TRUE(Material->SetMaterialExpressions({},Root)); ASSERT_TRUE(RequestMaterialRecompile(*Material));
		FinishTestAssetCompilation(*Material); ASSERT_TRUE(Material->GetGameThreadShaderMap());
		TStrongObjectPtr<DMaterial> Translucent(NewObject<DMaterial>());
		Translucent->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		Properties.BlendMode=EMaterialBlendMode::Translucent; ASSERT_TRUE(Translucent->SetStaticProperties(Properties));
		Root.Get(EMaterialProperty::MP_EmissiveColor).SetConstant({.8f,.2f,.1f});
		Root.Get(EMaterialProperty::MP_Opacity).SetConstant({.25f});
		ASSERT_TRUE(Translucent->SetMaterialExpressions({},Root)); ASSERT_TRUE(RequestMaterialRecompile(*Translucent));
		FinishTestAssetCompilation(*Translucent);
		FSceneTestOwner Scene; FProceduralGeometry Geometry;
		const auto Surface=Material->GetRenderProxy();
		const auto Overlay=Translucent->GetRenderProxy();
		EnqueueRenderCommand("PostProcessInputGeometry",[&](FRHICommandListImmediate& C) {
			Geometry=FProceduralGeometry::Create(C,1,false);
			auto P=std::make_unique<FProceduralProxy>(); P->Geometry=Geometry;
			P->Materials={Surface,Surface}; ASSERT_TRUE(P->PublishGeometry());
			ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene,FPrimitiveComponentId(8040),std::move(P),FMatrix(1.0)));
			auto Top=std::make_unique<FProceduralProxy>(); Top->Geometry=Geometry;
			Top->Materials={Overlay,Overlay}; ASSERT_TRUE(Top->PublishGeometry());
			FMatrix Transform(1.0); Transform[3][2]=-.25;
			ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene,FPrimitiveComponentId(8041),std::move(Top),Transform));
		}); FlushRenderingCommands();
		std::shared_ptr<FMaterialRenderProxy> Slot;
		const auto Publish=[&](std::shared_ptr<const FMaterialShaderMap> Program,bool Pending=false) {
			if (!Slot) { FMaterialRenderProxyRef Ref(new FMaterialRenderProxy()); auto* Pointer=Ref.GetReference();
				Slot=std::shared_ptr<FMaterialRenderProxy>(Pointer,[Ref=std::move(Ref)](FMaterialRenderProxy*) mutable { Ref={}; }); }
			Durin::Testing::QueueMaterialTestState(*Slot, {.ShaderMap = std::move(Program), .bIsCompiling = Pending});
			FlushRenderingCommands();
		};
		struct FCapture { FByteBuffer HDR,Input,Final; FRDGCapture Graph; };
		enum class EReadback { All, FinalOnly, GraphOnly };
		const auto Render=[&](uint32 Extent,float EV,bool FXAA,bool Reverse,FCapture& Out, EReadback Readback,
			bool Debug=false, bool Bloom=false) {
			FSceneViewInitOptions View; View.UnconstrainedViewRect.Width=Extent; View.UnconstrainedViewRect.Height=Extent; View.AspectRatioConstraint=2;
			View.ClearColor={.07f,.11f,.13f,.3f}; View.Settings.AmbientOcclusion.bEnabled=false;
			View.Settings.Mode.VisibilityMode=EViewVisibilityMode::FrustumCullingDisabled;
			View.Settings.PostProcess.Material=Slot; View.Settings.PostProcess.ExposureEV=EV; View.Settings.PostProcess.bEnableFXAA=FXAA;
			View.Settings.PostProcess.bEnableBloom = Bloom;
			View.DepthConvention=Reverse ? ESceneDepthConvention::ReversedZ : ESceneDepthConvention::ForwardZ;
			if (Reverse) { View.ProjectionMatrix[2][2]=-1; View.ProjectionMatrix[3][2]=1;  }
			FSceneViewRenderOptions Options; if (Debug) Options.GBufferDebugMode=EGBufferDebugMode::Emissive;
			Durin::Tests::FPassCapture Reads;
			if (Readback == EReadback::All)
			{
				Reads.PreDisplay = [&Out](auto& Graph, const auto& Inputs) {
					return AddPreDisplayReadbackPass(Graph, Inputs, &Out.HDR, &Out.Input);
				};
			}
			const auto Result=RenderPreparedGeometryView(Renderer,*Scene,View,
				FRHITextureCreateDesc::Create2D("PostProcessMaterialTest",Extent,Extent,EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable|ETextureCreateFlags::ShaderResource|ETextureCreateFlags::SourceCopy), {},
				[&](FRHICommandListImmediate& C, FRHITexture* Target) {
					if (Readback != EReadback::GraphOnly) ReadGeometryTexture(C, Target, Out.Final);
				},
				{.Options = Options, .Readbacks = &Reads, .OutGraph = &Out.Graph, .bCaptureFirstReadyFrame = true});
			EXPECT_EQ(Result,ERenderViewResult::Success);
		};
		const auto Half=[](const FByteBuffer& B,size_t I) { uint16 H; std::memcpy(&H,B.data()+I*2,2); return glm::unpackHalf2x16(H).x; };
		const auto EffectPass=[](const FCapture& C) { return std::ranges::find(C.Graph.Passes,"Scene.PostProcessMaterial",&FRDGPassCapture::Name)!=C.Graph.Passes.end(); };
		const auto SaveEvidence = [](const std::string& Name, const FByteBuffer& Pixels) {
			if (const auto* Directory = std::getenv("DURIN_MATERIAL_POSTPROCESS_EVIDENCE_DIR"))
				EXPECT_TRUE(FFileHelper::SaveArrayToFile(Pixels, std::filesystem::path(Directory) / Name));
		};
		std::string Measurements="extent,ev,fxaa,reversed,mode,channel,expected,actual\n";
		for (const auto Extent : {64u,96u}) for (const float EV : {-2.f,0.f,2.f})
		for (const bool FXAA : {false,true}) for (const bool Reverse : {false,true})
		{
			SCOPED_TRACE(std::format("extent {} EV {} FXAA {} reverse {}",Extent,EV,FXAA,Reverse));
			Slot.reset(); FCapture Baseline; Render(Extent, EV, FXAA, Reverse, Baseline, EReadback::All);
			ASSERT_EQ(Baseline.HDR.size(),Extent*Extent*8u); ASSERT_EQ(Baseline.Final.size(),Extent*Extent*4u); EXPECT_FALSE(EffectPass(Baseline));
			EXPECT_EQ(std::ranges::count(Baseline.Graph.Resources,"Material.PostProcessOutput",&FRDGResourceCapture::Name),0);
			// Leave the accepted tint installed for the pending/recovery checks.
			FByteBuffer AcceptedPixels;
			for (uint32 Mode : {0u, 2u, 1u})
			{
				Publish(Programs[Mode]); FCapture Out; Render(Extent, EV, FXAA, Reverse, Out, EReadback::All); EXPECT_TRUE(EffectPass(Out));
				const auto Effect=std::ranges::find(Out.Graph.Passes,"Scene.PostProcessMaterial",&FRDGPassCapture::Name);
				const auto Display=std::ranges::find(Out.Graph.Passes,"Scene.PostProcess",&FRDGPassCapture::Name);
				EXPECT_LT(Effect,Display);
				ASSERT_EQ(std::ranges::count(Out.Graph.Resources,"Material.PostProcessOutput",&FRDGResourceCapture::Name),1);
				const auto Target=std::ranges::find(Out.Graph.Resources,"Material.PostProcessOutput",&FRDGResourceCapture::Name);
				EXPECT_FALSE(Target->bExternal); EXPECT_EQ(Target->TextureFormat,EPixelFormat::RGBA16_FLOAT);
				EXPECT_EQ(Target->TextureExtent,FIntPoint(Extent,Extent));
				EXPECT_EQ(Out.HDR,Baseline.HDR); // The composed input remains read-only.
				ASSERT_EQ(Out.Input.size(),Baseline.HDR.size()); ASSERT_EQ(Out.Final.size(),Baseline.Final.size());
				if (Mode==0) { EXPECT_EQ(Out.Input,Baseline.HDR); EXPECT_EQ(Out.Final,Baseline.Final); }
				const size_t Pixel=(Extent/2*Extent+uint32(Extent*.275f))*4;
				for (uint32 C=0;C<4;++C)
				{
					const float Expected=C==3 ? 1.f : Mode==2 ? (C==2 ? 1.f : .5f) : Half(Baseline.HDR,Pixel+C)*(Mode==1 ? (C==0 ? .5f : C==2 ? 2.f : 1.f) : 1.f);
					EXPECT_NEAR(Half(Out.Input,Pixel+C),Expected,.002f);
					Measurements+=std::format("{},{},{},{},{},{},{},{}\n",Extent,EV,FXAA,Reverse,Mode,C,Expected,Half(Out.Input,Pixel+C));
					EXPECT_EQ(Half(Out.Input,C),Half(Baseline.HDR,C)); // Letterbox and alpha.
					if (C==3) EXPECT_EQ(Out.Final[Pixel+C],Baseline.Final[Pixel+C]);
					else { const double X=Expected*std::exp2(EV); const double L=std::clamp((X*(2.51*X+.03))/(X*(2.43*X+.59)+.14),0.,1.);
						const double SRGB=L<=.0031308 ? L*12.92 : 1.055*std::pow(L,1./2.4)-.055;
						EXPECT_NEAR(std::to_integer<int>(Out.Final[Pixel+C]),std::round(SRGB*255),1); }
				}
				if (Mode==2) { const size_t ClearPixel=(Extent/2*Extent+Extent/2)*4; EXPECT_EQ(Half(Out.Input,ClearPixel+1),0); EXPECT_EQ(Half(Out.Input,ClearPixel+2),0); }
				if (const auto* Directory=std::getenv("DURIN_MATERIAL_POSTPROCESS_EVIDENCE_DIR")) {
					const auto Name=std::format("{}-ev{}-fxaa{}-reverse{}-mode{}",Extent,EV,FXAA,Reverse,Mode);
					ASSERT_TRUE(FFileHelper::SaveArrayToFile(Out.Input,std::filesystem::path(Directory)/(Name+".rgba16f")));
					ASSERT_TRUE(FFileHelper::SaveArrayToFile(Out.Final,std::filesystem::path(Directory)/(Name+".rgba8"))); }
				if (Mode == 1) AcceptedPixels = std::move(Out.Final);
			}
			Publish(Programs[1], true);
			FlushRenderingCommands();
			FCapture Pending;
			Render(Extent, EV, FXAA, Reverse, Pending, EReadback::FinalOnly);
			EXPECT_TRUE(EffectPass(Pending));
			EXPECT_EQ(Pending.Final, AcceptedPixels);

			Publish(nullptr);
			FCapture Failed;
			Render(Extent, EV, FXAA, Reverse, Failed, EReadback::All);
			EXPECT_FALSE(EffectPass(Failed));
			EXPECT_EQ(Failed.Final, Baseline.Final);
			EXPECT_EQ(Failed.Input, Baseline.HDR);

			Publish(Programs[1]);
			FCapture Recovered;
			Render(Extent, EV, FXAA, Reverse, Recovered, EReadback::FinalOnly);
			EXPECT_TRUE(EffectPass(Recovered));
			EXPECT_EQ(Recovered.Final, AcceptedPixels);
			FCapture Debug;
			Render(Extent, EV, FXAA, Reverse, Debug, EReadback::GraphOnly, true);
			EXPECT_FALSE(EffectPass(Debug));
		}
		Publish(Programs[1]);
		EnqueueRenderCommand("CheckSplitPostProcessMaterialOutputs", [&](FRHICommandListImmediate& Commands) {
			constexpr uint32 EyeWidth = 64, Height = 64, Width = 2 * EyeWidth;
			const auto RenderSplit = [&](std::array<bool, 2> HasMaterial, FByteBuffer& Pixels) {
				FSceneViewFamily Family;
				Family.Scene = &*Scene;
				Family.bCaptureGraph = true;
				for (uint32 Eye = 0; Eye < 2; ++Eye)
				{
					FSceneViewInitOptions View;
					View.ViewFamily = &Family;
					View.UnconstrainedViewRect = {Eye * EyeWidth, 0, EyeWidth, Height};
					View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
					if (HasMaterial[Eye]) View.Settings.PostProcess.Material = Slot;
					AddSceneView(std::move(View));
				}
				const auto Target = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("SplitPostProcessOutput", Width, Height, EPixelFormat::SRGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy));
				ASSERT_TRUE(Target);
				ASSERT_TRUE(PrepareQualificationView(Renderer, Commands, Family, Target));
				FGeometryQualificationFrame Frame(Commands);
				Renderer.BeginFrame_RenderThread(Commands);
				const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
				ASSERT_EQ(Result.Result, ERenderViewResult::Success);
				ASSERT_TRUE(Result.GraphCapture);
				const auto& Resources = Result.GraphCapture->Resources;
				for (uint32 Eye = 0; Eye < 2; ++Eye)
				{
					const auto Output = std::ranges::find(Resources, std::format("View[{}]/Material.PostProcessOutput", Eye),
						&FRDGResourceCapture::Name);
					if (!HasMaterial[Eye]) { EXPECT_EQ(Output, Resources.end()); continue; }
					ASSERT_NE(Output, Resources.end());
					EXPECT_FALSE(Output->bExternal);
					EXPECT_EQ(Output->TextureExtent, FIntPoint(Width, Height));
				}
				ReadGeometryTexture(Commands, Target, Pixels);
			};
			FByteBuffer LeftOnly, Both;
			RenderSplit({true, false}, LeftOnly);
			RenderSplit({true, true}, Both);
			SaveEvidence("split-both.rgba8", Both);
			ASSERT_EQ(LeftOnly.size(), Width * Height * 4u);
			ASSERT_EQ(Both.size(), LeftOnly.size());
			bool bRightChanged = false;
			for (uint32 Y = 0; Y < Height; ++Y)
			{
				const auto Row = size_t(Y) * Width * 4;
				const auto Left = std::span(LeftOnly).subspan(Row, Width * 4);
				const auto Pair = std::span(Both).subspan(Row, Width * 4);
				EXPECT_TRUE(std::ranges::equal(Left.first(EyeWidth * 4), Pair.first(EyeWidth * 4)));
				bRightChanged |= !std::ranges::equal(Left.last(EyeWidth * 4), Pair.last(EyeWidth * 4));
			}
			EXPECT_TRUE(bRightChanged);
		});
		FlushRenderingCommands();
		FCapture WithoutBloom, WithBloom, DebugWithoutBloom, DebugWithBloom;
		Render(64, 2, false, false, WithoutBloom, EReadback::All);
		Render(64, 2, false, false, WithBloom, EReadback::All, false, true);
		const auto& Passes = WithBloom.Graph.Passes;
		const auto MaterialPass = std::ranges::find(Passes, "Scene.PostProcessMaterial", &FRDGPassCapture::Name);
		const auto ExtractPass = std::ranges::find(Passes, "Scene.Bloom.Extract", &FRDGPassCapture::Name);
		const auto DisplayPass = std::ranges::find(Passes, "Scene.PostProcess", &FRDGPassCapture::Name);
		ASSERT_NE(DisplayPass, Passes.end());
		EXPECT_LT(MaterialPass, ExtractPass);
		EXPECT_LT(ExtractPass, DisplayPass);
		const auto CheckDisplayInputs = [](const FRDGCapture& Graph, bool bBloom) {
			const auto Display = std::ranges::find(Graph.Passes, "Scene.PostProcess", &FRDGPassCapture::Name);
			ASSERT_NE(Display, Graph.Passes.end());
			for (const auto Name : {"SceneColor", "Bloom"})
			{
				const auto Field = std::ranges::find_if(Graph.Parameters, [&](const FRDGParameterCapture& P) {
					return P.PassDeclarationIndex == Display->DeclarationIndex && P.ShaderBindingName == Name;
				});
				ASSERT_NE(Field, Graph.Parameters.end()) << Name;
				EXPECT_EQ(Field->Kind, ERDGParameterMemberKind::TextureSRV);
				EXPECT_EQ(Field->bPresent, bBloom || std::string_view(Name) == "SceneColor");
				if (Field->bPresent)
					EXPECT_EQ(Field->TextureRange, (FRHITextureSubresourceRange{ERHITextureAspect::Color, 0, 1, 0, 1}));
			}
		};
		CheckDisplayInputs(WithoutBloom.Graph, false);
		CheckDisplayInputs(WithBloom.Graph, true);
		EXPECT_EQ(WithBloom.Input, WithoutBloom.Input);
		ASSERT_EQ(WithBloom.Final.size(), 64u * 64u * 4u);
		ASSERT_EQ(WithoutBloom.Final.size(), WithBloom.Final.size());
		EXPECT_NE(WithBloom.Final, WithoutBloom.Final);
		EXPECT_TRUE(std::equal(WithBloom.Final.begin(), WithBloom.Final.begin() + 64 * 4, WithoutBloom.Final.begin()));
		Render(64, 2, false, false, DebugWithoutBloom, EReadback::FinalOnly, true);
		Render(64, 2, false, false, DebugWithBloom, EReadback::FinalOnly, true, true);
		EXPECT_EQ(DebugWithBloom.Final, DebugWithoutBloom.Final);
		EXPECT_EQ(std::ranges::find(DebugWithBloom.Graph.Passes, "Scene.Bloom.Extract", &FRDGPassCapture::Name),
			DebugWithBloom.Graph.Passes.end());
		FCapture BaselineBloom;
		Slot.reset();
		Render(64, 2, false, false, BaselineBloom, EReadback::GraphOnly, false, true);
		const auto CopyCount = [](const FCapture& Capture) {
			return std::ranges::count(Capture.Graph.Passes, "Scene.PostProcessMaterial.CopyInput", &FRDGPassCapture::Name);
		};
		EXPECT_EQ(CopyCount(WithBloom), 0);
		EXPECT_EQ(CopyCount(BaselineBloom), 0);
		EXPECT_FALSE(EffectPass(BaselineBloom));
		SaveEvidence("bloom-accepted.rgba8", WithBloom.Final);
		if (const auto* Directory=std::getenv("DURIN_MATERIAL_POSTPROCESS_EVIDENCE_DIR")) ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Measurements)),std::filesystem::path(Directory)/"postprocess.csv"));
		EnqueueRenderCommand("PostProcessRemoveInputs", [&](FRHICommandListImmediate&) {
			FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(8041));
			FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(8040));
		});
		FlushRenderingCommands();
	}
	CollectGarbage(EObjectFlags::Standalone); FlushRenderingCommands();
}

TEST(FInstancedLevelTests, ReopensSandboxInstancesAndDrawsFromAuthoredCameras)
{
	using namespace Durin;
	using namespace Durin::Tests;
	InitializeDObjectSystem();
	Testing::FScopedMountRegistryFixture OriginalMounts;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	const auto Defaults = FMountPaths::GetRegisteredMountPoints();
	std::vector<FMountPoint> Mounts(Defaults.begin(), Defaults.end());
	std::erase_if(Mounts, [](const auto& Mount) { return Mount.VirtualRoot == "/Game/"; });
	Mounts.push_back({.VirtualRoot = "/Game/", .Owner = EMountOwner::ActiveProject,
		.Root = std::filesystem::path(FPaths::RootDir()) / "Sandbox", .ContentPath = "Content",
		.bAutoScan = true, .Dependencies = {"/Engine/"}});
	Testing::FScopedMountRegistryFixture Sandbox(Mounts);
	ASSERT_TRUE(Sandbox.IsValid()) << Sandbox.GetError();
	ASSERT_TRUE(InitializeAssetRuntime());
	ASSERT_TRUE(RefreshTestAssetRegistry());
	FModuleManager::Get().LoadModuleChecked("AssetForgeBuiltins");
	FModuleManager::Get().LoadModuleChecked("MeshBuilder");
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	FModuleManager::Get().LoadModuleChecked("RenderCore");
	Durin::Testing::InitializeTestRHI(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("InstancedLevel");
	Lifecycle.Start(Renderer);
	FGeometryRendererCleanup RendererCleanup(Lifecycle);
	ASSERT_TRUE(DMaterial::InitDefaultMaterials());
	struct FDefaultCleanup { ~FDefaultCleanup() { DMaterial::ShutdownDefaultMaterials(); } } DefaultCleanup;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/Game/Levels/GPUInstanceCulling64", Path));
	std::optional<UnifiedError::FError> Error;
	auto* World = LoadObject<DWorld>(Testing::MakePackageLeafAssetObjectPathForTests(Path), nullptr, &Error);
	ASSERT_TRUE(World) << (Error ? Error->ToString() : "");
	auto* Level = World->GetPersistentLevel();
	ASSERT_TRUE(Level);
	auto* Boxes = Level->FindActorByName("Boxes");
	ASSERT_TRUE(Boxes);
	ASSERT_EQ(Boxes->GetComponents().size(), 1u);
	auto* ISM = Boxes->FindComponentByClass<DInstancedStaticMeshComponent>();
	ASSERT_TRUE(ISM);
	auto* Mesh = ISM->GetStaticMesh();
	ASSERT_TRUE(Mesh);
	Mesh->RequestRenderDataAndResources();
	FinishTestAssetCompilation(*Mesh);
	Mesh->RequestRenderDataAndResources();
	FlushRenderingCommands();
	struct FMeshCleanup { DStaticMesh* Mesh; ~FMeshCleanup() { Mesh->ReleaseResources(); FlushRenderingCommands(); } } MeshCleanup{Mesh};
	auto Proxy = ISM->CreateSceneProxy();
	ASSERT_NE(dynamic_cast<FInstancedStaticMeshSceneProxy*>(Proxy.get()), nullptr);
	const auto Instances = ISM->GetRenderInstances();
	ASSERT_TRUE(Instances);
	ASSERT_EQ(Instances->size(), 64u);
	const auto MeshBounds = Mesh->GetLOD0LocalBounds();
	ASSERT_TRUE(MeshBounds);
	FBox ExpectedBounds;
	for (uint32 I = 0; I < Instances->size(); ++I)
	{
		SCOPED_TRACE(I);
		FStaticMeshRenderInstance Expected{.Id = I + 1};
		Expected.LocalToPrimitive = Math::ScaleMatrix(FVector3(0.4 / Mesh->GetNormalizedSize()));
		Expected.LocalToPrimitive[3] = FVector4(0, (I % 2 ? -7.0 : 7.0) + 0.6 * ((I / 2) % 4), 0.6 * (I / 8) - 2.1, 1);
		Expected.CustomData.Values[0] = float(I + 1) / 64;
		EXPECT_EQ((*Instances)[I], Expected);
		const auto Bounds = TransformPrimitiveBounds(*MeshBounds, Expected.LocalToPrimitive);
		ExpectedBounds.AddPoint(Bounds.Min);
		ExpectedBounds.AddPoint(Bounds.Max);
	}
	EXPECT_EQ(Proxy->GetLocalBounds().Min, ExpectedBounds.Min);
	EXPECT_EQ(Proxy->GetLocalBounds().Max, ExpectedBounds.Max);
	FSceneTestOwner Scene;
	World->InitWorld();
	World->SetRenderScene(&*Scene);
	struct FWorldCleanup
	{
		DWorld* World;
		~FWorldCleanup()
		{
			World->DeactivatePersistentLevel();
			World->SetRenderScene(nullptr);
			World->CleanupWorld();
		}
	} WorldCleanup{World};
	ASSERT_TRUE(World->ActivatePersistentLevel());
	FlushRenderingCommands();
	FByteBuffer DirectPixels;
	for (const auto& [Name, GPU, ExpectedVisible] : {std::tuple{"AllVisible", false, 64u},
		std::tuple{"AllVisible", true, 64u}, std::tuple{"AllCulled", true, 0u}})
	{
		SCOPED_TRACE(testing::Message() << Name << " GPU=" << GPU);
		const auto* Actor = Cast<ACameraActor>(Level->FindActorByName(Name));
		ASSERT_TRUE(Actor);
		const auto* Camera = Actor->GetCameraComponent();
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = 320;
		View.UnconstrainedViewRect.Height = 180;
		View.ViewLocation = Camera->GetWorldLocation();
		View.ViewMatrix = Camera->GetViewMatrix();
		View.ProjectionMatrix = Camera->GetProjectionMatrix(320.f / 180.f);
		FSceneViewRenderOptions Options;
		Options.bEnableGPUCulling = GPU;
		FInstanceCullingCapture Capture;
		FByteBuffer Pixels;
		const auto Result = RenderPreparedGeometryView(Renderer, *Scene, View,
			FRHITextureCreateDesc::Create2D("InstancedLevel", 320, 180, EPixelFormat::SRGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy),
			{}, [&](FRHICommandListImmediate& Commands, FRHITexture* Target) {
				ReadGeometryTexture(Commands, Target, Pixels);
			}, {.Options = Options, .CullingCapture = &Capture});
		ASSERT_EQ(Result, ERenderViewResult::Success);
		EXPECT_EQ(Capture.LocalDirectDraws, 0u);
		EXPECT_EQ(Capture.IndirectDraws, 1u);
		ASSERT_EQ(Pixels.size(), 320u * 180u * 4u);
		if (!GPU)
		{
			DirectPixels = std::move(Pixels);
			continue;
		}
		if (ExpectedVisible) EXPECT_EQ(Pixels, DirectPixels);
		else EXPECT_NE(Pixels, DirectPixels);
		const auto Counts = ReadVisibilityCounts(Capture);
		ASSERT_TRUE(Counts);
		EXPECT_EQ(Counts->Candidates, 64u);
		EXPECT_EQ(Counts->Visible, ExpectedVisible);
		EXPECT_EQ(Counts->Culled, 64u - ExpectedVisible);
	}
}
