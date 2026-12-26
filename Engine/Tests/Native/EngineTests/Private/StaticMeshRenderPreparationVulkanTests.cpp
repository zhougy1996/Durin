#include "UnitOrthoCameraTestSupport.h"
#include "PipelineStateCache.h"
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
#include "MixedGeometryPreparationTestSupport.h"
#include "StaticMeshTestAccess.h"
#include "PSOPrecache.h"
#include "PSOPrecacheComponent.h"
#include "ComponentPSOPrecacheTestSupport.h"
#include "Renderers/ForwardLighting.h"
#include "Renderers/MeshVertexFactory.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/InstanceCulling.h"
#include "MeshReadbackTestSupport.h"
#include "Renderers/RendererRDGAllocator.h"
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
#include "../../SceneViewWarmup.h"
#include "Rendering/StaticMeshBatchPublication.h"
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
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	Durin::Testing::RemoveTestWorkDirectory(Root);
	ASSERT_TRUE(Durin::InitializeAssetRuntime());
}

using FStaticMeshRenderPreparationVulkanTests = Durin::Testing::FVulkanRenderingTest;

TEST_F(FStaticMeshRenderPreparationVulkanTests,
	PreparesMixedGeometryAcrossRepeatedViews)
{
	auto RenderData = MakeRenderData();
	const auto Materials = MakeMixedGeometryMaterials();
	Durin::FSceneTestOwner SceneOwner;
	auto& Scene = *SceneOwner;
	constexpr size_t PrimitiveCount = 4;
	AddMixedGeometry(Scene, *RenderData, Materials, PrimitiveCount);
	Durin::FSceneInterfaceTestAccess::FlushPrimitiveUpdates(Scene);

	Durin::FSceneViewInitOptions View;
	View.UnconstrainedViewRect.Width = 192;
	View.UnconstrainedViewRect.Height = 108;
	View.Settings.Mode.VisibilityMode = Durin::EViewVisibilityMode::FrustumCullingDisabled;
	const auto Desc = Durin::FRHITextureCreateDesc::Create2D("MixedPasses", 192, 108, Durin::EPixelFormat::SRGBA8_UNORM)
		.SetFlags(Durin::ETextureCreateFlags::RenderTargetable | Durin::ETextureCreateFlags::ShaderResource);
	for (size_t Frame = 0; Frame < 2; ++Frame)
	{
		static Durin::FViewRenderTelemetry Observed;
		Observed = {};
		ASSERT_EQ(RenderPreparedGeometryView(Rendering->GetRenderer(), Scene, View, Desc, [] {
			Durin::SetViewRenderTelemetrySink(+[](const Durin::FViewRenderTelemetry& Value) { Observed = Value; });
		}), Durin::ERenderViewResult::Success);
		EXPECT_EQ(Observed.StaticMesh.OpaqueStaticMeshSections, 8u);
		EXPECT_EQ(Observed.StaticMesh.MaskedStaticMeshSections, 4u);
		EXPECT_EQ(Observed.StaticMesh.TranslucentStaticMeshSections, 4u);
		EXPECT_EQ(Observed.SplineMesh.PreparedSplineMeshPrimitives, 2u);
	}
	SceneOwner.Reset();
	Durin::FlushRenderingCommands();
	Durin::EnqueueRenderCommand("InitializePreparedStaticMeshResources",
		[&](Durin::FRHICommandListImmediate&) { RenderData->ReleaseResources(); });
	Durin::FlushRenderingCommands();
}

TEST_F(FStaticMeshRenderPreparationVulkanTests, SelectsPublishedAndGatheredSectionsIndependentlyPerView)
{
	using namespace Durin;
	using namespace RendererPrivate;
	struct FMixedProxy final : FStaticMeshSceneProxy
	{
		using FStaticMeshSceneProxy::FStaticMeshSceneProxy;
		mutable size_t Publications = 0;
		auto GetViewRelevance(const FSceneView& View) const -> FPrimitiveViewRelevance override
		{
			auto Result = FStaticMeshSceneProxy::GetViewRelevance(View);
			Result.bDynamicRelevance = View.Settings.Mode.LODMode == EViewLODMode::ForceLOD0;
			Result.bShadowRelevance = Result.bDynamicRelevance;
			return Result;
		}
		void DrawStaticElements(FStaticPrimitiveDrawInterface* PDI) const override
		{
			++Publications;
			struct FFirstSection final : FStaticPrimitiveDrawInterface
			{
				FStaticPrimitiveDrawInterface* Target;
				void DrawMesh(const FMeshBatch& Mesh, float Size, const FMaterialRenderProxy* Material) override
				{
					if (Mesh.bUseForMaterial && Mesh.SegmentIndex == 0) Target->DrawMesh(Mesh, Size, Material);
				}
			} First;
			First.Target = PDI;
			FStaticMeshSceneProxy::DrawStaticElements(&First);
		}
		void CollectMeshBatches(const FMeshCollectionContext& Context, FMeshBatchCollector& Collector) const override
		{
			ASSERT_TRUE(IsInRenderingThread());
			ASSERT_TRUE(Context.PreparedLOD);
			EXPECT_EQ(Context.PreparedLOD->Selected, 0u);
			FMeshBatchCollector All(Context.Purpose);
			FStaticMeshSceneProxy::CollectMeshBatches(Context, All);
			ASSERT_EQ(All.GetBatches().size(), 4u);
			auto Batch = All.GetBatches()[1];
			ASSERT_EQ(Batch.SegmentIndex, 1u);
			EXPECT_EQ(Collector.Add(std::move(Batch)), EGeometrySubmissionOutcome::Submitted);
		}
	};
	auto Data = MakeRenderData();
	FReleaseMesh Release{*Data};
	FSceneTestOwner Scene;
	EnqueueRenderCommand("InitMixedSections", [&](FRHICommandListImmediate& Commands) {
		ASSERT_TRUE(Data->InitResources(Commands));
	});
	FlushRenderingCommands();
	auto Proxy = std::make_unique<FMixedProxy>(Data.get(), MakeMixedGeometryMaterials());
	const auto* Source = Proxy.get();
	FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(812), std::move(Proxy), FMatrix(1.0));
	FSceneViewInitOptions View;
	View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = 96;
	View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
	View.Settings.Mode.RenderMode = ERenderMode::Unlit;
	const auto Target = FRHITextureCreateDesc::Create2D("MixedSections", 96, 96, EPixelFormat::SRGBA8_UNORM)
		.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource);
	const auto Render = [&](size_t Gathered, size_t Rebuilt) {
		static FViewRenderTelemetry Observed;
		Observed = {};
		ASSERT_EQ(RenderPreparedGeometryView(Rendering->GetRenderer(), *Scene, View, Target, [] {
			SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) { Observed = Value; });
		}), ERenderViewResult::Success);
		EXPECT_EQ(Observed.StaticMesh.OpaqueStaticMeshSections, 1u);
		EXPECT_EQ(Observed.StaticMesh.MaskedStaticMeshSections, Gathered);
		EXPECT_EQ(Observed.StaticMesh.PersistentCommandHits, 1u - Rebuilt);
		EXPECT_EQ(Observed.StaticMesh.ReceiverDynamicBuilds, Gathered + Rebuilt);
		EXPECT_EQ(Observed.StaticMesh.PreparedStaticMeshPrimitives, 1u);
	};
	Render(0, 0);
	View.Settings.Mode.LODMode = EViewLODMode::ForceLOD0;
	Render(1, 0);
	if (GDynamicRHI->RHIGetCapabilities()->bSupportsNonSolidFill)
	{
		View.Settings.Mode.RasterMode = ERasterMode::Wireframe;
		Render(1, 1);
	}
	EnqueueRenderCommand("CheckMixedCaster", [&](FRHICommandListImmediate&) {
		const auto& Info = *Scene->GetPrimitiveSceneInfos().front();
		const auto Revision = Info.GetStaticMeshCommandRevision();
		std::vector<FViewInfo> Family(2);
		Family[1].Settings.Mode.LODMode = EViewLODMode::ForceLOD0;
		FVisibilityTaskData Tasks;
		Tasks.LaunchVisibilityTasks(*Scene, Family, true);
		ASSERT_TRUE(Tasks.FinishLightVisibility());
		for (const size_t Index : {1u, 0u})
		{
			ASSERT_TRUE(Tasks.ProcessRenderThreadTasks(Index));
			const auto& Visible = Family[Index].Logical.Visibility;
			const auto& Item = Visible.PrimitiveViewRelevanceMap.at(Info.GetIndex());
			EXPECT_TRUE(Item.Flags.bStaticRelevance);
			EXPECT_TRUE(Item.bHasCachedCommands);
			EXPECT_EQ(Item.Flags.bDynamicRelevance, Index == 1);
			EXPECT_EQ(bool(Item.Dynamic), Index == 1);
			EXPECT_EQ(Visible.BuildRequests.size(), Index);
		}
		EXPECT_EQ(Source->Publications, 1u);
		EXPECT_EQ(Info.GetStaticMeshCommandRevision(), Revision);
		FSceneView Eye;
		FShadowCasterPacket Hidden;
		Hidden.AddPrimitive(Info, Eye, {}, 0, false);
		EXPECT_EQ(Hidden.Members, 0u);
		Eye.Settings.Mode.LODMode = EViewLODMode::ForceLOD0;
		FShadowCasterPacket Packet;
		Packet.AddPrimitive(Info, Eye, {}, 0, false);
		FSceneVisibilityResult Selection;
		ASSERT_TRUE(Packet.AppendToSelection(Eye, Selection));
		ASSERT_EQ(Selection.BuildRequests.size(), 1u);
		const auto& Work = *Selection.BuildRequests.front().Relevance;
		ASSERT_EQ(Work.UncachedMeshes.size(), 1u);
		EXPECT_EQ(Work.UncachedMeshes.front().MeshIndex, 0u);
		EXPECT_EQ(Work.UncachedMeshes.front().PassMask, MeshPassMask(EMeshPipelinePass::ShadowDepth));
		ASSERT_TRUE(Work.Dynamic);
		ASSERT_EQ(Work.Dynamic->Batches.size(), 1u);
		EXPECT_EQ(Work.Dynamic->Batches.front().SegmentIndex, 1u);
	});
	FlushRenderingCommands();
}

TEST_F(FStaticMeshRenderPreparationVulkanTests, CachedRangesFollowLiveRowsAndRejectStaleViews)
{
	using namespace Durin;
	using namespace RendererPrivate;
	auto Data = MakeRenderData();
	FReleaseMesh Release{*Data};
	FSceneTestOwner Scene;
	EnqueueRenderCommand("InitCachedRange", [&](FRHICommandListImmediate& Commands) {
		ASSERT_TRUE(Data->InitResources(Commands));
	});
	FlushRenderingCommands();
	const FPrimitiveComponentId Id(871);
	const FStaticMeshRenderInstance A{10, FMatrix(1.0), {}}, B{20, FMatrix(1.0), {}};
	const FStaticMeshRenderInstance Mirror{15, Math::ScaleMatrix(FVector3(-1, 1, 1)), {}};
	const FStaticMeshRenderInstance Inactive{40, Math::ScaleMatrix(FVector3(1e-40, 1e20, 1e20)), {}};
	auto Proxy = std::make_unique<FInstancedStaticMeshSceneProxy>(Data.get(), MakeMixedGeometryMaterials(),
		FStaticMeshRenderInstances::TryCreate(std::array{A}).value());
	FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, Id, std::move(Proxy), FMatrix(1.0));
	FSceneViewInitOptions View;
	View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = 64;
	View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
	View.Settings.Mode.RenderMode = ERenderMode::Unlit;
	const auto Target = FRHITextureCreateDesc::Create2D("LiveCachedRange", 64, 64, EPixelFormat::SRGBA8_UNORM)
		.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource);
	ASSERT_EQ(RenderPreparedGeometryView(Rendering->GetRenderer(), *Scene, View, Target, {}), ERenderViewResult::Success);
	uint64 Revision = 0;
	uint32 InitialBase = INDEX_NONE_U32;
	std::array<const FMeshDrawCommand*, 2> Published{};
	FViewInfo Stale;
	FShadowCasterPacket OldShadow;
	FGPUScenePrimitiveData Pinned;
	const auto Check = [&](std::vector<uint32> Expected) {
		EnqueueRenderCommand("InspectLiveRange", [&](FRHICommandListImmediate&) {
			const auto& Info = *Scene->GetPrimitiveSceneInfos().front();
			const auto& List = *Info.GetStaticMeshes();
			ASSERT_EQ(List.Meshes.size(), 8u);
			for (uint32 Index = 0; Index < List.Meshes.size(); ++Index)
			{
				const auto& Mesh = List.Meshes[Index];
				EXPECT_EQ(Mesh.Winding, Index % 2 ? -1 : 1);
				EXPECT_EQ(Mesh.SegmentIndex, Index / 2);
				EXPECT_TRUE(Mesh.CastShadow);
				EXPECT_EQ(Info.GetStaticMeshRelevance(Index).CanCache(Mesh), Mesh.SegmentIndex != 2);
			}
			const auto Base = Info.InstanceSceneDataOffset;
			const bool First = !Published[0];
			if (First)
			{
				Revision = Info.GetStaticMeshCommandRevision();
				InitialBase = Base;
			}
			EXPECT_EQ(Revision, Info.GetStaticMeshCommandRevision());
			for (uint32 Index = 0; Index < 2; ++Index)
			{
				const auto& Mesh = List.Meshes[Index];
				EXPECT_EQ(Mesh.CacheEligibility, EMeshCommandCacheEligibility::Eligible);
				if (First && Index == 0)
				{
					using E = EMeshCommandCacheEligibility;
					const auto Reject = [&](auto Change, E Reason) {
						FMeshBatch Copy = Mesh;
						Change(Copy);
						EXPECT_EQ(SupportsCachingMeshDrawCommands(Copy), Reason);
					};
					Reject([](auto& M) { M.SegmentIndex = INDEX_NONE_U32; }, E::ElementCount);
					Reject([](auto& M) { M.bViewDependentArguments = true; }, E::ViewDependent);
					Reject([](auto& M) { M.bHasExternalBindings = true; }, E::ExternalBinding);
					Reject([](auto& M) { M.Binding.reset(); }, E::UnstableGeometry);
					Reject([](auto& M) { M.InstanceSceneDataId = {10}; }, E::UnsupportedAddress);
					Reject([](auto& M) { M.Winding = 0; }, E::UnsupportedAddress);
					Reject([](auto& M) { M.PrimitiveIdMode = EPrimitiveIdMode::PrimID_DynamicPrimitiveShaderData; }, E::UnsupportedAddress);
					auto Spline = std::make_unique<FSplineMeshBatchBinding>();
					static_cast<FVertexFactoryInputBinding&>(*Spline) = *Mesh.GeometryRecord->GetBinding();
					auto Replacement = Mesh.GeometryRecord->WithBinding(std::move(Spline));
					ASSERT_TRUE(Replacement);
					Reject([&](auto& M) {
						M.GeometryRecord = *Replacement;
						M.Binding = M.GeometryRecord->GetBinding();
						M.FactoryKey = M.Binding->GetFactoryKey();
						M.LayoutKey = M.Binding->GetLayoutKey();
					}, E::UnsupportedFactory);
				}
				EXPECT_FALSE(Mesh.InstanceRuns);
				EXPECT_FALSE(Mesh.InstanceSceneDataId.IsValid());
				const auto Selected = Scene->SelectStaticCommand(Info, List, Index, EMeshPipelinePass::Forward);
				ASSERT_TRUE(Selected.Command);
				if (First) Published[Index] = Selected.Command;
				EXPECT_EQ(Published[Index], Selected.Command);
			}
			const auto Gather = [&](FViewInfo& Eye) {
				Eye.Settings.Mode = View.Settings.Mode;
				FVisibilityTaskData Tasks;
				Tasks.LaunchVisibilityTasks(*Scene, {&Eye, 1}, true);
				ASSERT_TRUE(Tasks.FinishLightVisibility());
				ASSERT_TRUE(Tasks.ProcessRenderThreadTasks(0));
				const auto& Requests = Eye.Logical.Visibility.BuildRequests;
				ASSERT_EQ(Requests.size(), Expected.empty() ? 0u : 1u);
				if (!Expected.empty())
				{
					const auto& Uncached = Requests.front().Relevance->UncachedMeshes;
					ASSERT_EQ(Uncached.size(), 1u);
					EXPECT_TRUE(Uncached.front().bExpandRows);
					EXPECT_EQ(List.Meshes[Uncached.front().MeshIndex].SegmentIndex, 2u);
				}
			};
			FGPUSceneDynamicContext Submission(Scene->GPUScene);
			if (First)
			{
				Gather(Stale);
				OldShadow.AddPrimitive(Info, Stale, {}, MeshPassMask(EMeshPipelinePass::ShadowDepth), true);
				EXPECT_EQ(OldShadow.Members, 1u);
			}
			else if (Expected.size() == 3)
			{
				EXPECT_NE(Base, InitialBase);
				FSceneVisibilityResult OldSelection;
				EXPECT_FALSE(OldShadow.AppendToSelection(Stale, OldSelection));
				FMeshDrawCommandPassSet Rejected;
				Stale.Logical.Visibility.NumDynamicPrimitives = 1;
				EXPECT_FALSE(Stale.Logical.Visibility.AppendStaticCommands(*Scene, Submission, Rejected));
				EXPECT_FALSE(Rejected.GPUSceneView.Context);
			}
			FViewInfo Eye;
			Gather(Eye);
			auto& Output = Eye.Resolved.Scene.Receiver;
			ASSERT_TRUE(Eye.Logical.Visibility.AppendStaticCommands(*Scene, Submission, Output));
			EXPECT_EQ(Output.Observations.PersistentCommandMisses, 0u);
			auto& Pass = Output.Get(EMeshPipelinePass::Forward);
			std::vector<uint32> Actual;
			for (const auto& Instance : Pass.GetInstances())
			{
				EXPECT_FALSE(Instance.Metadata.bSupportsDynamicInstancing);
				if (Instance.SectionId != Info.GetStaticMeshRelevance(0).SectionId) continue;
				EXPECT_EQ(Instance.SceneData.InstanceId, Base);
				if (Instance.SceneData.Runs && !Pinned.Runs) Pinned = Instance.SceneData;
				Instance.SceneData.ForEachInstanceRange([&](uint32 Start, uint32 Count) {
					for (uint32 Row = Start; Row < Start + Count; ++Row) Actual.push_back(Row - Base);
				});
			}
			EXPECT_EQ(Actual, Expected);
		});
		FlushRenderingCommands();
	};
	Check({0});
	const auto Update = [&](std::vector<FStaticMeshRenderInstance> Rows, std::vector<uint32> Expected) {
		Scene->UpdatePrimitiveInstances(Id, FStaticMeshRenderInstances::TryCreate(Rows).value());
		FSceneInterfaceTestAccess::FlushPrimitiveUpdates(*Scene);
		Check(std::move(Expected));
	};
	Update({A, Mirror, B, Inactive}, {0, 2, 1});
	Scene->UpdatePrimitiveTransform(Id, Mirror.LocalToPrimitive);
	FSceneInterfaceTestAccess::FlushPrimitiveUpdates(*Scene);
	Check({1, 0, 2});
	Scene->UpdatePrimitiveTransform(Id, FMatrix(1.0));
	Update({Inactive}, {});
	Update({}, {});
	Update({B, A}, {0, 1});
	ASSERT_TRUE(Pinned.Runs);
	EXPECT_EQ(Pinned.GetInstanceCountOverride(), 2u);
	EXPECT_EQ(Pinned.Runs->NumRuns, 2u);
	const std::weak_ptr<const FMeshInstanceRuns> OldRuns = Pinned.Runs;
	Pinned = {};
	EXPECT_TRUE(OldRuns.expired());

	// Replacing the mixed materials with compatible opaque slots enables one unified depth record.
	auto* Opaque = MakeMaterial(EMaterialBlendMode::Opaque);
	auto Replacement = std::make_unique<FInstancedStaticMeshSceneProxy>(Data.get(), std::vector(4, Opaque),
		FStaticMeshRenderInstances::TryCreate(std::array{A, Mirror}).value());
	ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, Id, std::move(Replacement), FMatrix(1.0)));
	Scene->UpdatePrimitiveVisibility(Id, false);
	uint64 UnifiedRevision = 0;
	std::weak_ptr<const FMeshInstanceGroups> LastGroups;
	std::unordered_set<const FMeshDrawCommand*> Slots;
	const auto VerifyUnified = [&](bool Visible, bool Rebuilt) {
		ASSERT_EQ(RenderPreparedGeometryView(Rendering->GetRenderer(), *Scene, View, Target, {}), ERenderViewResult::Success);
		EnqueueRenderCommand("VerifyUnifiedISM", [&](FRHICommandListImmediate&) {
			const auto& Info = *Scene->GetPrimitiveSceneInfos().front();
			EXPECT_EQ(Info.IsVisible(), Visible);
			if (Rebuilt) EXPECT_GT(Info.GetStaticMeshCommandRevision(), UnifiedRevision);
			else EXPECT_EQ(Info.GetStaticMeshCommandRevision(), UnifiedRevision);
			UnifiedRevision = Info.GetStaticMeshCommandRevision();
			ASSERT_TRUE(Info.GetStaticMeshes());
			const auto& List = *Info.GetStaticMeshes();
			ASSERT_EQ(List.Meshes.size(), 10u);
			LastGroups = Info.InstanceGroups;
			std::unordered_set<const FMeshDrawCommand*> Current;
			for (uint32 Index = 0; Index < List.Meshes.size(); ++Index)
			{
				const auto& Mesh = List.Meshes[Index];
				const bool Depth = Index < 2;
				EXPECT_EQ(Mesh.CastShadow, Depth);
				EXPECT_EQ(Mesh.bUseForMaterial, !Depth);
				EXPECT_EQ(Mesh.Winding, Index % 2 ? -1 : 1);
				EXPECT_EQ(Mesh.GeometryRecord == Data->LODResources[0].ShadowGeometryRecord, Depth);
				EXPECT_EQ(bool(Scene->SelectStaticCommand(Info, List, Index, EMeshPipelinePass::ShadowDepth).Command), Depth);
				EXPECT_EQ(bool(Scene->SelectStaticCommand(Info, List, Index, EMeshPipelinePass::Forward).Command), !Depth);
				for (size_t Slot = 0; Slot < MeshPassSlotCount; ++Slot)
					if (const auto* Draw = Scene->SelectStaticCommand(Info, List, Index, static_cast<EMeshPipelinePass>(Slot)).Command)
						Current.insert(Draw);
			}
			ASSERT_FALSE(Current.empty());
			if (Slots.empty()) Slots = Current;
			else EXPECT_EQ(Current, Slots);
		});
		FlushRenderingCommands();
	};
	VerifyUnified(false, true);
	Scene->UpdatePrimitiveVisibility(Id, true);
	VerifyUnified(true, false);
	// Row count changes and repeated material rebuilds must reuse the same paged command slots.
	for (uint32 Count : {64u, 256u, 64u, 256u})
	{
		std::vector<FStaticMeshRenderInstance> Rows;
		for (uint32 Index = 0; Index < Count; ++Index)
			Rows.push_back({Index + 1, Index % 2 ? Mirror.LocalToPrimitive : A.LocalToPrimitive, {}});
		const auto PreviousGroups = LastGroups;
		ASSERT_FALSE(PreviousGroups.expired());
		Scene->UpdatePrimitiveInstances(Id, FStaticMeshRenderInstances::TryCreate(Rows).value());
		VerifyUnified(true, false);
		EXPECT_TRUE(PreviousGroups.expired());
		EnqueueRenderCommand("InvalidateISMSource", [&](FRHICommandListImmediate&) {
			Scene->UpdateStaticDrawListsForMaterials(std::array{Opaque});
		});
		VerifyUnified(true, true);
	}
	EnqueueRenderCommand("StreamISMGeometry", [&](FRHICommandListImmediate&) {
		Data->SetLODReady_RenderThread(0, false);
		EXPECT_FALSE(Scene->GetPrimitiveSceneInfos().front()->GetStaticMeshes());
		Data->SetLODReady_RenderThread(0, true);
	});
	VerifyUnified(true, true);
	FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, Id);
	FSceneInterfaceTestAccess::FlushPrimitiveUpdates(*Scene);
	EXPECT_TRUE(LastGroups.expired());
	EnqueueRenderCommand("CheckISMRetirement", [&](FRHICommandListImmediate&) {
		EXPECT_TRUE(Scene->GetPrimitiveSceneInfos().empty());
		Scene->ResetCachedMeshDrawCommands(); // Requires empty direct storage and zero bucket references.
	});
	FlushRenderingCommands();
}

TEST_F(FStaticMeshRenderPreparationVulkanTests, QualifiesIndependentMultiBatchGeometryAndFactory)
{
	using namespace Durin;
	using namespace Durin::Tests;
	const auto Local = RendererPrivate::FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
	const auto Spline = RendererPrivate::FindMeshVertexFactory(FSplineMeshBatchBinding{}.GetFactoryKey());
	ASSERT_TRUE(Local && Spline);
	EXPECT_TRUE(Local->SupportsCachingMeshDrawCommands(FStaticMeshBatchBinding{}));
	EXPECT_FALSE(Spline->SupportsCachingMeshDrawCommands(FSplineMeshBatchBinding{}));
	EXPECT_FALSE(FQualificationFactory{}.SupportsCachingMeshDrawCommands(FStaticMeshBatchBinding{}));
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
				const FQualificationFactory Factory(false, static_cast<uint32>(Index));
				const FMeshPassProcessorBatch Batch{Surface->GetRenderingThreadProperties(), Factory, {}, EGeometryTopology::TriangleList, {}, true};
				FMeshPassShaders Shaders;
				const auto Result = Processor.PrepareShaders(Batch.Material, Batch.Factory, Authored, Shaders);
				ASSERT_TRUE(Result) << Result.error();
				const FQualificationFactory Other(false, static_cast<uint32>(1 - Index));
				const FMeshPassProcessorBatch OtherBatch{Batch.Material, Other, {}, Batch.Topology, {}};
				FMeshPassShaderBindings Rejected;
				EXPECT_FALSE(Processor.PreparePipeline(OtherBatch, Shaders, Binding.Declaration, Rejected));
				EXPECT_FALSE(Rejected);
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
	EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& CommandList) {
		FSceneView View;
		View.ViewRect.Width = 192; View.ViewRect.Height = 108;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		Scene.UpdateAllPrimitiveSceneInfos();
		FViewInfo Eye;
		static_cast<FSceneView&>(Eye) = View;
		FVisibilityTaskData Work;
		Work.LaunchVisibilityTasks(Scene, {&Eye, 1}, false);
		ASSERT_TRUE(Work.FinishLightVisibility());
		ASSERT_TRUE(Work.ProcessRenderThreadTasks(0));
		const auto& Visible = Eye.Logical.Visibility;
		ASSERT_EQ(Visible.BuildRequests.size(), 2u);
		EXPECT_EQ(Visible.Counts.VisiblePrimitives, 2u);
		EXPECT_EQ(Visible.Counts.DrawRelevantPrimitives, 2u);
		ASSERT_EQ(Visible.PrimitiveViewRelevanceMap.size(), 2u);
		for (const auto& Relevance : Visible.PrimitiveViewRelevanceMap)
		{
			EXPECT_TRUE(Relevance.Flags.bDynamicRelevance);
			EXPECT_FALSE(Relevance.Flags.bStaticRelevance);
		}
		for (const auto& Request : Visible.BuildRequests)
		{
			ASSERT_TRUE(Request.Relevance->Dynamic);
			const auto& Batches = Request.Relevance->Dynamic->Batches;
			ASSERT_EQ(Batches.size(), 2u);
			EXPECT_GE(Batches.front().BatchId, uint64{1} << 40);
			EXPECT_GE(Batches.front().GetElement(0).ElementId, uint64{1} << 48);
		}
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
	View.Settings.DirectionalShadow.MaxCascadeCount = 1u;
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
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = 192; View.UnconstrainedViewRect.Height = 108;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		View.Settings.Mode.RenderMode = ERenderMode::Lit;
		Durin::Tests::SetUnitOrthoCamera(View);
		View.Settings.DirectionalShadow.MaxCascadeCount = 1u;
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
	ASSERT_NE(PublishLightForTest<FPointLightSceneProxy>(*ForwardOwner, FLightComponentId(3),
		FPointLightSceneData{.Position = {0, 0, 2}, .Intensity = 5.f, .Range = 8.f}), nullptr);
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
		Durin::Tests::SetUnitOrthoCamera(View);
		View.Settings.DirectionalShadow.MaxCascadeCount = 1u;
		const auto Desc = FRHITextureCreateDesc::Create2D("MeshPassFallback", 192, 108, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource);
		static FViewRenderTelemetry Telemetry;
		Telemetry = {};
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *ForwardOwner, View, Desc,
			[&] {
				SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) { Telemetry = Value; });
			}), ERenderViewResult::Success);
		// Opaque lighting uses volumes. Only admitted sorted translucency requires the grid.
		EXPECT_EQ(Telemetry.LocalRecordUploadBytes, bMissingTranslucent ? 0u : sizeof(FForwardLocalLightUniform));
		EXPECT_EQ(Telemetry.StaticMesh.WithheldPrimitives, bMissingTranslucent ? 1u : 0u);
		EXPECT_EQ(Telemetry.CombinedTranslucentGeometryDraws, bMissingTranslucent ? 0u : 1u);
		EXPECT_EQ(Telemetry.GBuffer.GBufferSuccessfulDraws, 1u);
		EXPECT_EQ(Telemetry.StaticMesh.StaticMeshSuccessfulDraws, bMissingTranslucent ? 0u : 1u);
	}
	ForwardOwner.Reset();
	FlushRenderingCommands();
	ForwardGeometry = {};
	// Replacement and detach cannot invalidate retained frame bindings/resources.
	auto OldBuffer = Geometries[0].Vertices.Buffer;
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
	EXPECT_NE(Geometries[0].Vertices.Buffer, OldBuffer);
	const auto Membership = Scene.GetPrimitiveSceneInfos().front()->GetSceneInfoRef();
	ASSERT_TRUE(Membership.IsSceneBound());
	const std::weak_ptr<const FVertexFactoryInputBinding> Binding = Geometries[0].Binding;
	Owner.Reset();
	FlushRenderingCommands();
	OldBuffer = {};
	Geometries = {};
	EXPECT_TRUE(Membership.GPUScene.expired());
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
			Family.Scene = Scene.Get();
			Family.bCaptureGraph = true;
			Family.StatisticsScope = EViewStatisticsScope::AllViews;
			for (uint32 Eye = 0; Eye < 2; ++Eye)
			{
				FSceneViewInitOptions View(Family);
				View.Settings.Mode.RenderMode = ERenderMode::Lit;
				View.Settings.DirectionalShadow.MaxCascadeCount = 1u;
				View.Settings.DirectionalShadow.Resolution = Eye == 0 ? 256u : 512u;
				View.ViewLightingChannelMask = Eye == 0 ? 1 : RightMask;
				View.UnconstrainedViewRect = {Eye * 64, 0, 64, 64};
				Durin::Tests::SetUnitOrthoCamera(View, {1.5 * Eye, 0, 0});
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
				const bool bLight = Pass.Name.ends_with("/Scene.DeferredDirectionalLight");
				if (!bLight && !Pass.Name.ends_with("/Scene.ProductionDeferred")) continue;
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
				EXPECT_FALSE(HasBinding("BasePassColor"));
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

TEST_F(FStaticMeshRenderPreparationVulkanTests, SplineCommandsFollowRasterAndRetainTheirUniformAcrossDeformation)
{
	using namespace Durin;
	using namespace Durin::Tests;
	using namespace RendererPrivate;
	struct FDynamicSpline final : FSplineMeshSceneProxy
	{
		using FSplineMeshSceneProxy::FSplineMeshSceneProxy;
		auto GetViewRelevance(const FSceneView& View) const -> FPrimitiveViewRelevance override
		{
			return FPrimitiveSceneProxy::GetViewRelevance(View);
		}
	};

	auto Data = MakeRenderData();
	Data->LODResources[0].Sections.resize(1);
	Data->RecalculateBounds();
	FReleaseMesh Release{*Data};
	EnqueueRenderCommand("InitSplineCache", [&](FRHICommandListImmediate& Commands) {
		ASSERT_TRUE(Data->InitResources(Commands));
	});
	FlushRenderingCommands();
	auto* Material = MakeMaterial(EMaterialBlendMode::Opaque);
	const std::vector<FMaterialRenderProxy*> Materials{Material};
	const FPrimitiveComponentId Id(872);
	FSplineMeshRenderDynamicData Shape;
	Shape.Params.StartPosition = {-1, 0, 0};
	Shape.Params.EndPosition = {1, 0, 0};
	Shape.Params.StartTangent = Shape.Params.EndTangent = {2, 0, 0};
	Shape.Params.SourceForwardMin = -1;
	Shape.Params.SourceForwardMax = 1;
	Shape.LocalBounds = Data->LocalBounds;
	auto World = Math::ScaleMatrix(FVector3(0.65));
	World[3][2] = 0.5;
	FSceneTestOwner Cached, Dynamic;
	FSceneInterfaceTestAccess::AddPrimitiveProxy(*Cached, Id, std::make_unique<FSplineMeshSceneProxy>(Data.get(), Materials, Shape), World);
	FSceneInterfaceTestAccess::AddPrimitiveProxy(*Dynamic, Id, std::make_unique<FDynamicSpline>(Data.get(), Materials, Shape), World);
	for (auto* Scene : {Cached.Get(), Dynamic.Get()})
		ASSERT_NE(PublishLightForTest<FDirectionalLightSceneProxy>(*Scene, FLightComponentId(1),
			FDirectionalLightSceneData{.Direction = {0, 0, -1}, .Intensity = 3}), nullptr);

	auto& Renderer = Rendering->GetRenderer();
	FSceneViewInitOptions View;
	View.UnconstrainedViewRect.Width = View.UnconstrainedViewRect.Height = 96;
	SetUnitOrthoCamera(View);
	View.Settings.Mode.RenderMode = ERenderMode::Lit;
	View.Settings.DirectionalShadow.MaxCascadeCount = 1;
	View.Settings.DirectionalShadow.Resolution = FSceneViewDirectionalShadowSettings::MinimumResolution;
	const auto Target = FRHITextureCreateDesc::Create2D("SplineCache", 96, 96, EPixelFormat::SRGBA8_UNORM)
		.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
	uint64 Revision = 0;
	std::shared_ptr<const FStaticMeshBatchList> Published;
	TRefCountPtr<FRHIUniformBuffer> Uniform;
	FByteBuffer PreviousDepth, PreviousShadow;
	const auto Compare = [&](bool Rebuild, bool Republish = false) {
		std::array<FByteBuffer, 2> Colors, Depths, Shadows;
		for (size_t I = 0; I < 2; ++I)
		{
			FPassCapture Reads;
			CaptureFirstShadowCascade(Reads, Shadows[I]);
			// Wireframe uses Forward and has no GBuffer completion callback.
			Reads.TextureCaptures.push_back({"Scene.Depth", 0, true,
				[&](FRDGBuilder& Graph, const FRDGTextureParameter& Depth, uint32) {
					AddDepthReadbackPass(Graph, Depth.Texture, Depths[I]);
				}});
			static FViewRenderTelemetry Stats;
			Stats = {};
			ASSERT_EQ(RenderPreparedGeometryView(Renderer, I ? *Dynamic : *Cached, View, Target, [] {
				SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) { Stats = Value; });
			}, [&](FRHICommandListImmediate& Commands, FRHITexture* Texture) {
				ReadGeometryTexture(Commands, Texture, Colors[I]);
			}, {.Readbacks = &Reads, .bCaptureFirstReadyFrame = true}), ERenderViewResult::Success);
			const bool FrameBuild = I || View.Settings.Mode.RasterMode == ERasterMode::Wireframe;
			EXPECT_EQ(Stats.StaticMesh.PersistentCommandHits, FrameBuild ? 0u : 1u);
			EXPECT_EQ(Stats.StaticMesh.ReceiverDynamicBuilds, FrameBuild ? 1u : 0u);
			EXPECT_EQ(Stats.DirectionalShadow.ShadowPersistentCommandHits, I ? 0u : 1u);
			EXPECT_EQ(Stats.DirectionalShadow.ShadowDynamicBuilds, I);
			EXPECT_EQ(Stats.SplineMesh.PreparedSplineMeshPrimitives, 1u);
			EXPECT_EQ(Stats.SplineMesh.PreparedSplineMeshSections, 1u);
		}
		ASSERT_FALSE(Shadows[0].empty());
		ASSERT_FALSE(Depths[0].empty());
		EXPECT_EQ(Colors[0], Colors[1]);
		EXPECT_EQ(Depths[0], Depths[1]);
		EXPECT_EQ(Shadows[0], Shadows[1]);
		PreviousDepth = std::move(Depths[0]);
		PreviousShadow = std::move(Shadows[0]);
		EnqueueRenderCommand("CheckSplineGeneration", [&](FRHICommandListImmediate&) {
			const auto& Info = *Cached->GetPrimitiveSceneInfos().front();
			const auto& List = Info.GetStaticMeshes();
			ASSERT_TRUE(List);
			if (Published) EXPECT_EQ(Published != List, Republish);
			Published = List;
			if (Rebuild) EXPECT_GT(Info.GetStaticMeshCommandRevision(), Revision);
			else EXPECT_EQ(Info.GetStaticMeshCommandRevision(), Revision);
			Revision = Info.GetStaticMeshCommandRevision();
			size_t Receivers = 0, Casters = 0;
			for (uint32 Index = 0; Index < List->Meshes.size(); ++Index)
			{
				const auto& Mesh = List->Meshes[Index];
				ASSERT_TRUE(Mesh.IsCacheEligible());
				const auto* Binding = dynamic_cast<const FSplineMeshBatchBinding*>(Mesh.Binding.get());
				ASSERT_TRUE(Binding && Binding->UniformBuffer);
				if (!Uniform) Uniform = Binding->UniformBuffer;
				EXPECT_EQ(Uniform.GetReference(), Binding->UniformBuffer.GetReference());
				Receivers += !!Cached->SelectStaticCommand(Info, *List, Index, EMeshPipelinePass::GBuffer).Command;
				Casters += !!Cached->SelectStaticCommand(Info, *List, Index, EMeshPipelinePass::ShadowDepth).Command;
			}
			EXPECT_EQ(Receivers, 1u);
			EXPECT_EQ(Casters, 1u);
		});
		FlushRenderingCommands();
	};
	Compare(true);
	const auto Straight = PreviousDepth;
	const auto StraightShadow = PreviousShadow;
	const auto Update = [&](double Start, double End, bool Rebuild) {
		SCOPED_TRACE(std::format("scale {} to {}", Start, End));
		Shape.Params.StartScale.x = Start;
		Shape.Params.EndScale.x = End;
		for (auto* Scene : {Cached.Get(), Dynamic.Get()}) Scene->UpdateSplineMeshDynamicData(Id, Shape);
		Compare(Rebuild);
	};
	Update(1, 0.5, false);
	EXPECT_NE(PreviousDepth, Straight);
	EXPECT_NE(PreviousShadow, StraightShadow);
	Update(1, 0.75, false);
	Update(-1, -1, true);
	Update(-1, 0, true);
	Update(-1, 1, false);
	Update(1, 1, true);
	EXPECT_EQ(PreviousDepth, Straight);
	EXPECT_EQ(PreviousShadow, StraightShadow);
	View.Settings.Mode.RasterMode = ERasterMode::Wireframe;
	Compare(false);
	View.Settings.Mode.RasterMode = ERasterMode::Solid;
	EnqueueRenderCommand("ReloadSplineMaterial", [&](FRHICommandListImmediate&) {
		Cached->UpdateStaticDrawListsForMaterials(std::array{Material});
	});
	// Material changes may alter unified shadow eligibility.
	Compare(true, true);
	EnqueueRenderCommand("StreamSplineLOD", [&](FRHICommandListImmediate&) {
		Data->SetLODReady_RenderThread(0, false);
		EXPECT_FALSE(Cached->GetPrimitiveSceneInfos().front()->GetStaticMeshes());
		Data->SetLODReady_RenderThread(0, true);
	});
	Compare(true, true);

	// Lose only this proxy's backing resource. The old published list still pins it.
	EnqueueRenderCommand("ReleaseSplineUniform", [&](FRHICommandListImmediate&) {
		FUniformBuffer* Source = nullptr;
		VisitInitializedRenderResources([&](FRenderResource& Resource) {
			if (auto* Buffer = dynamic_cast<FUniformBuffer*>(&Resource); Buffer && Buffer->GetRHI() == Uniform.GetReference())
				Source = Buffer;
		});
		ASSERT_TRUE(Source);
		Source->ReleaseResource();
	});
	FlushRenderingCommands();
	const auto PreviousUniform = std::exchange(Uniform, {});
	Cached->UpdateSplineMeshDynamicData(Id, Shape);
	Compare(true, true);
	EXPECT_NE(PreviousUniform.GetReference(), Uniform.GetReference());

	using FDeferred = FCachedPassMeshDrawListContextDeferred;
	FDeferred::FContexts Delayed;
	const auto Config = Renderer.GetSceneRenderPreparationConfig(Cached->GetFeatureLevel());
	EnqueueRenderCommand("CaptureSplineBeforeRemoval", [&](FRHICommandListImmediate&) {
		Delayed = FDeferred::Capture(*Cached, Cached->GetPrimitiveSceneInfos(), Config);
	});
	FlushRenderingCommands();
	ASSERT_EQ(Delayed.size(), 1u);
	Published.reset();
	Uniform = nullptr;
	FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Cached, Id);
	FSceneInterfaceTestAccess::FlushPrimitiveUpdates(*Cached);
	std::jthread Worker([&] { EXPECT_GT(Delayed.front().Build(), 0u); });
	Worker.join();
	EnqueueRenderCommand("RejectRemovedSpline", [&](FRHICommandListImmediate&) {
		FDeferred::DeferredFinalizeMeshDrawCommands(Delayed, *Cached);
		EXPECT_TRUE(Cached->GetPrimitiveSceneInfos().empty());
		Cached->ResetCachedMeshDrawCommands();
	});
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
						if (bTwoSided && WorldSide > 0 && Scale.x > 0 && Scale.y > 0)
						{
							auto Narrow = Dynamic;
							Narrow.Params.EndScale = FVector2(0.5, 0.5);
							Spline->UpdateSplineMeshDynamicData(FPrimitiveComponentId(602), Narrow);
							FObservation Deformed, Restored;
							Render(Spline.Get(), Mode, Deformed);
							EXPECT_NE(Deformed.Depth, B.Depth);
							Spline->UpdateSplineMeshDynamicData(FPrimitiveComponentId(602), Dynamic);
							Render(Spline.Get(), Mode, Restored);
							EXPECT_EQ(Restored.Depth, B.Depth);
							EXPECT_EQ(Restored.Normals, B.Normals);
							EXPECT_EQ(Restored.Pixels, B.Pixels);
						}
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
					auto Remapped = Request;
					std::swap(Remapped.Primitives[0].Id, Remapped.Primitives[1].Id);
					SameFrameMap = Renderer.RenderHitProxies(Commands, &Scene, Remapped);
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
	EXPECT_EQ(SameFramePixel.Id.Value, 17u);
	FPrimitiveSceneInfoRef Retired;
	const RendererPrivate::FMeshDrawCommand* SharedCommand = nullptr;
	uint64 Revision = 0;
	const auto InspectPicking = [&] {
		EnqueueRenderCommand("InspectCachedPicking", [&](FRHICommandListImmediate&) {
			const auto& Infos = Scene.GetPrimitiveSceneInfos();
			ASSERT_EQ(Infos.size(), 2u);
			for (auto* Info : Infos)
			{
				const auto& List = Info->GetStaticMeshes();
				ASSERT_TRUE(List);
				const auto Selected = Scene.SelectStaticCommand(*Info, *List, 0, RendererPrivate::EMeshPipelinePass::HitProxy);
				ASSERT_TRUE(Selected.Command && Selected.Command->bCached);
				if (!SharedCommand) SharedCommand = Selected.Command;
				EXPECT_EQ(Selected.Command, SharedCommand);
				if (Info->GetId().Value == 501)
				{
					if (!Retired.IsSceneBound())
					{
						Retired = Info->GetSceneInfoRef();
						Revision = Info->GetStaticMeshCommandRevision();
					}
					EXPECT_EQ(Info->GetStaticMeshCommandRevision(), Revision);
				}
			}
		});
		FlushRenderingCommands();
	};
	InspectPicking();
	Request.Primitives.erase(Request.Primitives.begin());
	EXPECT_EQ(CaptureCenter(), 0u); // The unmapped front surface still occludes 502.
	Request.Primitives.push_back({501, {93}});
	EXPECT_EQ(CaptureCenter(), 93u);
	Request.Primitives = {{501, {0xabcdef12}}, {502, {17}}};
	InspectPicking();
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
		EXPECT_FALSE(Retired.Resolve());
		const auto& Infos = Scene.GetPrimitiveSceneInfos();
		const auto Found = std::ranges::find_if(Infos, [](const auto* Info) { return Info->GetId() == FPrimitiveComponentId(501); });
		ASSERT_NE(Found, Infos.end());
		FShadowCasterPacket Packet;
		Packet.AddPrimitive(**Found, Request.View, ComputeProjectedScreenSize(Request.View, (*Found)->GetWorldBounds()), 0, true);
		FSceneVisibilityResult Selection;
		ASSERT_TRUE(Packet.AppendToSelection(Request.View, Selection));
		ASSERT_EQ(Selection.BuildRequests.size(), 1u);
		const auto& Item = *Selection.BuildRequests.front().Relevance;
		ASSERT_TRUE(Item.ViewFact.LOD);
		EXPECT_FALSE(Item.Dynamic);
		ASSERT_TRUE((*Found)->bHasInactiveInstances);
		ASSERT_EQ(Item.UncachedMeshes.size(), 1u);
		FGPUSceneDynamicContext Submission(Scene.GPUScene);
		FGPUSceneView Bound;
		ASSERT_TRUE(Bound.Bind(Submission, Scene.GPUScene->GetPersistentRevision()));
		const auto& Batch = (*Found)->GetStaticMeshes()->Meshes.at(Item.UncachedMeshes.front().MeshIndex);
		EXPECT_FALSE(Batch.InstanceRuns);
		EXPECT_FALSE(Batch.InstanceSceneDataId.IsValid());
		EXPECT_TRUE(Batch.bFetchInstanceCountFromScene);
		const auto Data = Bound.GetPersistentInstance(**Found, Batch);
		ASSERT_TRUE(Data);
		EXPECT_EQ(Data->GetInstanceCountOverride(), 1u);
		EXPECT_TRUE(Data->Runs);
		EXPECT_EQ(Bound.GetPersistentInstance(**Found, {.InstanceSceneDataId = {9}}), std::unexpected(EInstanceSelectionError::Empty));
		auto Owner = FMeshInstanceGroups::Create<1>(1u, std::array{1u, 0u}, [](uint32) {
			return FMeshInstanceRunPage(std::array{1u, 0u}, [](uint32, auto Slice) { Slice.front() = {1, 1}; });
		});
		const std::shared_ptr<const FMeshInstanceRuns> Invalid(Owner, &(*Owner)[0]);
		EXPECT_EQ(Bound.GetPersistentInstance(**Found, {.InstanceRuns = Invalid}), std::unexpected(EInstanceSelectionError::InvalidAddress));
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
			Packet.AddPrimitive(Info, View, ComputeProjectedScreenSize(View, Info.GetWorldBounds()),
				MeshPassMask(EMeshPipelinePass::ShadowDepth), true);
			if (bDynamic)
			{
				ASSERT_EQ(Packet.Builds.size(), 1u);
				FSceneVisibilityResult Selection;
				ASSERT_TRUE(Packet.AppendToSelection(View, Selection));
				ASSERT_EQ(Selection.BuildRequests.size(), 1u);
				const auto& Request = Selection.BuildRequests.front();
				ASSERT_EQ(Request.Relevance, &Packet.Builds.front().second);
				ASSERT_TRUE(Request.Relevance->Dynamic);
				const auto& Batches = Request.Relevance->Dynamic->Batches;
				ASSERT_FALSE(Batches.empty());
				EXPECT_EQ(Batches.front().GetElement(0).Indices.Buffer, Data.LODResources[0].IndexBuffer.GetRHI());
			}
			else
			{
				ASSERT_FALSE(Info.GetStaticMeshes()->Meshes.empty());
				EXPECT_EQ(Info.GetStaticMeshes()->Meshes.front().RequestedMaterial, Material);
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
	const auto CountSelectedCommands = [&] {
		using namespace RendererPrivate;
		size_t Count = 0;
		for (const auto* Owner : Scene->GetPrimitiveSceneInfos())
		{
			const auto& List = Owner->GetStaticMeshes();
			if (!List) continue;
			for (uint32 Mesh = 0; Mesh < List->Meshes.size(); ++Mesh)
				for (size_t Slot = 0; Slot < MeshPassSlotCount; ++Slot)
					if (Scene->SelectStaticCommand(*Owner, *List, Mesh, static_cast<EMeshPipelinePass>(Slot)).Command)
						++Count;
		}
		return Count;
	};
	uint64 RemovalSerial = 0;
	const FMeshDrawCommand* ForwardCommand = nullptr;
	const auto RenderHidden = [&]() -> size_t {
		size_t Count = 0;
		const auto Result = RenderPreparedGeometryView(Renderer, *Scene, View, Target, {},
			[&](FRHICommandListImmediate&, FRHITexture*) {
				EXPECT_FALSE(Scene->GetPrimitiveSceneInfos().front()->IsVisible());
				EXPECT_EQ(ObservedProxy->Submissions, ExpectedSubmissions);
				Count = CountSelectedCommands();
				RemovalSerial = Scene->GetCachedMeshDrawCommandRemovalSerial();
				const auto& Owner = *Scene->GetPrimitiveSceneInfos().front();
				ForwardCommand = Scene->SelectStaticCommand(Owner, *Owner.GetStaticMeshes(), 0, RendererPrivate::EMeshPipelinePass::Forward).Command;
				EXPECT_TRUE(Scene->UpdateStaticMeshes().empty());
			});
		EXPECT_EQ(Result, ERenderViewResult::Success);
		return Count;
	};
	const auto SetLastLODReady = [&](bool bReady, bool bShadowOnly = false) {
		++ExpectedSubmissions;
		EnqueueRenderCommand("InitializePreparedStaticMeshResources", [&](FRHICommandListImmediate&) {
			ObservedProxy->bSubmitShadowOnly = bShadowOnly;
			Data->SetLODReady_RenderThread(2, bReady);
			EXPECT_EQ(CountSelectedCommands(), 0u);
		});
		FlushRenderingCommands();
	};
	// A complete generated map publishes all hidden LODs in the first update.
	constexpr size_t PerLOD = 4; // Forward, GBuffer, shadow and editor picking.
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
			EXPECT_TRUE(List.Meshes[LOD].IsCacheEligible());
		}
		EXPECT_EQ(CountSelectedCommands(), TwoLODs);
		EXPECT_TRUE(Scene->UpdateStaticMeshes().empty());
	});
	FlushRenderingCommands();
	EXPECT_EQ(RenderHidden(), TwoLODs);
	const auto Config = Renderer.GetSceneRenderPreparationConfig(Scene->GetFeatureLevel());
	EnqueueRenderCommand("DelayStaticMeshPublication", [&](FRHICommandListImmediate& Commands) {
		auto* Owner = Scene->GetPrimitiveSceneInfos().front();
		Owner->BeginDeferredUpdateStaticMeshes();
		FRDGBuilder Graph;
		Tasks::FTaskEvent Gate("StaticMesh.FirstReader");
		const auto Task = Scene->CacheMeshDrawCommands(Graph, Scene->UpdateStaticMeshes(), Config, Tasks::Prerequisites(Gate));
		EXPECT_TRUE(Task.IsValid());
		EXPECT_FALSE(Task.IsCompleted());
		RendererPrivate::FParallelMeshDrawCommandPass Pass(RendererPrivate::EMeshPipelinePass::Forward);
		const auto Reader = Graph.AddSetupTask([&Scene, Owner, &Pass] {
			const auto Selected = Scene->SelectStaticCommand(*Owner, *Owner->GetStaticMeshes(), 0,
				RendererPrivate::EMeshPipelinePass::Forward);
			ASSERT_TRUE(Selected.Command);
			Pass.AddCachedMeshDrawCommand(*Selected.Command, std::nullopt);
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
			EXPECT_TRUE(Visible.BuildRequests.empty());
		}
		EXPECT_FALSE(Task.IsCompleted());
		EXPECT_FALSE(Reader.IsCompleted());
		EXPECT_FALSE(Owner->IsVisible());
		EXPECT_EQ(Owner->GetStaticMeshes()->Meshes.size(), 2u);
		const auto Missing = Scene->SelectStaticCommand(*Owner, *Owner->GetStaticMeshes(), 0, RendererPrivate::EMeshPipelinePass::Forward);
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
		EXPECT_FALSE(Scene->CacheMeshDrawCommands(Graph, Scene->UpdateStaticMeshes(), Config).IsValid());

		Visibility.Finish();
		Owner->SetVisible(true);
		{
			FGPUSceneDynamicContext Submission(Scene->GPUScene);
			const auto Base = Owner->InstanceSceneDataOffset;
			ASSERT_NE(Base, INDEX_NONE_U32);
			const auto Revision = Owner->GetStaticMeshCommandRevision();
			const auto Submissions = ObservedProxy->Submissions;
			std::array<FGPUSceneView, 2> Bindings;
			for (uint32 LOD = 0; LOD < 2; ++LOD)
			{
				const auto View = MakeOrthographicView(LOD ? 2.5 : 2.0);
				FViewInfo Eye;
				static_cast<FSceneView&>(Eye) = View;
				Eye.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
				FVisibilityTaskData Work;
				Work.LaunchVisibilityTasks(*Scene, {&Eye, 1}, false);
				ASSERT_TRUE(Work.FinishLightVisibility());
				ASSERT_TRUE(Work.ProcessRenderThreadTasks(0));
				const auto& Visible = Eye.Logical.Visibility;
				ASSERT_EQ(Visible.PrimitiveViewRelevanceMap.size(), 1u);
				ASSERT_TRUE(Visible.PrimitiveViewRelevanceMap.front().ViewFact.LOD);
				EXPECT_EQ(Visible.PrimitiveViewRelevanceMap.front().ViewFact.LOD->Selected, LOD);
				ASSERT_TRUE(Bindings[LOD].Bind(Submission, Scene->GPUScene->GetPersistentRevision()));
				EXPECT_EQ(Bindings[LOD].GetPersistentInstance(*Owner, {}).value().InstanceId, Base);
				const auto Selected = Scene->SelectStaticCommand(*Owner, *Owner->GetStaticMeshes(),
					LOD, RendererPrivate::EMeshPipelinePass::Forward);
				EXPECT_TRUE(Selected.Command);
			}
			EXPECT_EQ(Owner->GetStaticMeshCommandRevision(), Revision);
			EXPECT_EQ(ObservedProxy->Submissions, Submissions);
		}
		for (const bool Parallel : {false, true})
		{
			using namespace RendererPrivate;
			std::vector<FViewInfo> Family(2);
			for (auto& Eye : Family) Eye.Settings.Mode.LODMode = EViewLODMode::ForceLOD0;
			FVisibilityTaskData Work;
			Work.LaunchVisibilityTasks(*Scene, Family, Parallel);
			ASSERT_TRUE(Work.FinishLightVisibility());
			const FMeshDrawCommand* Previous = nullptr;
			for (const size_t Index : {1u, 0u})
			{
				ASSERT_TRUE(Work.ProcessRenderThreadTasks(Index));
				auto& Eye = Family[Index];
				auto& Visible = Eye.Logical.Visibility;
				ASSERT_TRUE(Visible.BuildRequests.empty());
				ASSERT_TRUE(Visible.PrimitiveViewRelevanceMap.at(Owner->GetIndex()).ViewFact.LOD);
				EXPECT_EQ(Visible.PrimitiveViewRelevanceMap.at(Owner->GetIndex()).ViewFact.LOD->Selected, 0u);
				auto& Output = Eye.Resolved.Scene.Receiver;
				FGPUSceneDynamicContext Submission(Scene->GPUScene);
				ASSERT_TRUE(Visible.AppendStaticCommands(*Scene, Submission, Output));
				EXPECT_EQ(Output.Observations.SelectedSections, 1u);
				EXPECT_TRUE(Output.MaterialUniforms.empty());
				const auto Draws = Output.Get(EMeshPipelinePass::GBuffer).GetMeshDrawCommands();
				ASSERT_EQ(Draws.size(), 1u);
				EXPECT_TRUE(Output.Get(EMeshPipelinePass::Forward).GetMeshDrawCommands().empty());
				ASSERT_TRUE(Draws[0].Command);
				if (Previous) EXPECT_EQ(Draws[0].Command, Previous);
				Previous = Draws[0].Command;
				EXPECT_EQ(Previous->CachedPipelineId.Resolve()->DepthStencilState->GetInitializer().CompareOp,
					ERHIDepthCompareOp::GreaterOrEqual);
			}
		}
		Owner->SetVisible(false);
		Owner->BeginDeferredUpdateStaticMeshes();
		Tasks::FTask Abandoned;
		{
			FRDGBuilder AbortedFamily;
			Tasks::FTaskEvent AbortGate("StaticMesh.Abort");
			Abandoned = Scene->CacheMeshDrawCommands(AbortedFamily, Scene->UpdateStaticMeshes(), Config,
				Tasks::Prerequisites(AbortGate));
			EXPECT_FALSE(Abandoned.IsCompleted());
			AbortGate.Trigger();
		}
		EXPECT_TRUE(Abandoned.IsCompleted());
		EXPECT_EQ(CountSelectedCommands(), TwoLODs);
		Owner->BeginDeferredUpdateStaticMeshes();
		Tasks::FTaskEvent ResetGate("StaticMesh.Reset");
		const auto ResetTask = Scene->CacheMeshDrawCommands(Graph, Scene->UpdateStaticMeshes(), Config,
			Tasks::Prerequisites(ResetGate));
		EXPECT_FALSE(ResetTask.IsCompleted());
		ResetGate.Trigger();
		Scene->ResetCachedMeshDrawCommands();
		EXPECT_TRUE(ResetTask.IsCompleted());
		EXPECT_EQ(CountSelectedCommands(), 0u);

		const auto Ready = Material->GetMaterialNoFallback(Material->GetFeatureLevel())->shared_from_this();
		Durin::Testing::InstallTestShaderMap_RenderThread(*Material, nullptr, {}, true);
		const auto Pending = Scene->UpdateStaticMeshes();
		ASSERT_EQ(Pending.size(), 1u);
		ASSERT_EQ(Pending.front(), Owner);
		Tasks::FTaskEvent PendingGate("StaticMesh.MaterialPublication");
		const auto Previous = Scene->CacheMeshDrawCommands(Graph, Pending, Config, Tasks::Prerequisites(PendingGate));
		EXPECT_TRUE(Previous.IsValid());
		EXPECT_FALSE(Previous.IsCompleted());
		PendingGate.Trigger();
		Material->SetMaterial_RenderThread(Ready, {});
		EXPECT_TRUE(Previous.IsCompleted());
		EXPECT_EQ(CountSelectedCommands(), 0u);
		// The next family must service exactly one newer request.
	});
	FlushRenderingCommands();
	ExpectedSubmissions += 2;
	EXPECT_EQ(RenderHidden(), TwoLODs);

	SetLastLODReady(true);
	const auto ThreeLODs = RenderHidden();
	ASSERT_EQ(ThreeLODs, 3 * PerLOD);
	EnqueueRenderCommand("VerifyCascadeCommandReuse", [&](FRHICommandListImmediate& Commands) {
		using namespace RendererPrivate;
		const auto& Owners = Scene->GetPrimitiveSceneInfos();
		ASSERT_EQ(Owners.size(), 1u);
		auto& Owner = *Owners.front();
		const FMeshDrawCommand* First = nullptr;
		for (const double Extent : {5.0, 2.0, 6.0})
		{
			const auto View = MakeOrthographicView(Extent);
			FShadowCasterPacket Packet;
			Packet.AddPrimitive(Owner, View, ComputeProjectedScreenSize(View, Owner.GetWorldBounds()),
				MeshPassMask(EMeshPipelinePass::ShadowDepth), true);
			ASSERT_TRUE(Packet.Builds.empty());
			ASSERT_TRUE(Packet.Commands);
			FSceneVisibilityResult Selection;
			ASSERT_TRUE(Packet.AppendToSelection(View, Selection));
			Selection.PersistentRevision = Scene->GPUScene->GetPersistentRevision();
			const uint32 LOD = Extent == 2.0 ? 0u : 2u;
			FMeshDrawCommandPassSet Output;
			const std::array<float, 3> Bias{float(Extent), 1.f, 0.f};
			FGPUSceneDynamicContext Submission(Scene->GPUScene);
			ASSERT_TRUE(Selection.AppendStaticCommands(*Scene, Submission, Output, Bias));
			const auto Draws = Output.Get(EMeshPipelinePass::ShadowDepth).GetMeshDrawCommands();
			ASSERT_EQ(Draws.size(), 1u);
			EXPECT_EQ(Draws[0].DepthBias, Bias);
			EXPECT_EQ(Draws[0].Command, Scene->SelectStaticCommand(Owner, *Owner.GetStaticMeshes(),
				LOD, EMeshPipelinePass::ShadowDepth).Command);
			if (!First) First = Draws[0].Command;
			EXPECT_EQ(Draws[0].Command == First, LOD == 2);
		}
	});
	FlushRenderingCommands();
	VerifyCasterUpdates(*Data, Material, Double->GetRenderProxy());
	SetLastLODReady(false);
	const auto Restored = RenderHidden();
	EXPECT_EQ(Restored * 3, ThreeLODs * 2);
	auto Settings = Renderer.GetSceneRenderPreparationConfig(Scene->GetFeatureLevel()).Settings;
	const auto OriginalSettings = Settings;
	Settings.bHybrid = false;
	ASSERT_TRUE(Renderer.SetPreparationSettings(Settings));
	const auto ForwardOnly = RenderHidden();
	EXPECT_EQ(ForwardOnly, 6u);
	const auto BeforePickingToggle = RemovalSerial;
	const auto* Preserved = ForwardCommand;
	ASSERT_NE(Preserved, nullptr);
	Settings.bHitProxy = false;
	ASSERT_TRUE(Renderer.SetPreparationSettings(Settings));
	EXPECT_EQ(RenderHidden(), 4u);
	EXPECT_EQ(RemovalSerial, BeforePickingToggle + 2);
	EXPECT_EQ(ForwardCommand, Preserved);
	Settings.bHitProxy = true;
	ASSERT_TRUE(Renderer.SetPreparationSettings(Settings));
	EXPECT_EQ(RenderHidden(), ForwardOnly);
	EXPECT_EQ(RemovalSerial, BeforePickingToggle + 2);
	EXPECT_EQ(ForwardCommand, Preserved);
	EXPECT_LT(ForwardOnly, Restored);
	ASSERT_TRUE(Renderer.SetPreparationSettings(OriginalSettings));
	EXPECT_EQ(RenderHidden(), Restored);
	SetLastLODReady(true, true);
	EXPECT_EQ(RenderHidden(), 3u); // One shadow command per LOD, with every receiver pass rejecting the same batches.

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
	ASSERT_EQ(RenderHidden(), Bulk);
	EXPECT_EQ(RenderHidden(), Bulk);
	EnqueueRenderCommand("VerifyStaticCommandVariants", [&](FRHICommandListImmediate&) {
		using namespace RendererPrivate;
		for (auto* Owner : Scene->GetPrimitiveSceneInfos())
		{
			if (Owner->GetId().Value == 831)
			{
				const auto Rejected = Scene->SelectStaticCommand(*Owner, *Owner->GetStaticMeshes(), 0, EMeshPipelinePass::Forward);
				EXPECT_FALSE(Rejected.Command);
				EXPECT_FALSE(Rejected.Source);
				continue;
			}
			const auto& List = *Owner->GetStaticMeshes();
			ASSERT_EQ(List.Meshes.size(), 3u);
			for (uint32 Mesh = 0; Mesh < 3; ++Mesh)
			{
				const auto Check = [&](EMeshPipelinePass Pass, ERHIDepthCompareOp Depth) {
					const auto Selected = Scene->SelectStaticCommand(*Owner, List, Mesh, Pass);
					ASSERT_TRUE(Selected.Command);
					EXPECT_EQ(Selected.Source.MeshPass, Pass);
					EXPECT_TRUE(Selected.Source);
					const auto* Command = Selected.Command;
					ASSERT_TRUE(Command && Command->bFinalized && Command->bCached);
					EXPECT_EQ(Command->CachedPipelineId.Resolve()->DepthStencilState->GetInitializer().CompareOp, Depth);
				};
				Check(EMeshPipelinePass::ShadowDepth, ERHIDepthCompareOp::Less);
				Check(EMeshPipelinePass::Forward, ERHIDepthCompareOp::GreaterOrEqual);
				Check(EMeshPipelinePass::GBuffer, ERHIDepthCompareOp::GreaterOrEqual);
				Check(EMeshPipelinePass::HitProxy, ERHIDepthCompareOp::GreaterOrEqual);
			}
		}
	});
	FlushRenderingCommands();
	using FDeferred = RendererPrivate::FCachedPassMeshDrawListContextDeferred;
	FDeferred::FContexts BeforeRetry, Delayed;
	FSceneTestOwner OtherScene;
	EnqueueRenderCommand("ProbePrimitiveRanges", [&](FRHICommandListImmediate&) {
		using namespace RendererPrivate;
		const auto& Owners = Scene->GetPrimitiveSceneInfos();
		ASSERT_EQ(Owners.size(), 9u);
		const auto Single = std::span(Owners).first(1);
		// Capture a real packet, then replace the owners without changing the GPUScene revision.
		const auto View = MakeOrthographicView(2.0);
		FShadowCasterPacket Packet;
		Packet.AddPrimitive(*Owners.front(), View, ComputeProjectedScreenSize(View, Owners.front()->GetWorldBounds()),
			MeshPassMask(EMeshPipelinePass::ShadowDepth), true);
		ASSERT_TRUE(Packet.Commands);
		ASSERT_TRUE(Packet.Builds.empty());
		FSceneVisibilityResult Selection;
		ASSERT_TRUE(Packet.AppendToSelection(View, Selection));
		// Matching revision numbers cannot make another scene's command addresses valid.
		Selection.PersistentRevision = OtherScene->GPUScene->GetPersistentRevision();
		FMeshDrawCommandPassSet Foreign;
		FGPUSceneDynamicContext ForeignSubmission(OtherScene->GPUScene);
		EXPECT_FALSE(Selection.AppendStaticCommands(*OtherScene, ForeignSubmission, Foreign));
		EXPECT_TRUE(Foreign.Get(EMeshPipelinePass::ShadowDepth).GetMeshDrawCommands().empty());
		Selection.PersistentRevision = Scene->GPUScene->GetPersistentRevision();
		auto Ranges = FDeferred::Capture(*Scene, Owners, Config);
		ASSERT_EQ(Ranges.size(), Owners.size());
		const auto Serial = Scene->GetCachedMeshDrawCommandRemovalSerial();
		size_t Commands = 0;
		std::jthread Worker([&] {
			for (auto It = Ranges.rbegin(); It != Ranges.rend(); ++It) Commands += It->Build();
		});
		Worker.join();
		EXPECT_EQ(Commands, Bulk);
		EXPECT_EQ(Scene->GetCachedMeshDrawCommandRemovalSerial(), Serial);
		FDeferred::DeferredFinalizeMeshDrawCommands(Ranges, *Scene);
		EXPECT_GT(Scene->GetCachedMeshDrawCommandRemovalSerial(), Serial);
		EXPECT_EQ(Selection.PersistentRevision, Scene->GPUScene->GetPersistentRevision());
		FMeshDrawCommandPassSet Rejected;
		FGPUSceneDynamicContext Submission(Scene->GPUScene);
		EXPECT_FALSE(Selection.AppendStaticCommands(*Scene, Submission, Rejected));
		EXPECT_TRUE(Rejected.Get(EMeshPipelinePass::ShadowDepth).GetMeshDrawCommands().empty());
		for (auto* Owner : Owners)
		{
			const bool ShadowOnly = Owner->GetId().Value == 831;
			const auto& List = *Owner->GetStaticMeshes();
			for (uint32 Mesh = 0; Mesh < List.Meshes.size(); ++Mesh)
			{
				for (const auto Pass : {EMeshPipelinePass::ShadowDepth, EMeshPipelinePass::Forward, EMeshPipelinePass::GBuffer})
				{
					const bool Expected = !ShadowOnly || Pass == EMeshPipelinePass::ShadowDepth;
					const auto Selected = Scene->SelectStaticCommand(*Owner, List, Mesh, Pass);
					EXPECT_EQ(bool(Selected.Source), Expected);
					EXPECT_EQ(bool(Selected.Command), Expected);
					if (Expected) EXPECT_EQ(Selected.Source.MeshPass, Pass);
				}
			}
		}
		auto Replaced = FDeferred::Capture(*Scene, Single, Config);
		Owners.front()->AddStaticMeshes();
		std::jthread Late([&] { EXPECT_EQ(Replaced.front().Build(), 3u); });
		Late.join();
		FDeferred::DeferredFinalizeMeshDrawCommands(Replaced, *Scene);
		EXPECT_FALSE(Scene->SelectStaticCommand(*Owners.front(), *Owners.front()->GetStaticMeshes(), 0,
			EMeshPipelinePass::ShadowDepth).Command);

		BeforeRetry = FDeferred::Capture(*Scene, Single, Config);
		ASSERT_EQ(BeforeRetry.size(), 1u);
		std::jthread SingleWorker([&] { EXPECT_EQ(BeforeRetry.front().Build(), 3u); });
	});
	FlushRenderingCommands();
	ASSERT_TRUE(Renderer.RequestResourceInvalidation(ERendererResourceInvalidationCause::ManualRetry).bSuccess);
	ASSERT_TRUE(Renderer.RequestResourceInvalidation(ERendererResourceInvalidationCause::ManualRetry).bSuccess);
	EnqueueRenderCommand("RejectCommandsFromBeforeRetry", [&](FRHICommandListImmediate&) {
		const auto& Owners = Scene->GetPrimitiveSceneInfos();
		// Both requests are consumed by one scene update. The mesh list itself is unchanged.
		EXPECT_GT(CountSelectedCommands(), 0u);
		EXPECT_EQ(Scene->UpdateStaticMeshes().size(), Owners.size());
		EXPECT_TRUE(Scene->UpdateStaticMeshes().empty());
		FDeferred::DeferredFinalizeMeshDrawCommands(BeforeRetry, *Scene);
		BeforeRetry.clear();
		EXPECT_EQ(CountSelectedCommands(), 0u);
		Delayed = FDeferred::Capture(*Scene, Owners, Config);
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
	FSceneTestOwner ReplacementScene;
	EnqueueRenderCommand("RejectDetachedCommands", [&](FRHICommandListImmediate&) {
		FDeferred::DeferredFinalizeMeshDrawCommands(Delayed, *ReplacementScene);
		// With no owners to release, reset verifies that no list or bucket received a stale draw.
		ReplacementScene->ResetCachedMeshDrawCommands();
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
	// A scene's first use of a different feature level must prepare its program
	// even with automatic PSO warming disabled.
	SetComponentPSOPrecacheMode(EComponentPSOPrecacheMode::Disabled);
	auto* LowComponent = AddComponent(*LowWorld);
	ASSERT_TRUE(HighComponent && LowComponent);
	ASSERT_TRUE(LowComponent->HasSceneProxy());
	ASSERT_FALSE(LowComponent->GetPSOPrecacheComponentData().IsPSOPrecacheCalled());
	FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
	ASSERT_TRUE(Material->GetGameThreadShaderMap(LowScene->GetFeatureLevel()));
	SetComponentPSOPrecacheMode(EComponentPSOPrecacheMode::Enabled);
	LowComponent->RecreateRenderState();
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
	ASSERT_TRUE(Ready);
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
	Material->PrecachePSOs(Renderer, ERHIFeatureLevel::ES3_1, Factories, {}, EPSOPrecachePriority::Medium, Repeated);
	ASSERT_EQ(Repeated.size(), 1u);
	ASSERT_EQ(LowComponent->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests().size(), 1u);
	EXPECT_EQ(Repeated[0], LowComponent->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests()[0]);
	{
		Testing::FRenderTestEngine Host(Renderer, EWorldType::Game);
		Testing::FEngineTestEnvironment EngineEnv(&Host);
		std::vector<FMaterialPSOPrecacheRequestID> ViaHost;
		Material->PrecachePSOs(ERHIFeatureLevel::ES3_1, Factories, {}, EPSOPrecachePriority::Medium, ViaHost);
		ASSERT_EQ(ViaHost.size(), 1u);
		EXPECT_EQ(ViaHost[0], Repeated[0]);
		if (HighScene->GetFeatureLevel() != ERHIFeatureLevel::ES3_1)
		{
			const auto HighRequests = HighComponent->GetPSOPrecacheComponentData().GetMaterialPSOPrecacheRequests();
			ASSERT_EQ(HighRequests.size(), 1u);
			EXPECT_NE(ViaHost[0], HighRequests[0]);
		}
		// Skipped inputs leave earlier observations intact.
		EngineEnv.SetEngine(nullptr);
		Material->PrecachePSOs(ERHIFeatureLevel::ES3_1, Factories, {}, EPSOPrecachePriority::Medium, ViaHost);
		ASSERT_EQ(ViaHost.size(), 1u);
		EXPECT_EQ(ViaHost[0], Repeated[0]);
		EXPECT_NE(FMaterialPSORequestManager::Get().GetState(ViaHost[0]), EMaterialPSOPrecacheState::Stale);
		Material->PrecachePSOs(Renderer, static_cast<ERHIFeatureLevel>(255), Factories, {}, EPSOPrecachePriority::Medium, ViaHost);
		ASSERT_EQ(ViaHost.size(), 1u);
		EXPECT_EQ(ViaHost[0], Repeated[0]);
		EXPECT_NE(FMaterialPSORequestManager::Get().GetState(ViaHost[0]), EMaterialPSOPrecacheState::Stale);
	}
	EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
		for (auto* Scene : {HighScene, LowScene}) {
			for (const auto* Owner : Scene->GetPrimitiveSceneInfos())
			{
				ASSERT_TRUE(Owner->GetStaticMeshes());
				for (const auto& Mesh : Owner->GetStaticMeshes()->Meshes)
				{
					const auto* Resource = Mesh.RequestedMaterial->GetMaterialNoFallback(Scene->GetFeatureLevel());
					ASSERT_TRUE(Resource && Resource->GetRenderingThreadShaderMap());
					EXPECT_EQ(Resource->GetRenderingThreadShaderMap()->CompilationOutput.FeatureLevel, Scene->GetFeatureLevel());
				}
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
	FPSOPrecacheRequestResult ExpectedCommandPipeline;
	FPSOPrecacheDataArray DirectInitializers;
	DirectInitializers.emplace_back(); // The append interface must preserve its prefix.
	struct FDirectCollectorCleanup {
		std::unique_ptr<RendererPrivate::FMeshPassProcessor>& Processor;
		FPSOPrecacheDataArray& Initializers;
		FPSOPrecacheRequestResult& Expected;
		~FDirectCollectorCleanup() {
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [this](FRHICommandListImmediate&) { Initializers.clear(); Processor.reset(); Expected = {}; });
			FlushRenderingCommands();
		}
	} DirectCleanup{DirectCollector, DirectInitializers, ExpectedCommandPipeline};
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
				const auto ShaderContext = DirectCollector->PrepareShaders(Batch.Material, Batch.Factory, LowProgram, Shaders);
				ASSERT_TRUE(ShaderContext) << ShaderContext.error();
				auto* Pixel = Shaders.GetMaterialShaders().GetShader(EShaderFrequency::Fragment);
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
					ExpectedCommandPipeline = PrecachePSO(FPSOPrecacheData(Initializer));
					ASSERT_TRUE(ExpectedCommandPipeline);
				}
				FMeshPassShaderBindings Command;
				const auto DrawContext = DirectCollector->PreparePipeline(Batch, Shaders, Initializer.VertexDeclaration, Command);
				CommandReady = static_cast<bool>(DrawContext);
				if (CommandReady) {
					ASSERT_TRUE(Command.GetInitializer().IsBound());
					FParallelMeshDrawCommandPass Destination(DirectCollector->GetPass());
					auto DrawInitializer = Destination.GetPipelineStateId(Command.GetInitializer()).Resolve(&Destination.GetPipelineStateSet())->AsGraphicsPipelineStateInitializer();
					EXPECT_EQ(DrawInitializer.RenderTargetLayout.NumColorRenderTargets, 0u);
					DrawInitializer.SetRenderTargets(Initializer.RenderTargetLayout);
					const auto DrawRequest = PrecachePSO(FPSOPrecacheData(DrawInitializer));
					ASSERT_TRUE(DrawRequest);
					EXPECT_EQ(DrawRequest.RequestID, ExpectedCommandPipeline.RequestID);
					EXPECT_TRUE(PipelineStateCache::GetAndOrCreateGraphicsPipelineState(Commands, DrawInitializer));
					EXPECT_EQ(Command.GetInitializer().VertexShader, Initializer.BoundShaders.VertexShader);
					EXPECT_EQ(Command.GetInitializer().FragmentShader, Initializer.BoundShaders.FragmentShader);
					EXPECT_EQ(Command.GetInitializer().VertexDeclaration, Initializer.VertexDeclaration);
				}
				else ADD_FAILURE() << DrawContext.Error;
				FGraphicsPipelineStateInitializer Rejected;
				Identity.BlendMode = EMaterialBlendMode::Translucent;
				FMeshPassShaders WrongMaterial;
				EXPECT_FALSE(DirectCollector->PrepareShaders(Batch.Material, Batch.Factory, LowProgram, WrongMaterial));
				EXPECT_FALSE(WrongMaterial.GetMaterialShaders());
				Identity.BlendMode = Properties.BlendMode;
				FMeshPassShaders WrongStages;
				const auto& Sky = FPassProcessorManager::GetMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::Sky);
				ASSERT_TRUE(Sky.PrepareShaders(Identity, *Factory, LowProgram, WrongStages));
				EXPECT_EQ(DirectCollector->BuildPSOInitializer(Batch, WrongStages, Initializer.VertexDeclaration, Rejected).Status,
					EShaderBuildStatus::Error);
                const auto PublishedPipeline = Command;
                const auto RejectedPipeline = DirectCollector->PreparePipeline(Batch, WrongStages, Initializer.VertexDeclaration, Command);
                EXPECT_EQ(RejectedPipeline.Status, EShaderBuildStatus::Error);
                EXPECT_EQ(Command.GetSelection(), PublishedPipeline.GetSelection());
                EXPECT_EQ(Command.GetInitializer().VertexShader, PublishedPipeline.GetInitializer().VertexShader);
                EXPECT_EQ(Command.GetInitializer().FragmentShader, PublishedPipeline.GetInitializer().FragmentShader);
                EXPECT_EQ(Command.GetInitializer().FixedState(), PublishedPipeline.GetInitializer().FixedState());
				EXPECT_EQ(Rejected.BoundShaders.VertexShader, nullptr);
				EXPECT_EQ(Commands.WaitAndGetNumRecordedDrawCommands(), Draws);
				if (CommandReady && !BindingContextsValidated) {
#if PSO_PRECACHING_VALIDATE
					PSOPrecacheValidation::SetEnabled(true);
					struct FValidationCleanup { ~FValidationCleanup() { PSOPrecacheValidation::SetEnabled(false); } } ValidationCleanup;
#endif
					const auto* Source = LowScene->GetPrimitiveSceneInfos().front();
					ASSERT_TRUE(Source && Source->GetStaticMeshes());
					FMeshBatch Mesh = Source->GetStaticMeshes()->Meshes.front();
					auto* Proxy = Source->GetStaticMeshes()->Meshes.front().RequestedMaterial;
					ASSERT_TRUE(Proxy);
					Mesh.PublishedMaterials = {const_cast<FMaterialRenderProxy*>(Proxy)};
					const auto Binding = std::dynamic_pointer_cast<const FVertexFactoryInputBinding>(Mesh.Binding);
					ASSERT_TRUE(Binding);
					const auto Element = Mesh.GetElement(0);
					auto PassProcessorInstance = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::ShadowDepth); auto& PassProcessor = *PassProcessorInstance;
					const FMeshPassProcessorBatch ShadowBatch{LowProperties, *Factory, MakeMeshPipelineState(LowProperties, {}),
						Element.Draw.Topology, {}, false};
					FMeshPassShaders ShadowShaders;
					const auto ShaderContext = PassProcessor.PrepareShaders(ShadowBatch.Material, ShadowBatch.Factory, LowProgram, ShadowShaders);
					ASSERT_TRUE(ShaderContext) << ShaderContext.error();
					const auto& ShadowStages = ShadowShaders.GetMaterialShaders();
					ASSERT_NE(ShadowStages.GetShader(EShaderFrequency::Vertex), nullptr);
					ASSERT_NE(ShadowStages.GetShader(EShaderFrequency::Fragment), nullptr);
					EXPECT_EQ(ShadowStages.GetShader(EShaderFrequency::Compute), nullptr);
					FMaterialShaderTypes WrongPermutation;
					WrongPermutation.AddShaderType(ShadowStages.GetShader(EShaderFrequency::Vertex)->GetType(),
						Factory->GetShaderPermutationId(ShadowShaders.GetSelection().VertexFactoryPass));
					WrongPermutation.AddShaderType(ShadowStages.GetShader(EShaderFrequency::Fragment)->GetType(),
						PassProcessor.GetFragmentShader(ShadowBatch.Material.BlendMode).PermutationId ^ 1u);
					EXPECT_FALSE(ShadowStages.MatchesShaderTypes(WrongPermutation));
					FMeshPassShaderBindings Pipeline;
					const auto PipelineContext = PassProcessor.PreparePipeline(ShadowBatch, ShadowShaders, Binding->Declaration, Pipeline);
					ASSERT_TRUE(PipelineContext) << PipelineContext.Error;
					EXPECT_EQ(ShadowStages.GetShader(EShaderFrequency::Vertex)->GetOrCreateRHIShader(), Pipeline.GetInitializer().VertexShader.GetReference());
					EXPECT_EQ(ShadowStages.GetShader(EShaderFrequency::Fragment)->GetOrCreateRHIShader(), Pipeline.GetInitializer().FragmentShader.GetReference());
#if PSO_PRECACHING_VALIDATE
					EXPECT_EQ(PSOPrecacheValidation::GetStatistics().Missed, 0u);
					EXPECT_EQ(PSOPrecacheValidation::GetStatistics().TooLate, 0u);
#endif
					FGraphicsPipelineStateInitializer ValidationInitializer;
					ASSERT_TRUE(PassProcessor.BuildPSOInitializer(ShadowBatch, ShadowShaders, Pipeline.GetInitializer().VertexDeclaration, ValidationInitializer));
					FPSOPrecacheData ValidationData(ValidationInitializer);
					ValidationData.PSOCollectorIndex = FPSOCollectorCreateManager::GetIndex(EShadingPath::Deferred, "ShadowDepth");
					ValidationData.VertexFactoryType = &Factory->GetType();
					const auto ShadowRequest = PrecachePSO(ValidationData);
					ASSERT_EQ(ShadowRequest.Wait(), ERHIPipelineState::Ready);
					const auto ShadowID = ShadowRequest.RequestID;
					EXPECT_FALSE(ShadowRequest.RequiresRelease());

				ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
				FMeshMaterialUniforms PassMaterial;
				auto* Cache = &Proxy->GetUniformExpressionCache();
				FMaterialRenderProxy::UpdateDeferredCachedUniformExpressions(Commands, [&](const auto& Map, FUniformExpressionCache& Target) {
					if (&Target == Cache) Target.UpdateUniformBuffer(Commands, Map);
				});
				ASSERT_TRUE(Cache->IsUpToDate(LowProgram.get()));
					PassMaterial.Uniform = Cache->GetRetainedUniformRange();
					FViewUniformShaderParameters ViewParameters;
					ViewParameters.MaterialView.Viewport = FVector4f(0, 0, 64, 64);
					FMeshDrawCommandBuildInput Input{Binding.get(), Mesh, LowProgram.get(), Pipeline, PassMaterial};
					FRendererRDGAllocator UploadAllocator;
					FGPUSceneDynamicContext SceneContext(LowScene->GPUScene);
                    FGPUSceneView SceneData;
					ASSERT_TRUE(SceneData.Bind(SceneContext, LowScene->GPUScene->GetPersistentRevision()));
					const auto Data = SceneData.GetPersistentInstance(*Source, Mesh).value();
                    ASSERT_TRUE(Data.HasInstanceId());
                    std::vector<uint32> DirectIds(Element.Draw.InstanceCount, Data.InstanceId);
					const FMeshDrawCommand* Cached = nullptr;
					const FMeshDrawCommand *DynamicA = nullptr, *DynamicB = nullptr;
					FParallelMeshDrawCommandPass PassA(EMeshPipelinePass::ShadowDepth), PassB(EMeshPipelinePass::ShadowDepth);
					using FDeferred = FCachedPassMeshDrawListContextDeferred;
					auto ShadowConfig = InitialConfig;
					ShadowConfig.Settings.bForward = ShadowConfig.Settings.bHybrid = false;
					auto& Low = *LowScene;
					auto Deferred = FDeferred::Capture(Low, Low.GetPrimitiveSceneInfos(), ShadowConfig);
					ASSERT_FALSE(Deferred.empty());
					for (auto& Range : Deferred) Range.Build();
					FDeferred::DeferredFinalizeMeshDrawCommands(Deferred, Low);
					const auto Selection = Low.SelectStaticCommand(*Source, *Source->GetStaticMeshes(), 0,
						Pipeline.GetSelection().Pass);
					if (!Selection.Command) { CommandReady = false; return; }
					const auto Info = Selection.Source;
					ASSERT_TRUE(Info);
					Cached = Selection.Command;
					ASSERT_TRUE(Cached);
					EXPECT_EQ(Cached->CachedPipelineId.Resolve()->DepthStencilState->GetInitializer(), Pipeline.GetInitializer().Depth);
					EXPECT_EQ(Cached->CachedPipelineId.Resolve()->RasterizerState->GetInitializer(), Pipeline.GetInitializer().Rasterizer);
					ASSERT_TRUE(Cached && Cached->bCached); EXPECT_EQ(Info.MeshPass, EMeshPipelinePass::ShadowDepth);
#if MESH_DRAW_COMMAND_DEBUG_DATA
					EXPECT_EQ(Cached->DebugData.VertexFactoryType, &Factory->GetType());
					EXPECT_EQ(Cached->DebugData.PSOCollectorIndex, PassProcessor.PSOCollectorIndex);
#endif
					ASSERT_TRUE(Cached->bFinalized);
					EXPECT_EQ(Cached->VertexStreams.size(), Binding->Streams.size());
					EXPECT_EQ(Cached->IndexBuffer, Element.Indices.Buffer);
					EXPECT_EQ(std::get<FRHIDrawIndexedArguments>(Cached->DrawParameters), Element.Draw.GetIndexedDrawArguments());
					Input.RasterBias = {1.0f, 2.0f, 0.0f};
					FParallelMeshDrawCommandPass WrongPass(EMeshPipelinePass::Forward);
					FDynamicPassMeshDrawListContext WrongContext(WrongPass);
					PassProcessor.SetDrawListContext(&WrongContext);
					EXPECT_FALSE(PassProcessor.BuildMeshDrawCommands(ShadowBatch, Input));
					EXPECT_TRUE(WrongPass.GetMeshDrawCommands().empty());
					FDynamicPassMeshDrawListContext DynamicContextA(PassA); PassProcessor.SetDrawListContext(&DynamicContextA); const auto DynamicContextAResult = PassProcessor.BuildMeshDrawCommands(ShadowBatch, Input);
					ASSERT_TRUE(DynamicContextAResult) << DynamicContextAResult.Error; DynamicA = PassA.GetMeshDrawCommands().back().Command;
					ASSERT_TRUE(DynamicA && !DynamicA->bCached);
                    const auto VisibleA = PassA.GetMeshDrawCommands();
                    ASSERT_EQ(VisibleA.size(), 1u);
                    ASSERT_TRUE(VisibleA[0].Command->VertexBindings);
					EXPECT_EQ(DynamicA->VertexBindings, Cached->VertexBindings);
					EXPECT_EQ(DynamicA->VertexStreams.size(), Cached->VertexStreams.size());
					EXPECT_EQ(DynamicA->IndexBuffer, Cached->IndexBuffer);
					EXPECT_EQ(DynamicA->DepthBias, *Input.RasterBias);
					EXPECT_NE(Cached->DepthBias, DynamicA->DepthBias);
					Input.RasterBias = {3.0f, 4.0f, 0.0f};

					FObservedCommandList DynamicContextB(PassB);
					PassProcessor.SetDrawListContext(&DynamicContextB); const auto DynamicContextBResult = PassProcessor.BuildMeshDrawCommands(ShadowBatch, Input);
					ASSERT_TRUE(DynamicContextBResult) << DynamicContextBResult.Error; DynamicB = PassB.GetMeshDrawCommands().back().Command;
					EXPECT_EQ(DynamicContextB.Added, 1u); EXPECT_EQ(DynamicContextB.Finalized, 1u);
					EXPECT_EQ(DynamicB->CachedPipelineId, DynamicA->CachedPipelineId);
					EXPECT_NE(DynamicB->CachedPipelineId, Cached->CachedPipelineId);
					EXPECT_EQ(DynamicB->VertexBindings, Cached->VertexBindings);
					auto VisibleB = PassB.GetMeshDrawCommands().front();
					EXPECT_EQ(DynamicB->VertexBindings, DynamicA->VertexBindings);
					EXPECT_EQ(DynamicB->DepthBias, *Input.RasterBias);
					EXPECT_NE(DynamicA->DepthBias, DynamicB->DepthBias);
					const auto Original = DynamicB;
					{
						FMeshBatch Multi;
						Multi.FactoryKey = Mesh.FactoryKey;
						Multi.LayoutKey = Mesh.LayoutKey;
						Multi.Binding = Mesh.Binding;
						Multi.Elements.resize(3);
						for (const auto I : {0, 2})
							Multi.Elements[I] = {.ElementId = uint64(I), .Draw = Element.Draw, .Vertices = Element.Vertices,
								.Indices = Element.Indices, .MaterialRenderProxy = const_cast<FMaterialRenderProxy*>(Proxy)};
						FParallelMeshDrawCommandPass Masked(EMeshPipelinePass::ShadowDepth);
						FObservedCommandList Context(Masked);
						PassProcessor.SetDrawListContext(&Context);
						FMeshDrawCommandBuildInput Sparse{Binding.get(), Multi, LowProgram.get(), Pipeline, PassMaterial};
						EXPECT_FALSE(PassProcessor.BuildMeshDrawCommands(ShadowBatch, Sparse, 0b111));
						EXPECT_EQ(Context.Added, 0u);
						ASSERT_TRUE(PassProcessor.BuildMeshDrawCommands(ShadowBatch, Sparse, 0b101));
						ASSERT_EQ(Masked.GetMeshDrawCommands().size(), 2u);
						EXPECT_EQ(Masked.GetMeshDrawCommands()[1].FirstInstanceInput, 1u);
						EXPECT_EQ(Masked.GetMeshDrawCommands()[0].Command->CachedPipelineId,
							Masked.GetMeshDrawCommands()[1].Command->CachedPipelineId);
						Multi.Elements[1] = Multi.Elements[0];
						Multi.Elements[1].InstanceStreams.push_back(Element.Vertices);
						EXPECT_FALSE(PassProcessor.BuildMeshDrawCommands(ShadowBatch, Sparse, 0b011));
						EXPECT_EQ(Masked.GetMeshDrawCommands().size(), 2u);
						Multi.Elements[1].InstanceStreams.clear();
						Multi.Elements[1].Vertices = {};
						EXPECT_FALSE(PassProcessor.BuildMeshDrawCommands(ShadowBatch, Sparse, 0b011));
						EXPECT_EQ(Masked.GetMeshDrawCommands().size(), 2u);
						PassProcessor.SetDrawListContext(&DynamicContextB);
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
					auto WrongBatch = ShadowBatch;
					WrongBatch.Topology = EGeometryTopology::LineList;
					const auto ValidBindings = Pipeline;
					ASSERT_TRUE(PassProcessor.PreparePipeline(WrongBatch, ShadowShaders, Binding->Declaration, Pipeline));
					ExpectRejected();
					Pipeline = ValidBindings;
                    // Geometry failure occurs after command construction starts; it must not publish
                    // or affect the next successful batch in this same build scope.
					Input.ElementIndex = 1;
					ExpectRejected();
					Input.ElementIndex = 0;
                    const auto OriginalInput = Input.FirstInstanceInput;
                    Input.FirstInstanceInput = 123;
                    EXPECT_EQ(Pipeline.GetMaterialShaders().GetShader(EShaderFrequency::Vertex),
                        ShadowStages.GetShader(EShaderFrequency::Vertex));
                    ASSERT_TRUE(PassProcessor.BuildMeshDrawCommands(ShadowBatch, Input));
                    ASSERT_EQ(PassB.GetMeshDrawCommands().size(), 2u);
                    EXPECT_EQ(DynamicContextB.Finalized, 2u);
                    EXPECT_EQ(PassB.GetMeshDrawCommands().back().FirstInstanceInput, 123u);
                    EXPECT_EQ(PassB.GetMeshDrawCommands().back().Command->VertexBindings, Original->VertexBindings);
                    EXPECT_NE(PassB.GetMeshDrawCommands().back().Command, Original);
                    EXPECT_EQ(PassB.GetMeshDrawCommands().back().Command->CachedPipelineId, Original->CachedPipelineId);
                    EXPECT_EQ(PassB.GetMeshDrawCommands().back().PrimitiveIdBufferOffset, VisibleB.PrimitiveIdBufferOffset);
                    EXPECT_EQ(Original->DepthBias, *Input.RasterBias);
                    Input.FirstInstanceInput = OriginalInput;
					EXPECT_EQ(Commands.WaitAndGetNumRecordedDrawCommands(), Draws);
					// Submission consumes captured geometry, not the source view or description.
					auto Detached = *DynamicB;
					auto Range = Element.Draw;
					Range.bIndexed = false;
					Range.FirstElement = 0;
					Range.VertexOffset = 0;
					Range.ElementCount = 3;

					FParallelMeshDrawCommandPass NonIndexedPass(EMeshPipelinePass::ShadowDepth);
					FDynamicPassMeshDrawListContext NonIndexedContext(NonIndexedPass);
					PassProcessor.SetDrawListContext(&NonIndexedContext);
					{
						FMeshBatch Plain;
						Plain.FactoryKey = Mesh.FactoryKey;
						Plain.LayoutKey = Mesh.LayoutKey;
						Plain.Binding = Mesh.Binding;
						Plain.Elements.push_back({.ElementId = Element.ElementId, .Draw = Range, .Vertices = Element.Vertices,
							.MaterialRenderProxy = const_cast<FMaterialRenderProxy*>(Proxy)});
						FMeshDrawCommandBuildInput PlainInput{Binding.get(), Plain, LowProgram.get(), Pipeline, PassMaterial};
						ASSERT_TRUE(PassProcessor.BuildMeshDrawCommands(ShadowBatch, PlainInput));
					}
					const auto& NonIndexed = *NonIndexedPass.GetMeshDrawCommands().front().Command;
					EXPECT_EQ(NonIndexed.CachedPipelineId, DynamicB->CachedPipelineId);
                    EXPECT_TRUE(NonIndexed.bFinalized);
					EXPECT_FALSE(NonIndexed.IndexBuffer);
					EXPECT_EQ(std::get<FRHIDrawArguments>(NonIndexed.DrawParameters).VertexCount, 3u);
					const auto DepthTarget = GDynamicRHI->RHICreateTexture(Commands,
						FRHITextureCreateDesc::Create2D("MeshCommandSubmission", 8, 8, EPixelFormat::D32)
						.SetFlags(ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::ShaderResource));
					ASSERT_TRUE(DepthTarget);
					FRDGBuilder Graph;
					ASSERT_TRUE(SceneContext.Upload(Graph));
					FSceneUniformBuffer Uniforms;
					Uniforms.Set(SceneContext.GetGPUScene());
					const auto Depth = Graph.RegisterExternalTexture(DepthTarget, "MeshCommandSubmission",
						ERHIAccess::Discard, ERHIAccess::DepthStencilReadWrite);
					auto Parameters = Graph.AllocParameters<FDirectionalShadowPassResources>();
					Parameters->View = Graph.CreateUniformBuffer(ViewParameters);
					Parameters->InstanceCulling.Scene = Uniforms.GetBuffer(Graph);
					Parameters->InstanceCulling.SetDirectInstanceIds(Graph, SceneContext.UploadInstanceIds(Graph, DirectIds));
					Parameters->RenderTargets.DepthStencil = {Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
					Graph.AddRasterPass(RDG_EVENT_NAME("MeshCommandSubmission"), Parameters,
						[&](FRHICommandListImmediate& Cmd, const FDirectionalShadowPassResources& Params) {
						const auto* ViewBuffer = Params.View.GetRHI();
						ASSERT_NE(ViewBuffer, nullptr);
						EXPECT_EQ(Cmd.GetStaticUniformBuffer(ERHIUniformBufferStaticSlot::View).Uniform.GetReference(), ViewBuffer);
						Cmd.SetViewport(0, 0, 0, 8, 8, 1);
						FMeshDrawCommandStateCache SubmitCache;
						VisibleB.Command = &Detached;
						EXPECT_TRUE(VisibleB.SubmitDraw(Cmd, PassB.GetPipelineStateSet(), &SubmitCache, {.PassParameters = &Params.InstanceCulling}));
						EXPECT_TRUE(NonIndexedPass.GetMeshDrawCommands().front().SubmitDraw(Cmd, NonIndexedPass.GetPipelineStateSet(), &SubmitCache, {.PassParameters = &Params.InstanceCulling}));
						EXPECT_TRUE(VisibleA[0].SubmitDraw(Cmd, PassA.GetPipelineStateSet(), &SubmitCache, {.PassParameters = &Params.InstanceCulling}));
						const auto BeforeSwitch = Cmd.WaitAndGetNumRecordedCommands();
						// Equal slot numbers from different passes must rebind even for equivalent states.
						auto EquivalentDraw = *DynamicA;
						EquivalentDraw.CachedPipelineId = DynamicB->CachedPipelineId;
						ASSERT_EQ(EquivalentDraw.CachedPipelineId, DynamicA->CachedPipelineId);
						auto EquivalentVisible = VisibleA[0];
						EquivalentVisible.Command = &EquivalentDraw;
						EXPECT_TRUE(EquivalentVisible.SubmitDraw(Cmd, PassB.GetPipelineStateSet(), &SubmitCache, {.PassParameters = &Params.InstanceCulling}));
						// Reusing the PSO still records a static-slot parameter batch for each consuming shader.
						const auto& Identity = *EquivalentDraw.CachedPipelineId.Resolve(&PassB.GetPipelineStateSet());
						const auto StaticSlotBatches = std::ranges::count_if(
							std::array{Identity.VertexShader.GetReference(), Identity.FragmentShader.GetReference()}, [](const FRHIShader* Shader) {
								return Shader && Shader->GetStaticSlotLayout().Slot != ERHIUniformBufferStaticSlot::Count;
							});
						const auto BeforeRepeat = Cmd.WaitAndGetNumRecordedCommands();
						EXPECT_GT(BeforeRepeat, BeforeSwitch + StaticSlotBatches + 1);
						EXPECT_TRUE(EquivalentVisible.SubmitDraw(Cmd, PassB.GetPipelineStateSet(), &SubmitCache, {.PassParameters = &Params.InstanceCulling}));
						EXPECT_EQ(Cmd.WaitAndGetNumRecordedCommands(), BeforeRepeat + StaticSlotBatches + 1);
						EXPECT_EQ(SubmitCache.PipelineId, DynamicB->CachedPipelineId);
						EXPECT_EQ(SubmitCache.LocalPipelineSet, &PassB.GetPipelineStateSet());
						EXPECT_EQ(Cmd.GetStaticUniformBuffer(ERHIUniformBufferStaticSlot::View).Uniform.GetReference(), ViewBuffer);
					});
					Graph.Execute(Commands, &UploadAllocator);
					ASSERT_TRUE(SceneContext.RegisterGraphUse(Graph));
					EXPECT_EQ(Commands.WaitAndGetNumRecordedDrawCommands(), Draws + 5);
					const auto Used = PipelineStateCache::GetPrecacheStatus(ShadowID);
					ASSERT_TRUE(Used);
					EXPECT_EQ(Used->RetainCount, 0u);
#if PSO_PRECACHING_VALIDATE
					EXPECT_EQ(PSOPrecacheValidation::GetStatistics().Hit, 1u); // Five draws, one full PSO identity.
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
		EXPECT_NE(FMaterialPSORequestManager::Get().GetState(UpdatedRequests[0]), EMaterialPSOPrecacheState::Stale);
	});
	auto Settings = InitialConfig.Settings;
	Settings.bHybrid = false;
	ASSERT_TRUE(Renderer.SetPreparationSettings(Settings));
	Settings.bHitProxy = false;
	ASSERT_TRUE(Renderer.SetPreparationSettings(Settings));
	EXPECT_EQ(FMaterialPSORequestManager::Get().GetState(Repeated[0]), EMaterialPSOPrecacheState::Stale);
	EXPECT_NE(FMaterialPSORequestManager::Get().GetState(Repeated[0]), EMaterialPSOPrecacheState::Completed);
	const auto Updated = Renderer.GetSceneRenderPreparationConfig(LowScene->GetFeatureLevel());
	EXPECT_GT(Updated.Version, InitialConfig.Version);
	// Admit before the queued render-thread update: it must survive old-work retirement.
	Material->PrecachePSOs(Renderer, LowScene->GetFeatureLevel(), Factories, {}, EPSOPrecachePriority::Medium, UpdatedRequests);
	ASSERT_EQ(UpdatedRequests.size(), 1u);
	EXPECT_NE(UpdatedRequests[0], Repeated[0]);
	// Collection and cache submission finish even while the old RT config is installed.
	ConfigUpdateBlocker.Release();
	FlushRenderingCommands();
	EXPECT_NE(FMaterialPSORequestManager::Get().GetState(UpdatedRequests[0]), EMaterialPSOPrecacheState::Stale);
	const auto UpdatedDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
	while (FMaterialPSORequestManager::Get().GetState(UpdatedRequests[0]) == EMaterialPSOPrecacheState::Pending && std::chrono::steady_clock::now() < UpdatedDeadline) {
		EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
			FGeometryQualificationFrame Frame(Commands);
			Renderer.BeginFrame_RenderThread(Commands);
		});
		FlushRenderingCommands();
		DPrimitiveComponent::ProcessPSOPrecacheRequests(LowWorld.Get());
		DPrimitiveComponent::ProcessPSOPrecacheRequests(HighWorld.Get());
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_EQ(FMaterialPSORequestManager::Get().GetState(UpdatedRequests[0]), EMaterialPSOPrecacheState::Completed);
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
