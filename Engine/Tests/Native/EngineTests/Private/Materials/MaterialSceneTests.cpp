#include "Materials/MaterialExpressionEditing.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "SurfaceFunctionTestSupport.h"
#include "MaterialExpressionTestFactory.h"
#include "Materials/Material.h"
#include "Client/ViewportClient.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialShaderMap.h"
#include "Rendering/SceneInterface.h"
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
	EXPECT_FALSE(Parent->HasUnsubmittedEdits());
	EXPECT_FALSE(Leaf->HasUnsubmittedEdits());
	EXPECT_FALSE(Leaf->HasPendingCompilation());
	EXPECT_FALSE(Leaf->GetMaterialResource(Level, Low));
	ASSERT_TRUE(RequestMaterialRecompile(*Leaf));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Leaf);
	ASSERT_TRUE(Base->GetMaterialResourceStatus(Level, High).IsReady());
	ASSERT_TRUE(Testing::CompileForRendering(*Leaf, Low, Level));
	auto CheckOwners = [&](DMaterialInterface* Expected) {
		for (const auto Quality : {High, Low})
		{
			const auto* Root = Base->GetMaterialResource(Level, Quality);
			ASSERT_TRUE(Root);
			EXPECT_EQ(Parent->GetMaterialResource(Level, Quality), Root);
			const auto* Selected = Leaf->GetMaterialResource(Level, Quality);
			ASSERT_TRUE(Selected);
			EXPECT_EQ(Selected, Expected->GetMaterialResource(Level, Quality));
			EXPECT_EQ(Selected->GetMaterialInterface(), Expected);
		}
	};
	CheckOwners(Base);
	auto* Proxy = Leaf->GetRenderBinding(Level, High);
	ASSERT_TRUE(Proxy);
	auto Check = [&](EMaterialDepthWritePolicy Expected, FName Input) {
		EnqueueRenderCommand("CheckInheritedDraw", [=](FRHICommandListImmediate&) {
			const auto Draw = Proxy->GetDrawBinding(Level);
			ASSERT_TRUE(Draw);
			EXPECT_EQ(Draw->Properties.DepthWritePolicy, Expected);
			EXPECT_TRUE(Draw->Material.GetRenderingThreadShaderMap()->FindParameterInput(EMaterialParameterType::Scalar, {.Name = Input}));
			EXPECT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
		});
		FlushRenderingCommands();
	};
	Check(EMaterialDepthWritePolicy::Disabled, "Rough");
	ASSERT_TRUE(Leaf->SetPropertyOverrides(Depth));
	Check(EMaterialDepthWritePolicy::Disabled, "Rough");
	Depth.Values.DepthWritePolicy = EMaterialDepthWritePolicy::Enabled;
	ASSERT_TRUE(Leaf->SetPropertyOverrides(Depth));
	Check(EMaterialDepthWritePolicy::Enabled, "Rough");
	CheckOwners(Base);
	EXPECT_FALSE(Leaf->HasUnsubmittedEdits());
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
	auto* Binding = Leaf->GetRenderBindingForScene(*Harness.World->GetRenderScene());
	ASSERT_TRUE(Binding);
	const auto Read = [&](FMaterialRenderRepresentation& Snapshot) {
		const auto Map = Leaf->GetGameThreadShaderMap();
		ASSERT_TRUE(Map);
		FMaterialRenderRepresentation Expected;
		ASSERT_TRUE(FUniformExpressionSet::Evaluate(Map->GetUniformProgram(), Leaf->GetMaterialRenderParameters(), Expected));
		EnqueueRenderCommand("ReadInheritedUniforms", [&](FRHICommandListImmediate&) {
			ASSERT_TRUE(Binding->EvaluateUniformExpressions_RenderThread());
			Snapshot = Binding->GetUniformExpressionCache().GetRepresentation();
		});
		FlushRenderingCommands();
		EXPECT_TRUE(std::ranges::equal(Snapshot.GetUniformPayload(), Expected.GetUniformPayload()));
	};
	FMaterialRenderRepresentation Before, After;
	ASSERT_NO_FATAL_FAILURE(Read(Before));
	const FByteBuffer Retained(std::from_range, Before.GetUniformPayload());
	ASSERT_TRUE(Leaf->SetParentEditorOnly(Second));
	ASSERT_TRUE(Leaf->SetScalarParameterValue("Second", .75f));
	MarkAsGarbage(Parent);
	MarkAsGarbage(First);
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_EQ(Binding, Leaf->GetRenderBindingForScene(*Harness.World->GetRenderScene()));
	ASSERT_NO_FATAL_FAILURE(Read(After));
	EXPECT_EQ(Before.GetLayout().Identity, After.GetLayout().Identity);
	EXPECT_TRUE(std::ranges::equal(Before.GetUniformPayload(), Retained));
	EXPECT_FALSE(std::ranges::equal(After.GetUniformPayload(), Retained));
}

TEST_F(FMaterialSceneTests, FailedLowQualityFallsBackWithoutDisplacingHighAndRecoversOnReparent)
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
	auto* Quality = Graph.Add<DMaterialExpressionQualitySwitch>();
	Quality->High = {Graph.Parameter("Fine")};
	// A texture cannot feed the numeric roughness input on the Low branch.
	Quality->Low = {Graph.Parameter<DMaterialExpressionTextureParameter>("Invalid")};
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Quality};
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	auto* Leaf = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Leaf->SetParentEditorOnly(Base));
	auto* HighView = Leaf->GetRenderBinding(Level, High);
	auto* LowView = Leaf->GetRenderBinding(Level, Low);
	ASSERT_TRUE(HighView);
	ASSERT_TRUE(LowView);
	EXPECT_EQ(&HighView->Proxy, Leaf->GetRenderProxy());
	EXPECT_EQ(&LowView->Proxy, Leaf->GetRenderProxy());
	EXPECT_EQ(Leaf->GetMaterialResourceStatus(Level, Low).State, EMaterialResourceState::Unrequested);
	Leaf->CacheResourceShadersForRendering(Level, High, EMaterialShaderPrecompileMode::Background);
	EXPECT_EQ(Leaf->GetMaterialResourceStatus(Level, High).State, EMaterialResourceState::Preparing);
	FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Leaf);
	EXPECT_TRUE(Base->HasPendingCompilation());
	auto CheckView = [Level](FMaterialRenderBinding* View, FName Input) {
		EnqueueRenderCommand("CheckQualitySelection", [=](FRHICommandListImmediate&) {
			const auto Draw = View->GetMaterialWithFallback(Level);
			if (Input == FName{})
			{
				EXPECT_EQ(&Draw.Binding, FMaterialRenderProxy::GetDefaultMaterial_RenderThread(Level, View->Configuration.Quality));
				EXPECT_TRUE(Draw.Material.IsRenderingThreadShaderMapComplete());
			}
			else
				EXPECT_TRUE(Draw.Material.GetRenderingThreadShaderMap()->FindParameterInput(EMaterialParameterType::Scalar, {.Name = Input}));
			EXPECT_TRUE(Draw.Binding.EvaluateUniformExpressions_RenderThread());
		});
		FlushRenderingCommands();
	};
	CheckView(HighView, {});
	ASSERT_TRUE(Testing::CompileForRendering(*Leaf, High, Level));
	EXPECT_FALSE(Testing::CompileForRendering(*Leaf, Low, Level));
	EXPECT_EQ(Leaf->GetMaterialResourceStatus(Level, Low).State, EMaterialResourceState::Failed);
	EXPECT_FALSE(Leaf->GetMaterialResourceDiagnostics(Level, Low).empty());
	CheckView(LowView, {});
	CheckView(HighView, "Fine");

	ASSERT_TRUE(Leaf->SetParentEditorOnly(nullptr));
	EXPECT_FALSE(Leaf->GetGameThreadShaderMap(Level, High));
	EXPECT_FALSE(Leaf->GetMaterialResourceDiagnostics(Level, High).empty());
	CheckView(HighView, {});
	EXPECT_TRUE(Base->GetMaterialResourceStatus(Level, High).IsReady());

	auto* Replacement = NewObject<DMaterial>();
	Testing::FMaterialTestGraph Valid;
	auto* Branch = Valid.Add<DMaterialExpressionQualitySwitch>();
	Branch->High = {Valid.Parameter("Fine")};
	Branch->Low = {Valid.Parameter("Coarse")};
	Valid.Outputs.Get(EMaterialProperty::MP_Roughness) = {Branch};
	ASSERT_TRUE(Valid.ApplyTo(*Replacement));
	ASSERT_TRUE(Testing::CompileForRendering(*Replacement, Low, Level));
	ASSERT_TRUE(Testing::CompileForRendering(*Replacement, High, Level));
	ASSERT_TRUE(Leaf->SetParentEditorOnly(Replacement));
	EXPECT_TRUE(Leaf->GetMaterialResourceDiagnostics(Level, Low).empty());
	CheckView(HighView, "Fine");
	CheckView(LowView, "Coarse");
	CheckView(HighView, "Fine");
	MarkAsGarbage(Leaf);
	MarkAsGarbage(Replacement);
	MarkAsGarbage(Base);
}

TEST_F(FMaterialSceneTests, DefaultAndPinnedViewDemandFollowsReparentAndUnbind)
{
	using namespace Durin;
	Testing::FRenderSceneHarness Harness;
	const auto Level = FSceneInterface::GetDefaultFeatureLevel();
	constexpr auto Low = EMaterialQualityLevel::Low;
	constexpr auto High = EMaterialQualityLevel::High;
	struct FRestoreQuality
	{
		EMaterialQualityLevel Previous = GetMaterialQualityLevel();
		~FRestoreQuality() { SetMaterialQualityLevel(Previous); }
	} Restore;
	ASSERT_TRUE(SetMaterialQualityLevel(High));
	TStrongObjectPtr<DMaterial> First(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterial> Second(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialInstanceConstant> Child(NewObject<DMaterialInstanceConstant>());
	First->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	Second->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(Child->SetParentEditorOnly(First.Get()));
	FViewportClient DefaultView, PinnedView;
	FSceneViewSettings Settings;
	Settings.PostProcess.Materials.emplace_back(*Child);
	DefaultView.SetViewSettings(Settings);
	Settings.PostProcess.Materials = {FPostProcessMaterialNode(*Child, Level, Low)};
	PinnedView.SetViewSettings(Settings);
	const auto Selected = [](const FViewportClient& View) {
		return View.GetViewSettings().PostProcess.Materials.front().GetBinding_GameThread();
	};
	const auto* Pinned = Selected(PinnedView);
	ASSERT_TRUE(Pinned);
	EXPECT_NE(Selected(DefaultView), Pinned);
	EXPECT_FALSE(First->GetMaterialResource(Level, Low));
	ASSERT_TRUE(SetMaterialQualityLevel(Low));
	EXPECT_EQ(Selected(DefaultView), Pinned);
	ASSERT_TRUE(SetMaterialQualityLevel(High));
	EXPECT_NE(Selected(DefaultView), Pinned);
	EXPECT_EQ(Selected(PinnedView), Pinned);
	ASSERT_TRUE(Child->SetParentEditorOnly(Second.Get()));
	EXPECT_EQ(Selected(PinnedView), Pinned);
	NotifyMaterialShaderReload(EMaterialShaderReloadScope::All);
	FAssetCompilingManager::Get().ProcessAsyncTasks();
	FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_TRUE(Second->GetMaterialResourceStatus(Level, Low).IsReady());
	EXPECT_TRUE(Second->GetMaterialResourceStatus(Level, High).IsReady());
	Second->SetEditCompileMode(EMaterialEditCompileMode::Immediate);
	FMaterialPropertyOverrides Local;
	Local.bOverrideTwoSided = true;
	Local.Values.bTwoSided = !Second->GetStaticProperties().bTwoSided;
	ASSERT_TRUE(Child->SetPropertyOverrides(Local));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Child);
	EXPECT_TRUE(Child->GetMaterialResourceStatus(Level, Low).IsReady());
	ASSERT_TRUE(Child->SetPropertyOverrides({}));
	Second->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	PinnedView.SetViewSettings({});
	auto Properties = Second->GetStaticProperties();
	Properties.bTwoSided = !Properties.bTwoSided;
	ASSERT_TRUE(Second->SetStaticProperties(Properties));
	ASSERT_TRUE(RequestMaterialRecompile(*Second));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Second);
	EXPECT_FALSE(Second->GetGameThreadShaderMap(Level, Low));
	EXPECT_TRUE(Second->GetMaterialResourceStatus(Level, High).IsReady());
	EXPECT_EQ(Selected(DefaultView), Child->GetRenderBinding(Level, High));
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
		auto* Binding = Owner.GetRenderBindingForScene(Scene);
		ASSERT_TRUE(Binding);
		EnqueueRenderCommand("ReadFunctionUniforms", [&](FRHICommandListImmediate&) {
			ASSERT_TRUE(Binding->EvaluateUniformExpressions_RenderThread());
			Snapshot = Binding->GetUniformExpressionCache().GetRepresentation();
		});
		FlushRenderingCommands();
	};
	FMaterialRenderRepresentation Before, Shadow, After, Inherited;
	ASSERT_NO_FATAL_FAILURE(Read(*First, Before));
	ASSERT_NO_FATAL_FAILURE(Read(*Leaf, Shadow));
	const FByteBuffer Retained(std::from_range, Before.GetUniformPayload());
	auto* Weight = Cast<DMaterialExpressionScalarParameter>(Function->GetExpressionCollection().Expressions.front().Get());
	ASSERT_TRUE(Weight);
	ASSERT_TRUE(Weight->SetParameterValue("Weight", FMaterialParameterMetadata(FMaterialParameterValue::MakeScalar(.5f)),
		EMaterialExpressionSetParameterValueFlags::SendPostEditChangeProperty));
	ASSERT_NO_FATAL_FAILURE(Read(*First, After));
	EXPECT_FALSE(std::ranges::equal(After.GetUniformPayload(), Retained));
	EXPECT_TRUE(std::ranges::equal(Before.GetUniformPayload(), Retained));
	ASSERT_NO_FATAL_FAILURE(Read(*Leaf, Inherited));
	EXPECT_TRUE(std::ranges::equal(Inherited.GetUniformPayload(), Shadow.GetUniformPayload()));
	ASSERT_TRUE(Parent->ClearParameterValueByInfo(EMaterialParameterType::Scalar, {.Name = "Weight"}));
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
	ASSERT_TRUE(Root->CompileEdits());
	ASSERT_TRUE(Root->HasPendingCompilation());
	auto* Weight = Cast<DMaterialExpressionScalarParameter>(Function->GetExpressionCollection().Expressions.front().Get());
	ASSERT_TRUE(Weight);
	Weight->Metadata.Name = "NewWeight";
	FMaterialExpressionEditing::Publish(*Function);
	FAssetCompilingManager::Get().FinishCompilationForObject(*Root);
	EXPECT_FALSE(Root->GetGameThreadShaderMap());
	EXPECT_TRUE(Root->HasUnsubmittedEdits());
	ASSERT_TRUE(Root->CompileEdits());
	FAssetCompilingManager::Get().FinishCompilationForObject(*Root);
	const auto Map = Root->GetGameThreadShaderMap();
	ASSERT_TRUE(Map);
	EXPECT_TRUE(Map->FindParameterInput(EMaterialParameterType::Scalar, {.Name = "NewWeight"}));
	EXPECT_FALSE(Map->FindParameterInput(EMaterialParameterType::Scalar, {.Name = "Weight"}));
}
