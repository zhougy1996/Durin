#include "Materials/MaterialExpressionEditing.h"
#include "Materials/MaterialShared.h"
#include "Materials/MaterialUniformInputs.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "SurfaceFunctionTestSupport.h"
#include "MaterialExpressionTestFactory.h"
#include "Materials/Material.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialShaderMap.h"
#include "PSOPrecacheMaterial.h"
#include "Rendering/SceneInterface.h"
#include "Scene.h"
#include "Tasks/Task.h"
#include "RenderingThread.h"
#include "../../../MaterialTestGraph.h"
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

TEST_F(FMaterialSceneTests, DepthOverridesSurvivePermutationChangesAndReturnToInheritance)
{
	using namespace Durin;
	Testing::FScopedMountRegistryFixture Mounts;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry());
	Testing::FRenderSceneHarness Harness;
	auto* Base = NewObject<DMaterial>();
	Testing::FMaterialTestGraph Graph;
	auto* Toggle = Graph.Add<DMaterialExpressionStaticBool>();
	Toggle->DeclarationId = FGuid::NewGuid();
	Toggle->Name = "UseDetail";
	auto* Switch = Graph.Add<DMaterialExpressionStaticSwitch>();
	Switch->Condition = {Toggle};
	Switch->FalseValue.Connection = {Graph.Parameter("Rough")};
	Switch->TrueValue.Connection = {Graph.Parameter("Detail")};
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Switch};
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	auto* Parent = NewObject<DMaterialInstanceConstant>();
	auto* Leaf = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Parent->SetParentEditorOnly(Base));
	ASSERT_TRUE(Leaf->SetParentEditorOnly(Parent));
	FMaterialPropertyOverrides Depth;
	Depth.bOverrideDepthWritePolicy = true;
	Depth.Values.DepthWritePolicy = EMaterialDepthWritePolicy::Disabled;
	ASSERT_TRUE(Parent->SetPropertyOverrides(Depth));
	ASSERT_TRUE(Leaf->SetScalarParameterValue("Rough", .75f));
	const auto Level = Harness.World->GetRenderScene()->GetFeatureLevel();
	constexpr auto High = EMaterialQualityLevel::High;
	constexpr auto Low = EMaterialQualityLevel::Low;
	EXPECT_EQ(Leaf->HasPendingCompilation(), Base->HasPendingCompilation());
	EXPECT_FALSE(Leaf->GetMaterialResource(Level, Low));
	ASSERT_TRUE(RequestMaterialRecompile(*Leaf));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Leaf);
	auto CheckOwners = [&](DMaterialInterface* Expected) {
		for (const auto Quality : {High, Low})
		{
			const auto* Root = Base->GetMaterialResource(Level, Quality);
			ASSERT_TRUE(Root);
			EXPECT_EQ(Parent->GetMaterialResource(Level, Quality), Root);
			const auto* Selected = Leaf->GetMaterialResource(Level, Quality);
			ASSERT_TRUE(Selected);
			EXPECT_EQ(Selected, Expected->GetMaterialResource(Level, Quality));
		}
	};
	auto* Proxy = Leaf->GetRenderProxy();
	ASSERT_TRUE(Proxy);
	auto Check = [&](EMaterialDepthWritePolicy Expected, FName Input) {
		EnqueueRenderCommand("CheckInheritedDraw", [=](FRHICommandListImmediate&) {
			const auto Draw = Proxy->GetDrawBinding(Level);
			ASSERT_TRUE(Draw);
			EXPECT_EQ(Draw->Properties.DepthWritePolicy, Expected);
			EXPECT_TRUE(Draw->Material.GetRenderingThreadShaderMap()->FindParameterInput(EMaterialParameterType::Scalar, {.Name = Input}));
			EXPECT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread(Level));
		});
		FlushRenderingCommands();
	};
	Check(EMaterialDepthWritePolicy::Disabled, "Rough");
	ASSERT_TRUE(Testing::CompileForRendering(*Leaf, Low, Level));
	CheckOwners(Base);
	// Inactive delivery must leave the evaluated High binding intact without another draw.
	EnqueueRenderCommand("CheckActiveUniformsAfterInactiveCompile", [=](FRHICommandListImmediate&) {
		const auto* Material = Proxy->GetMaterialNoFallback(Level);
		ASSERT_TRUE(Material);
		EXPECT_EQ(Material->Configuration.Quality, High);
		EXPECT_FALSE(Proxy->GetUniformExpressionCache(Level).GetRepresentation().GetUniformPayload().empty());
	});
	FlushRenderingCommands();
	ASSERT_TRUE(Leaf->SetPropertyOverrides(Depth));
	Check(EMaterialDepthWritePolicy::Disabled, "Rough");
	Depth.Values.DepthWritePolicy = EMaterialDepthWritePolicy::Enabled;
	ASSERT_TRUE(Leaf->SetPropertyOverrides(Depth));
	Check(EMaterialDepthWritePolicy::Enabled, "Rough");
	CheckOwners(Base);
	EXPECT_FALSE(Leaf->HasPendingCompilation());
	ASSERT_TRUE(Leaf->SetPropertyOverrides({}));
	ASSERT_TRUE(Leaf->SetStaticBoolOverrideByInfo({.Name = "UseDetail"}, true));
	ASSERT_TRUE(Testing::CompileForRendering(*Leaf, High, Level));
	ASSERT_TRUE(Testing::CompileForRendering(*Leaf, Low, Level));
	CheckOwners(Leaf);
	Check(EMaterialDepthWritePolicy::Disabled, "Detail");
	ASSERT_TRUE(Leaf->ClearStaticBoolOverrideByInfo({.Name = "UseDetail"}));
	Check(EMaterialDepthWritePolicy::Disabled, "Rough");
	CheckOwners(Base);
	FMaterialPropertyOverrides Local;
	Local.bOverrideTwoSided = true;
	Local.Values.bTwoSided = true;
	ASSERT_TRUE(Leaf->SetPropertyOverrides(Local));
	ASSERT_TRUE(RequestMaterialRecompile(*Leaf));
	ASSERT_TRUE(Leaf->HasPendingCompilation());
	EXPECT_FALSE(FMaterialPSOPrecacheParams::FromMaterial(*Leaf, Level));
	EnqueueRenderCommand("CheckPendingPermutation", [=](FRHICommandListImmediate&) {
		const auto Draw = Proxy->GetMaterialWithFallback(Level);
		EXPECT_EQ(&Draw.Proxy, FMaterialRenderProxy::GetDefaultMaterial_RenderThread());
	});
	FlushRenderingCommands();
	ASSERT_TRUE(Leaf->SetParentAndPropertyOverrides(Base, {}));
	FAssetCompilingManager::Get().FinishAllCompilation();
	CheckOwners(Base);
	Check(EMaterialDepthWritePolicy::Automatic, "Rough");
	float Value;
	ASSERT_TRUE(Leaf->GetScalarParameterValue("Rough", Value));
	EXPECT_FLOAT_EQ(Value, .75f);
	MarkAsGarbage(Leaf);
	MarkAsGarbage(Parent);
	MarkAsGarbage(Base);
}

TEST_F(FMaterialSceneTests, MaskedInstanceFollowsThresholdEditsOnOpaqueParent)
{
	using namespace Durin;
	Testing::FRenderSceneHarness Harness;
	const auto Level = Harness.World->GetRenderScene()->GetFeatureLevel();
	auto* Base = NewObject<DMaterial>();
	auto* Child = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Child->SetParentEditorOnly(Base));
	FMaterialPropertyOverrides Overrides;
	Overrides.bOverrideBlendMode = true;
	Overrides.Values.BlendMode = EMaterialBlendMode::Masked;
	Overrides.bOverrideTwoSided = true;
	ASSERT_TRUE(Child->SetPropertyOverrides(Overrides));
	ASSERT_TRUE(Testing::CompileForRendering(*Child, GetMaterialQualityLevel(), Level));
	ASSERT_TRUE(Child->GetRenderProxy());
	auto Properties = Base->GetStaticProperties();
	ASSERT_EQ(Properties.BlendMode, EMaterialBlendMode::Opaque);
	// A local override masks a parent edit. An inherited threshold still changes the program.
	const auto Original = Child->GetGameThreadShaderMap(Level);
	ASSERT_TRUE(Original);
	Properties.bTwoSided = true;
	ASSERT_TRUE(Base->SetStaticProperties(Properties));
	Child->CacheResourceShadersForRendering(Level, EMaterialShaderPrecompileMode::Background);
	EXPECT_EQ(Child->GetGameThreadShaderMap(Level), Original);
	EXPECT_FALSE(Child->HasPendingCompilation());
	const auto OriginalThreshold = Properties.OpacityMaskThreshold;
	Properties.OpacityMaskThreshold = 0.73f;
	ASSERT_TRUE(Base->SetStaticProperties(Properties));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Child);
	EnqueueRenderCommand("CheckInheritedThreshold", [Level, Proxy = Child->GetRenderProxy()](FRHICommandListImmediate&) {
		const auto Draw = Proxy->GetDrawBinding(Level);
		ASSERT_TRUE(Draw);
		EXPECT_FLOAT_EQ(Draw->Properties.OpacityMaskThreshold, 0.73f);
	});
	FlushRenderingCommands();
	Properties.OpacityMaskThreshold = OriginalThreshold;
	ASSERT_TRUE(Base->SetStaticProperties(Properties));
	EXPECT_EQ(Child->GetGameThreadShaderMap(Level), Original);
	EXPECT_FALSE(Child->HasPendingCompilation());
	MarkAsGarbage(Child);
	MarkAsGarbage(Base);
}

TEST_F(FMaterialSceneTests, ReparentResolvesTheNewProgramAndPreservesRetainedUniforms)
{
	using namespace Durin;
	Testing::FRenderSceneHarness Harness;
	auto* First = NewObject<DMaterial>();
	auto* Second = NewObject<DMaterial>();
	auto* Parent = NewObject<DMaterialInstanceConstant>();
	TStrongObjectPtr<DMaterialInstanceConstant> Leaf(NewObject<DMaterialInstanceConstant>());
	const auto Level = Harness.World->GetRenderScene()->GetFeatureLevel();
	const auto Compile = [Level](DMaterial& Base, FName Name) {
		Testing::FMaterialTestGraph Graph;
		Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Graph.Parameter(Name)};
		ASSERT_TRUE(Graph.ApplyTo(Base));
		ASSERT_TRUE(Testing::CompileForRendering(Base, EMaterialQualityLevel::High, Level));
	};
	ASSERT_NO_FATAL_FAILURE(Compile(*First, "First"));
	ASSERT_NO_FATAL_FAILURE(Compile(*Second, "Second"));
	ASSERT_TRUE(Parent->SetParentEditorOnly(First));
	ASSERT_TRUE(Leaf->SetParentEditorOnly(Parent));
	ASSERT_TRUE(Parent->SetScalarParameterValue("First", .25f));
	const auto Read = [&](FMaterialRenderRepresentation& Snapshot, FName Name, float Value) {
		auto* Binding = Leaf->GetRenderProxy();
		ASSERT_TRUE(Binding);
		const auto Map = Leaf->GetGameThreadShaderMap();
		ASSERT_TRUE(Map);
		FMaterialRenderRepresentation Expected;
		const auto Input = Map->FindParameterInput(EMaterialParameterType::Scalar, {.Name = Name});
		ASSERT_TRUE(Input);
		FMaterialUniformInputs Inputs(Map->GetUniformProgram());
		ASSERT_TRUE(Inputs.SetParameter(*Input, FMaterialParameterValue::MakeScalar(Value)));
		ASSERT_TRUE(FUniformExpressionSet::Evaluate(Map->GetUniformProgram(), Inputs, Expected));
		EnqueueRenderCommand("ReadInheritedUniforms", [&](FRHICommandListImmediate&) {
			ASSERT_TRUE(Binding->EvaluateUniformExpressions_RenderThread(Level));
			Snapshot = Binding->GetUniformExpressionCache(Level).GetRepresentation();
		});
		FlushRenderingCommands();
		EXPECT_TRUE(std::ranges::equal(Snapshot.GetUniformPayload(), Expected.GetUniformPayload()));
	};
	FMaterialRenderRepresentation Before, After;
	ASSERT_NO_FATAL_FAILURE(Read(Before, "First", .25f));
	const FByteBuffer Retained(std::from_range, Before.GetUniformPayload());
	ASSERT_TRUE(Parent->ClearParameterValueByInfo(EMaterialParameterType::Scalar, {.Name = "First"}));
	ASSERT_TRUE(First->SetScalarParameterValue("First", .5f));
	First->CommitParameterEdits();
	ASSERT_NO_FATAL_FAILURE(Read(After, "First", .5f));
	auto* Default = Cast<DMaterialExpressionScalarParameter>(First->GetExpressionCollection().Expressions.front().Get());
	ASSERT_TRUE(Default);
	ASSERT_TRUE(Default->SetParameterValue("First", FMaterialParameterMetadata{.Value = FMaterialParameterValue::MakeScalar(.625f)},
		EMaterialExpressionSetParameterValueFlags::SendPostEditChangeProperty));
	ASSERT_NO_FATAL_FAILURE(Read(After, "First", .625f));
	ASSERT_TRUE(Leaf->SetParentEditorOnly(Second));
	ASSERT_TRUE(Leaf->SetScalarParameterValue("Second", .75f));
	MarkAsGarbage(Parent);
	MarkAsGarbage(First);
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_NO_FATAL_FAILURE(Read(After, "Second", .75f));
	EXPECT_EQ(Before.GetLayout().Identity, After.GetLayout().Identity);
	EXPECT_TRUE(std::ranges::equal(Before.GetUniformPayload(), Retained));
	EXPECT_FALSE(std::ranges::equal(After.GetUniformPayload(), Retained));
}

TEST_F(FMaterialSceneTests, QualitySwitchPreparesMissingMapsAndFailedDrawsDoNotRetry)
{
	using namespace Durin;
	Testing::FScopedMountRegistryFixture Mounts;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry());
	Testing::FRenderSceneHarness Harness;
	const auto Level = Harness.World->GetRenderScene()->GetFeatureLevel();
	constexpr auto High = EMaterialQualityLevel::High;
	constexpr auto Low = EMaterialQualityLevel::Low;
	auto* Base = NewObject<DMaterial>();
	Testing::FMaterialTestGraph Graph;
	auto* Switch = Graph.Add<DMaterialExpressionQualitySwitch>();
	Switch->High = {Graph.Parameter("Fine")};
	// A texture cannot feed the numeric roughness input on the Low branch.
	Switch->Low = {Graph.Parameter<DMaterialExpressionTextureParameter>("Invalid")};
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Switch};
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	auto* Leaf = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Leaf->SetParentEditorOnly(Base));
	struct FRestoreQuality
	{
		EMaterialQualityLevel Previous = GetMaterialQualityLevel();
		~FRestoreQuality() { SetMaterialQualityLevel(Previous); }
	} Restore;
	ASSERT_TRUE(SetMaterialQualityLevel(High));
	EXPECT_EQ(Leaf->GetMaterialResource(Level, High), Base->GetMaterialResource(Level, High));
	Leaf->CacheResourceShadersForRendering(Level, High, EMaterialShaderPrecompileMode::Background);
	FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Leaf);
	EXPECT_TRUE(Base->HasPendingCompilation());
	auto CheckView = [Level, Leaf](EMaterialQualityLevel Quality, FName Input) {
		ASSERT_TRUE(SetMaterialQualityLevel(Quality));
		auto* Proxy = Leaf->GetRenderProxy();
		ASSERT_TRUE(Proxy);
		EnqueueRenderCommand("CheckQualitySelection", [=](FRHICommandListImmediate&) {
			const auto Draw = Proxy->GetMaterialWithFallback(Level);
			EXPECT_EQ(Draw.Material.Configuration.Quality, Quality);
			if (Input == FName{})
			{
				EXPECT_EQ(&Draw.Proxy, FMaterialRenderProxy::GetDefaultMaterial_RenderThread());
			}
			else
				EXPECT_TRUE(Draw.Material.GetRenderingThreadShaderMap()->FindParameterInput(EMaterialParameterType::Scalar, {.Name = Input}));
			EXPECT_TRUE(Draw.Proxy.EvaluateUniformExpressions_RenderThread(Level));
		});
		FlushRenderingCommands();
	};
	CheckView(High, {});
	// Detach the last consumer and request the same input again before draining old jobs.
	FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Base);
	ASSERT_FALSE(Base->HasPendingCompilation());
	Leaf->CacheResourceShadersForRendering(Level, High, EMaterialShaderPrecompileMode::Background);
	ASSERT_TRUE(Base->HasPendingCompilation());
	FAssetCompilingManager::Get().FinishCompilationForObject(*Leaf);
	ASSERT_TRUE(Base->GetGameThreadShaderMap(Level, High));
	CheckView(High, "Fine");
	ASSERT_FALSE(Leaf->GetMaterialResource(Level, Low));
	CheckView(Low, {});
	FAssetCompilingManager::Get().FinishCompilationForObject(*Leaf);
	EXPECT_FALSE(Leaf->GetGameThreadShaderMap(Level, Low));
	EXPECT_FALSE(Leaf->GetMaterialResourceDiagnostics(Level, Low).empty());
	CheckView(Low, {});
	EXPECT_FALSE(Base->HasPendingCompilation());
	CheckView(High, "Fine");

	ASSERT_TRUE(Leaf->SetParentEditorOnly(nullptr));
	EXPECT_FALSE(Leaf->GetGameThreadShaderMap(Level, High));
	EXPECT_FALSE(Leaf->GetMaterialResourceDiagnostics(Level, High).empty());
	CheckView(High, {});
	EXPECT_TRUE(Base->GetGameThreadShaderMap(Level, High));

	auto* Replacement = NewObject<DMaterial>();
	Testing::FMaterialTestGraph Valid;
	auto* Branch = Valid.Add<DMaterialExpressionQualitySwitch>();
	Branch->High = {Valid.Parameter("Fine")};
	Branch->Low = {Valid.Parameter("Coarse")};
	Valid.Outputs.Get(EMaterialProperty::MP_Roughness) = {Branch};
	ASSERT_TRUE(Valid.ApplyTo(*Replacement));
	ASSERT_TRUE(Testing::CompileForRendering(*Replacement, High, Level));
	ASSERT_TRUE(Leaf->SetParentEditorOnly(Replacement));
	EXPECT_TRUE(Leaf->GetMaterialResourceDiagnostics(Level, Low).empty());
	CheckView(High, "Fine");
	ASSERT_TRUE(SetMaterialQualityLevel(Low));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Leaf);
	CheckView(Low, "Coarse");
	CheckView(High, "Fine");
	MarkAsGarbage(Leaf);
	MarkAsGarbage(Replacement);
	MarkAsGarbage(Base);
}

TEST_F(FMaterialSceneTests, InheritedDrawsSeeFirstPreparationWithoutAnotherProxyRequest)
{
	using namespace Durin;
	Testing::FScopedMountRegistryFixture Mounts;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry());
	Testing::FRenderSceneHarness Harness;
	const auto Level = Harness.World->GetRenderScene()->GetFeatureLevel();
	auto* Base = NewObject<DMaterial>();
	auto* Child = DMaterialInstanceDynamic::Create(Base);
	ASSERT_TRUE(Child);
	auto* Proxy = Child->GetRenderProxy();
	ASSERT_TRUE(Proxy);
	EXPECT_FALSE(Base->GetMaterialResource(Level));
	EnqueueRenderCommand("CheckUnpreparedMaterial", [=](FRHICommandListImmediate&) {
		EXPECT_FALSE(Proxy->GetMaterialNoFallback(Level));
		EXPECT_EQ(&Proxy->GetMaterialWithFallback(Level).Proxy, FMaterialRenderProxy::GetDefaultMaterial_RenderThread());
	});
	Base->CacheResourceShadersForRendering(Level, EMaterialShaderPrecompileMode::Synchronous);
	const auto* Resource = Base->GetMaterialResource(Level);
	EnqueueRenderCommand("CheckPreparedMaterial", [=](FRHICommandListImmediate&) {
		ASSERT_TRUE(Resource);
		EXPECT_EQ(Proxy->GetMaterialNoFallback(Level), Resource);
		EXPECT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread(Level));
	});
	FlushRenderingCommands();
	MarkAsGarbage(Child);
	MarkAsGarbage(Base);
}

TEST_F(FMaterialSceneTests, SharedShaderAndDepthChangesInvalidateOcclusionHistory)
{
	using namespace Durin;
	Testing::FRenderSceneHarness Harness;
	auto* Scene = static_cast<FScene*>(Harness.World->GetRenderScene());
	auto* Base = NewObject<DMaterial>();
	Testing::FMaterialTestGraph Graph;
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Graph.Parameter("Roughness")};
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	auto* Child = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Child->SetParentEditorOnly(Base));
	auto* Mesh = Testing::CreateDebugTriangle();
	auto* First = Harness.CreateStaticMeshComponent("First");
	auto* Second = Harness.CreateStaticMeshComponent("Second");
	First->SetStaticMesh(Mesh);
	Second->SetStaticMesh(Mesh);
	ASSERT_TRUE(First->SetMaterial(Base));
	ASSERT_TRUE(Second->SetMaterial(Child));
	Harness.World->SendAllEndOfFrameUpdates();
	ASSERT_TRUE(First->HasSceneProxy() && Second->HasSceneProxy());

	uint64 Revision = 0;
	EnqueueRenderCommand("CaptureMaterialUsers", [&](FRHICommandListImmediate&) {
		Scene->Update();
		Revision = Scene->GetOcclusionRevision_RenderThread();
	});
	FlushRenderingCommands();
	const auto CheckUsers = [&] {
		Harness.World->SendAllEndOfFrameUpdates();
		EnqueueRenderCommand("CheckMaterialUsers", [&](FRHICommandListImmediate&) {
			Scene->Update();
			EXPECT_EQ(Scene->GetPrimitiveSceneInfos().size(), 2u);
			EXPECT_GT(Scene->GetOcclusionRevision_RenderThread(), Revision);
			Revision = Scene->GetOcclusionRevision_RenderThread();
		});
		FlushRenderingCommands();
	};
	ASSERT_TRUE(Testing::CompileForRendering(*Base, GetMaterialQualityLevel(), Scene->GetFeatureLevel()));
	CheckUsers();
	auto Properties = Base->GetStaticProperties();
	Properties.DepthWritePolicy = EMaterialDepthWritePolicy::Disabled;
	ASSERT_TRUE(Base->SetStaticProperties(Properties));
	CheckUsers();
	First->UnregisterComponent();
	Second->UnregisterComponent();
	MarkAsGarbage(Mesh);
	MarkAsGarbage(Child);
	MarkAsGarbage(Base);
}

TEST_F(FMaterialSceneTests, EmptyReplacementPSOSetResumesWithheldProxy)
{
	using namespace Durin;
	Testing::FRenderSceneHarness Harness;
	auto* Material = NewObject<DMaterial>();
	auto* Mesh = Testing::CreateDebugTriangle();
	auto* Component = Harness.CreateStaticMeshComponent("Waiting");
	Component->SetStaticMesh(Mesh);
	ASSERT_TRUE(Component->SetMaterial(Material));
	Harness.World->SendAllEndOfFrameUpdates();
	Component->DestroyRenderState();
	Tasks::FTaskEvent Gate("OldMaterialPSO");
	const std::array<Tasks::FTask, 1> Pending{Gate};
	Component->GetPSOPrecacheComponentData().SetRequests({}, Pending, Component);
	EXPECT_TRUE(Component->IsPSOPrecaching());
	auto Properties = Material->GetStaticProperties();
	Properties.DepthWritePolicy = EMaterialDepthWritePolicy::Disabled;
	EXPECT_TRUE(Material->SetStaticProperties(Properties));
	Harness.World->SendAllEndOfFrameUpdates();
	EXPECT_FALSE(Component->IsPSOPrecaching());
	EXPECT_TRUE(Component->HasSceneProxy());
	Gate.Trigger();
	Component->UnregisterComponent();
	MarkAsGarbage(Mesh);
	MarkAsGarbage(Material);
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

TEST_F(FMaterialSceneTests, SharedFunctionDefaultUpdatesInheritedUniformsAndPreservesSnapshots)
{
	using namespace Durin;
	Testing::FRenderSceneHarness Harness;
	auto& Scene = *Harness.World->GetRenderScene();
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	ASSERT_TRUE(Testing::SetSurfaceWeight(*Function, FGuid::NewGuid(), .125f));
	auto Call = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
	ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Call.Get()};
	const auto Prepare = [&](DMaterial& Root) {
		ASSERT_TRUE(Root.SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Call.Get()}, Outputs));
		ASSERT_TRUE(Testing::CompileForRendering(Root, EMaterialQualityLevel::High, Scene.GetFeatureLevel()));
	};
	TStrongObjectPtr<DMaterial> First(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterial> Second(NewObject<DMaterial>());
	ASSERT_NO_FATAL_FAILURE(Prepare(*First));
	ASSERT_NO_FATAL_FAILURE(Prepare(*Second));
	auto* Parent = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Parent->SetParentEditorOnly(First.Get()));
	ASSERT_TRUE(Parent->SetScalarParameterValue("Weight", .75f));
	TStrongObjectPtr<DMaterialInstanceDynamic> Leaf(DMaterialInstanceDynamic::Create(Parent));
	TStrongObjectPtr<DMaterialInstanceDynamic> Other(DMaterialInstanceDynamic::Create(Second.Get()));
	ASSERT_TRUE(Leaf && Other);
	ASSERT_TRUE(Other->SetScalarParameterValue("Weight", .875f));
	const auto Read = [&](DMaterialInterface& Owner, FMaterialRenderRepresentation& Snapshot) {
		const auto Level = Scene.GetFeatureLevel();
		auto* Binding = Owner.GetRenderProxy();
		ASSERT_TRUE(Binding);
		EnqueueRenderCommand("ReadFunctionUniforms", [&](FRHICommandListImmediate&) {
			ASSERT_TRUE(Binding->EvaluateUniformExpressions_RenderThread(Level));
			Snapshot = Binding->GetUniformExpressionCache(Level).GetRepresentation();
		});
		FlushRenderingCommands();
	};
	FMaterialRenderRepresentation Before, Shadow, After, Inherited;
	ASSERT_NO_FATAL_FAILURE(Read(*First, Before));
	ASSERT_NO_FATAL_FAILURE(Read(*Leaf, Shadow));
	const FByteBuffer Retained(std::from_range, Before.GetUniformPayload());
	auto* Weight = Cast<DMaterialExpressionScalarParameter>(Function->GetExpressionCollection().Expressions.front().Get());
	ASSERT_TRUE(Weight);
	ASSERT_TRUE(Weight->SetParameterValue("Weight", FMaterialParameterMetadata{.Value = FMaterialParameterValue::MakeScalar(.5f)},
		EMaterialExpressionSetParameterValueFlags::SendPostEditChangeProperty));
	DObject* Callers[]{First.Get(), Second.Get()};
	FAssetCompilingManager::Get().FinishCompilationForObjects(Callers);
	ASSERT_NO_FATAL_FAILURE(Read(*First, After));
	EXPECT_FALSE(std::ranges::equal(After.GetUniformPayload(), Retained));
	EXPECT_TRUE(std::ranges::equal(Before.GetUniformPayload(), Retained));
	ASSERT_NO_FATAL_FAILURE(Read(*Leaf, Inherited));
	EXPECT_TRUE(std::ranges::equal(Inherited.GetUniformPayload(), Shadow.GetUniformPayload()));
	// A committed parent edit preserves the leaf override.
	ASSERT_TRUE(Leaf->SetScalarParameterValue("Weight", .875f));
	FMaterialRenderRepresentation Local;
	ASSERT_NO_FATAL_FAILURE(Read(*Leaf, Local));
	ASSERT_TRUE(Parent->SetScalarParameterValue("Weight", .625f));
	Parent->CommitParameterEdits();
	ASSERT_NO_FATAL_FAILURE(Read(*Leaf, Inherited));
	EXPECT_TRUE(std::ranges::equal(Inherited.GetUniformPayload(), Local.GetUniformPayload()));
	ASSERT_TRUE(Leaf->ClearParameterValueByInfo(EMaterialParameterType::Scalar, {.Name = "Weight"}));
	ASSERT_NO_FATAL_FAILURE(Read(*Leaf, Inherited));
	FMaterialRenderRepresentation UpdatedParent;
	ASSERT_NO_FATAL_FAILURE(Read(*Parent, UpdatedParent));
	EXPECT_TRUE(std::ranges::equal(Inherited.GetUniformPayload(), UpdatedParent.GetUniformPayload()));
	ASSERT_TRUE(Parent->ClearParameterValueByInfo(EMaterialParameterType::Scalar, {.Name = "Weight"}));
	Parent->CommitParameterEdits();
	ASSERT_NO_FATAL_FAILURE(Read(*Leaf, Inherited));
	EXPECT_TRUE(std::ranges::equal(Inherited.GetUniformPayload(), After.GetUniformPayload()));
	// First draw on the independent caller happens after both the edit and the sibling clear.
	ASSERT_NO_FATAL_FAILURE(Read(*Other, Inherited));
	EXPECT_FALSE(std::ranges::equal(Inherited.GetUniformPayload(), After.GetUniformPayload()));
	float OtherValue = 0;
	ASSERT_TRUE(Other->GetScalarParameterValue("Weight", OtherValue));
	EXPECT_FLOAT_EQ(OtherValue, .875f);
	ASSERT_TRUE(Other->ClearParameterValueByInfo(EMaterialParameterType::Scalar, {.Name = "Weight"}));
	ASSERT_NO_FATAL_FAILURE(Read(*Other, Inherited));
	EXPECT_TRUE(std::ranges::equal(Inherited.GetUniformPayload(), After.GetUniformPayload()));
}

TEST_F(FMaterialSceneTests, FunctionRenameRetiresPendingCompilationBeforePublishingTheNewInput)
{
	using namespace Durin;
	Testing::FRenderSceneHarness Harness;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	ASSERT_TRUE(Testing::SetSurfaceWeight(*Function, FGuid::NewGuid(), .25f));
	TStrongObjectPtr<DMaterial> Root(NewObject<DMaterial>());
	Testing::FMaterialTestGraph Graph;
	auto* Call = Graph.Add<DMaterialExpressionFunctionCall>();
	ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Call};
	ASSERT_TRUE(Graph.ApplyTo(*Root));
	ASSERT_TRUE(Root->HasPendingCompilation());
	auto* Weight = Cast<DMaterialExpressionScalarParameter>(Function->GetExpressionCollection().Expressions.front().Get());
	ASSERT_TRUE(Weight);
	Weight->Metadata.Name = "NewWeight";
	FMaterialExpressionEditing::Publish(*Function);
	FAssetCompilingManager::Get().FinishCompilationForObject(*Root);
	const auto Map = Root->GetGameThreadShaderMap();
	ASSERT_TRUE(Map);
	EXPECT_TRUE(Map->FindParameterInput(EMaterialParameterType::Scalar, {.Name = "NewWeight"}));
	EXPECT_FALSE(Map->FindParameterInput(EMaterialParameterType::Scalar, {.Name = "Weight"}));
}
