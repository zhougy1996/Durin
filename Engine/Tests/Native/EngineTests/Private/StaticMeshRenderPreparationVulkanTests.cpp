#include "UnitOrthoCameraTestSupport.h"
#include "PipelineStateCache.h"
#include "NativeCookFixture.h"
#include "Materials/MaterialUniformTestSupport.h"
#include "AssetForgeBuiltinsEnvironment.h"
#include "NativeTestEnvironments.h"
#include "EngineTestEnvironment.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeRenderingEnvironment.h"
#include "RenderingTest.h"
#include "RenderTracing.h"
#include <iomanip>
#include "NativeTaskEnvironment.h"
#include "RHIGlobals.h"
#include "../../MaterialTestCompilation.h"
#include "RHITransition.h"
#include "ShaderCore.h"
#include "Tasks/TaskScheduler.h"
#include "Tasks/Task.h"
#include "GeometryDepthCaptureTestSupport.h"
#include "MaterialRenderProxyUpdateTestSupport.h"
#include "DObject/Package.h"
#include "Hash/XxHash.h"
#include "Threading/ThreadEvent.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionScene.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "StaticMeshRenderPreparationTestSupport.h"
#include "StaticMeshTestAccess.h"
#include "PSOPrecache.h"
#include "PSOPrecacheComponent.h"
#include "Renderers/ForwardLighting.h"
#include "Renderers/MeshPassProcessor.h"
#include "PSOPrecacheMaterial.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialProgramCompiler.h"
#include "GeometrySubmissionTestSupport.h"
#include "QualificationViewPreparation.h"
#include "Texture/Texture2D.h"
#include "Texture/TextureCube.h"
#include "PBRLighting.h"
#include "Actors/SkyLightActor.h"
#include "Components/SkyLightComponent.h"
#include <glm/gtc/packing.hpp>
#include "Asset/AssetCompilingManager.h"
#include "LightSceneTestSupport.h"
#include "Renderers/MeshPassTypes.h"
#include "Renderers/RendererProfilingSamples.h"
#include "ShaderBuild/ShaderPaths.h"
#include "Shader/IShaderBuildModule.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "Misc/FileHelper.h"
#include "Renderers/SceneVisibility.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/DirectionalShadowView.h"
#include "Renderers/DirectionalShadowRenderer.h"
#include "SceneView.h"
#include "Asset/PackageSerialization.h"
#include "Asset/CookedMeshLoadManager.h"
#include "Asset/CookedMeshLoadManagerPrivate.h"
#include "StaticMesh/StaticMeshLoadUpdate.h"
#include "Asset/Load.h"
#include "Asset/AssetCook.h"
#include "Components/StaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "InstanceUniformShaderParameters.h"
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
#include "Asset/Cook.h"
#include "AssetRegistry/Catalog.h"
#include "AssetRegistry/Scan.h"
#include "DObject/DObjectGlobals.h"
#include "Rendering/SplineMeshSceneProxy.h"
#include "RenderResource.h"
#include "UniformBuffer.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "Rendering/InstancedStaticMeshSceneProxy.h"
#include "Rendering/MeshBatch.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Rendering/MeshGeometryRecord.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialRenderProxy.h"
#include "Math/Operations.h"
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"
#include "NativeTestSupport.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "RendererModule.h"
#include "Resources/RendererResourceCoordinator.h"
#include "Rendering/StaticMeshBatchPublication.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/DirectionalShadowRendering.h"
#include "SceneTestAccess.h"
#include "SceneInfo.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshBuild.h"
#include "StaticMesh/StaticMeshResources.h"
#include <barrier>
#include <gtest/gtest.h>
#include <vulkan/vulkan.hpp>
#include "VulkanRHIPrivate.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "GeometryViewTestSupport.h"

namespace Durin::Tests
{
	DURIN_IMPLEMENT_MESH_MATERIAL_SHADER(FQualificationVertexShader);
	DURIN_IMPLEMENT_MESH_MATERIAL_SHADER(FForwardQualificationVertexShader);
	static const FMeshMaterialShaderPass QualificationPasses(*GetQualificationType(), FQualificationVertexShader::StaticType(), 15);
	static const FMeshMaterialShaderPass ForwardPasses(*GetForwardQualificationType(), FForwardQualificationVertexShader::StaticType(), 13);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDepthCaptureVertexShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDepthCaptureFragmentShader);
}

namespace Durin::Tests
{
	class FGeometryQualificationEnvironment final : public FMeshShaderEnvironment
	{
	public:
		FGeometryQualificationEnvironment() : FMeshShaderEnvironment({.bGameThreadExecutor = true}) {}

		auto SetUp() -> void override
		{
			const auto Root = Testing::CreateTestFixtureDirectory("GeometryQualification");
			std::filesystem::create_directories(Root / "Source");
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(
				std::as_bytes(std::span(DepthCaptureSource)), Root / "Source/Depth.slang"));
			FShaderPaths::RegisterMountPoint("/GeometryQualification/",
				(Root / "Source").generic_string(), (Root / "Cache").generic_string());
			ASSERT_NO_FATAL_FAILURE(FMeshShaderEnvironment::SetUp());
		}
	};

	static Durin::Testing::TTestEnvironments<Durin::Testing::FDerivedDataCacheEnvironment,
		FGeometryQualificationEnvironment, Durin::Testing::FAssetForgeBuiltinsEnvironment> Environments;
}

namespace
{
	using namespace Durin::Tests::Preparation;

	auto MakeOrthographicView(double HalfExtent) -> Durin::FSceneView
	{
		Durin::FSceneView View;
		View.ProjectionMatrix = Durin::FMatrix(0.0);
		View.ProjectionMatrix[1][0] = 1.0 / HalfExtent;
		View.ProjectionMatrix[2][1] = -1.0 / HalfExtent;
		View.ProjectionMatrix[0][2] = -0.1;
		View.ProjectionMatrix[3][2] = 1.1;
		View.ProjectionMatrix[3][3] = 1.0;
		View.ViewProjectionMatrix = View.ProjectionMatrix;
		View.ViewRect.Width = 800;
		View.ViewRect.Height = 800;
		return View;
	}

	auto MakeMultiLODRenderData()
		-> std::unique_ptr<Durin::FStaticMeshRenderData>
	{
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
	CookedComponentProxyConvergesFromCpuReadyGpuQueuedWithoutMutation)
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
			const auto& Infos = Scene.GetPrimitiveSceneInfos();
			ASSERT_EQ(Infos.size(), 1u);
			const auto& List = Infos.front()->GetStaticMeshes();
			ASSERT_TRUE(List);
			EXPECT_EQ(std::ranges::count_if(List->Meshes, [](const auto& Mesh) { return Mesh.bUseForMaterial; }), 4);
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
	Rendering.reset();
	Durin::ShutdownAssetRuntime();
	Durin::CollectGarbage(Durin::EObjectFlags::NoFlags);
	Durin::Testing::RemoveTestWorkDirectory(Root);
	ASSERT_TRUE(Durin::InitializeAssetRuntime());
}

using FStaticMeshRenderPreparationVulkanTests = Durin::Testing::FRenderingTest;

TEST_F(FStaticMeshRenderPreparationVulkanTests, SharedStaticCommandsRetainPipelinesUntilTheLastSourceIsRemoved)
{
	using namespace Durin;
	using namespace RendererPrivate;
	auto Data = MakeRenderData();
	Data->LODResources.front().Sections.resize(1);
	FReleaseMesh Release{*Data};
	FSceneTestOwner Scene;
	EnqueueRenderCommand("InitSharedMesh", [&](FRHICommandListImmediate& Commands) {
		ASSERT_TRUE(Data->InitResources(Commands));
	});
	FlushRenderingCommands();
	auto* Shared = MakeMaterial(EMaterialBlendMode::Opaque);
	auto* Other = MakeMaterial(EMaterialBlendMode::Opaque, true);
	for (uint32 Id = 1; Id <= 3; ++Id)
		FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(Id),
			std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector{Id == 3 ? Other : Shared}), FMatrix(1.0));

	FSceneViewInitOptions View;
	View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = 64;
	View.Settings.Mode.RenderMode = ERenderMode::Unlit;
	View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
	const auto Target = FRHITextureCreateDesc::Create2D("SharedMesh", 64, 64, EPixelFormat::SRGBA8_UNORM)
		.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource);
	ASSERT_EQ(RenderPreparedGeometryView(Rendering->GetRenderer(), *Scene, View, Target), ERenderViewResult::Success);

	const auto Select = [&](uint32 Id) {
		const auto& Owners = Scene->GetPrimitiveSceneInfos();
		const auto It = std::ranges::find(Owners, FPrimitiveComponentId(Id), &FPrimitiveSceneInfo::GetId);
		if (It == Owners.end() || !(*It)->GetStaticMeshes()) return FSelectedStaticCommand{};
		return Scene->SelectStaticCommand(**It, *(*It)->GetStaticMeshes(), 0, EMeshPipelinePass::Forward);
	};
	FGraphicsMinimalPipelineStateId Pipeline;
	EnqueueRenderCommand("CheckSharedMeshCommands", [&](FRHICommandListImmediate&) {
		const auto First = Select(1);
		ASSERT_TRUE(First.Command);
		ASSERT_NE(First.Source.StateBucketId, INDEX_NONE);
		EXPECT_EQ(First.Command, Select(2).Command);
		Pipeline = First.Command->CachedPipelineId;
		ASSERT_TRUE(Select(3).Command);
		Other->ReleaseRHI();
		EXPECT_FALSE(Select(3).Command);
		EXPECT_EQ(Select(1).Command, First.Command);
	});
	FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(1));
	EnqueueRenderCommand("ResetBeforePackedRemoval", [&](FRHICommandListImmediate&) {
		const auto& Packed = Scene->GetPrimitiveSceneInfos();
		ASSERT_EQ(Packed.size(), 3u);
		EXPECT_FALSE(Select(1).Command);
		const auto Live = Select(2);
		ASSERT_TRUE(Live.Command);
		EXPECT_EQ(Live.Command->CachedPipelineId, Pipeline);
		EXPECT_TRUE(Pipeline.Resolve());
		Scene->ResetCachedMeshDrawCommands();
		EXPECT_FALSE(Pipeline.Resolve());
		Scene->UpdateAllPrimitiveSceneInfos();
		EXPECT_EQ(Packed.size(), 2u);
		EXPECT_EQ(Scene->UpdateStaticMeshes().size(), 2u);
		EXPECT_TRUE(Scene->UpdateStaticMeshes().empty());
	});
	FlushRenderingCommands();
}

TEST_F(FStaticMeshRenderPreparationVulkanTests, QualifiesIndependentMultiBatchGeometryAndFactory)
{
	using namespace Durin;
	using namespace Durin::Tests;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());

	auto& Renderer = Rendering->GetRenderer();
	Durin::Testing::FEngineTestEnvironment EngineEnv;
	ASSERT_TRUE(EngineEnv.InitForRendering(Renderer));
	FSceneTestOwner Owner;
	auto& Scene = *Owner;
	const auto Opaque = MakeMaterial(EMaterialBlendMode::Opaque, true);
	const auto Masked = MakeMaterial(EMaterialBlendMode::Masked, true);
	std::array<FProceduralGeometry, 2> Geometries;
	std::shared_ptr<const FMaterialShaderMap> Authored;
	EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& CommandList) {
		const auto* Surface = Opaque->GetMaterialNoFallback(Opaque->GetFeatureLevel());
		ASSERT_TRUE(Surface);
		Authored = Surface->GetRenderingThreadShaderMap();
		// Keep the entry-point collision that previously substituted the
		// generated Local vertex stage for this independent factory's shader.
		for (const auto& Proxy : {Opaque, Masked})
		{
			const auto* Material = Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel());
			ASSERT_TRUE(Material && Material->GetRenderingThreadShaderMap());
			const auto& Program = *Material->GetRenderingThreadShaderMap();
			const auto& Type = FQualificationVertexShader::StaticType();
			ASSERT_TRUE(Program.FindShaderIndex(Type, GetQualificationType(), 0));
			ASSERT_TRUE(Program.FindShaderIndex(Type, GetQualificationType(), 1));
			EXPECT_FALSE(Program.FindShaderIndex(Type, GetForwardQualificationType(), 0));
			EXPECT_FALSE(Program.FindShaderIndex(Type, GetQualificationType(), 2));
			ASSERT_TRUE(std::ranges::any_of(Program.CompiledShaders,
				[](const FShaderCode& Shader) {
					return Shader->Frequency == EShaderFrequency::Vertex
						&& Shader->SourceEntryPoint == FQualificationVertexShader::StaticType().GetEntryPoint();
				}));
		}
		Geometries[0] = FProceduralGeometry::Create(CommandList, 1, false);
		Geometries[1] = FProceduralGeometry::Create(CommandList, 2, true,
			ETestTriangleLayout::SideBySide, {0.05f, 0.0f, 0.0f, 0.8f});
	});
	FlushRenderingCommands();
	EnqueueRenderCommand("QualificationVertexPermutations", [&](FRHICommandListImmediate&) {
		ASSERT_TRUE(Authored);
		std::array<FShaderRHIRef, 2> Vertices;
		for (uint32 Index = 0; Index < Vertices.size(); ++Index)
		{
			FMaterialShaderTypes Types;
			Types.AddShaderType(&FQualificationVertexShader::StaticType(), Index);
			FMaterialShaders Stages;
			ASSERT_TRUE(Authored->TryGetShaders(Types, GetQualificationType(), Stages));
			auto* Vertex = Stages.GetMeshShader(EShaderFrequency::Vertex);
			ASSERT_TRUE(Vertex);
			EXPECT_EQ(Vertex->GetPermutationId(), Index);
			Vertices[Index] = Vertex->GetOrCreateRHIShader();
			ASSERT_TRUE(Vertices[Index]);
		}
		EXPECT_NE(Vertices[0]->GetHash(), Vertices[1]->GetHash());
	});
	FlushRenderingCommands();
	for (size_t I = 0; I < Geometries.size(); ++I)
	{
		auto Proxy = std::make_unique<FProceduralProxy>();
		Proxy->Geometry = Geometries[I]; Proxy->Materials = {Opaque, Masked}; Proxy->bReverse = I == 1;
		FSceneInterfaceTestAccess::AddPrimitiveProxy(Scene, FPrimitiveComponentId(100 + I), std::move(Proxy), FMatrix(1.0));
	}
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
	Durin::Tests::SetUnitOrthoCamera(View);
	for (auto Mode : {ERenderMode::Unlit, ERenderMode::Lit})
	{
		View.Settings.Mode.RenderMode = Mode;
		std::array<FByteBuffer, 2> Pixels;
		for (size_t I = 0; I < 2; ++I)
		{
			const auto Desc = FRHITextureCreateDesc::Create2D("GeometryParity", 1920, 1080, EPixelFormat::SRGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
			const auto Result = RenderPreparedGeometryView(Renderer, I == 0 ? *ReferenceOwner : *DeformedOwner,
				View, Desc, {}, [&](FRHICommandListImmediate& Commands, FRHITexture* Target) {
				ReadGeometryColor(Commands, Target, Pixels[I]);
			});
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
	}

	ReferenceOwner.Reset(); DeformedOwner.Reset();
	Owner.Reset();
	FlushRenderingCommands();
	Geometries = {};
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

TEST_F(FStaticMeshRenderPreparationVulkanTests, SplineMirrorsMatchStaticTransformsAndRecoverAfterDeformation)
{
	using namespace Durin;
	using namespace Durin::Tests;
	if (!FAssetCompilingManager::Get().IsAcceptingRequests())
		InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
	{
		TStrongObjectPtr<DMaterial> SingleSided(NewObject<DMaterial>());
		TStrongObjectPtr<DMaterial> TwoSided(NewObject<DMaterial>());
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_BaseColor).SetConstant({0.8f, 0.2f, 0.1f});
		Outputs.Get(EMaterialProperty::MP_EmissiveColor).SetConstant({0.4f, 0.1f, 0.05f});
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
			Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
			ASSERT_EQ(Material->GetMaterialResourceStatus().State, EMaterialResourceState::Ready);
		}
		auto Data = MakeRenderData();
		Data->LODResources[0].Sections.resize(1);
		Data->RecalculateBounds();
		FReleaseMesh ReleaseMesh{*Data};
		EnqueueRenderCommand("InitializePreparedStaticMeshResources", [&](FRHICommandListImmediate& Commands) {
			ASSERT_TRUE(Data->InitResources(Commands));
		});
		FlushRenderingCommands();
		FSceneTestOwner Reference, Spline;
		auto Render = [&](FScene* Scene, ERenderMode Mode, FByteBuffer& Pixels) {
			FSceneViewInitOptions View;
			View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = 96;
			View.Settings.Mode.RenderMode = Mode;
			View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
			const auto Result = RenderPreparedGeometryView(Renderer, *Scene, View,
				FRHITextureCreateDesc::Create2D("SplineMirrorRegression", 96, 96, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy),
				{}, [&](FRHICommandListImmediate& Commands, FRHITexture* Target) {
					ReadGeometryColor(Commands, Target, Pixels);
				});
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
						std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<Durin::FMaterialRenderProxy*>{Material}), StaticTransform));
					ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Spline, FPrimitiveComponentId(602),
						std::make_unique<FSplineMeshSceneProxy>(Data.get(), std::vector<Durin::FMaterialRenderProxy*>{Material}, Dynamic), World));
					FlushRenderingCommands();
					for (const auto Mode : {ERenderMode::Unlit, ERenderMode::Lit})
					{
						FByteBuffer A, B;
						Render(Reference.Get(), Mode, A);
						Render(Spline.Get(), Mode, B);
						ASSERT_EQ(A.size(), 96u * 96u * 4u);
						EXPECT_EQ(A, B);
						if (Mode != ERenderMode::Lit) continue;
						if (bTwoSided && WorldSide > 0 && Scale.x > 0 && Scale.y > 0)
						{
							auto Narrow = Dynamic;
							Narrow.Params.EndScale = FVector2(0.5, 0.5);
							Spline->UpdateSplineMeshDynamicData(FPrimitiveComponentId(602), Narrow);
							FByteBuffer Deformed, Restored;
							Render(Spline.Get(), Mode, Deformed);
							EXPECT_NE(Deformed, B);
							Spline->UpdateSplineMeshDynamicData(FPrimitiveComponentId(602), Dynamic);
							Render(Spline.Get(), Mode, Restored);
							EXPECT_EQ(Restored, B);
						}
					}
				}
	}
}

TEST_F(FStaticMeshRenderPreparationVulkanTests, HitProxyIdsRespectDepthBackgroundAndVisibility)
{
	using namespace Durin;
	auto& Renderer = Rendering->GetRenderer();
	auto Data = MakeMultiLODRenderData();
	const auto Material = MakeMaterial(EMaterialBlendMode::Opaque, true);
	FReleaseMesh ReleaseMesh{*Data};
	FSceneTestOwner Owner;
	auto& Scene = *Owner;
	EnqueueRenderCommand("InitializePreparedStaticMeshResources", [&](FRHICommandListImmediate& Commands) {
		ASSERT_TRUE(Data->InitResources(Commands));
	});
	FlushRenderingCommands();
	FSceneInterfaceTestAccess::AddPrimitiveProxy(Scene, FPrimitiveComponentId(501),
		std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxy*>{Material}), FMatrix(1.0));
	FMatrix FarTransform(1.0);
	FarTransform[3][0] = 2.0;
	FSceneInterfaceTestAccess::AddPrimitiveProxy(Scene, FPrimitiveComponentId(502),
		std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxy*>{Material}), FarTransform);
	FHitProxyRenderRequest Request;
	Request.View.ProjectionMatrix = FMatrix(0.0);
	Request.View.ProjectionMatrix[1][0] = 0.5;
	Request.View.ProjectionMatrix[2][1] = -0.5;
	Request.View.ProjectionMatrix[0][2] = -0.1;
	Request.View.ProjectionMatrix[3][2] = 1.1;
	Request.View.ProjectionMatrix[3][3] = 1.0;
	Request.View.ViewProjectionMatrix = Request.View.ProjectionMatrix;
	Request.View.ViewRect.Width = Request.View.ViewRect.Height = 64;
	Request.View.Settings.Mode.LODMode = EViewLODMode::ForceLOD0;
	Request.Primitives = {{501, {0xabcdef12}}, {502, {17}}};
	float CenterDistance = 0.0f;
	bool bSubmitDuplicate = true;
	std::shared_ptr<const FHitProxyMap> LastMap, SameFrameMap;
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
						EXPECT_FALSE(Renderer.RenderHitProxies(Commands, &Scene, Invalid));
					}
					auto Remapped = Request;
					std::swap(Remapped.Primitives[0].Id, Remapped.Primitives[1].Id);
					SameFrameMap = Renderer.RenderHitProxies(Commands, &Scene, Remapped);
				}

				Commands.GetExecutor().SubmitEndFrame();
			});
			FlushRenderingCommands();
			if (LastMap && (!bSubmitDuplicate || SameFrameMap)) break;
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
	ASSERT_TRUE(SameFrameMap); // Further GPU work in this frame remains valid after the blocking readback.
	EXPECT_NE(SameFrameMap, InitialMap);
	FHitProxyPixel SameFramePixel;
	ASSERT_TRUE(SameFrameMap->ReadPixel(32, 32, SameFramePixel));
	EXPECT_EQ(SameFramePixel.Id.Value, 17u);
	// A missing index buffer on another primitive must not invalidate the hit map.
	{
		auto Incomplete = std::make_unique<Durin::Tests::FProceduralProxy>();
		EnqueueRenderCommand("PrepareIncompletePickingMesh", [&](FRHICommandListImmediate& Commands) {
			Incomplete->Geometry = Durin::Tests::FProceduralGeometry::Create(Commands, 1, false);
		});
		FlushRenderingCommands();
		Incomplete->Geometry.Indices.Buffer = nullptr;
		Incomplete->ElementsPerBatch = {1, 0};
		Incomplete->Materials = {Material, Material};
		FSceneInterfaceTestAccess::AddPrimitiveProxy(Scene, FPrimitiveComponentId(503), std::move(Incomplete), FMatrix(1.0));
		EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
		FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, FPrimitiveComponentId(503));
		FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);
	}
	Request.Primitives.erase(Request.Primitives.begin());
	EXPECT_EQ(CaptureCenter(), 0u); // The unmapped front surface still occludes 502.
	Request.Primitives.push_back({501, {93}});
	EXPECT_EQ(CaptureCenter(), 93u);
	Request.Primitives = {{501, {0xabcdef12}}, {502, {17}}};
	ASSERT_TRUE(InitialMap->ReadPixel(32, 32, SameFramePixel));
	EXPECT_EQ(SameFramePixel.Id.Value, 0xabcdef12u);
	Request.View.ViewRect.Width = Request.View.ViewRect.Height = 32;
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	Request.View.ViewRect.Width = Request.View.ViewRect.Height = 64;
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	const float OriginDistance = CenterDistance;
	Scene.UpdatePrimitiveTransform(FPrimitiveComponentId(501), Math::TranslationMatrix(FVector3(0.0, 10.0, 0.0)));
	EXPECT_EQ(CaptureCenter(), 17u);
	Scene.UpdatePrimitiveTransform(FPrimitiveComponentId(501), FMatrix(1.0));
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	const auto BeforeVisibilityChange = LastMap;
	Scene.UpdatePrimitiveVisibility(FPrimitiveComponentId(501), false);
	EXPECT_EQ(CaptureCenter(), 17u);
	EXPECT_NE(LastMap, BeforeVisibilityChange);
	FHitProxyPixel PreviousPixel;
	ASSERT_TRUE(BeforeVisibilityChange->ReadPixel(32, 32, PreviousPixel));
	EXPECT_EQ(PreviousPixel.Id.Value, 0xabcdef12u);
	Scene.UpdatePrimitiveVisibility(FPrimitiveComponentId(501), true);
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	// Draws with the same material retain distinct request IDs.
	FMatrix SideTransform = FarTransform;
	SideTransform[3][1] = 2.0;
	FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(502),
		std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxy*>{Material}), SideTransform);
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	FHitProxyPixel SidePixel;
	ASSERT_TRUE(LastMap->ReadPixel(56, 32, SidePixel));
	EXPECT_EQ(SidePixel.Id.Value, 17u);
	FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(502),
		std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxy*>{Material}), FarTransform);
	// A finite double inverse can overflow the GPU record. Keep the drawable sibling.
	const std::array Rows{
		FStaticMeshRenderInstance{9, Math::ScaleMatrix(FVector3(1e-40, 1e20, 1e20)), {}},
		FStaticMeshRenderInstance{3, FMatrix(1.0), {}}};
	FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(501),
		std::make_unique<FInstancedStaticMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxy*>{Material},
			FStaticMeshRenderInstances::TryCreate(Rows).value()), FMatrix(1.0));
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	const FVector3 LargeOrigin{1099511627776.0, -1099511627776.0, 1099511627776.0};
	const FMatrix LargeTranslation = Math::TranslationMatrix(LargeOrigin);
	FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(501),
		std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxy*>{Material}), LargeTranslation);
	FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(502),
		std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxy*>{Material}), LargeTranslation * FarTransform);
	Request.View.ViewLocation = LargeOrigin;
	Request.View.ViewMatrix = Math::TranslationMatrix(-LargeOrigin);
	Request.View.ViewProjectionMatrix = Request.View.ProjectionMatrix * Request.View.ViewMatrix;
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	EXPECT_NEAR(CenterDistance, OriginDistance, 1.0e-4f);
	// Restore the origin for the existing depth, mask, spline, and invalid-output cases.
	FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(501),
		std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxy*>{Material}), FMatrix(1.0));
	FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(502),
		std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxy*>{Material}), FarTransform);
	Request.View.ViewLocation = FVector3(0.0);
	Request.View.ViewMatrix = FMatrix(1.0);
	Request.View.ViewProjectionMatrix = Request.View.ProjectionMatrix;

	FHitProxyOverlay Handle;
	Handle.Id = FHitProxyId{91};
	const std::array<FVector4f, 4> Corners{FVector4f(-.2f,-.2f,.2f,1.f), FVector4f(.2f,-.2f,.2f,1.f),
		FVector4f(.2f,.2f,.2f,1.f), FVector4f(-.2f,.2f,.2f,1.f)};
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
	Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Masked);
	FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(501),
		std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxy*>{Masked->GetRenderProxy()}), FMatrix(1.0));
	EXPECT_EQ(CaptureCenter(), 17u); // Masked-out fragments reveal the far surface.
	// The same cached mask reads live material time. Only explicit time permits map reuse.
	auto* Time = NewObject<DMaterialExpressionTime>(Masked, "PickTime");
	Time->Id = FGuid::NewGuid();
	Outputs.Get(EMaterialProperty::MP_OpacityMask) = {Time};
	ASSERT_TRUE(Masked->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Time}, Outputs));
	Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Masked);
	Request.View.MaterialTimeSeconds = 0;
	EXPECT_EQ(CaptureCenter(), 17u);
	ASSERT_TRUE(LastMap);
	EXPECT_FALSE(LastMap->bFrameDependent);
	Request.View.MaterialTimeSeconds = 1;
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	Request.View.MaterialTimeSeconds = -1;
	CaptureCenter();
	ASSERT_TRUE(LastMap);
	EXPECT_TRUE(LastMap->bFrameDependent);
	FSplineMeshRenderDynamicData Spline;
	Spline.Params.SourceForwardMax = 5.0;
	Spline.LocalBounds = Data->LocalBounds;
	FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(501),
		std::make_unique<FSplineMeshSceneProxy>(Data.get(), std::vector<FMaterialRenderProxy*>{Material}, Spline), FMatrix(1.0));
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	const auto BeforeInvalidMap = LastMap;
	Request.View.ViewRect.Width = 0;
	EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
		LastMap = Renderer.RenderHitProxies(Commands, &Scene, Request);
	});
	FlushRenderingCommands();
	EXPECT_FALSE(LastMap);
	Request.View.ViewRect.Width = 64;
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	FHitProxyPixel RetiredPixel;
	ASSERT_TRUE(BeforeInvalidMap->ReadPixel(32, 32, RetiredPixel));
	EXPECT_EQ(RetiredPixel.Id.Value, 0xabcdef12u);
	struct FDynamicPickProxy final : FStaticMeshSceneProxy
	{
		using FStaticMeshSceneProxy::FStaticMeshSceneProxy;
		auto GetViewRelevance(const FSceneView& View) const -> FPrimitiveViewRelevance override
		{
			return FPrimitiveSceneProxy::GetViewRelevance(View);
		}
	};
	FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, FPrimitiveComponentId(501),
		std::make_unique<FDynamicPickProxy>(Data.get(), std::vector<FMaterialRenderProxy*>{Material}), FMatrix(1.0));
	EXPECT_EQ(CaptureCenter(), 0xabcdef12u);
	FSceneInterfaceTestAccess::RemovePrimitiveProxy(Scene, FPrimitiveComponentId(501));
	EXPECT_EQ(CaptureCenter(), 17u);
	Owner.Reset();
	FlushRenderingCommands();
	ASSERT_TRUE(InitialMap->ReadPixel(32, 32, RetiredPixel));
	EXPECT_EQ(RetiredPixel.Id.Value, 0xabcdef12u);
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

static void VerifyCasterUpdates(Durin::FStaticMeshRenderData& Data, Durin::FMaterialRenderProxy* Material,
	Durin::FMaterialRenderProxy* Replacement)
{
	using namespace Durin;
	using namespace RendererPrivate;
	struct FDynamicProxy final : FStaticMeshSceneProxy
	{
		using FStaticMeshSceneProxy::FStaticMeshSceneProxy;
		auto GetViewRelevance(const FSceneView& View) const -> FPrimitiveViewRelevance override
		{ return FPrimitiveSceneProxy::GetViewRelevance(View); }
		auto DrawStaticElements(FStaticPrimitiveDrawInterface*) const -> void override {}
	};
	FSceneTestOwner Scene;
	const FPrimitiveComponentId Id(832);
	const FMatrix Identity(1.0);
	const auto Mirrored = Math::ScaleMatrix(FVector3(1.0, -2.0, 1.0));
	FPrimitiveSceneInfoRef Original;
	FPrimitiveCustomData Custom;
	Custom.Values[0] = 0.75f;
	const auto CheckCaster = [&](const FMatrix& Transform, const FPrimitiveCustomData& Expected, bool bDynamic) {
		FSceneInterfaceTestAccess::FlushPrimitiveUpdates(*Scene);
		EnqueueRenderCommand("VerifyCasterUpdates", [&](FRHICommandListImmediate& Commands) {
			const auto& Owners = Scene->GetPrimitiveSceneInfos();
			ASSERT_EQ(Owners.size(), 1u);
			const auto& Info = *Owners.front();
			if (!Original.IsSceneBound()) Original = Info.GetSceneInfoRef();
			EXPECT_EQ(Info.GetId(), Id);
			EXPECT_EQ(Info.GetProxy().GetCustomPrimitiveData(), Expected);
			EXPECT_EQ(Info.GetProxy().GetLocalToWorld(), Transform);
			EXPECT_EQ(bool(Info.GetStaticMeshes()), !bDynamic);
			const auto View = MakeOrthographicView(2.0);
			FShadowCasterPacket Packet;
			Packet.AddPrimitive(Info, View, ComputeProjectedScreenSize(View, Info.GetWorldBounds()), true);
			if (bDynamic)
			{
				FSceneVisibilityResult Selection;
				ASSERT_TRUE(Packet.AppendToSelection(View, Selection));
				ASSERT_EQ(Selection.BuildRequests.size(), 1u);
				const auto& Request = Selection.BuildRequests.front();
				ASSERT_TRUE(Request.Relevance->Dynamic);
				const auto& Batches = Request.Relevance->Dynamic->GetBatches();
				ASSERT_FALSE(Batches.empty());
				EXPECT_EQ(Batches.front().GetElement(0).Indices.Buffer, Data.LODResources[0].IndexBuffer.GetRHI());
			}
			else
			{
				ASSERT_FALSE(Info.GetStaticMeshes()->Meshes.empty());
				EXPECT_EQ(Info.GetStaticMeshes()->Meshes.front().MaterialRenderProxy, Material);
			}
		});
		FlushRenderingCommands();
	};
	FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, Id,
		std::make_unique<FStaticMeshSceneProxy>(&Data, std::vector{Material}), Identity);
	CheckCaster(Identity, {}, false);
	Scene->UpdatePrimitiveTransform(Id, Mirrored);
	Scene->UpdatePrimitiveCustomData(Id, Custom);
	CheckCaster(Mirrored, Custom, false);
	EnqueueRenderCommand("AdvanceCasterFrame", [&](FRHICommandListImmediate& Commands) {
		FGeometryQualificationFrame Frame(Commands);
	});
	Scene->UpdatePrimitiveTransform(Id, Identity);
	Custom.Values[0] = 0.25f;
	Scene->UpdatePrimitiveCustomData(Id, Custom);
	CheckCaster(Identity, Custom, false);
	FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, Id);
	FSceneInterfaceTestAccess::FlushPrimitiveUpdates(*Scene);
	EnqueueRenderCommand("VerifyRetiredCaster", [&](FRHICommandListImmediate& Commands) {
		EXPECT_FALSE(Original.Resolve());
		EXPECT_TRUE(Scene->GetPrimitiveSceneInfos().empty());
	});
	FlushRenderingCommands();
	FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, Id,
		std::make_unique<FDynamicProxy>(&Data, std::vector{Replacement}), Identity);
	CheckCaster(Identity, {}, true);
	ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, Id,
		std::make_unique<FStaticMeshSceneProxy>(&Data, std::vector{Material}), Identity));
	CheckCaster(Identity, {}, false);
}

TEST_F(FStaticMeshRenderPreparationVulkanTests, ConcurrentShaderPublicationSurvivesMapReplacementAndRecording)
{
	using namespace Durin;
	using namespace Durin::Tests;
	const std::array<const FShaderType*, 2> Types{&FDepthCaptureVertexShader::StaticType(), &FDepthCaptureFragmentShader::StaticType()};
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
			}, 0);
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
	auto* World = LoadObject<DWorld>(Testing::MakePackageLeafAssetObjectPathForTests(Path), &Error);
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
	Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Mesh);
	Mesh->RequestRenderDataAndResources();
	FlushRenderingCommands();
	struct FMeshCleanup { DStaticMesh* Mesh; ~FMeshCleanup() { Mesh->ReleaseResources(); FlushRenderingCommands(); } } MeshCleanup{Mesh};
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
	ASSERT_TRUE(World->InitWorld({.Renderer = &Renderer}));
	auto* Scene = World->GetRenderScene();
	struct FWorldCleanup
	{
		DWorld* World;
		~FWorldCleanup()
		{
			World->CleanupWorld();
		}
	} WorldCleanup{World};
	ASSERT_TRUE(Scene);
	const auto Capture = [&](const char* Name, FByteBuffer& Pixels) {
		SCOPED_TRACE(Name);
		const auto* Actor = Cast<ACameraActor>(Level->FindActorByName(Name));
		ASSERT_TRUE(Actor);
		const auto* Camera = Actor->GetCameraComponent();
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = 320;
		View.UnconstrainedViewRect.Height = 180;
		View.ViewLocation = Camera->GetWorldLocation();
		View.ViewMatrix = Camera->GetViewMatrix();
		View.ProjectionMatrix = Camera->GetProjectionMatrix(320.f / 180.f);
		const auto Desc = FRHITextureCreateDesc::Create2D("AuthoredInstances", 320, 180, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View, Desc, {},
			[&](FRHICommandListImmediate& Commands, FRHITexture* Target) {
				ReadGeometryColor(Commands, Target, Pixels);
			}), ERenderViewResult::Success);
		ASSERT_EQ(Pixels.size(), 320u * 180u * 4u);
	};
	FByteBuffer Visible, Away, Hidden, HiddenAway;
	ASSERT_NO_FATAL_FAILURE(Capture("AllVisible", Visible));
	ASSERT_NO_FATAL_FAILURE(Capture("AllCulled", Away));
	Boxes->SetActorHiddenInGame(true);
	World->SendAllEndOfFrameUpdates();
	ASSERT_NO_FATAL_FAILURE(Capture("AllVisible", Hidden));
	ASSERT_NO_FATAL_FAILURE(Capture("AllCulled", HiddenAway));
	EXPECT_NE(Visible, Hidden);
	EXPECT_EQ(Away, HiddenAway);
}
