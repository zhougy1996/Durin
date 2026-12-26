#pragma once

#include "AssetForgeBuiltinsEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeRenderingEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "NativeTestEnvironments.h"
#include "Asset/AssetCompilingManager.h"
#include "AssetRegistry/Scan.h"
#include "DObject/ObjectLifecycle.h"
#include "Misc/MountPathTestSupport.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"

namespace Durin::Testing
{
	using FSandboxSceneEnvironments = TTestEnvironments<FDerivedDataCacheEnvironment, FAssetEnvironment,
		FAuthoredShaderEnvironment, FAssetForgeBuiltinsEnvironment>;

	template<class F>
	void WithSandboxRenderer(bool bWater, F&& Run)
	{
		FScopedTaskEnvironment Workers({.bGameThreadExecutor = true});
		const std::filesystem::path Root(FPaths::RootDir());
		std::vector<FMountPoint> Mounts{
			FMountPoint{.VirtualRoot = "/Engine/", .Owner = EMountOwner::Engine, .Root = FPaths::EngineContentDir(), .bAutoScan = true},
			FMountPoint{.VirtualRoot = "/Game/", .Owner = EMountOwner::ActiveProject, .Root = Root / "Sandbox/Content", .bAutoScan = true}};
		if (bWater) Mounts.push_back({.VirtualRoot = "/Plugins/Water/", .Owner = EMountOwner::Extension, .Root = Root / "Engine/Plugins/Water/Content", .bAutoScan = true});
		FScopedMountRegistryFixture Registry(Mounts);
		ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
		if (bWater) FModuleManager::Get().LoadModuleChecked("Water");
		for (auto Name : {"TextureCompressor", "MeshBuilder", "RenderCore"})
			FModuleManager::Get().LoadModuleChecked(Name);
		ASSERT_TRUE(RefreshAssetRegistry());
		const auto Backend = ResolveRHIBackend(std::getenv("DURIN_RHI_BACKEND"));
		ASSERT_TRUE(Backend);
		FScopedRenderingEnvironment Rendering(Backend);
		InitializeAssetCompilingManager();
		const std::shared_ptr<void> Cleanup(nullptr, [](void*) {
			ShutdownAssetCompilingManager();
			CollectGarbage(EObjectFlags::NoFlags);
		});
		Run(Rendering.GetRenderer());
	}
}
