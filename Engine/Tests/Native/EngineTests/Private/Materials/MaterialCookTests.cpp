#include "Asset/Cook.h"
#include "Asset/Asset.h"
#include "DObject/Package.h"
#include "Materials/Material.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativeTestSupport.h"
#include "Misc/MountPathTestSupport.h"
#include <gtest/gtest.h>

TEST(FMaterialCookTests, PreparationRejectsMaterialBeforeWritingPayload)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	const auto Root = Testing::CreateTestFixtureDirectory("UnavailableMaterial");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/MaterialTests/", .Owner = EMountOwner::Test,
		.Root = Root, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialTests/UnavailableMaterial", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_TRUE(NewObject<DMaterial>(Package, "UnavailableMaterial"));
	FCookContext Context(ECookTargetPlatform::Win64, ECookTargetProfile::Game);
	const auto Result = Context.AddPackage(Path.ToString(), Package);
	ASSERT_FALSE(Result);
	EXPECT_NE(FormatCookPlanError(Result.Error).find("Material Cook is unavailable"), std::string::npos) << FormatCookPlanError(Result.Error);
	std::vector<FCookSavePlan> Plans;
	EXPECT_TRUE(Context.TakeSavePlans(Plans));
	EXPECT_TRUE(Plans.empty());
}
