#include "AssetSceneTest.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "Asset/PackageReload.h"
#include "Asset/AssetCompilingManager.h"
#include "DObject/PackagePersistence.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "MaterialRenderingTestFixture.h"
#include "MaterialProgramTestFixture.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "PropertyEditor/PropertyHandle.h"
#include "Texture/Texture2D.h"

using FMaterialSceneTests = Durin::Testing::FAssetSceneTest;

TEST_F(FMaterialSceneTests, DynamicInstanceRetainsOverridesAcrossParentRecompile)
{
	using namespace Durin;
	using namespace Durin::AssetForge::Builtins;
	FRenderSceneHarness Harness;
	auto* Base = MakeCompiledPBRMaterialForTest();
	ASSERT_TRUE(Base);
	auto* Asset = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Asset->SetParentEditorOnly(Base));
	auto* Dynamic = DMaterialInstanceDynamic::Create(Asset, nullptr, "DynamicGenerationChild");
	ASSERT_TRUE(Dynamic);
	const DMaterialInterface& BaseInterface = *Base;
	DMaterialInterface& ConstantInterface = *Asset;
	const DMaterialInterface& DynamicInterface = *Dynamic;
	ASSERT_EQ(BaseInterface.GetEditorOnlyData(), Base->GetEditorOnlyData());
	ASSERT_EQ(ConstantInterface.GetEditorOnlyData(), Asset->GetEditorOnlyData());
	ASSERT_TRUE(BaseInterface.GetEditorOnlyData());
	ASSERT_TRUE(ConstantInterface.GetEditorOnlyData());
	EXPECT_EQ(BaseInterface.GetEditorOnlyData()->GetOuter(), Base);
	EXPECT_EQ(ConstantInterface.GetEditorOnlyData()->GetOuter(), Asset);
	EXPECT_EQ(DynamicInterface.GetEditorOnlyData(), nullptr);
	ASSERT_TRUE(Dynamic->SetScalarParameterValue(MaterialParameters::RoughnessName(), 0.37f));
	Base->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FMaterialPropertyOverrides Overrides;
	Overrides.bOverrideBlendMode = true;
	Overrides.Values.BlendMode = EMaterialBlendMode::Masked;
	ASSERT_TRUE(Asset->SetPropertyOverrides(Overrides));
	ASSERT_TRUE(RequestMaterialRecompile(*Asset));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Asset));
	EXPECT_EQ(Dynamic->GetStaticProperties().BlendMode, EMaterialBlendMode::Masked);
	float Roughness = 0;
	ASSERT_TRUE(Dynamic->GetScalarParameterValue("Roughness", Roughness));
	EXPECT_FLOAT_EQ(Roughness, 0.37f);
	// A broken asset chain invalidates the dynamic child rather than retaining stale code.
	ASSERT_TRUE(Asset->SetParentEditorOnly(nullptr));
	EXPECT_FALSE(Dynamic->SetScalarParameterValue(MaterialParameters::RoughnessName(), 0.5f));
	MarkAsGarbage(Dynamic);
	MarkAsGarbage(Asset);
	MarkAsGarbage(Base);
}

TEST_F(FMaterialSceneTests, InstanceAppliesDepthAndBlendOverrides)
{
	FRenderSceneHarness Harness;
	auto* Base = MakeCompiledPBRMaterialForTest();
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_NE(Base, nullptr);
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));

	auto PipelineOnly = Base->GetStaticProperties();
	PipelineOnly.DepthWritePolicy = Durin::EMaterialDepthWritePolicy::Disabled;
	ASSERT_TRUE(Instance->SetPropertyOverrides({true, true, true, true, true, PipelineOnly}));
	EXPECT_EQ(Instance->GetStaticProperties().DepthWritePolicy, PipelineOnly.DepthWritePolicy);

	auto Incompatible = PipelineOnly;
	Incompatible.BlendMode = Durin::EMaterialBlendMode::Masked;
	ASSERT_TRUE(Instance->SetPropertyOverrides({true, true, true, true, true, Incompatible}));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Instance));
	EXPECT_EQ(Instance->GetStaticProperties().BlendMode, Incompatible.BlendMode);

	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
}

TEST_F(FMaterialSceneTests, SlotOverridesSurviveSwitchingToASmallerMesh)
{
	Durin::Testing::FScopedMountRegistryFixture DefaultMounts;
	ASSERT_TRUE(Durin::FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	FRenderSceneHarness Harness;
	auto* Shared = MakeCompiledPBRMaterialForTest();
	auto* Override = MakeCompiledPBRMaterialForTest();
	auto* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	Mesh->SetMaterialSlotDefaultMaterial(0, Shared);
	AddDebugMaterialSlot(Mesh, "Override");
	AddDebugMaterialSlot(Mesh, "SharedAgain");
	Mesh->SetMaterialSlotDefaultMaterial(1, Shared);
	Mesh->SetMaterialSlotDefaultMaterial(2, Shared);
	auto* Component = Harness.CreateStaticMeshComponent("SharedSlotComponent");
	Component->SetStaticMesh(Mesh);
	ASSERT_TRUE(Component->SetMaterial(1, Override));
	Component->RegisterComponent();

	EXPECT_EQ(Component->GetMaterial(0), Shared);
	EXPECT_EQ(Component->GetMaterial(1), Override);
	EXPECT_EQ(Component->GetMaterial(2), Shared);
	auto* SmallerMesh = Durin::DStaticMesh::CreateDebugTriangle();
	Component->SetStaticMesh(SmallerMesh);
	EXPECT_EQ(Component->GetMaterialOverride(1), Override);
	Component->SetStaticMesh(Mesh);
	EXPECT_EQ(Component->GetMaterial(1), Override);
	EXPECT_EQ(Component->GetMaterial(2), Shared);

	Component->UnregisterComponent();
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(SmallerMesh);
	Durin::MarkAsGarbage(Mesh);
	Durin::MarkAsGarbage(Override);
	Durin::MarkAsGarbage(Shared);
}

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
	FRenderSceneHarness Harness;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/ReloadMaterialSlots/Shared", Path));
	DMaterial* Shared = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Shared));
	ASSERT_TRUE(Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions().Apply(*Shared));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Shared));
	ASSERT_TRUE(SavePackage(Shared->GetPackage()));
	auto* Mesh = DStaticMesh::CreateDebugTriangle();
	AddDebugMaterialSlot(Mesh, "Override");
	AddDebugMaterialSlot(Mesh, "Other");
	Mesh->SetMaterialSlotDefaultMaterial(0, Shared);
	auto* Component = Harness.CreateStaticMeshComponent("ReloadSlots");
	Component->SetStaticMesh(Mesh);
	ASSERT_TRUE(Component->SetMaterial(1, Shared));
	auto* Other = MakeCompiledPBRMaterialForTest();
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
	FRenderSceneHarness Harness;
	Durin::DMaterial* First = MakeExpandedMaterial("FirstDetailsMaterial");
	Durin::DMaterial* Second = MakeExpandedMaterial("SecondDetailsMaterial");
	Durin::DStaticMesh* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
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

TEST_F(FMaterialSceneTests, DynamicOverrideSurvivesParentParameterRename)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	auto* Parent = MakeCompiledPBRMaterialForTest();
	ASSERT_TRUE(Parent);
	auto* Dynamic = DMaterialInstanceDynamic::Create(Parent);
	ASSERT_NE(Dynamic, nullptr);
	const FMaterialParameterInfo Metallic{.Name = "Metallic"};
	ASSERT_TRUE(Dynamic->SetScalarParameterValue(Metallic.Name, 0.375f));

	auto Graph = Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions();
	for (const auto& Node : Graph.Expressions)
		if (auto* Scalar = Cast<DMaterialExpressionScalarParameter>(Node.Get()); Scalar && Scalar->Metadata.Name == FName("Roughness"))
			Scalar->Metadata.Name = "BeforeMetallic";
	ASSERT_TRUE(Graph.Apply(*Parent));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Parent));
	float Value = 0.f;
	ASSERT_TRUE(Dynamic->GetScalarParameterValue(Metallic.Name, Value));
	EXPECT_FLOAT_EQ(Value, 0.375f);
	ASSERT_TRUE(Dynamic->SetScalarParameterValue(Metallic.Name, 0.625f));
	ASSERT_TRUE(Dynamic->GetScalarParameterValue(Metallic.Name, Value));
	EXPECT_FLOAT_EQ(Value, 0.625f);
	MarkAsGarbage(Parent);
	MarkAsGarbage(Dynamic);
}

TEST_F(FMaterialSceneTests, ParentProgramChangesReevaluateDormantOverrides)
{
	FRenderSceneHarness Harness;
	auto* Base = MakeCompiledPBRMaterialForTest();
	ASSERT_NE(Base, nullptr);
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	ASSERT_TRUE(Instance->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.1, 0.3, 0.8)));
	auto Validation = Base->SetMaterialExpressions({}, {});
	ASSERT_TRUE(Validation);
	ASSERT_TRUE(FinishMaterialCompileForTest(*Base));
	EXPECT_FALSE(Instance->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.9)));
	EXPECT_TRUE(Instance->IsParameterValueOrphanByInfo({.Name = Durin::AssetForge::Builtins::MaterialParameters::BaseColorName()}));
	ASSERT_TRUE((Validation = Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions().Apply(*Base)));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Base));
	Durin::FVector3 Color;
	ASSERT_TRUE(Instance->GetVectorParameterValue("BaseColor", Color));
	EXPECT_EQ(Durin::FVector3f(Color), Durin::FVector3f(0.1f, 0.3f, 0.8f));
	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
}

TEST_F(FMaterialSceneTests, TemplateIdentitiesDoNotOverrideEditedDeclarations)
{
	FRenderSceneHarness Harness;
	auto* Base = Durin::NewObject<Durin::DMaterial>();
	auto Graph = Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions();
	for (auto& Expression : Graph.Expressions)
	{
		if (auto* Scalar = Durin::Cast<Durin::DMaterialExpressionScalarParameter>(Expression.Get());
			Scalar && Scalar->Metadata.Name == Durin::AssetForge::Builtins::MaterialParameters::RoughnessName())
		{
			Scalar->MaximumValue = 4.f;
			Scalar->DefaultValue = 2.5f;
		}
	}
	ASSERT_TRUE(Graph.Apply(*Base));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Base));
	float Roughness = 0;
	ASSERT_TRUE(Base->GetScalarParameterValue("Roughness", Roughness));
	EXPECT_FLOAT_EQ(Roughness, 2.5f);
	Durin::MarkAsGarbage(Base);
}

TEST_F(FMaterialSceneTests, ReparentingAnAncestorUpdatesTheLeaf)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	auto* Base = MakeCompiledPBRMaterialForTest();
	ASSERT_TRUE(Base);
	auto* Alternate = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Alternate->SetParentEditorOnly(Base));
	ASSERT_TRUE(Alternate->SetScalarParameterValue("Metallic", .75f));
	auto* Parent = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Parent->SetParentEditorOnly(Base));
	auto* Leaf = DMaterialInstanceDynamic::Create(Parent);
	ASSERT_TRUE(Leaf);
	float Value = 0;
	ASSERT_TRUE(Leaf->GetScalarParameterValue("Metallic", Value));
	EXPECT_NE(Value, .75f);
	ASSERT_TRUE(Parent->SetParentEditorOnly(Alternate));
	ASSERT_TRUE(Leaf->GetScalarParameterValue("Metallic", Value));
	EXPECT_EQ(Value, .75f);
	MarkAsGarbage(Leaf);
	MarkAsGarbage(Parent);
	MarkAsGarbage(Alternate);
	MarkAsGarbage(Base);
}
