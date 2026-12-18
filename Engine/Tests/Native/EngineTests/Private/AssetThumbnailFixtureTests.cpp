#include "AssetForge/Builtins/PBRMaterialParameters.h"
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

TEST(FAssetThumbnailFixtureTests, CreatesVersionedRenderedAssetFixtures)
{
	Durin::Tests::FAssetThumbnailFixtureSet Fixtures;
	std::string Error;
	ASSERT_TRUE(Durin::Tests::CreateAssetThumbnailFixtures(Fixtures, Error)) << Error;

	ASSERT_NE(Fixtures.Material, nullptr);
	ASSERT_NE(Fixtures.MaterialInstance, nullptr);
	ASSERT_NE(Fixtures.InvalidMaterialInstance, nullptr);
	ASSERT_NE(Fixtures.ParentTexture, nullptr);
	ASSERT_NE(Fixtures.OverrideTexture, nullptr);
	ASSERT_NE(Fixtures.DirectionalCube, nullptr);
	ASSERT_NE(Fixtures.StaticMesh, nullptr);
	EXPECT_EQ(Durin::Tests::FAssetThumbnailFixtureSet::Version, 2u);

	Durin::FVector3 BaseColor;
	ASSERT_TRUE(Fixtures.Material->GetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), BaseColor));
	EXPECT_EQ(BaseColor, Durin::FVector3(0.35, 0.55, 0.75));
	ASSERT_TRUE(Fixtures.MaterialInstance->GetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), BaseColor));
	EXPECT_EQ(BaseColor, Durin::FVector3(0.8f, 0.28f, 0.12f));
	EXPECT_EQ(Fixtures.MaterialInstance->GetParent(), Fixtures.Material);
	EXPECT_EQ(Fixtures.InvalidMaterialInstance->GetParent(), nullptr);

	ASSERT_TRUE(Fixtures.DirectionalCube->GetSource().IsValid());
	ASSERT_NE(Fixtures.DirectionalCube->GetPlatformData(), nullptr);
	EXPECT_TRUE(Fixtures.DirectionalCube->HasPlatformData());
	EXPECT_TRUE(Fixtures.DirectionalCube->HasPlatformData());
	EXPECT_TRUE(Fixtures.StaticMesh->GetLOD0LocalBounds().has_value());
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
