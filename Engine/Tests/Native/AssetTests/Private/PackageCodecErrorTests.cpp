#include "NativeTaskEnvironment.h"
#include <gtest/gtest.h>
#include "Asset/PackageSerialization.h"
#include "DObject/PackageCapture.h"
#include "DObject/ObjectLifecycle.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativeTestSupport.h"

using FPackageAssetTests = Durin::Testing::TTaskTest<2, true>;

TEST_F(FPackageAssetTests, PackageSerializationAllowsRetryAfterInvalidOverride)
{
	using namespace Durin;
	Testing::FScopedMountRegistryFixture Mounts;
	ASSERT_TRUE(Mounts.IsValid());
	Testing::RegisterMountPointForTests("/CodecCauseTests/",
		Testing::CreateTestFixtureDirectory("CaptureCause").generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CodecCauseTests/Capture", Path));
	DObject* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Asset));
	struct FCleanup
	{
		DPackage* Package;
		~FCleanup() { MarkObjectHierarchyAsGarbage(Package); CollectGarbage(Durin::EObjectFlags::Standalone); }
	} Cleanup{Asset->GetPackage()};
	FByteBuffer Bytes;
	auto Overrides = std::make_shared<FObjectSaveOverrides>();
	ASSERT_TRUE(Overrides->AddObjectOmission(*Asset));
	FAssetPackageSerializationOptions Options;
	Options.SaveOverrides = Overrides;
	const auto Failure = SerializeAssetPackageBytes(Asset->GetPackage(), Bytes, Options);
	EXPECT_EQ(Failure.Failure, ObjectPackage::EPackageWriterFailure::InvalidInput);

	const auto Saved = SerializeAssetPackageBytes(Asset->GetPackage(), Bytes);
	ASSERT_TRUE(Saved) << Saved.Message;
}
