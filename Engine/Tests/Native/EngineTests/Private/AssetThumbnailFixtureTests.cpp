#include "Misc/MountPathTestSupport.h"
#include "Thumbnail/AssetThumbnailTestFixtures.h"

#include <gtest/gtest.h>

namespace
{
	auto HasDependency(
		const Durin::FPackageData& Asset,
		std::string_view Dependency
	) -> bool
	{
		Durin::FPackagePath Path;
		if (!Durin::Tests::MakeThumbnailFixturePath(Dependency, Path)) return false;
		return std::ranges::find(Asset.Dependencies, Path) != Asset.Dependencies.end();
	}
}

TEST(FAssetThumbnailFixtureTests, CachedAssetsResolveInFreshMountRegistry)
{
	Durin::Tests::FAssetThumbnailFixtureSet Original;
	std::string Error;
	ASSERT_TRUE(Durin::Tests::CreateAssetThumbnailFixtures(Original, Error)) << Error;

	Durin::Testing::FScopedMountRegistryFixture FreshRegistry;
	Durin::Tests::FAssetThumbnailFixtureSet Cached;
	ASSERT_TRUE(Durin::Tests::CreateAssetThumbnailFixtures(Cached, Error)) << Error;
	EXPECT_EQ(Cached.StaticMesh, Original.StaticMesh);
}

TEST(FAssetThumbnailFixtureTests, RecordsDirectAndTransitiveDependencyInputs)
{
	Durin::Tests::FAssetThumbnailFixtureSet Fixtures;
	std::string Error;
	ASSERT_TRUE(Durin::Tests::CreateAssetThumbnailFixtures(Fixtures, Error)) << Error;

	Durin::FPackagePath MaterialPath;
	Durin::FPackagePath InstancePath;
	Durin::FPackagePath StaticMeshPath;
	ASSERT_TRUE(Durin::Tests::MakeThumbnailFixturePath(
		Durin::Tests::FAssetThumbnailFixtureSet::MaterialPath, MaterialPath));
	ASSERT_TRUE(Durin::Tests::MakeThumbnailFixturePath(
		Durin::Tests::FAssetThumbnailFixtureSet::MaterialInstancePath, InstancePath));
	ASSERT_TRUE(Durin::Tests::MakeThumbnailFixturePath(
		Durin::Tests::FAssetThumbnailFixtureSet::StaticMeshPath, StaticMeshPath));

	const Durin::FPackageCatalogEntry MaterialData =
		Durin::FindPackageExact(MaterialPath);
	const Durin::FPackageCatalogEntry InstanceData =
		Durin::FindPackageExact(InstancePath);
	const Durin::FPackageCatalogEntry StaticMeshData =
		Durin::FindPackageExact(StaticMeshPath);
	ASSERT_NE(MaterialData, nullptr);
	ASSERT_NE(InstanceData, nullptr);
	ASSERT_NE(StaticMeshData, nullptr);
	EXPECT_TRUE(HasDependency(
		*MaterialData,
		Durin::Tests::FAssetThumbnailFixtureSet::ParentTexturePath));
	EXPECT_TRUE(HasDependency(
		*InstanceData,
		Durin::Tests::FAssetThumbnailFixtureSet::MaterialPath));
	EXPECT_TRUE(HasDependency(
		*InstanceData,
		Durin::Tests::FAssetThumbnailFixtureSet::OverrideTexturePath));
	EXPECT_FALSE(HasDependency(
		*InstanceData,
		Durin::Tests::FAssetThumbnailFixtureSet::ParentTexturePath));
	EXPECT_TRUE(HasDependency(
		*StaticMeshData,
		Durin::Tests::FAssetThumbnailFixtureSet::MaterialPath));
}
