#pragma once

#include "Asset/Load.h"
#include "AssetRegistry/Scan.h"
#include "CoreMinimal.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativePackageUnloadTestSupport.h"
#include "NativeTestSupport.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	// MI_Tiled overrides the MR surface's color texture, metallic and separate color/normal UV transforms.
	// UseDetail switches the parent's roughness from the sampled value to .125.
	struct FTexturedSurfaceFixture
	{
		FScopedMountRegistryFixture Registry;
		FPackagePath BasePath, InstancePath, TexturePath;

		auto Initialize() -> void
		{
			const auto Content = CreateTestFixtureDirectory("TexturedSurface");
			std::filesystem::copy(std::filesystem::path(DURIN_TEST_DATA_DIR) / "TexturedSurface", Content,
				std::filesystem::copy_options::recursive);
			RegisterMountPointForTests("/TexturedSurface/", Content.generic_string() + "/");
			ASSERT_TRUE(FPackagePath::TryCreate("/TexturedSurface/M_Surface", BasePath));
			ASSERT_TRUE(FPackagePath::TryCreate("/TexturedSurface/MI_Tiled", InstancePath));
			ASSERT_TRUE(FPackagePath::TryCreate("/TexturedSurface/T_Checker", TexturePath));
			ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
		}

		// Loading the parent alone needs no texture build services.
		auto LoadBase() const -> DMaterial*
		{
			return LoadObject<DMaterial>(MakePackageLeafAssetObjectPathForTests(BasePath));
		}

		auto LoadInstance() const -> DMaterialInstanceConstant*
		{
			return LoadObject<DMaterialInstanceConstant>(MakePackageLeafAssetObjectPathForTests(InstancePath));
		}

		auto Unload(EAssetPackageUnloadPolicy Policy) const -> void
		{
			for (const auto& Path : {InstancePath, BasePath, TexturePath})
				ASSERT_TRUE(EnsurePackageNotResident(Path, Policy)) << Path.ToString();
		}

		~FTexturedSurfaceFixture()
		{
			Unload(EAssetPackageUnloadPolicy::DiscardUnsaved);
		}
	};
}
