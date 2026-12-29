#include "Materials/Material.h"
#include "DObject/Package.h"
#include "AssetRegistry/Scan.h"
#include "DObject/Class.h"
#include "DObject/Property.h"
#include "Materials/MaterialInstance.h"
#include "Asset/PackageSerialization.h"
#include "RenderSceneHarness.h"
#include "../StaticMesh/DebugTriangle.h"
#include "AssetSceneTest.h"
#include "Asset/PackageReload.h"
#include "Asset/AssetCompilingManager.h"
#include "DObject/PackagePersistence.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "PropertyEditor/PropertyHandle.h"

using FMaterialSceneTests = Durin::Testing::FAssetSceneTest;

TEST_F(FMaterialSceneTests, PackageReloadRefreshesAllSlotsRegardlessOfLastOverride)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("ReloadMaterialSlots");
	Durin::Testing::FScopedMountRegistryFixture DefaultMounts;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	auto Mounts = FMountPaths::GetRegisteredMountPoints();
	Mounts.push_back({.VirtualRoot = "/ReloadMaterialSlots/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true});
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
	ASSERT_TRUE(RefreshAssetRegistry());
	Durin::Testing::FRenderSceneHarness Harness;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/ReloadMaterialSlots/Shared", Path));
	DMaterial* Shared = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Shared));
	ASSERT_TRUE(SavePackage(Shared->GetPackage()));
	auto* Mesh = Durin::Testing::CreateDebugTriangle(nullptr, {"Override", "Other"});
	Mesh->SetMaterialSlotDefaultMaterial(0, Shared);
	auto* Component = Harness.CreateStaticMeshComponent("ReloadSlots");
	Component->SetStaticMesh(Mesh);
	ASSERT_TRUE(Component->SetMaterial(1, Shared));
	auto* Other = NewObject<DMaterial>();
	ASSERT_NE(Other, nullptr);
	ASSERT_TRUE(Component->SetMaterial(2, Other));
	Component->RegisterComponent();
	auto* Unrelated = Harness.CreateStaticMeshComponent("Unrelated");
	Unrelated->SetStaticMesh(Mesh);
	ASSERT_TRUE(Unrelated->SetMaterial(0, Other));
	Unrelated->RegisterComponent();
	EXPECT_EQ(Component->GetMaterial(0), Shared);
	EXPECT_EQ(Component->GetMaterial(1), Shared);

	FPackageReloadRequest Request{.Packages = {Shared->GetPackage()}};
	ASSERT_TRUE(ReloadPackages(Request).Wait().Succeeded());
	auto* Reloaded = Component->GetMaterial(0);
	ASSERT_NE(Reloaded, nullptr);
	EXPECT_EQ(Component->GetMaterial(1), Reloaded);
	EXPECT_EQ(Component->GetMaterial(2), Other);
	EXPECT_EQ(Unrelated->GetMaterial(0), Other);
	Unrelated->UnregisterComponent();
	MarkAsGarbage(Unrelated);
	Component->UnregisterComponent();
	MarkAsGarbage(Component);
	MarkAsGarbage(Mesh);
	MarkAsGarbage(Other);
}

TEST_F(FMaterialSceneTests, ReflectedPositionalMaterialOverrideUsesSharedTransactions)
{
	Durin::Testing::FRenderSceneHarness Harness;
	Durin::DMaterial* First = Durin::NewObject<Durin::DMaterial>();
	Durin::DMaterial* Second = Durin::NewObject<Durin::DMaterial>();
	Durin::DStaticMesh* Mesh = Durin::Testing::CreateDebugTriangle();
	Durin::DStaticMeshComponent* Component = Harness.CreateStaticMeshComponent("DetailsMeshComponent");
	Component->SetStaticMesh(Mesh);
	Component->SetMaterial(First);
	Component->RegisterComponent();
	EXPECT_EQ(Component->GetMaterial(0), First);

	Durin::FProperty* OverridesProperty = Component->GetClass()->FindPropertyByName("OverrideMaterials");
	ASSERT_NE(OverridesProperty, nullptr);
	Durin::FPropertyValueSnapshot Original;
	Durin::FPropertyValueSnapshot Proposed;
	ASSERT_TRUE(Durin::CapturePropertyValue(OverridesProperty, Component, 0, Original));
	ASSERT_TRUE(Component->SetMaterial(0, Second));
	ASSERT_TRUE(Durin::CapturePropertyValue(OverridesProperty, Component, 0, Proposed));
	ASSERT_TRUE(Durin::RestorePropertyValue(OverridesProperty, Component, 0, Original));
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	auto EditSession = Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Component, OverridesProperty));
	ASSERT_TRUE(EditSession);
	EXPECT_TRUE(EditSession->SetValueFromSnapshot(Proposed, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange).has_value());
	EXPECT_TRUE(EditSession->CommitInteractiveChange());
	EXPECT_EQ(Component->GetMaterial(0), Second);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Component->GetMaterial(0), First);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Component->GetMaterial(0), Second);
	Transactions->Reset();

	Component->UnregisterComponent();
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(Mesh);
	Durin::MarkAsGarbage(Second);
	Durin::MarkAsGarbage(First);
}
