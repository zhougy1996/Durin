#include "AssetSceneVulkanTest.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "Asset/PackageReload.h"
#include "Asset/AssetCompilingManager.h"
#include "DObject/PackagePersistence.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "MaterialRenderingTestFixture.h"
#include "MaterialResourceTestSupport.h"
#include "MaterialProgramTestFixture.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialShaderMap.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "PropertyEditor/PropertyEditSession.h"
#include "Texture/Texture2D.h"

using FMaterialSceneVulkanTests = Durin::Testing::FAssetSceneVulkanTest;

TEST_F(FMaterialSceneVulkanTests, DynamicInstancesFollowAcceptedParentGenerationAndProxyUpdates)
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
	auto* Mesh = DStaticMesh::CreateDebugTriangle();
	auto* Component = Harness.CreateStaticMeshComponent("DynamicGenerationComponent");
	Component->SetStaticMesh(Mesh);
	Component->SetMaterial(Dynamic);
	Component->RegisterComponent();
	const auto Proxy = Dynamic->GetRenderProxy(Harness.Scene->GetFeatureLevel());
	const auto Initial = Testing::CaptureMaterialShaderMap(Proxy);
	ASSERT_TRUE(Initial);
	ASSERT_TRUE(Dynamic->SetScalarParameterValue(MaterialParameters::RoughnessName(), 0.37f));
	Base->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FMaterialPropertyOverrides Overrides;
	Overrides.bOverrideBlendMode = true;
	Overrides.Values.BlendMode = EMaterialBlendMode::Masked;
	ASSERT_TRUE(Asset->SetPropertyOverrides(Overrides));
	EXPECT_FALSE(Dynamic->GetGameThreadShaderMap());
	EXPECT_FALSE(Testing::CaptureMaterialShaderMap(Proxy));
	ASSERT_TRUE(RequestMaterialRecompile(*Asset));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Asset));
	const auto Accepted = Testing::CaptureMaterialShaderMap(Proxy);
	ASSERT_TRUE(Accepted);
	EXPECT_EQ(Accepted, Asset->GetGameThreadShaderMap());
	EXPECT_NE(Accepted, Initial);
	EXPECT_EQ(Dynamic->GetStaticProperties().BlendMode, EMaterialBlendMode::Masked);
	float Roughness = 0;
	ASSERT_TRUE(Dynamic->GetScalarParameterValue("Roughness", Roughness));
	EXPECT_FLOAT_EQ(Roughness, 0.37f);
	EXPECT_EQ(Dynamic->GetMaterialResource(), Asset->GetMaterialResource());
	// A broken asset chain invalidates the dynamic child rather than retaining stale code.
	ASSERT_TRUE(Asset->SetParentEditorOnly(nullptr));
	EXPECT_FALSE(Dynamic->GetGameThreadShaderMap());
	EXPECT_FALSE(Testing::CaptureMaterialShaderMap(Proxy));
	EXPECT_FALSE(Dynamic->SetScalarParameterValue(MaterialParameters::RoughnessName(), 0.5f));
	Component->UnregisterComponent();
	MarkAsGarbage(Component);
	MarkAsGarbage(Mesh);
	MarkAsGarbage(Dynamic);
	MarkAsGarbage(Asset);
	MarkAsGarbage(Base);
}

TEST_F(FMaterialSceneVulkanTests, InstanceStaticOverridesNeverReuseIncompatibleParentCode)
{
	FRenderSceneHarness Harness;
	auto* Base = MakeCompiledPBRMaterialForTest();
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_NE(Base, nullptr);
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	const auto ParentProgram = Base->GetGameThreadShaderMap();
	ASSERT_NE(ParentProgram, nullptr);
	const auto Proxy = Instance->GetRenderProxy();

	auto PipelineOnly = Base->GetStaticProperties();
	PipelineOnly.DepthWritePolicy = Durin::EMaterialDepthWritePolicy::Disabled;
	ASSERT_TRUE(Instance->SetPropertyOverrides({true, true, true, true, true, PipelineOnly}));
	EXPECT_EQ(Instance->GetGameThreadShaderMap(), ParentProgram);
	EXPECT_EQ(Durin::Testing::CaptureMaterialShaderMap(Proxy), ParentProgram);

	auto Incompatible = PipelineOnly;
	Incompatible.BlendMode = Durin::EMaterialBlendMode::Masked;
	ASSERT_TRUE(Instance->SetPropertyOverrides({true, true, true, true, true, Incompatible}));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Instance));
	ASSERT_TRUE(Instance->GetGameThreadShaderMap());
	EXPECT_NE(Instance->GetGameThreadShaderMap()->ShaderMapId, ParentProgram->ShaderMapId);
	EXPECT_EQ(Durin::Testing::CaptureMaterialShaderMap(Proxy), Instance->GetGameThreadShaderMap());

	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
}

TEST_F(FMaterialSceneVulkanTests, SceneCommandsPreserveLatestTransformAndReleaseAllProxies)
{
	FRenderSceneHarness Harness;
	Durin::DStaticMesh* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	Durin::DStaticMeshComponent* Component = Harness.CreateStaticMeshComponent("SceneCommandComponent");
	Component->SetStaticMesh(Mesh);
	Component->RegisterComponent();
	Component->SetWorldLocation(Durin::FVector3(4.0, 5.0, 6.0));
	Durin::EnqueueRenderCommand("CheckPublishedTransform", [Scene = Harness.Scene](Durin::FRHICommandListImmediate&) {
		Scene->UpdateAllPrimitiveSceneInfos();
		const auto& Primitives = Scene->GetPrimitiveSceneInfos();
		ASSERT_EQ(Primitives.size(), 1u);
		const auto& Transform = Primitives.front()->GetProxy().GetLocalToWorld();
		EXPECT_NEAR(Transform[3][0], 4.0, 1.e-6);
		EXPECT_NEAR(Transform[3][1], 5.0, 1.e-6);
		EXPECT_NEAR(Transform[3][2], 6.0, 1.e-6);
	});

	Component->UnregisterComponent();
	Durin::EnqueueRenderCommand("CheckSceneReleased", [Scene = Harness.Scene](Durin::FRHICommandListImmediate&) {
		Scene->UpdateAllPrimitiveSceneInfos();
		EXPECT_TRUE(Scene->GetPrimitiveSceneInfos().empty());
	});
	WaitForRenderingThread();
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(Mesh);

}

TEST_F(FMaterialSceneVulkanTests, StaticPropertyChangesUpdateStaticPropertiesWithoutRecreatingProxy)
{
	FRenderSceneHarness Harness;
	auto* Material = MakeCompiledPBRMaterialForTest();
	auto* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	auto* Component = Harness.CreateStaticMeshComponent("StaticIdentityComponent");
	Component->SetStaticMesh(Mesh);
	Component->SetMaterial(Material);
	Component->RegisterComponent();

	const FMaterialSlotsSnapshot Initial = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(Initial.MaterialProxies.size(), 1u);

	Durin::FMaterialStaticProperties Properties;
	Properties.BlendMode = Durin::EMaterialBlendMode::Masked;
	Properties.ShadingModel = Durin::EMaterialShadingModel::Unlit;
	Properties.bTwoSided = true;
	Properties.DepthWritePolicy = Durin::EMaterialDepthWritePolicy::Disabled;
	Properties.OpacityMaskThreshold = 0.6f;
	ASSERT_TRUE(Material->SetStaticProperties(Properties));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Material));

	const FMaterialSlotsSnapshot Updated = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(Updated.MaterialProxies.size(), 1u);
	EXPECT_EQ(Updated.Proxy, Initial.Proxy);

	EXPECT_EQ(Updated.MaterialProxies, Initial.MaterialProxies);
	const auto Proxy = Material->GetRenderProxy(Harness.Scene->GetFeatureLevel());
	ASSERT_EQ(Updated.MaterialProxies.front(), Proxy);
	Durin::EnqueueRenderCommand("CheckPublishedBlendMode", [Proxy](Durin::FRHICommandListImmediate&) {
		const auto* Selected = Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel());
		ASSERT_TRUE(Selected);
		EXPECT_EQ(Selected->GetBlendMode(), Durin::EMaterialBlendMode::Masked);
	});
	WaitForRenderingThread();

	Component->UnregisterComponent();
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(Mesh);
	Durin::MarkAsGarbage(Material);
}

TEST_F(FMaterialSceneVulkanTests, StaticMeshProxyUsesSharedEngineDefaultForUnassignedSlots)
{
	Durin::Testing::FScopedMountRegistryFixture DefaultMounts;
	ASSERT_TRUE(Durin::FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	FRenderSceneHarness Harness;
	Durin::DStaticMesh* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	AddDebugMaterialSlot(Mesh, "Second");
	Durin::DStaticMeshComponent* Component = Harness.CreateStaticMeshComponent("FallbackMeshComponent");
	Component->SetStaticMesh(Mesh);
	Component->RegisterComponent();

	const FMaterialSlotsSnapshot Snapshot = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(Snapshot.MaterialProxies.size(), 2u);
	ASSERT_TRUE(Snapshot.MaterialProxies[0]);
	EXPECT_EQ(Snapshot.MaterialProxies[0], Snapshot.MaterialProxies[1]);

	Component->UnregisterComponent();
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(Mesh);
}

TEST_F(FMaterialSceneVulkanTests, StaticMeshProxyPreservesSharedAndOverriddenSlotsAcrossUpdates)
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
	AddDebugMaterialSlot(Mesh, "Fallback");
	Mesh->SetMaterialSlotDefaultMaterial(1, Shared);
	Mesh->SetMaterialSlotDefaultMaterial(2, Shared);
	auto* Component = Harness.CreateStaticMeshComponent("SharedSlotComponent");
	Component->SetStaticMesh(Mesh);
	ASSERT_TRUE(Component->SetMaterial(1, Override));
	Component->RegisterComponent();

	const FMaterialSlotsSnapshot Initial = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(Initial.MaterialProxies.size(), 4u);
	const auto Level = Harness.Scene->GetFeatureLevel();
	EXPECT_EQ(Initial.MaterialProxies[0], Shared->GetRenderProxy(Level));
	EXPECT_EQ(Initial.MaterialProxies[1], Override->GetRenderProxy(Level));
	EXPECT_EQ(Initial.MaterialProxies[2], Initial.MaterialProxies[0]);
	ASSERT_TRUE(Initial.MaterialProxies[3]);
	EXPECT_EQ(Component->GetMaterial(2), Shared);

	ASSERT_TRUE(Shared->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.4, 0.5, 0.6)));
	const FMaterialSlotsSnapshot Updated = CaptureMaterialSlots(Harness.Scene);
	EXPECT_EQ(Updated.Proxy, Initial.Proxy);

	EXPECT_EQ(Updated.MaterialProxies, Initial.MaterialProxies);

	auto* SmallerMesh = Durin::DStaticMesh::CreateDebugTriangle();
	Component->SetStaticMesh(SmallerMesh);
	const FMaterialSlotsSnapshot Dormant = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(Dormant.MaterialProxies.size(), 1u);
	EXPECT_EQ(Dormant.MaterialProxies[0], Initial.MaterialProxies[3]);
	EXPECT_EQ(Component->GetMaterialOverride(1), Override);
	Component->SetStaticMesh(Mesh);
	const FMaterialSlotsSnapshot Reactivated = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(Reactivated.MaterialProxies.size(), 4u);
	EXPECT_EQ(Reactivated.MaterialProxies[1], Override->GetRenderProxy(Level));

	Component->UnregisterComponent();
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(SmallerMesh);
	Durin::MarkAsGarbage(Mesh);
	Durin::MarkAsGarbage(Override);
	Durin::MarkAsGarbage(Shared);
}

TEST_F(FMaterialSceneVulkanTests, PackageReloadRefreshesAllSlotsRegardlessOfLastOverride)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("ReloadMaterialSlots");
	Durin::Testing::FScopedMountRegistryFixture DefaultMounts;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	const auto Defaults = FMountPaths::GetRegisteredMountPoints();
	std::vector<FMountPoint> Mounts(Defaults.begin(), Defaults.end());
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
	const auto OtherId = Unrelated->GetPrimitiveComponentId();
	const auto Unchanged = CaptureMaterialSlots(Harness.Scene, OtherId);
	ASSERT_TRUE(Unchanged.Proxy);
	const auto Before = CaptureMaterialSlots(Harness.Scene, Component->GetPrimitiveComponentId());
	ASSERT_EQ(Before.MaterialProxies.size(), 3u);
	EXPECT_EQ(Before.MaterialProxies[0], Before.MaterialProxies[1]);

	FPackageReloadRequest Request{.Packages = {Shared->GetPackage()}};
	ASSERT_TRUE(ReloadPackages(Request).Wait().Succeeded());
	auto* Reloaded = Component->GetMaterial(0);
	ASSERT_NE(Reloaded, nullptr);
	EXPECT_EQ(Component->GetMaterial(1), Reloaded);
	const auto Expected = Reloaded->GetRenderProxy(Harness.Scene->GetFeatureLevel(), Harness.Scene->GetMaterialQuality());
	const auto After = CaptureMaterialSlots(Harness.Scene, Component->GetPrimitiveComponentId());
	ASSERT_EQ(After.MaterialProxies.size(), 3u);
	EXPECT_EQ(CaptureMaterialSlots(Harness.Scene, OtherId).Proxy, Unchanged.Proxy);
	EXPECT_NE(Expected, Before.MaterialProxies[0]);
	EXPECT_EQ(After.MaterialProxies[0], Expected);
	EXPECT_EQ(After.MaterialProxies[1], Expected);
	EXPECT_EQ(After.MaterialProxies[2], Before.MaterialProxies[2]);
	Unrelated->UnregisterComponent();
	MarkAsGarbage(Unrelated);
	Component->UnregisterComponent();
	MarkAsGarbage(Component);
	MarkAsGarbage(Mesh);
	MarkAsGarbage(Other);
}

TEST_F(FMaterialSceneVulkanTests, SlotEditsCoalesceAndUnregisterCancelsPendingRecreation)
{
	FRenderSceneHarness Harness;
	auto* First = MakeCompiledPBRMaterialForTest();
	auto* Second = MakeCompiledPBRMaterialForTest();
	auto* Replacement = MakeCompiledPBRMaterialForTest();
	auto* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	AddDebugMaterialSlot(Mesh, "Second");
	auto* Component = Harness.CreateStaticMeshComponent("RapidSlotComponent");
	Component->SetStaticMesh(Mesh);
	ASSERT_TRUE(Component->SetMaterial(0, First));
	ASSERT_TRUE(Component->SetMaterial(1, Second));
	EXPECT_EQ(Component->GetNumMaterials(), 2u);
	EXPECT_EQ(Component->GetMaterial(), First);
	EXPECT_EQ(Component->GetMaterial(1), Second);
	Component->RegisterComponent();
	const FMaterialSlotsSnapshot Initial = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(Initial.MaterialProxies.size(), 2u);
	const auto Level = Harness.Scene->GetFeatureLevel();
	const auto Quality = Harness.Scene->GetMaterialQuality();
	EXPECT_EQ(Initial.MaterialProxies[0], First->GetRenderProxy(Level, Quality));
	EXPECT_EQ(Initial.MaterialProxies[1], Second->GetRenderProxy(Level, Quality));

	ASSERT_TRUE(Component->SetMaterial(0, Second));
	ASSERT_TRUE(Component->SetMaterial(0, Replacement));
	const FMaterialSlotsSnapshot Rebound = CaptureMaterialSlots(Harness.Scene);

	ASSERT_EQ(Rebound.MaterialProxies.size(), 2u);
	EXPECT_EQ(Rebound.MaterialProxies[1], Initial.MaterialProxies[1]);
	EXPECT_EQ(Rebound.MaterialProxies[0], Replacement->GetRenderProxy(Level, Quality));

	// Unregister before publication. No queued recreation may resurrect this proxy.
	Component->SetMaterial(0, First);
	Component->SetMaterial(1, Replacement);
	Component->UnregisterComponent();
	EXPECT_FALSE(CaptureMaterialSlots(Harness.Scene).Proxy);
	Component->SetMaterial(0, Replacement);
	Component->SetMaterial(1, First);
	Component->RegisterComponent();
	Component->SetMaterial(1, Second);
	const FMaterialSlotsSnapshot Ordered = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(Ordered.MaterialProxies.size(), 2u);
	EXPECT_EQ(Ordered.MaterialProxies[0], Replacement->GetRenderProxy(Harness.Scene->GetFeatureLevel()));
	EXPECT_EQ(Ordered.MaterialProxies[1], Second->GetRenderProxy(Harness.Scene->GetFeatureLevel()));

	Component->UnregisterComponent();
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(Mesh);
	Durin::MarkAsGarbage(Replacement);
	Durin::MarkAsGarbage(Second);
	Durin::MarkAsGarbage(First);
}

TEST_F(FMaterialSceneVulkanTests, ReflectedPositionalMaterialOverrideUsesSharedTransactions)
{
	FRenderSceneHarness Harness;
	Durin::DMaterial* First = MakeExpandedMaterial("FirstDetailsMaterial");
	Durin::DMaterial* Second = MakeExpandedMaterial("SecondDetailsMaterial");
	Durin::DStaticMesh* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	Durin::DStaticMeshComponent* Component = Harness.CreateStaticMeshComponent("DetailsMeshComponent");
	Component->SetStaticMesh(Mesh);
	Component->SetMaterial(First);
	Component->RegisterComponent();
	const auto CheckSlot = [&](Durin::DMaterial* Expected) {
		EXPECT_EQ(Component->GetMaterial(0), Expected);
		const auto Slots = CaptureMaterialSlots(Harness.Scene);
		ASSERT_EQ(Slots.MaterialProxies.size(), 1u);
		EXPECT_EQ(Slots.MaterialProxies.front(), Expected->GetRenderProxy(Harness.Scene->GetFeatureLevel()));
	};
	CheckSlot(First);

	Durin::FProperty* OverridesProperty = Component->GetClass()->FindPropertyByName("OverrideMaterials");
	ASSERT_NE(OverridesProperty, nullptr);
	Durin::FPropertyValueSnapshot Original;
	Durin::FPropertyValueSnapshot Proposed;
	ASSERT_TRUE(Durin::CapturePropertyValue(OverridesProperty, Component, 0, Original));
	ASSERT_TRUE(Component->SetMaterial(0, Second));
	ASSERT_TRUE(Durin::CapturePropertyValue(OverridesProperty, Component, 0, Proposed));
	ASSERT_TRUE(Durin::RestorePropertyValue(OverridesProperty, Component, 0, Original));
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	Durin::PropertyEditor::FPropertyEditSession EditSession;
	ASSERT_TRUE(EditSession.Begin(Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Component, OverridesProperty)), true));
	EXPECT_TRUE(EditSession.Update(Proposed));
	EXPECT_TRUE(EditSession.Commit());
	CheckSlot(Second);
	ASSERT_TRUE(Transactions->Undo());
	CheckSlot(First);
	ASSERT_TRUE(Transactions->Redo());
	CheckSlot(Second);
	Transactions->Reset();

	Component->UnregisterComponent();
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(Mesh);
	Durin::MarkAsGarbage(Second);
	Durin::MarkAsGarbage(First);
}
