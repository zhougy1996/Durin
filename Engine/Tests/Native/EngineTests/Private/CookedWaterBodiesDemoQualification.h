#pragma once

#include "WaterBodiesDemoQualification.h"
#include "Async/AsyncFileHandle.h"
#include "Asset/CookedMeshLoadManager.h"
#include "Asset/CookedAsset.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "Shader/ShaderData.h"

namespace Durin::Testing
{
	// Shut FileIO workers down before static task queue state is destroyed.
	class FWaterFileIOEnvironment final : public ::testing::Environment
	{
		void TearDown() override { ShutdownAsyncFileIOThreadPool(); }
	};

	static TTestEnvironments<FGameThreadTaskEnvironment, FWaterFileIOEnvironment, FAssetEnvironment> Environments;
}

static auto QualifyCookedWaterBodiesDemo(Durin::ERHIBackend Backend, Durin::EShaderTargetPlatform Platform) -> void
{
	using namespace Durin;
	const auto* Directory = std::getenv("DURIN_WATER_DEMO_COOK_DIR");
	ASSERT_TRUE(Directory && *Directory) << "Set DURIN_WATER_DEMO_COOK_DIR to the Sandbox Cook directory.";
	const auto Cook = std::filesystem::absolute(Directory);
	const auto Content = CookLayout::ContentRoot(Cook, ECookLayout::Workspace);
	const std::array MountDefinitions{
		FMountPoint{.VirtualRoot = "/Engine/", .Owner = EMountOwner::Engine, .Root = Content / "Engine", .bAutoScan = true},
		FMountPoint{.VirtualRoot = "/Game/", .Owner = EMountOwner::ActiveProject, .Root = Content / "Game", .bAutoScan = true},
		FMountPoint{.VirtualRoot = "/Plugins/Water/", .Owner = EMountOwner::Extension, .Root = Content / "Plugins/Water", .bAutoScan = true}};
	Testing::FScopedMountRegistryFixture Mounts(MountDefinitions);
	ASSERT_TRUE(Mounts.IsValid()) << Mounts.GetError();
	ASSERT_NE(FModuleManager::Get().LoadModule("Water"), nullptr);
	const auto ShaderData = InitializeShaderData(FShaderDataConfiguration::Cooked(Content, Platform));
	ASSERT_TRUE(ShaderData) << (ShaderData ? "" : ShaderData.error());
	const std::shared_ptr<void> ShaderCleanup(nullptr, [](void*) { ShutdownShaderData(); });
	FModuleManager::Get().LoadModuleChecked("RenderCore");
	Durin::Testing::FScopedRenderingEnvironment Rendering(Backend);
	auto& Renderer = Rendering.GetRenderer();
	Testing::FScopedAssetRuntimeForTests Runtime;
	ASSERT_TRUE(Runtime.RestartCooked(Cook));
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	InitializeAssetCompilingManager();
	const std::shared_ptr<void> AssetCleanup(nullptr, [](void*) { ShutdownAssetCompilingManager(); });
	ASSERT_TRUE(InitializeCookedMeshLoadManager());
	const std::shared_ptr<void> MeshCleanup(nullptr, [](void*) { ShutdownCookedMeshLoadManager(); });

	QualifyWaterBodiesDemo(Renderer, true);
}
