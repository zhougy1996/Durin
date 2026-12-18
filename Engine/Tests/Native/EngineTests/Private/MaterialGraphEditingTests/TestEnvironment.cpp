#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"

#if DURIN_MATERIAL_GRAPH_WATER_TESTS
#include "Misc/MountPathTestSupport.h"
#include "Misc/Paths.h"

namespace Durin::Testing
{
	class FMaterialGraphWaterMountEnvironment final : public ::testing::Environment
	{
		auto SetUp() -> void override
		{
			const auto Existing = FMountPaths::GetRegisteredMountPoints();
			std::vector<FMountPoint> Definitions(Existing.begin(), Existing.end());
			// The Water component's class default validates its asset paths during DObject startup.
			Definitions.push_back({.VirtualRoot = "/Plugins/Water/", .Owner = EMountOwner::Extension,
				.Root = std::filesystem::path(FPaths::RootDir()) / "Engine/Plugins/Water/Content"});
			Mounts = std::make_unique<FScopedMountRegistryFixture>(Definitions);
			ASSERT_TRUE(Mounts->IsValid()) << Mounts->GetError();
		}

		auto TearDown() -> void override { Mounts.reset(); }

		std::unique_ptr<FScopedMountRegistryFixture> Mounts;
	};

	[[maybe_unused]] const auto* WaterMountEnvironment =
		::testing::AddGlobalTestEnvironment(new FMaterialGraphWaterMountEnvironment);
}
#endif

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
}
