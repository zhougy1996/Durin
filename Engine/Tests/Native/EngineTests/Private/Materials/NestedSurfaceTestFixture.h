#pragma once

#include "CoreMinimal.h"
#include "Asset/Load.h"
#include "AssetRegistry/Scan.h"
#include "Materials/Material.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativePackageUnloadTestSupport.h"
#include "NativeTestSupport.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	// M_Surface uses MF_Surface (roughness .25) over MF_Base (metallic .625).
	// Its inactive individual roughness input connects .75 with a stored constant of .375.
	struct FNestedSurfaceFixture
	{
		FScopedMountRegistryFixture Registry;
		FPackagePath BasePath, SurfacePath, MaterialPath;

		auto Initialize() -> void
		{
			const auto Content = CreateTestFixtureDirectory("NestedSurface");
			std::filesystem::copy(std::filesystem::path(DURIN_TEST_DATA_DIR) / "NestedSurface", Content,
				std::filesystem::copy_options::recursive);
			RegisterMountPointForTests("/NestedSurface/", Content.generic_string() + "/");
			ASSERT_TRUE(FPackagePath::TryCreate("/NestedSurface/MF_Base", BasePath));
			ASSERT_TRUE(FPackagePath::TryCreate("/NestedSurface/MF_Surface", SurfacePath));
			ASSERT_TRUE(FPackagePath::TryCreate("/NestedSurface/M_Surface", MaterialPath));
			ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
		}

		auto LoadMaterial() const -> DMaterial*
		{
			return LoadObject<DMaterial>(MakePackageLeafAssetObjectPathForTests(MaterialPath));
		}

		auto Unload() const -> void
		{
			for (const auto& Path : {MaterialPath, SurfacePath, BasePath})
				ASSERT_TRUE(EnsurePackageNotResident(Path)) << Path.ToString();
		}
	};
}
