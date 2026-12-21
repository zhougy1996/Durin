#include "NativeCookFixture.h"
#include "Materials/MaterialUniformTestSupport.h"
#include "AssetForgeBuiltinsEnvironment.h"
#include "NativeTestEnvironments.h"
#include "EngineTestEnvironment.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeRenderingEnvironment.h"
#include "VulkanRenderingTest.h"
#include "RenderTracing.h"
#include <iomanip>
#include "NativeTaskEnvironment.h"
#include "RHIGlobals.h"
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
#include "ComponentPSOPrecacheTestSupport.h"
#include "RenderPipelineCreation.h"
#include "RenderResourceCreation.h"
#include "Renderers/MeshVertexFactory.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/InstanceCulling.h"
#include "MeshReadbackTestSupport.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Resources/RendererResourceCoordinator.h"
#include "Renderers/MaterialPSOPrecacheCollector.h"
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
#include "Renderers/ViewInfo.h"
#include "Renderers/ViewRenderTelemetry.h"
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
#include "GeometryViewTestSupport.h"

namespace Durin::Tests
{
	class FGBufferOnlyVertexShader final : public FQualificationVertexShader
	{
	public:
		using FQualificationVertexShader::FQualificationVertexShader;
		static auto StaticType() -> FMeshMaterialShaderType&;
		static auto FactoryType() -> const FVertexFactoryType*
		{
			static const FVertexFactoryType Type("GBufferOnlyQualification", EVertexFactoryFlags::None, nullptr,
				GetQualificationType()->GetShaderDescription());
			return &Type;
		}
		static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
		{
			auto Desc = FQualificationVertexShader::GetMaterialCompilationDescription();
			Desc.PassUsage = 1u << RendererPrivate::MaterialMeshPassGBuffer;
			Desc.VertexFactory = FactoryType;
			Desc.AdditionalPermutationIds.clear();
			return Desc;
		}
	};
	class FGBufferOnlyFactory final : public RendererPrivate::FMeshVertexFactoryImplementation
	{
	public:
		auto GetType() const -> const FVertexFactoryType& override { return *FGBufferOnlyVertexShader::FactoryType(); }
		auto GetLayoutKey() const -> FXxHash64 override { return FQualificationFactory{}.GetLayoutKey(); }
		auto GetShaderType(uint32 Pass) const -> FShaderType* override
		{
			return Pass == RendererPrivate::MaterialMeshPassGBuffer ? &FGBufferOnlyVertexShader::StaticType() : nullptr;
		}
	};
	DURIN_IMPLEMENT_MESH_MATERIAL_SHADER(FGBufferOnlyVertexShader);
	DURIN_IMPLEMENT_MESH_MATERIAL_SHADER(FQualificationVertexShader);
	DURIN_IMPLEMENT_MESH_MATERIAL_SHADER(FForwardQualificationVertexShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDepthCaptureVertexShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDepthCaptureFragmentShader);
}

namespace Durin::Tests
{
	class FGeometryQualificationEnvironment final : public FGeometryDepthEnvironment
	{
	public:
		auto SetUp() -> void override
		{
			ASSERT_TRUE(RendererPrivate::RegisterMeshVertexFactory(std::make_shared<FQualificationFactory>()));
			ASSERT_TRUE(RendererPrivate::RegisterMeshVertexFactory(std::make_shared<FQualificationFactory>(true)));
			ASSERT_TRUE(RendererPrivate::RegisterMeshVertexFactory(std::make_shared<FGBufferOnlyFactory>()));
			FGeometryDepthEnvironment::SetUp();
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
	Durin::Testing::FScopedRenderingEnvironment Rendering(Durin::ERHIBackend::Vulkan);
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
	ASSERT_TRUE(CookContext.AddPackage(AuthoredMesh->GetPackage())) << Error;
	ASSERT_TRUE(Durin::Testing::PublishCookFixture(CookContext, CookRoot)) << Error;
	ASSERT_TRUE(Durin::UnloadPackage(
		AuthoredPath,
		Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
	Durin::ShutdownAssetRuntime();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);

	const std::array CookedMounts{
		Durin::FMountPoint{
			.VirtualRoot = "/CookedStaticMeshRenderPreparation/",
			.Owner = Durin::EMountOwner::Test,
			.Root = CookRoot / "CookedStaticMeshRenderPreparation",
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
			CookedPath, AuthoredPath.GetPackageName()), nullptr, &LoadedError);
		CookedMesh = Loaded;
	ASSERT_TRUE(Loaded) << (LoadedError ? LoadedError->ToString() : "");
	ASSERT_NE(CookedMesh, nullptr);
	ASSERT_EQ(CookedMesh->GetRenderData(), nullptr);
	ASSERT_TRUE(Durin::InitializeCookedMeshLoadManager());

	ASSERT_EQ(Durin::GDynamicRHI, nullptr);
	Durin::FModuleManager::Get().LoadModule("RenderCore");
	std::optional<Durin::Testing::FScopedRenderingEnvironment> Rendering(std::in_place, Durin::ERHIBackend::Vulkan);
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
	Rendering.reset();
	Durin::ShutdownAssetRuntime();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	Durin::Testing::RemoveTestWorkDirectory(Root);
	ASSERT_TRUE(Durin::InitializeAssetRuntime());
}

using FStaticMeshRenderPreparationVulkanTests = Durin::Testing::FVulkanRenderingTest;

TEST_F(FStaticMeshRenderPreparationVulkanTests, ClassifiesResolvedSectionsAndRecomputesPerViewFacts)
{
	ASSERT_TRUE(Durin::FMountPaths::InitDefaultMountPoints());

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
			FStaticMeshSceneProxy Replacement(RenderData.get(), {Translucent, Masked, Translucent, Opaque});
			FMeshBatchCollector After(EMeshCollectionPurpose::Receiver);
			Replacement.CollectMeshBatches(Context, After);
			ASSERT_EQ(After.GetBatches().size(), 1u);
			EXPECT_EQ(Original.GeometryRecord, After.GetBatches()[0].GeometryRecord);
			EXPECT_EQ(Original.Binding, After.GetBatches()[0].Binding);
			EXPECT_EQ(After.GetBatches()[0].GetElement(0).MaterialRenderProxy->GetMaterialNoFallback(FSceneInterface::GetDefaultFeatureLevel())->GetBlendMode(), EMaterialBlendMode::Translucent);
			EXPECT_EQ(Original.GetElement(0).MaterialRenderProxy->GetMaterialNoFallback(FSceneInterface::GetDefaultFeatureLevel())->GetBlendMode(), EMaterialBlendMode::Opaque);
			const std::array Rows{FStaticMeshRenderInstance{7, Math::TranslationMatrix(FVector3(2.0, 0.0, 0.0)), {}}};
			auto Instanced = std::make_shared<FInstancedStaticMeshSceneProxy>(RenderData.get(),
				std::vector<FMaterialRenderProxy*>{Opaque, Masked, Translucent, Opaque}, FStaticMeshRenderInstances::TryCreate(Rows).value());
			FPrimitiveSceneInfo Info(Context.PrimitiveId, Instanced, FMatrix(1.0));
			FMeshBatchCollector Initial(EMeshCollectionPurpose::Receiver);
			Instanced->CollectMeshBatches(Context, Initial);
			ASSERT_EQ(Initial.GetBatches().size(), 1u);
			const auto Parent = Math::TranslationMatrix(FVector3(5.0, 0.0, 0.0));
			Info.SetTransform(Parent);
			FMeshBatchCollector Shadow(EMeshCollectionPurpose::Shadow);
			auto ShadowContext = Context;
			ShadowContext.Purpose = EMeshCollectionPurpose::Shadow;
			Instanced->CollectMeshBatches(ShadowContext, Shadow);
			ASSERT_EQ(Shadow.GetBatches().size(), 1u);
			const auto& Moved = Shadow.GetBatches().front();
			EXPECT_EQ(Moved.LocalToWorld, Parent * Rows.front().LocalToPrimitive);
			EXPECT_NEAR(Moved.WorldBounds.Min.x - Initial.GetBatches().front().WorldBounds.Min.x, 5.0, 1.e-10);
			EXPECT_EQ(Initial.GetBatches().front().LocalToWorld, Rows.front().LocalToPrimitive);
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
			std::vector<Durin::FMaterialRenderProxy*>{Opaque, Masked, Translucent, Opaque}, SplineDynamic), Durin::FMatrix(1.0));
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
			std::vector<Durin::FMaterialRenderProxy*>{Opaque, Opaque, Opaque, Opaque}), Durin::FMatrix(1.0));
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
			const auto GBuffer = FMeshPassShaderBindings(EMeshPipelinePass::GBuffer, Initializer);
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
			const auto GBufferKey = Cache.MakeKey(First, *Receiver.GetPrimitive(First), GBuffer);
			const auto FirstCommand = Publish(FirstKey, Forward);
			const auto SecondCommand = Publish(SecondKey, Forward);
			const auto GBufferCommand = Publish(GBufferKey, GBuffer);
			ASSERT_EQ(Cache.Num(), 3u);
			EXPECT_EQ(Cache.FindCachedCommand(FirstKey, Owner), FirstCommand);
			EXPECT_EQ(Cache.FindCachedCommand(SecondKey, Owner), SecondCommand);
			EXPECT_EQ(Cache.FindCachedCommand(GBufferKey, Owner), GBufferCommand);
			const auto Candidate = [&](const FCachedMeshDrawCommandStorage::FKey& Key) {
				const auto& Location = Key.Mesh;
				return Cache.SelectStaticCommand(Owner, *Location.List, Location.MeshIndex, Key.Pipeline.Selection.Pass).Source;
			};
			EXPECT_EQ(Candidate(FirstKey), FirstCommand);
			EXPECT_EQ(Candidate(SecondKey), SecondCommand);
			EXPECT_EQ(Candidate(GBufferKey), GBufferCommand);
			const auto Variant = FirstKey.Pipeline.Selection.Pass;
			const auto SelectFirst = [&]() {
				return Cache.SelectStaticCommand(Owner, *FirstKey.Mesh.List, First.StaticMeshIndex, Variant, Input).Command;
			};
			const auto Owners = Forward.GetPipelineId().use_count();
			const auto Borrowed = Cache.SelectStaticCommand(Owner, *List, First.StaticMeshIndex, Variant, Input);
			EXPECT_EQ(Forward.GetPipelineId().use_count(), Owners);
			EXPECT_EQ(Borrowed.Command, Cache.GetCommand(FirstCommand));
			EXPECT_EQ(Borrowed.Source, FirstCommand);
			EXPECT_EQ(Cache.SelectStaticCommand(Owner, *List, First.StaticMeshIndex,
				GBufferKey.Pipeline.Selection.Pass, Input).Command, Cache.GetCommand(GBufferCommand));
			EXPECT_FALSE(Cache.SelectStaticCommand(Owner, *List, INDEX_NONE_U32, Variant).Source);
			FStaticMeshBatchBinding OtherInput;
			EXPECT_EQ(Cache.SelectStaticCommand(Owner, *List, First.StaticMeshIndex, Variant, Input).Source, FirstCommand);
			EXPECT_FALSE(Cache.SelectStaticCommand(Owner, *List, First.StaticMeshIndex, Variant, &OtherInput).Source);
			EXPECT_FALSE(Cache.FindCachedCommand(FirstKey, Owner, &OtherInput));
			FCachedMeshDrawCommandStorage OtherCache;
			EXPECT_FALSE(OtherCache.SelectStaticCommand(Owner, *List, First.StaticMeshIndex, Variant).Command);
			EXPECT_FALSE(OtherCache.SelectStaticCommand(Owner, *List, First.StaticMeshIndex, Variant).Source);

			EXPECT_NE(FirstCommand, GBufferCommand);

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
			auto Map = std::make_shared<FMaterialShaderMap>();
			Map->CompilationOutput.UniformExpressionSet.Layout = Layout.Layout;
			const auto PublishValues = [&](std::initializer_list<std::pair<FMaterialFieldKey, FMaterialParameterValue>> Values) {
				ASSERT_TRUE(Testing::EvaluateTestUniforms({Map, &Map->GetUniformExpressionSet()}, Expressions.Representation, Values));
				Expressions.UpdateUniformBuffer(CommandList, Map);
			};
			PublishValues({{Scalar, FMaterialParameterValue::MakeScalar(1.0f)}});
			EXPECT_TRUE(Expressions.IsUpToDate(Map.get()));
			Map = std::make_shared<FMaterialShaderMap>(*Map);
			EXPECT_FALSE(Expressions.IsUpToDate(Map.get()));
			PublishValues({{Scalar, FMaterialParameterValue::MakeScalar(1.0f)}});
			const auto* Unshared = Expressions.UniformBuffer->GetRHI();
			PublishValues({{Scalar, FMaterialParameterValue::MakeScalar(0.75f)}});
			EXPECT_EQ(Expressions.UniformBuffer->GetRHI(), Unshared);
			EXPECT_TRUE(std::ranges::equal(Expressions.UniformBuffer->GetData(), Expressions.Representation.GetUniformPayload()));

			// Holding a range and publishing a command must not freeze the old scalar.
			const auto OldRange = Expressions.GetRetainedUniformRange();
			ASSERT_NE(OldRange.Buffer, nullptr);
			const auto OldKey = Cache.MakeKey(MaterialDraw, *Receiver.GetPrimitive(First), Forward, OldRange.Buffer);
			const auto PreviousIndex = FirstCommand.CommandIndex;
			const auto Before = Publish(OldKey, Forward);
			ASSERT_TRUE(Before);
			PublishValues({{Scalar, FMaterialParameterValue::MakeScalar(0.25f)}});
			EXPECT_TRUE(Expressions.IsUpToDate(Map.get()));
			EXPECT_TRUE(std::ranges::equal(Expressions.UniformBuffer->GetData(), Expressions.Representation.GetUniformPayload()));
			const auto Retained = Expressions.GetRetainedUniformRange();
			EXPECT_EQ(Retained.Buffer, OldRange.Buffer);
			EXPECT_EQ(Cache.FindCachedCommand(Cache.MakeKey(MaterialDraw, *Receiver.GetPrimitive(First), Forward, Retained.Buffer), Owner), Before);

			// Explicit teardown recreates even an unchanged representation.
			const auto RetainedParameters = Expressions.Representation;
			Expressions.ReleaseRHI();
			Expressions.Representation = RetainedParameters;
			EXPECT_FALSE(Expressions.IsUpToDate(Map.get()));
			Expressions.UpdateUniformBuffer(CommandList, Map);
			const auto NewRange = Expressions.GetRetainedUniformRange();
			ASSERT_NE(NewRange.Buffer, nullptr);
			ASSERT_NE(NewRange.Buffer, OldRange.Buffer);
			const auto Changed = Cache.MakeKey(MaterialDraw, *Receiver.GetPrimitive(First), Forward, NewRange.Buffer);
			EXPECT_EQ(Candidate(Changed), Before);
			EXPECT_FALSE(Cache.FindCachedCommand(Changed, Owner));
			EXPECT_TRUE(Cache.FindCachedCommand(OldKey, Owner));
			const auto Replacement = Publish(Changed, Forward);
			ASSERT_TRUE(Replacement);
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
			Map = std::make_shared<FMaterialShaderMap>();
			Map->CompilationOutput.UniformExpressionSet.Layout = Larger.Layout;
			PublishValues({{Scalar, FMaterialParameterValue::MakeScalar(0.25f)},
				{Vector, FMaterialParameterValue::MakeVector4(FVector4(1, 0, 0, 1))}});
			const auto ExpandedRange = Expressions.GetRetainedUniformRange();
			ASSERT_TRUE(ExpandedRange.Buffer);
			ASSERT_NE(ExpandedRange.Buffer, NewRange.Buffer);
			const auto ExpandedKey = Cache.MakeKey(MaterialDraw, *Receiver.GetPrimitive(First), Forward, ExpandedRange.Buffer);
			EXPECT_FALSE(Cache.FindCachedCommand(ExpandedKey, Owner));
			{
				FParallelMeshDrawCommandPass Pass(EMeshPipelinePass::Forward);
				const auto Rebuilt = Publish(ExpandedKey, Forward);
				ASSERT_TRUE(Rebuilt);
				const auto* Selected = SelectFirst();
				ASSERT_EQ(Selected, Cache.GetCommand(Rebuilt));
				ASSERT_TRUE(Selected);
				Pass.AddCachedMeshDrawCommand(*Selected, {});
				ASSERT_EQ(Pass.GetMeshDrawCommands().size(), 1u);
				EXPECT_EQ(Pass.GetMeshDrawCommands().front().Command, Cache.GetCommand(Rebuilt));
			}
			const auto AcceptedOpaque = Opaque->GetMaterialNoFallback(Opaque->GetFeatureLevel())->shared_from_this();
			Durin::Testing::InstallTestShaderMap_RenderThread(*Opaque, AcceptedOpaque->GetRenderingThreadShaderMap(), AcceptedOpaque->GetRenderingThreadProperties(), true);
			SplineScene.UpdateStaticMeshes();
			EXPECT_EQ(Cache.Num(), 0u);
			EXPECT_FALSE(Candidate(Changed));
			EXPECT_FALSE(SelectFirst());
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
			Durin::Testing::InstallTestShaderMap_RenderThread(*Opaque, AcceptedOpaque->GetRenderingThreadShaderMap(), AcceptedOpaque->GetRenderingThreadProperties());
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
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Id, std::make_unique<Durin::FStaticMeshSceneProxy>(RenderData.get(), std::vector<Durin::FMaterialRenderProxy*>{Opaque, Masked, Translucent, Opaque}), Durin::Math::ScaleMatrix(Durin::FVector3(-1.0, 1.0, 1.0)));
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
			auto Visible = Durin::PrepareSceneVisibility(Scene, FirstView);
			ASSERT_EQ(Visible.SceneInfos.size(), 1u);
			ASSERT_TRUE(Visible.PrimitiveViewRelevanceMap.front().bStaticRelevance);
			EXPECT_FALSE(Visible.PrimitiveViewRelevanceMap.front().bDynamicRelevance);
			const auto First = Durin::FinishStaticMeshView(Durin::BeginStaticMeshView_RenderThread(
				CommandList, Visible.SceneInfos, FirstView, Durin::ERasterMode::Wireframe,
				Durin::ERenderPreparationMode::Full, &SharedFacts, &Visible));
			ASSERT_EQ(Visible.StaticMeshVisibilityMap.size(), 1u);
			EXPECT_EQ(Visible.StaticMeshVisibilityMap.front(), 0xfu);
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
			const size_t MaterialGroups = First.MaterialUniformGroups.size();
			EXPECT_GT(MaterialGroups, 0u);

			Durin::FSceneView SecondView;
			SecondView.Settings.Mode.TranslucentSortPolicy = Durin::ETranslucentSortPolicy::Distance;
			SecondView.ViewLocation = Durin::FVector3(0.0, 0.0, 5.0);
			const Durin::FPreparedStaticMeshView Second =
				Durin::PrepareStaticMeshView_RenderThread(
					CommandList, Scene.GetPrimitiveSceneInfos(), SecondView,
					Durin::ERasterMode::Solid, Durin::ERenderPreparationMode::Full, &SharedFacts
				);
			ASSERT_EQ(Second.GetNumSections(), First.GetNumSections());
			EXPECT_EQ(Second.MaterialUniformGroups.size(), MaterialGroups);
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
			const auto& SolidBatch = *FirstCascade->GetBatch(0, 0).Batch;
			ASSERT_TRUE(SolidBatch.Elements.empty());
			ASSERT_TRUE(SolidBatch.StaticElement.Command);
			EXPECT_EQ(&SolidBatch, SecondCascade->GetBatch(0, 0).Batch);
			EXPECT_NE(&SolidBatch, WireCascade->GetBatch(0, 0).Batch);
			const auto PreparedWire = Durin::PrepareStaticMeshInputs(*WireCascade);
			ASSERT_FALSE(PreparedWire.Opaque.empty());
			EXPECT_EQ(PreparedWire.Opaque.front().Command->PipelineKey.Rasterizer.PolygonMode, Durin::ERHIPolygonMode::Line);
			EXPECT_TRUE(PreparedWire.Translucent.empty());
			ASSERT_EQ(SharedFacts.StaticCollection.Primitives.size(), 1u);
			const auto& AdmittedBatchIndices = SharedFacts.StaticCollection.AdmittedBatchIndices;
			ASSERT_EQ(AdmittedBatchIndices.size(), 4u);
			EXPECT_EQ(SharedFacts.StaticCollection.Batches[AdmittedBatchIndices.front()].Snapshot.get(), &Collected->Primitives.front().Batches.front().GetBatch());

			// Repeat with a fresh submission. A changed material input in the middle
			// must not shift the resolved indices of the surrounding retained draws.
			for (const bool Mixed : {false, true})
			{
				Durin::FStaticMeshPreparationCache Next;
				Next.Commands = &Commands;
				if (Mixed) SceneInfos.front()->GetStaticMeshes()->Meshes[1].MaterialInputs.reset();
				auto Selection = Durin::CollectStaticMeshView_RenderThread(CommandList, SceneInfos, SecondView,
					Durin::ERasterMode::Solid, Durin::ERenderPreparationMode::Full, &Next);
				auto Inputs = Durin::ResolveCollectedStaticMeshView_RenderThread(CommandList, Selection, &Next);
				ASSERT_EQ(Inputs->Primitives.size(), 1u);
				EXPECT_EQ(Next.StaticCollection.Batches.size(), Mixed ? 1u : 0u);
				EXPECT_EQ(Inputs->Primitives.front().Batches.size(), Mixed ? 1u : 0u);
				const auto Warm = Durin::PrepareStaticMeshInputs(*Inputs);
				ASSERT_EQ(Warm.GetNumSections(), Second.GetNumSections());
				for (uint32 Index = 0; Index < Warm.GetNumSections(); ++Index)
				{
					const auto& Draw = Warm.GetDraw(Index);
					const auto& Expected = Second.GetDraw(Index);
					EXPECT_EQ(Draw.StaticMeshIndex, Expected.StaticMeshIndex);
					EXPECT_EQ(Draw.Command, Expected.Command);
					EXPECT_EQ(Draw.MaterialUniformIndex, Expected.MaterialUniformIndex);
					EXPECT_EQ(Draw.TranslucentSortDepth, Expected.TranslucentSortDepth);
				}
			}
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
			std::vector<Durin::FMaterialRenderProxy*>(4, Translucent)),
		Durin::Math::TranslationMatrix(Durin::FVector3(0.0, 0.0, 20.0)));
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(OrderingScene,
		Durin::FPrimitiveComponentId(80),
		std::make_unique<Durin::FStaticMeshSceneProxy>(
			RenderData.get(),
			std::vector<Durin::FMaterialRenderProxy*>(4, Translucent)),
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
				std::vector<Durin::FMaterialRenderProxy*>{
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
			std::vector<Durin::FMaterialRenderProxy*>{Opaque}),
		Durin::FMatrix(1.0));
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(MultiLODScene);
	Durin::EnqueueRenderCommand("CapturePreparedStaticMeshView",
		[&MultiLODScene, &MultiLODRenderData](
			Durin::FRHICommandListImmediate& CommandList) {
			auto MakePerspectiveView = [](
				double CameraX, uint32 Width, uint32 Height) {
				Durin::FSceneView View;
				View.ViewLocation = {CameraX, 0.0, 0.0};
				View.ViewMatrix[3][0] = -CameraX;
				const double Aspect = static_cast<double>(Width) / Height;
				View.ProjectionMatrix = Durin::FMatrix(0.0);
				View.ProjectionMatrix[1][0] = 1.0 / Aspect;
				View.ProjectionMatrix[2][1] = -1.0;
				View.ProjectionMatrix[0][2] = -0.1;
				View.ProjectionMatrix[3][2] = 1.1;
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
				EXPECT_EQ(Shared.StaticCollection.Batches.size(), 2u);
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
			std::vector<Durin::FMaterialRenderProxy*>{Opaque}),
		Durin::Math::ScaleMatrix(Durin::FVector3(1.0, 0.5, 2.0)));
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(MultiLODScene);
	Durin::EnqueueRenderCommand("CapturePreparedStaticMeshView",
		[&MultiLODScene](Durin::FRHICommandListImmediate& CommandList) {
			Durin::FSceneView View;
			View.ProjectionMatrix = Durin::FMatrix(0.0);
			View.ProjectionMatrix[1][0] = 0.2;
			View.ProjectionMatrix[2][1] = -0.2;
			View.ProjectionMatrix[0][2] = -0.1;
			View.ProjectionMatrix[3][2] = 1.1;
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
			std::vector<Durin::FMaterialRenderProxy*>{Opaque}),
		Durin::Math::ScaleMatrix(Durin::FVector3(0.0, 1.0, 1.0)));
	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(DegenerateTransformScene,
		Durin::FPrimitiveComponentId(103),
		std::make_unique<Durin::FStaticMeshSceneProxy>(
			MultiLODRenderData.get(),
			std::vector<Durin::FMaterialRenderProxy*>{Opaque}),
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

	Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene, Id, std::make_unique<Durin::FStaticMeshSceneProxy>(RenderData.get(), std::vector<Durin::FMaterialRenderProxy*>{Opaque, Masked, Translucent, Opaque}), Durin::FMatrix(1.0));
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
					std::vector<Durin::FMaterialRenderProxy*>{Opaque, Masked, Translucent, Opaque});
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
				const auto Singular = Durin::PrepareStaticMeshView_RenderThread(CommandList, RetainedInfos,
					SourceView, Durin::ERasterMode::Solid);
				EXPECT_EQ(Singular.GetNumSections(), 0u);
				const auto Mirrored = Durin::Math::ScaleMatrix(Durin::FVector3(-2.0, 1.0, 1.0));
				RetainedInfo->SetTransform(Mirrored);
				EXPECT_EQ(RetainedProxy->GetLocalToWorld(), Mirrored);
				const auto Updated = Durin::PrepareStaticMeshView_RenderThread(CommandList, RetainedInfos,
					SourceView, Durin::ERasterMode::Solid);
				ASSERT_FALSE(Updated.Primitives.empty());
				EXPECT_DOUBLE_EQ(Updated.Primitives.front().LocalToWorld[0][0], -2.0);
				const auto Captured = Durin::ResolveCollectedStaticMeshView_RenderThread(CommandList, Collected);
				EXPECT_EQ(Captured->Collected->Primitives.front().LocalToWorld, Durin::FMatrix(1.0));
				SourceView.ViewLocation = Durin::FVector3(500.0);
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
}

TEST_F(FStaticMeshRenderPreparationVulkanTests,
	PreparesMixedGeometryAcrossRepeatedViews)
{
	auto RenderData = MakeRenderData();
	const std::vector<Durin::FMaterialRenderProxy*> Materials{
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
}

TEST_F(FStaticMeshRenderPreparationVulkanTests, QualifiesIndependentMultiBatchGeometryAndFactory)
{
	using namespace Durin;
	using namespace Durin::Tests;
	const auto Local = RendererPrivate::FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
	const auto Spline = RendererPrivate::FindMeshVertexFactory(FSplineMeshBatchBinding{}.GetFactoryKey());
	ASSERT_TRUE(Local && Spline);
	EXPECT_TRUE(Local->SupportsCachingMeshDrawCommands());
	EXPECT_FALSE(Spline->SupportsCachingMeshDrawCommands());
	EXPECT_FALSE(FQualificationFactory{}.SupportsCachingMeshDrawCommands());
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
	std::shared_ptr<const FStaticMeshPreparationInputs> FrozenInput;
	FPreparedStaticMeshView FrozenExpected;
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
			EXPECT_TRUE(Program.FindShaderIndex(FGBufferOnlyVertexShader::StaticType(), FGBufferOnlyVertexShader::FactoryType(), 0));
			EXPECT_FALSE(Program.FindShaderIndex(Type, GetForwardQualificationType(), 0));
			EXPECT_FALSE(Program.FindShaderIndex(Type, GetQualificationType(), 2));
			ASSERT_TRUE(std::ranges::any_of(Program.CompiledShaders,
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
			const auto* Surface = Opaque->GetMaterialNoFallback(Opaque->GetFeatureLevel());
			ASSERT_TRUE(Surface);
			const auto& Binding = *Geometries[1].Binding;
			const auto& Processor = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::GBuffer);
			for (size_t Index = 0; Index < PSOs.size(); ++Index)
			{
				FRenderPipelinePreparationScope Preparation(Attempts[Index], {});
				const FQualificationFactory Factory(false, static_cast<uint32>(Index));
				const FMeshPassProcessorBatch Batch{Surface->GetRenderingThreadProperties(), Factory, {}, EGeometryTopology::TriangleList, {}, true};
				FMeshPassShaders Shaders;
				const auto Result = Processor.PrepareShaders(Batch, Authored, Shaders);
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
		EXPECT_EQ(Visible.Counts.DrawRelevantPrimitives, 2u);
		ASSERT_EQ(Visible.PrimitiveViewRelevanceMap.size(), 2u);
		for (const auto& Relevance : Visible.PrimitiveViewRelevanceMap)
		{
			EXPECT_TRUE(Relevance.bDynamicRelevance);
			EXPECT_FALSE(Relevance.bStaticRelevance);
		}
		EXPECT_TRUE(Visible.StaticMeshVisibilityMap.empty());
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
		for (const auto& Batch : PublishedView.Primitives) EXPECT_GT(Batch.GPUSceneInstanceCount, 0u);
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
					EXPECT_EQ(Actual[Element].bSupportsForward, Expected[Element].bSupportsForward);
					EXPECT_EQ(Actual[Element].bSupportsShadow, Expected[Element].bSupportsShadow);
					EXPECT_EQ(Actual[Element].bSupportsGBuffer, Expected[Element].bSupportsGBuffer);
				}
			}
		}

		// Compare the same caster packet under both scheduling policies.
		for (auto Mode : {EViewLODMode::ForceLOD0, View.Settings.Mode.LODMode})
		{
			auto LODView = View;
			LODView.Settings.Mode.LODMode = Mode;
			std::vector<const FPrimitiveSceneInfo*> Inputs(1536, Visible.SceneInfos.front());
			FShadowCasterPacket Serial(LODView, std::vector(Inputs), EStaticMeshPreparationPolicy::Inline);
			FShadowCasterPacket Worker(LODView, std::move(Inputs), EStaticMeshPreparationPolicy::Tasks);
			ASSERT_TRUE(Worker.Ready.IsValid());
			ASSERT_TRUE(Worker.Ready.Wait());
			ASSERT_TRUE(Worker.bSucceeded && Serial.bSucceeded);
			ASSERT_EQ(Worker.Relevance.size(), Serial.Relevance.size());
			for (size_t Index = 0; Index < Worker.Relevance.size(); ++Index)
			{
				const auto& Actual = Worker.Relevance[Index].ViewFact;
				const auto& Expected = Serial.Relevance[Index].ViewFact;
				EXPECT_EQ(Actual.Projected.Status, Expected.Projected.Status);
				EXPECT_FLOAT_EQ(Actual.Projected.NormalizedScreenSize, Expected.Projected.NormalizedScreenSize);
				ASSERT_TRUE(Worker.Relevance[Index].Dynamic);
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
		{
			auto DirectInputs = std::make_shared<FStaticMeshPreparationInputs>(*LargeInputs);
			auto DirectCollected = std::make_shared<FCollectedStaticMeshView>(*LargeCollected);
			DirectCollected->Primitives.resize(512);
			DirectInputs->Primitives.resize(512);
			DirectInputs->Collected = DirectCollected;
			const auto Expected = PrepareStaticMeshInputs(*DirectInputs);
			FPreparedStaticMeshView Direct;
			{
				auto Pending = StartStaticMeshPreparation(DirectInputs, EStaticMeshPreparationPolicy::Auto, {}, &Direct);
				EXPECT_TRUE(Pending.Completion.IsValid());
				EXPECT_TRUE(Pending.Workers.empty());
			}
			EXPECT_EQ(Direct.PreparationTaskCount, 1u);
			ASSERT_EQ(Direct.Primitives.size(), Expected.Primitives.size());
			ASSERT_EQ(Direct.GetNumSections(), Expected.GetNumSections());
			for (uint32 Index = 0; Index < Direct.GetNumSections(); ++Index)
			{
				const auto& Draw = Direct.GetDraw(Index);
				const auto& Reference = Expected.GetDraw(Index);
				EXPECT_EQ(Draw.SortKey, Reference.SortKey);
				EXPECT_EQ(Draw.PrimitiveIndex, Reference.PrimitiveIndex);
				EXPECT_EQ(Draw.Command, Reference.Command);
			}
		}
		auto Work = StartStaticMeshPreparation(LargeInputs);
		EXPECT_EQ(Work.Workers.size(), 8u);
		ASSERT_TRUE(Work.Completion.Wait());
		ASSERT_TRUE(Work.Completion.IsCompleted());
		ASSERT_TRUE(Work.AsyncOutput && *Work.AsyncOutput);
		EXPECT_EQ((*Work.AsyncOutput)->PreparationTaskCount, 12u);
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
		FailedWork.AsyncOutput = std::make_unique<FStaticMeshPreparationWork::FResult>();
		FailedWork.Completion = Tasks::Launch("MeshPreparationFailure",
			[Output = FailedWork.AsyncOutput.get()] {
				*Output = std::unexpected(FStaticMeshPreparationError{.Code = EStaticMeshPreparationFailure::MissingChunk});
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
		Tasks::FTask PartialWorker;
		{
			FStaticMeshPreparationWork Partial;
			PartialWorker = Tasks::Launch("PartiallyLaunchedMeshGroup", [] {});
			Partial.Workers.push_back(PartialWorker);
		}
		EXPECT_TRUE(PartialWorker.IsCompleted());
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
			ASSERT_EQ(Actual.Primitives.size(), FrozenExpected.Primitives.size());
			for (size_t Index = 0; Index < Actual.Primitives.size(); ++Index)
			{
				const auto& Primitive = Actual.Primitives[Index];
				const auto& Expected = FrozenExpected.Primitives[Index];
				EXPECT_EQ(Primitive.PrimitiveId, Expected.PrimitiveId);
				EXPECT_EQ(Primitive.BatchId, Expected.BatchId);
				EXPECT_EQ(Primitive.RequestedLODIndex, Expected.RequestedLODIndex);
				EXPECT_EQ(Primitive.SelectedLODIndex, Expected.SelectedLODIndex);
			}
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
				ASSERT_EQ(Depth[0] > 0.f, Depth[1] > 0.f) << Offset;
				if (Depth[0] <= 0.0f) continue;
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
	EnqueueRenderCommand("GBufferOnlyReceiver", [&](FRHICommandListImmediate& Commands) {
		auto Proxy = std::make_shared<FProceduralProxy>();
		Proxy->Geometry = FProceduralGeometry::Create(Commands, 499, true);
		Proxy->Geometry.Binding->bGBufferOnly = true;
		Proxy->SetFeatureLevel(Opaque->GetFeatureLevel());
		Proxy->Materials = {Opaque, Masked};
		FPrimitiveSceneInfo Info(FPrimitiveComponentId(499), Proxy, FMatrix(1.0));
		const std::array<const FPrimitiveSceneInfo*, 1> Infos{&Info};
		FSceneView View;
		View.ViewRect.Width = 192;
		View.ViewRect.Height = 108;
		View.Settings.Mode.RenderMode = ERenderMode::Lit;
		const auto Lit = PrepareStaticMeshView_RenderThread(Commands, Infos, View, ERasterMode::Solid);
		ASSERT_EQ(Lit.GetNumSections(), 2u);
		EXPECT_EQ(Lit.Opaque.front().Command->PipelinePass, RendererPrivate::EMeshPipelinePass::GBuffer);
		EXPECT_EQ(PrepareStaticMeshView_RenderThread(Commands, Infos, View, ERasterMode::Wireframe).GetNumSections(), 0u);
		EXPECT_EQ(PrepareStaticMeshView_RenderThread(Commands, Infos, View, ERasterMode::Solid,
			ERenderPreparationMode::ShadowDepth).GetNumSections(), 0u);
	});
	FlushRenderingCommands();
	// A forward-only factory skips deferred opaque draws and still participates in translucency and shadows.
	std::vector<FMaterialRenderProxyOwner> IncompleteMaterials;
	FSceneTestOwner ForwardOwner;
	FProceduralGeometry ForwardGeometry;
	const auto Translucent = MakeMaterial(EMaterialBlendMode::Translucent, true);
	EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
		ForwardGeometry = FProceduralGeometry::Create(Commands, 500, true);
		ForwardGeometry.Binding->bForwardOnly = true;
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
		if (Publication == EPublication::SharedDefault) Proxy->Materials[0] = InstanceProxy;
		else if (Publication != EPublication::Ready)
		{
			auto& Slot = Proxy->Materials[bMissingTranslucent ? 1 : 0];
			Slot = IncompleteMaterials.emplace_back(FMaterialRenderProxy::Create()).get();
			EnqueueRenderCommand("InstallIncompleteMaterial",
				[Slot, Source = bMissingTranslucent ? Translucent : Opaque, bMissingTranslucent, Publication](FRHICommandListImmediate&) {
					const auto* Material = Source->GetMaterialNoFallback(Source->GetFeatureLevel());
					ASSERT_TRUE(Material);
					const auto Properties = Material->GetRenderingThreadProperties();
					if (Publication == EPublication::Pending)
					{
						Durin::Testing::InstallTestShaderMap_RenderThread(*Slot, nullptr, Properties, true);
						return;
					}
					auto Map = std::make_shared<FMaterialShaderMap>(*Material->GetRenderingThreadShaderMap());
					// Keep the required variants complete while making only this pass fail shader lookup.
					for (size_t Index = 0; Index < Map->CompilationOutput.Entries.size(); ++Index)
						if (Map->CompilationOutput.Entries[Index].Shader.ShaderType == (bMissingTranslucent ? "FSurfaceFragmentShader" : "FGBufferFragmentShader"))
							Map->CompiledShaders[Index].SourceEntryPoint = "MissingPassShader";
					ASSERT_TRUE(Map->IsComplete(Map->RequiredEntries));
					Durin::Testing::InstallTestShaderMap_RenderThread(*Slot, std::move(Map), Properties);
				});
		}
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
				EXPECT_EQ(Shadow.Opaque.front().Command->MaterialRenderProxy, DefaultProxy);
				if (Publication == EPublication::SharedDefault)
				{
					EXPECT_EQ(Prepared.Opaque.front().Command->Material.get(), Default);
					EXPECT_EQ(Prepared.Opaque.front().Command->MaterialRenderProxy, InstanceProxy);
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

TEST_F(FStaticMeshRenderPreparationVulkanTests, FamilyPacksAllChannelVisibleLightsPerView)
{
	using namespace Durin;
	using namespace Durin::Tests;
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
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

TEST_F(FStaticMeshRenderPreparationVulkanTests, SplineMirrorsMatchStaticTransformsInPixelsAndNormalMapping)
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
			Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
			ASSERT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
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
						std::make_unique<FStaticMeshSceneProxy>(Data.get(), std::vector<Durin::FMaterialRenderProxy*>{Material}), StaticTransform));
					ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Spline, FPrimitiveComponentId(602),
						std::make_unique<FSplineMeshSceneProxy>(Data.get(), std::vector<Durin::FMaterialRenderProxy*>{Material}, Dynamic), World));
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
							Covered += Depth > 0.0f;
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
					std::make_unique<FSplineMeshSceneProxy>(Data.get(), std::vector<Durin::FMaterialRenderProxy*>{TwoSided->GetRenderProxy()}, Dynamic), World));
				ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Spline, FPrimitiveComponentId(602),
					std::make_unique<FSplineMeshSceneProxy>(Data.get(), std::vector<Durin::FMaterialRenderProxy*>{SingleSided->GetRenderProxy()}, Dynamic), World));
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
					const auto Before = Scene.GPUScene->GetStatistics();
					SameFrameMap = Renderer.RenderHitProxies(Commands, &Scene, Request);
					if (LastMap && SameFrameMap)
					{
						const auto After = Scene.GPUScene->GetStatistics();
						EXPECT_GT(After.InstanceIdUploadBytes, Before.InstanceIdUploadBytes);
						EXPECT_EQ(After.UploadBytes, Before.UploadBytes);
					}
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
	// Two visible draws with the same material share one view cache, but never their request IDs.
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
	EnqueueRenderCommand("CheckMixedInstanceSubmission", [&](FRHICommandListImmediate& Commands) {
		FStaticMeshPreparationCache Facts;
		Facts.bAllowInstanceRanges = true;
		const auto Prepared = PrepareStaticMeshView_RenderThread(Commands, Scene.GetPrimitiveSceneInfos(),
			Request.View, ERasterMode::Solid, ERenderPreparationMode::Full, &Facts);
		const auto Found = std::ranges::find(Prepared.Primitives, FPrimitiveComponentId(501), &FPreparedStaticMeshPrimitive::PrimitiveId);
		ASSERT_NE(Found, Prepared.Primitives.end());
		EXPECT_EQ(Found->InstanceSceneDataId.Id, 3u);
		EXPECT_FALSE(Found->InstanceRuns);
		EXPECT_EQ(std::ranges::count(Prepared.Primitives, FPrimitiveComponentId(501), &FPreparedStaticMeshPrimitive::PrimitiveId), 1);
	});
	FlushRenderingCommands();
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

static void VerifyCasterUpdates(Durin::FStaticMeshRenderData& Data, const Durin::FMaterialRenderProxyRef& Material,
	const Durin::FMaterialRenderProxyRef& Replacement)
{
	using namespace Durin;
	using namespace RendererPrivate;
	struct FDynamicProxy final : FStaticMeshSceneProxy
	{
		using FStaticMeshSceneProxy::FStaticMeshSceneProxy;
		auto DrawStaticElements(FStaticPrimitiveDrawInterface*) const -> void override {}
	};
	FSceneTestOwner Scene;
	const FPrimitiveComponentId Id(832);
	const FMatrix Identity(1.0);
	const auto Mirrored = Math::ScaleMatrix(FVector3(1.0, -2.0, 1.0));
	FMeshDrawDescriptionCache Templates;
	FPreparedStaticMeshView Original;
	FPrimitiveCustomData Custom;
	Custom.Values[0] = 0.75f;
	const auto CheckCaster = [&](const FMatrix& Transform, const FPrimitiveCustomData& Expected, bool bDynamic) {
		FSceneInterfaceTestAccess::FlushPrimitiveUpdates(*Scene);
		EnqueueRenderCommand("VerifyCasterUpdates", [&](FRHICommandListImmediate& Commands) {
			const auto& Owners = Scene->GetPrimitiveSceneInfos();
			ASSERT_EQ(Owners.size(), 1u);
			FStaticMeshPreparationCache Shared;
			Shared.Commands = &Templates;
			Templates.BeginSubmission();
			for (const auto Mode : {ERenderPreparationMode::Full, ERenderPreparationMode::ShadowDepth, ERenderPreparationMode::ShadowDepth})
			{
				auto Collected = CollectStaticMeshView_RenderThread(Commands, Owners, MakeOrthographicView(2.0),
					ERasterMode::Solid, Mode, &Shared);
				auto Inputs = ResolveCollectedStaticMeshView_RenderThread(Commands, std::move(Collected), &Shared);
				auto Prepared = PrepareStaticMeshInputs(*Inputs);
				ASSERT_EQ(Prepared.GetNumSections(), 1u);
				ASSERT_EQ(Prepared.Primitives.size(), 1u);
				const auto& Instance = Prepared.Primitives.front();
				EXPECT_EQ(Instance.PrimitiveId, Id);
				EXPECT_EQ(Instance.SceneInfo.Resolve(), Owners.front());
				EXPECT_EQ(bool(Instance.StaticMeshes), !bDynamic);
				EXPECT_EQ(Instance.CustomPrimitiveData, Expected);
				EXPECT_EQ(Instance.LocalToWorld, Transform);
				EXPECT_EQ(Instance.WorldBounds.Min, Owners.front()->GetWorldBounds().Min);
				EXPECT_EQ(Instance.WorldBounds.Max, Owners.front()->GetWorldBounds().Max);
				ASSERT_TRUE(Instance.CollectedBinding);
				EXPECT_EQ(Instance.CollectedBinding->Declaration, Data.LODVertexFactories[0].VertexFactory.GetDeclaration());
				const auto& Draw = Prepared.GetDraw(0);
				EXPECT_EQ(Draw.Command->Indices.Buffer, Data.LODResources[0].IndexBuffer.GetRHI());
				EXPECT_EQ(Draw.StaticMeshIndex == INDEX_NONE_U32, bDynamic);
				if (Mode == ERenderPreparationMode::Full)
					EXPECT_EQ(Draw.Command->MaterialRenderProxy.GetReference(), (bDynamic ? Replacement : Material).GetReference());
				if (Mode != ERenderPreparationMode::ShadowDepth) continue;
				if (Original.Primitives.empty()) Original = Prepared;
				if (Transform[1][1] < 0)
				{
					EXPECT_EQ(Original.RenderFrame, Prepared.RenderFrame);
					EXPECT_NE(Instance.WorldBounds.Max.y, Original.Primitives.front().WorldBounds.Max.y);
					EXPECT_NE(Draw.Command->PipelineKey.Rasterizer.FrontFace, Original.GetDraw(0).Command->PipelineKey.Rasterizer.FrontFace);
				}
			}
			EXPECT_EQ(Shared.StaticCollection.Batches.size(), bDynamic ? 0u : 1u);
			Templates.EndSubmission();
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
		EXPECT_GT(GRenderFrameCounterRenderThread, Original.RenderFrame);
	});
	Scene->UpdatePrimitiveTransform(Id, Identity);
	Custom.Values[0] = 0.25f;
	Scene->UpdatePrimitiveCustomData(Id, Custom);
	CheckCaster(Identity, Custom, false);
	FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, Id);
	FSceneInterfaceTestAccess::FlushPrimitiveUpdates(*Scene);
	EnqueueRenderCommand("VerifyRetiredCaster", [&](FRHICommandListImmediate& Commands) {
		ASSERT_EQ(Original.Primitives.size(), 1u);
		EXPECT_FALSE(Original.Primitives.front().SceneInfo.Resolve());
		EXPECT_TRUE(Scene->GetPrimitiveSceneInfos().empty());
		auto Empty = PrepareStaticMeshView_RenderThread(Commands, Scene->GetPrimitiveSceneInfos(),
			MakeOrthographicView(2.0), ERasterMode::Solid, ERenderPreparationMode::ShadowDepth);
		EXPECT_EQ(Empty.GetNumSections(), 0u);
	});
	FlushRenderingCommands();
	FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, Id,
		std::make_unique<FDynamicProxy>(&Data, std::vector{Replacement}), Identity);
	CheckCaster(Identity, {}, true);
	ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, Id,
		std::make_unique<FStaticMeshSceneProxy>(&Data, std::vector{Material}), Identity));
	CheckCaster(Identity, {}, false);
}

TEST_F(FStaticMeshRenderPreparationVulkanTests, HiddenStaticMeshPublishesReadyLODsBeforeVisibility)
{
	using namespace Durin;
	Tests::FScopedComponentPSOPrecacheMode PrecacheMode(EComponentPSOPrecacheMode::Disabled);
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
	Durin::Testing::FEngineTestEnvironment EngineEnv;
	ASSERT_TRUE(EngineEnv.InitForRendering(Renderer));
	TStrongObjectPtr<DMaterial> Single(NewObject<DMaterial>()), Double(NewObject<DMaterial>());
	for (auto* Source : {Single.Get(), Double.Get()})
	{
		FMaterialStaticProperties Properties;
		Properties.bTwoSided = Source == Double.Get();
		ASSERT_TRUE(Source->SetStaticProperties(Properties));
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_BaseColor).SetConstant({0.7f, 0.4f, 0.2f});
		ASSERT_TRUE(Source->SetMaterialExpressions({}, Outputs));
		Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Source);
		ASSERT_EQ(Source->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
	}
	auto Data = MakeMultiLODRenderData();
	FReleaseMesh ReleaseMesh{*Data};
	FSceneTestOwner Scene;
	FMaterialRenderProxy* Material = Single->GetRenderProxy();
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
				auto DrawMesh(const FMeshBatch& Mesh, float ScreenSize, const FMaterialRenderProxy* Material) -> void override
				{
					FMeshBatch Shadow = Mesh;
					Shadow.bUseForMaterial = false;
					Target.DrawMesh(Shadow, ScreenSize, Material);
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
	constexpr size_t PerLOD = 3;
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
			EXPECT_TRUE(List.Meshes[LOD].bSupportsCachingMeshDrawCommands);
		}
		const auto* Storage = Scene->FindCachedMeshDrawCommands();
		ASSERT_TRUE(Storage);
		EXPECT_EQ(Storage->Num(), TwoLODs);
		EXPECT_TRUE(Scene->UpdateStaticMeshes().empty());
	});
	FlushRenderingCommands();
	EXPECT_EQ(RenderHidden(TwoLODs), TwoLODs);
	const auto Config = Renderer.GetSceneRenderPreparationConfig(Scene->GetFeatureLevel());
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
		// Both views can classify the packed scene while the first command reader is gated.
		std::vector<FViewInfo> Views(2);
		FVisibilityTaskData Visibility(Task);
		Visibility.LaunchVisibilityTasks(*Scene, Views);
		EXPECT_TRUE(Visibility.FinishLightVisibility());
		for (const size_t Index : {1u, 0u})
		{
			const auto Frustum = Visibility.GetFrustumTask(Index);
			EXPECT_TRUE(Frustum.IsValid());
			const bool bReady = Frustum.Wait(5.0);
			EXPECT_TRUE(bReady);
			if (!bReady) break;
			EXPECT_FALSE(Visibility.GetRelevanceTask(Index, 0).IsCompleted());
			const auto& Visible = Views[Index].Logical.Visibility;
			EXPECT_EQ(Visible.Counts.HiddenPrimitives, 1u);
			EXPECT_TRUE(Visible.SceneInfos.empty());
		}
		EXPECT_FALSE(Task.IsCompleted());
		EXPECT_FALSE(Reader.IsCompleted());
		EXPECT_FALSE(Owner->IsVisible());
		EXPECT_EQ(Owner->GetStaticMeshes()->Meshes.size(), 2u);
		EXPECT_EQ(Storage.Num(), 0u);
		const auto Missing = Storage.SelectStaticCommand(*Owner, *Owner->GetStaticMeshes(), 0, RendererPrivate::EMeshPipelinePass::Forward);
		EXPECT_FALSE(Missing.Command);
		Gate.Trigger();
		// The first pass reader reaches published commands through its prerequisite alone.
		for (size_t Index : {1u, 0u})
		{
			EXPECT_TRUE(Visibility.ProcessRenderThreadTasks(Index));
			EXPECT_TRUE(Visibility.GetRelevanceTask(Index, 0).IsCompleted());
		}
		ASSERT_TRUE(Reader.Wait());
		EXPECT_TRUE(Task.IsCompleted());
		EXPECT_EQ(Pass.GetMeshDrawCommands().size(), 1u);
		EXPECT_EQ(Scene->FindCachedMeshDrawCommands()->Num(), TwoLODs);
		EXPECT_FALSE(Storage.CacheMeshDrawCommands(Graph, *Scene, Scene->UpdateStaticMeshes(), Config).IsValid());

		Visibility.Finish();
		Owner->SetVisible(true);
		for (const bool Parallel : {false, true})
		{
			using namespace RendererPrivate;
			std::vector<FViewInfo> Family(2);
			for (auto& Eye : Family) Eye.Settings.Mode.LODMode = EViewLODMode::ForceLOD0;
			FVisibilityTaskData Work;
			Work.LaunchVisibilityTasks(*Scene, Family, Parallel);
			ASSERT_TRUE(Work.FinishLightVisibility());
			int32 PreviousSlot = INDEX_NONE;
			for (const size_t Index : {1u, 0u})
			{
				ASSERT_TRUE(Work.ProcessRenderThreadTasks(Index));
				const auto& Eye = Family[Index];
				const auto& Visible = Eye.Logical.Visibility;
				ASSERT_EQ(Visible.StaticReferences, std::vector<uint32>{0});
				const auto& Packet = Visible.PrimitiveViewRelevanceMap[Owner->GetIndex()];
				ASSERT_EQ(Packet.FirstReference, 0u);
				ASSERT_EQ(Packet.NumReferences, 1u);
				const auto Selected = Storage.SelectStaticCommand(*Owner, *Owner->GetStaticMeshes(),
					Visible.StaticReferences[Packet.FirstReference], EMeshPipelinePass::GBuffer);
				ASSERT_TRUE(Selected.Command);
				if (PreviousSlot != INDEX_NONE) EXPECT_EQ(Selected.Source.CommandIndex, PreviousSlot);
				PreviousSlot = Selected.Source.CommandIndex;
				EXPECT_EQ(Selected.Command->CachedPipelineId->DepthStencilState->GetInitializer().CompareOp,
					ERHIDepthCompareOp::GreaterOrEqual);
			}
		}
		Owner->SetVisible(false);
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

		const auto Ready = Material->GetMaterialNoFallback(Material->GetFeatureLevel())->shared_from_this();
		Durin::Testing::InstallTestShaderMap_RenderThread(*Material, nullptr, {}, true);
		const auto Pending = Scene->UpdateStaticMeshes();
		ASSERT_EQ(Pending.size(), 1u);
		ASSERT_EQ(Pending.front(), Owner);
		Tasks::FTaskEvent PendingGate("StaticMesh.MaterialPublication");
		const auto Previous = Storage.CacheMeshDrawCommands(Graph, *Scene, Pending, Config, Tasks::Prerequisites(PendingGate));
		EXPECT_TRUE(Previous.IsValid());
		EXPECT_FALSE(Previous.IsCompleted());
		PendingGate.Trigger();
		Material->SetMaterial_RenderThread(Ready, {});
		EXPECT_TRUE(Previous.IsCompleted());
		EXPECT_EQ(Storage.Num(), 0u);
		// The next family must service exactly one newer request.
	});
	FlushRenderingCommands();
	ExpectedSubmissions += 2;
	EXPECT_EQ(RenderHidden(TwoLODs), TwoLODs);

	SetLastLODReady(true);
	const auto ThreeLODs = RenderHidden(3 * PerLOD);
	ASSERT_EQ(ThreeLODs, 3 * PerLOD);
	EnqueueRenderCommand("VerifyCascadeCommandReuse", [&](FRHICommandListImmediate& Commands) {
		using namespace RendererPrivate;
		const auto& Owners = Scene->GetPrimitiveSceneInfos();
		ASSERT_EQ(Owners.size(), 1u);
		auto& Owner = *Owners.front();
		const auto& Storage = *Scene->FindCachedMeshDrawCommands();
		FStaticMeshPreparationCache Shared;
		FMeshDrawDescriptionCache Templates;
		Templates.BeginSubmission();
		Shared.Commands = &Templates;
		const auto Resolve = [&](double Extent) {
			auto Collected = CollectStaticMeshView_RenderThread(Commands, Owners, MakeOrthographicView(Extent),
				ERasterMode::Solid, ERenderPreparationMode::ShadowDepth, &Shared);
			return ResolveCollectedStaticMeshView_RenderThread(Commands, std::move(Collected), &Shared);
		};
		// The first cascade builds the description. Later cascades can borrow its published section.
		const auto Initial = Resolve(5.0);
		const auto Cold = PrepareStaticMeshInputs(*Initial);
		ASSERT_EQ(Cold.GetNumSections(), 1u);
		ASSERT_EQ(Cold.GetDraw(0).StaticMeshIndex, 2u);
		EXPECT_EQ(Cold.DrawDescriptionBuilds, 1u);
		const auto Far = Resolve(5.0);
		const auto Near = Resolve(2.0);
		const auto Again = Resolve(6.0);
		const auto A = PrepareStaticMeshInputs(*Far);
		const auto B = PrepareStaticMeshInputs(*Near);
		const auto C = PrepareStaticMeshInputs(*Again);
		for (const auto* View : {&A, &B, &C})
		{
			ASSERT_EQ(View->GetNumSections(), 1u);
			ASSERT_EQ(View->Primitives.size(), 1u);
		}
		EXPECT_EQ(Initial->GetBatch(0, 0).Batch, Far->GetBatch(0, 0).Batch);
		EXPECT_EQ(Far->GetBatch(0, 0).Batch, Again->GetBatch(0, 0).Batch);
		EXPECT_NE(Far->GetBatch(0, 0).Batch, Near->GetBatch(0, 0).Batch);
		EXPECT_EQ(Shared.StaticCollection.Batches.size(), 2u);
		EXPECT_EQ(A.GetDraw(0).Command, Cold.GetDraw(0).Command);
		EXPECT_EQ(A.GetDraw(0).Command, C.GetDraw(0).Command);
		EXPECT_EQ(C.DrawDescriptionBuilds, 0u);
		EXPECT_EQ(C.DrawDescriptionReuses, 1u);
		const auto Select = [&](const FPreparedStaticMeshView& Prepared) {
			const auto& Draw = Prepared.GetDraw(0);
			return Storage.SelectStaticCommand(Owner, *Owner.GetStaticMeshes(), Draw.StaticMeshIndex,
				EMeshPipelinePass::ShadowDepth, Prepared.GetPrimitive(Draw)->CollectedBinding.get());
		};
		const auto First = Select(A), OtherLOD = Select(B), Last = Select(C);
		ASSERT_TRUE(First.Command && OtherLOD.Command && Last.Command);
		EXPECT_EQ(First.Source, Last.Source);
		EXPECT_EQ(First.Command, Last.Command);
		EXPECT_NE(First.Source, OtherLOD.Source);
		EXPECT_NE(First.Command, OtherLOD.Command);
		EXPECT_EQ(B.GetDraw(0).StaticMeshIndex, 0u);
		Templates.EndSubmission();
	});
	FlushRenderingCommands();
	VerifyCasterUpdates(*Data, Material, Double->GetRenderProxy());
	SetLastLODReady(false);
	const auto Restored = RenderHidden(TwoLODs);
	EXPECT_EQ(Restored * 3, ThreeLODs * 2);
	auto Settings = Renderer.GetSceneRenderPreparationConfig(Scene->GetFeatureLevel()).Settings;
	const auto OriginalSettings = Settings;
	Settings.bHybrid = false;
	ASSERT_TRUE(Renderer.SetPreparationSettings(Settings));
	const auto ForwardOnly = RenderHidden(4);
	EXPECT_EQ(ForwardOnly, 4u);
	EXPECT_LT(ForwardOnly, Restored);
	ASSERT_TRUE(Renderer.SetPreparationSettings(OriginalSettings));
	EXPECT_EQ(RenderHidden(Restored), Restored);
	SetLastLODReady(true, true);
	EXPECT_EQ(RenderHidden(3), 3u); // One shadow command per LOD, with every receiver pass rejecting the same batches.

	// Reproduce the Stage 0 bulk update across range boundaries with two materials
	// and both transform signs. Each source retains both depth variants.
	FMaterialRenderProxy* TwoSided = Double->GetRenderProxy();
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
				EXPECT_FALSE(Rejected.Source);
				continue;
			}
			const auto& List = *Owner->GetStaticMeshes();
			ASSERT_EQ(List.Meshes.size(), 3u);
			for (uint32 Mesh = 0; Mesh < 3; ++Mesh)
			{
				std::vector<int32> Slots;
				const auto Check = [&](EMeshPipelinePass Pass, ERHIDepthCompareOp Depth) {
					const auto Selected = Storage.SelectStaticCommand(*Owner, List, Mesh, Pass);
					ASSERT_TRUE(Selected.Command);
					EXPECT_EQ(Selected.Source.MeshPass, Pass);
					EXPECT_EQ(std::ranges::find(Slots, Selected.Source.CommandIndex), Slots.end());
					Slots.push_back(Selected.Source.CommandIndex);
					const auto Info = Selected.Source;
					const auto* Command = Storage.GetCommand(Info);
					ASSERT_TRUE(Command && Command->bFinalized && Command->bCached);
					EXPECT_EQ(Command->CachedPipelineId->DepthStencilState->GetInitializer().CompareOp, Depth);
				};
				Check(EMeshPipelinePass::ShadowDepth, ERHIDepthCompareOp::Less);
				Check(EMeshPipelinePass::Forward, ERHIDepthCompareOp::GreaterOrEqual);
				Check(EMeshPipelinePass::GBuffer, ERHIDepthCompareOp::GreaterOrEqual);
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
		++Stale.Generation.Shader;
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

TEST_F(FStaticMeshRenderPreparationVulkanTests, ColdShaderPublicationSurvivesMapReplacementAndRecording)
{
	using namespace Durin;
	using namespace Durin::Tests;
	// This case releases every shader map's device resources, including those of a live renderer.
	Rendering->ReleaseRenderer();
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

TEST_F(FStaticMeshRenderPreparationVulkanTests, SceneFeatureLevelMatchesComponentMaterialAndPSOSelection)
{
	Durin::Tests::FScopedComponentPSOPrecacheMode PrecacheMode(Durin::EComponentPSOPrecacheMode::Enabled);
	using namespace Durin; using namespace Durin::Tests;
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints()); ASSERT_TRUE(Durin::RefreshAssetRegistry());
	auto& Renderer = Rendering->GetRenderer();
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
	Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
	const auto DefaultProgram = Material->GetGameThreadShaderMap(); ASSERT_TRUE(DefaultProgram);
	TStrongObjectPtr<DWorld> HighWorld(NewObject<DWorld>()), LowWorld(NewObject<DWorld>());
	ASSERT_TRUE(HighWorld->InitWorld({.Renderer = &Renderer}));
	ASSERT_TRUE(LowWorld->InitWorld({.Renderer = &Renderer, .FeatureLevel = ERHIFeatureLevel::ES3_1}));
	auto* HighScene = static_cast<FScene*>(HighWorld->GetRenderScene());
	auto* LowScene = static_cast<FScene*>(LowWorld->GetRenderScene());
	EXPECT_EQ(HighScene->GetFeatureLevel(), GDynamicRHI->RHIGetCapabilities()->FeatureLevel);
	EXPECT_EQ(LowScene->GetFeatureLevel(), ERHIFeatureLevel::ES3_1);
	EXPECT_FALSE(Renderer.CreateScene(static_cast<ERHIFeatureLevel>(255)));
	auto* Mesh = NewObject<DStaticMesh>();
	struct FSceneCleanup {
		DWorld* High; DWorld* Low; DStaticMesh* Mesh;
		~FSceneCleanup() {
			High->CleanupWorld();
			Low->CleanupWorld();
			FlushRenderingCommands();
			auto* Data = FStaticMeshTestAccess::GetMutableRenderData(Mesh);
			if (Data) EnqueueRenderCommand("CapturePreparedStaticMeshView", [Data](FRHICommandListImmediate&) { Data->ReleaseResources(); });
			FlushRenderingCommands(); MarkAsGarbage(Mesh); CollectGarbage(Durin::EObjectFlags::Standalone); FlushRenderingCommands();
		}
	} Cleanup{HighWorld.Get(), LowWorld.Get(), Mesh};
	std::vector<FMeshMaterialSlotDefinition> Slots;
	for (uint32 Slot = 0; Slot < 4; ++Slot) Slots.push_back({.Name = FName(std::format("FeatureSlot{}", Slot)), .SourceMaterialIndex = Slot, .DefaultMaterial = Material.Get()});
	auto RenderData = MakeRenderData();
	for (size_t Index = 0; Index < Slots.size(); ++Index)
		RenderData->MaterialSlots[Index].Name = Slots[Index].Name.ToString();
	FStaticMeshTestAccess::SetMaterialSlots(Mesh, std::move(Slots));
	ASSERT_TRUE(PublishStaticMeshRenderData(*Mesh, std::move(RenderData)));
	auto AddComponent = [&](DWorld& World) -> DStaticMeshComponent* {
		auto* Level = World.InitializePersistentLevel();
		auto* Actor = Level->SpawnActor<AActor>();
		auto* Component = Cast<DStaticMeshComponent>(Actor->AddInstanceComponent(DStaticMeshComponent::StaticClass()));
		Component->SetStaticMesh(Mesh);
		return Component;
	};
	auto* HighComponent = AddComponent(*HighWorld);
	auto* LowComponent = AddComponent(*LowWorld);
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
			HighScene->UpdateAllPrimitiveSceneInfos();
			LowScene->UpdateAllPrimitiveSceneInfos();
			Ready = HighScene->GetPrimitiveSceneInfos().size() == 1
				&& LowScene->GetPrimitiveSceneInfos().size() == 1;
		});
		FlushRenderingCommands(); if (!Ready) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_TRUE(Ready) << HighComponent->GetPSOPrecacheDiagnostic() << "; " << LowComponent->GetPSOPrecacheDiagnostic();
	const auto HighProgram = Material->GetGameThreadShaderMap(HighScene->GetFeatureLevel());
	const auto LowProgram = Material->GetGameThreadShaderMap(LowScene->GetFeatureLevel());
	ASSERT_TRUE(HighProgram && LowProgram);
	const auto LowProperties = Material->GetMaterialResource(LowScene->GetFeatureLevel())->GetEffectiveProperties();
	EXPECT_EQ(Material->GetGameThreadShaderMap(), DefaultProgram);
	EXPECT_EQ(LowProgram->CompilationOutput.FeatureLevel, ERHIFeatureLevel::ES3_1);
	if (HighScene->GetFeatureLevel() != ERHIFeatureLevel::ES3_1)
		EXPECT_NE(HighProgram->ShaderMapId, LowProgram->ShaderMapId);
	const auto Factory = RendererPrivate::FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey()); ASSERT_TRUE(Factory);
	const std::array Factories{FPSOPrecacheVertexFactoryData(&Factory->GetType())};
	std::vector<FMaterialPSOPrecacheRequestID> Repeated;
	ASSERT_TRUE(Material->PrecachePSOs(Renderer, ERHIFeatureLevel::ES3_1, Factories, {}, EPSOPrecachePriority::Medium, Repeated));
	ASSERT_EQ(Repeated.size(), 1u);
	ASSERT_EQ(LowComponent->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequestIDs().size(), 1u);
	EXPECT_EQ(Repeated[0].GetValue(), LowComponent->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequestIDs()[0].GetValue());
	{
		Testing::FRenderTestEngine Host(Renderer, EWorldType::Game);
		Testing::FEngineTestEnvironment EngineEnv(&Host);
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
		EngineEnv.SetEngine(nullptr);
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
		for (auto* Scene : {HighScene, LowScene}) {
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
				const auto Properties = LowProperties;
				auto Identity = Properties;
				const auto Raster = DirectCollector->GetPSOPrecacheVariants(InitialConfig, {}).front().Raster;
				FMeshPassProcessorBatch Batch{Identity, *Factory, MakeMeshPipelineState(Identity, Raster),
					EGeometryTopology::TriangleList, {}, true};
				FMeshPassShaders Shaders;
				const auto Generation = Renderer.GetResourceInvalidationSnapshot_RenderThread().Generation;
				const auto ShaderContext = DirectCollector->PrepareShaders(Batch, LowProgram, Shaders);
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
				ASSERT_TRUE(LowProgram->TryGetShaders(SplineQuery, Spline->VertexFactory(), SplineStages));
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
				EXPECT_FALSE(DirectCollector->PrepareShaders(Batch, LowProgram, WrongMaterial));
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
					const auto Prepared = PrepareStaticMeshView_RenderThread(Commands, LowScene->GetPrimitiveSceneInfos(), BindingView, ERasterMode::Solid, ERenderPreparationMode::ShadowDepth);
					ASSERT_FALSE(Prepared.Opaque.empty());
					auto BindingDraw = Prepared.Opaque.front();
					const auto* Primitive = Prepared.GetPrimitive(BindingDraw); ASSERT_TRUE(Primitive && Primitive->CollectedBinding);
					auto PassProcessorInstance = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::ShadowDepth); auto& PassProcessor = *PassProcessorInstance;
					const FMeshPassProcessorBatch ShadowBatch{BindingDraw.Command->Material->GetRenderingThreadProperties(), *Factory,
						{BindingDraw.Command->PipelineKey.Rasterizer, BindingDraw.Command->PipelineKey.Depth, BindingDraw.Command->PipelineKey.ColorBlend},
						BindingDraw.Command->PipelineKey.Topology, {}, BindingDraw.Command->bSupportsGBuffer};
					FMeshPassShaders ShadowShaders;
					const auto ShaderContext = PassProcessor.PrepareShaders(ShadowBatch, LowProgram, ShadowShaders);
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

					auto* Proxy = BindingDraw.Command->MaterialRenderProxy;
				ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
				FResolvedStaticMeshView::FMaterialUniform PassMaterial;
				auto* Cache = &Proxy->GetUniformExpressionCache();
				FMaterialRenderProxy::UpdateDeferredCachedUniformExpressions(Commands, [&](const auto& Map, FUniformExpressionCache& Target) {
					if (&Target == Cache) Target.UpdateUniformBuffer(Commands, Map);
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
					auto& Low = *LowScene;
					Persistent.Generation = Generation;
					auto Deferred = FDeferred::Capture(Low, Low.GetPrimitiveSceneInfos(), ShadowConfig, Generation);
					ASSERT_FALSE(Deferred.empty());
					for (auto& Range : Deferred) Range.Build();
					FDeferred::DeferredFinalizeMeshDrawCommands(Deferred, Persistent);
					if (!Persistent.Num()) { CommandReady = false; return; }
					ASSERT_EQ(Persistent.Num(), 1u);
					const auto Selection = Persistent.SelectStaticCommand(*Source, *Primitive->StaticMeshes, BindingDraw.StaticMeshIndex,
						Pipeline.GetDrawKey().Selection.Pass, Primitive->CollectedBinding.get());
					const auto Info = Selection.Source;
					ASSERT_TRUE(Info);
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
							ShadowBatch, LowProgram, Input.Material};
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
						FailedPass.DispatchDynamicMeshDrawCommands({{*Primitive, Failed.Opaque, Mask | 2, ShadowBatch, LowProgram, Input.Material}});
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
	ASSERT_EQ(DirectInitializers.size(), 1u + (InitialConfig.bSupportsWireframe ? 4u : 2u));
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
			Warmup = Durin::Tests::WarmupView(Renderer, Commands, Durin::FSceneViewFamily(LowScene, ConfigView), ConfigTarget);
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
		IRendererModule& Renderer;
		FRendererPreparationSettings OriginalSettings;
		~FConfigUpdateDrain()
		{
			Blocker.Release();
			EXPECT_TRUE(Renderer.SetPreparationSettings(OriginalSettings));
			FlushRenderingCommands();
		}
	} ConfigUpdateDrain{ConfigUpdateBlocker, Renderer, InitialConfig.Settings};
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
		EXPECT_EQ(Renderer.RenderViewFamily_RenderThread(Commands, Durin::FSceneViewFamily(LowScene, ConfigView), ConfigTarget).Result, ERenderViewResult::RendererResourcesUnavailable);
		FHitProxyRenderRequest Picking;
		Picking.View = MakeGeometryTestView(ConfigView);
		EXPECT_FALSE(Renderer.RenderHitProxies(Commands, LowScene, Picking));
	});
	FlushRenderingCommands();
}

TEST(FInstancedLevelTests, ReopensSandboxInstancesAndDrawsFromAuthoredCameras)
{
	using namespace Durin;
	using namespace Durin::Tests;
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
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	FModuleManager::Get().LoadModuleChecked("MeshBuilder");
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	FModuleManager::Get().LoadModuleChecked("RenderCore");
	Durin::Testing::FScopedRenderingEnvironment Rendering(Durin::ERHIBackend::Vulkan);
	auto& Renderer = Rendering.GetRenderer();
	Durin::Testing::FEngineTestEnvironment EngineEnv;
	ASSERT_TRUE(EngineEnv.InitForRendering(Renderer));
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
	Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Mesh);
	Mesh->RequestRenderDataAndResources();
	FlushRenderingCommands();
	struct FMeshCleanup { DStaticMesh* Mesh; ~FMeshCleanup() { Mesh->ReleaseResources(); FlushRenderingCommands(); } } MeshCleanup{Mesh};
	auto Proxy = ISM->CreateSceneProxy();
	ASSERT_NE(dynamic_cast<FInstancedStaticMeshSceneProxy*>(Proxy.get()), nullptr);
	const auto Instances = ISM->ExportRenderInstances();
	ASSERT_EQ(Instances.size(), 64u);
	const auto MeshBounds = Mesh->GetLOD0LocalBounds();
	ASSERT_TRUE(MeshBounds);
	FBox ExpectedBounds;
	for (uint32 I = 0; I < Instances.size(); ++I)
	{
		SCOPED_TRACE(I);
		FStaticMeshRenderInstance Expected{.Id = I + 1};
		Expected.LocalToPrimitive = Math::ScaleMatrix(FVector3(0.4 / Mesh->GetNormalizedSize()));
		Expected.LocalToPrimitive[3] = FVector4(0, (I % 2 ? -7.0 : 7.0) + 0.6 * ((I / 2) % 4), 0.6 * (I / 8) - 2.1, 1);
		Expected.CustomData.Values[0] = float(I + 1) / 64;
		EXPECT_EQ(Instances[I], Expected);
		const auto Bounds = TransformPrimitiveBounds(*MeshBounds, Expected.LocalToPrimitive);
		ExpectedBounds.AddPoint(Bounds.Min);
		ExpectedBounds.AddPoint(Bounds.Max);
	}
	EXPECT_EQ(Proxy->GetLocalBounds().Min, ExpectedBounds.Min);
	EXPECT_EQ(Proxy->GetLocalBounds().Max, ExpectedBounds.Max);
	const auto& Last = Instances.back();
	ASSERT_TRUE(ISM->SetInstanceCustomData(Last.Id, 31, std::array{7.f}));
	EXPECT_EQ(Proxy->GetInstanceSceneDataBuffers()->GetInstances().back().CustomData.Values[31], 0.f);

	ASSERT_TRUE(World->InitWorld({.Renderer = &Renderer}));
	auto* Scene = static_cast<FScene*>(World->GetRenderScene());
	struct FWorldCleanup
	{
		DWorld* World;
		~FWorldCleanup()
		{
			World->CleanupWorld();
		}
	} WorldCleanup{World};
	struct FInstanceSnapshot
	{
		FGPUSceneStatistics Stats;
		uint32 Offset;
		uint64 Occlusion;
	};
	const auto CheckInstances = [&](FScene* Target, DInstancedStaticMeshComponent* Component, float Expected) {
		FInstanceSnapshot State{};
		EnqueueRenderCommand("CheckPublishedInstances", [&, Id = Component->GetPrimitiveComponentId()](FRHICommandListImmediate&) {
			Target->UpdateAllPrimitiveSceneInfos();
			const auto& Infos = Target->GetPrimitiveSceneInfos();
			const auto Found = std::ranges::find(Infos, Id, &FPrimitiveSceneInfo::GetId);
			ASSERT_NE(Found, Infos.end());
			const auto Data = (*Found)->GetProxy().GetInstanceSceneDataBuffers();
			ASSERT_TRUE(Data);
			ASSERT_EQ(Data->GetInstances().size(), Instances.size());
			EXPECT_EQ(Data->GetInstances().back().Id.Id, Last.Id);
			EXPECT_EQ(Data->GetInstances().back().CustomData.Values[31], Expected);
			State = {Target->GPUScene->GetStatistics(), (*Found)->InstanceSceneDataOffset,
				Target->GetOcclusionRevision_RenderThread()};
		});
		FlushRenderingCommands();
		return State;
	};
	const auto CheckPublished = [&](float Expected) { return CheckInstances(Scene, ISM, Expected); };
	CheckPublished(7.f);
	ASSERT_TRUE(ISM->SetInstanceCustomData(Last.Id, 31, std::array{0.f}));
	// Recreation consumes the pending row even if the final slot matches the original.
	auto* OriginalOverride = ISM->GetMaterialOverride(0);
	ASSERT_TRUE(ISM->SetMaterial(0, OriginalOverride ? nullptr : DMaterial::GetDefaultMaterial()));
	ASSERT_TRUE(ISM->SetMaterial(0, OriginalOverride));
	// Synchronizing already queued work leaves unpublished component changes alone.
	FlushRenderingCommands();
	CheckPublished(7.f);
	World->SendAllEndOfFrameUpdates();
	CheckPublished(0.f);

	TStrongObjectPtr<DWorld> OtherWorld(NewObject<DWorld>());
	ASSERT_TRUE(OtherWorld->InitWorld({.Renderer = &Renderer}));
	FWorldCleanup OtherCleanup{OtherWorld.Get()};
	auto* OtherScene = static_cast<FScene*>(OtherWorld->GetRenderScene());
	auto* OtherLevel = OtherWorld->GetPersistentLevel();
	auto* OtherActor = OtherLevel->SpawnActor<AActor>();
	auto* OtherISM = Cast<DInstancedStaticMeshComponent>(OtherActor->AddInstanceComponent(DInstancedStaticMeshComponent::StaticClass()));
	ASSERT_TRUE(OtherISM && OtherISM->IsRegistered());
	ASSERT_TRUE(OtherISM->SetRenderInstances(Instances));
	OtherISM->SetStaticMesh(Mesh);
	CheckInstances(OtherScene, OtherISM, 0.f);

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
		auto Draw = [&] {
			return RenderPreparedGeometryView(Renderer, *Scene, View,
				FRHITextureCreateDesc::Create2D("InstancedLevel", 320, 180, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy),
				{}, [&](FRHICommandListImmediate& Commands, FRHITexture* Target) {
					ReadGeometryTexture(Commands, Target, Pixels);
				}, {.Options = Options, .CullingCapture = &Capture});
		};
		ASSERT_EQ(Draw(), ERenderViewResult::Success);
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
		if (ExpectedVisible)
		{
			const auto Before = CheckPublished(0.f);
			ASSERT_TRUE(ISM->SetInstanceCustomData(Last.Id, 31, std::array{9.f}));
			ASSERT_TRUE(OtherISM->SetInstanceCustomData(Last.Id, 31, std::array{5.f}));
			// Rendering this family must leave the other World's change pending.
			Renderer.BeginRenderingViewFamily(FSceneViewFamily(&*Scene, View));
			ASSERT_EQ(Draw(), ERenderViewResult::Success);
			const auto After = CheckPublished(9.f);
			CheckInstances(OtherScene, OtherISM, 0.f);
			OtherScene->UpdateSkyLighting();
			CheckInstances(OtherScene, OtherISM, 5.f);
			EXPECT_EQ(After.Occlusion, Before.Occlusion);
			EXPECT_EQ(After.Offset, Before.Offset);
			EXPECT_EQ(After.Stats.UploadBytes - Before.Stats.UploadBytes, sizeof(FPrimitiveCustomData));
			EXPECT_EQ(After.Stats.UploadRanges - Before.Stats.UploadRanges, 1u);
			ASSERT_EQ(Draw(), ERenderViewResult::Success);
			EXPECT_EQ(CheckPublished(9.f).Stats.UploadBytes, After.Stats.UploadBytes);
		}
	}
	ASSERT_TRUE(ISM->SetInstanceCustomData(Last.Id, 31, std::array{10.f}));
	Scene->UpdateSkyLighting();
	CheckPublished(10.f);
	ASSERT_TRUE(ISM->SetInstanceCustomData(Last.Id, 31, std::array{12.f}));
	ISM->UnregisterComponent();
	ASSERT_TRUE(ISM->SetInstanceCustomData(Last.Id, 31, std::array{11.f}));
	ISM->RegisterComponent();
	CheckPublished(11.f);
}
