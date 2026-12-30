#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "AssetRegistry/Scan.h"
#include "Asset/AssetRetention.h"
#include "Misc/MountPathTestSupport.h"
#include "DObject/Package.h"
#include "StaticMesh/StaticMeshResources.h"
#include "StaticMesh/StaticMesh.h"
#include "PreviewSceneHarness.h"
#include "Actors/PostProcessVolume.h"
#include "Client/SceneViewport.h"
#include "DObject/Property.h"
#include "Engine/World.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Rendering/SceneInterface.h"
#include "PostProcessFadeTestSupport.h"
#include "AssetSceneTest.h"
#include <gtest/gtest.h>
#include "RenderingThread.h"
#include "Asset/AssetCompilingManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionScene.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "Toolkits/MonaAssetEditorToolkit.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MViewport.h"
#include "Client/ViewportClient.h"
#include "SceneView.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Widgets/MaterialPreview.h"
#include "Widgets/MaterialControls.h"
#include "MaterialAssetDefinitions.h"
#include "Materials/MaterialFunction.h"
#include "Editor/EditorEngineTestSupport.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditor.h"
#include "PostProcessSettings.h"
#include "SceneViewStateReference.h"
#include "Components/CameraComponent.h"
#include "DObject/ObjectKey.h"
#include "Engine/Actor.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/StaticMeshComponent.h"

using FMaterialSceneTests = Durin::Testing::FAssetSceneTest;

namespace
{
	auto PreparePreviewMeshes() -> void
	{
		using namespace Durin;
		for (const auto Text : {"/Engine/Models/Sphere.Sphere", "/Engine/Models/Box.Box"})
		{
			FSoftObjectPath Path;
			ASSERT_TRUE(FSoftObjectPath::TryCreate(Text, Path));
			FRetainedAsset Asset;
			std::string Error;
			ASSERT_TRUE(FAssetRetentionService::Acquire(Path, Asset, Error)) << Error;
			auto* Mesh = Cast<DStaticMesh>(Asset.Get());
			ASSERT_NE(Mesh, nullptr);
			FAssetCompilingManager::Get().FinishCompilationForObject(*Mesh);
			ASSERT_FALSE(Mesh->IsCompiling());
			ASSERT_NE(Mesh->GetRenderData(), nullptr);
			EXPECT_FALSE(Mesh->GetRenderData()->LODResources.empty());
		}
	}
}

TEST_F(FMaterialSceneTests, ClosingRetainedToolkitReleasesMaterialAndFunctionPreviewsBeforeDestruction)
{
	Durin::Testing::FScopedMountRegistryFixture MountRegistry;
	Durin::Testing::FPreviewSceneHarness Harness;
	ASSERT_TRUE(Durin::FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	auto* Material = Durin::NewObject<Durin::DMaterial>(Durin::GetTransientPackage(), "RetainedMaterial");
	Durin::TStrongObjectPtr<Durin::DEditorEngine> Editor(Durin::NewObject<Durin::DEditorEngine>());
	Durin::FEditorEngineTestAccess::StartEditor(*Editor);
	auto* AssetEditorSubsystem = Editor->GetEditorSubsystem<Durin::DAssetEditorSubsystem>();
	ASSERT_NE(AssetEditorSubsystem, nullptr);
	auto* Instance = AssetEditorSubsystem->OpenAssetEditor(Durin::MaterialEditor::Z_Construct_DClass_DMaterialAssetEditor(), {
		.OpenArgs = {.AssetEditors = AssetEditorSubsystem}, .Assets = {Material}});
	ASSERT_NE(Instance, nullptr);
	const auto Toolkit = Instance->GetToolkit();
	ASSERT_NE(Toolkit, nullptr);
	auto Native = std::dynamic_pointer_cast<Durin::FMonaAssetEditorToolkit>(Toolkit);
	ASSERT_TRUE(Native);
	Durin::FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({1280, 720}, 1));
	ASSERT_TRUE(Root.SetContent(Native->GetWorkspaceContent()));
	Native->Tick(0.f);
	Root.Update();
	ASSERT_EQ(Harness.GetPreviewWorlds().size(), 1u);

	auto* Function = Durin::NewObject<Durin::DMaterialFunction>(Material->GetPackage(), "RetainedFunction");
	auto* FunctionInstance = AssetEditorSubsystem->OpenAssetEditor(
		Durin::MaterialEditor::Z_Construct_DClass_DMaterialFunctionAssetEditor(), {
			.OpenArgs = {.AssetEditors = AssetEditorSubsystem}, .Assets = {Function}});
	ASSERT_NE(FunctionInstance, nullptr);
	const auto FunctionToolkit = FunctionInstance->GetToolkit();
	const auto Worlds = Harness.GetPreviewWorlds();
	ASSERT_EQ(Worlds.size(), 2u);
	const Durin::FObjectKey First(Worlds[0]), Second(Worlds[1]);
	Editor->PreExit();
	EXPECT_TRUE(FunctionToolkit->IsClosed());
	EXPECT_TRUE(Toolkit->IsClosed());
	EXPECT_TRUE(Toolkit->CloseWindow(Durin::EAssetEditorCloseReason::AssetEditorHostClosed));
	// Exercise renderer scene-count assertions before collecting the editor or World.
	// Both the toolkit and reflected editor still have strong references here.
	Durin::FlushRenderingCommands();
	Harness.ShutdownRenderer();
	Durin::MarkObjectHierarchyAsGarbage(Editor.Get());
	Editor.Reset();
	Durin::FlushRenderingCommands();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_FALSE(First.ResolveObjectPtr());
	EXPECT_FALSE(Second.ResolveObjectPtr());
	EXPECT_EQ(Durin::FAssetRetentionService::NumRetained(), 0u);
}

TEST_F(FMaterialSceneTests, MaterialPreviewDocumentsShareAssetsAcrossGarbageCollectionAndTeardown)
{
	Durin::Testing::FPreviewSceneHarness Harness;
	Durin::Testing::FScopedMountRegistryFixture MountRegistry;
	Durin::FMountPaths::InitDefaultMountPoints();
	ASSERT_TRUE(Durin::RefreshAssetRegistry());

	{
		Durin::MaterialEditor::FMaterialPreview FirstPreview("First");
		Durin::MaterialEditor::FMaterialPreview SecondPreview("Second");
		ASSERT_EQ(Durin::FAssetRetentionService::NumRetained(), 2u);
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		const auto Worlds = Harness.GetPreviewWorlds();
		ASSERT_EQ(Worlds.size(), 2u);
		for (auto* World : Worlds)
		{
			EXPECT_TRUE(std::ranges::any_of(World->GetActors(), [](const auto& Actor) {
				return Actor && Actor->template FindComponentByClass<Durin::DDirectionalLightComponent>();
			}));
		}

		ASSERT_NO_FATAL_FAILURE(PreparePreviewMeshes());
	}

	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::FAssetRetentionService::NumRetained(), 0u);
}

TEST_F(FMaterialSceneTests, MaterialViewportRoutesCameraInputAndFramesWithoutChangingTheMesh)
{
	using namespace Durin;
	Testing::FScopedMountRegistryFixture MountRegistry;
	FMountPaths::InitDefaultMountPoints();
	ASSERT_TRUE(RefreshAssetRegistry());
	Durin::Testing::FPreviewSceneHarness Harness;
	MaterialEditor::FMaterialPreview Preview("Orbit");
	ASSERT_NO_FATAL_FAILURE(PreparePreviewMeshes());
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({640, 480}, 1));
	ASSERT_TRUE(Root.SetContent(Preview.CreateWidget()));
	Preview.SetMaterial(DMaterial::GetDefaultMaterial());
	Root.Update();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {200, 300}}));
	auto Widget = std::dynamic_pointer_cast<MViewport>(Root.GetCapture());
	ASSERT_TRUE(Widget);
	auto Viewport = std::dynamic_pointer_cast<FSceneViewport>(Widget->GetDisplaySource());
	ASSERT_TRUE(Viewport);
	auto Eye = [&] {
		FSceneViewInitOptions View;
		EXPECT_TRUE(Viewport->GetViewportClient()->CalcSceneViewInitOptions(640, 360, View));
		return View.ViewLocation;
	};
	const auto Initial = Eye();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {260, 330}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {260, 330}}));
	const auto Orbited = Eye();
	EXPECT_NE(Initial, Orbited);
	EXPECT_NEAR(Math::Length(Initial), Math::Length(Orbited), 1.e-5);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::MiddleDown, {200, 300}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {230, 310}}));
	Root.LoseCapture();
	EXPECT_NE(Orbited, Eye());
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::F}));
	EXPECT_EQ(Initial, Eye());
	for (const auto Delta : {100.f, -100.f})
	{
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Wheel, .Position = {200, 300}, .WheelDelta = Delta}));
		EXPECT_NEAR(Math::Length(Eye()) / Math::Length(Initial), Delta > 0 ? .4 : 4., 1.e-5);
	}
	Preview.SetVisible(false);
	FSceneViewInitOptions Hidden;
	EXPECT_FALSE(Viewport->GetViewportClient()->CalcSceneViewInitOptions(640, 360, Hidden));
}

TEST_F(FMaterialSceneTests, DomainAndShadingChangesUpdatePreviewMeshMaterials)
{
	using namespace Durin;
	Testing::FScopedMountRegistryFixture MountRegistry;
	FMountPaths::InitDefaultMountPoints();
	ASSERT_TRUE(RefreshAssetRegistry());
	Durin::Testing::FPreviewSceneHarness Harness;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FMaterialConfiguration Configuration;
	Configuration.Properties.ShadingModel = EMaterialShadingModel::Unlit;
	MaterialEditor::FMaterialPreview Preview("DomainSwitch");
	ASSERT_NO_FATAL_FAILURE(PreparePreviewMeshes());

	const auto ExpectBindings = [&](DMaterialInterface* Surface, DMaterialInterface* Bed = nullptr) {
		ASSERT_TRUE(Material->SetMaterialConfiguration(Configuration));
		Preview.SetMaterial(Material.Get());
		FlushRenderingCommands();
		const auto Worlds = Harness.GetPreviewWorlds();
		ASSERT_EQ(Worlds.size(), 1u);
		std::vector<DStaticMeshComponent*> Meshes;
		for (const auto& Actor : Worlds.front()->GetActors())
		{
			for (auto* Component : Actor->FindComponentsByClass<DStaticMeshComponent>())
			{
				if (!Component->GetStaticMesh()) continue;
				ASSERT_GT(Component->GetNumMaterials(), 0u);
				Meshes.push_back(Component);
			}
		}
		ASSERT_EQ(Meshes.size(), Bed ? 2u : 1u);
		if (Bed)
		{
			// Identify the water surface by its position above the bed.
			auto Height = [](const auto* Mesh) { return Mesh->GetWorldLocation().z; };
			std::ranges::sort(Meshes, std::greater{}, Height);
			EXPECT_GT(Height(Meshes.front()), Height(Meshes.back()));
			EXPECT_EQ(Meshes.back()->GetMaterial(0), Bed);
		}
		EXPECT_EQ(Meshes.front()->GetMaterial(0), Surface);
	};

	ExpectBindings(Material.Get());
	Configuration.Domain = EMaterialDomain::PostProcess;
	ExpectBindings(DMaterial::GetDefaultMaterial());
	Configuration.Domain = EMaterialDomain::Surface;
	ExpectBindings(Material.Get());
	Configuration.Properties.ShadingModel = EMaterialShadingModel::SingleLayerWater;
	ExpectBindings(Material.Get(), DMaterial::GetDefaultMaterial());
	Configuration.Properties.ShadingModel = EMaterialShadingModel::Unlit;
	ExpectBindings(Material.Get());
}

TEST_F(FMaterialSceneTests, MonaParameterDragsPreviewCompiledValuesWithoutEditingEitherParent)
{
	using namespace Durin;
	using namespace Durin::MaterialEditor;
	Durin::Testing::FPreviewSceneHarness Harness;
	TStrongObjectPtr<DMaterial> Base(NewObject<DMaterial>());
	ASSERT_NO_FATAL_FAILURE(Tests::BuildFadeMaterial(Base.Get()));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Base);
	ASSERT_TRUE(Base->GetGameThreadShaderMap());
	TStrongObjectPtr<DMaterialInstanceConstant> Asset(NewObject<DMaterialInstanceConstant>());
	ASSERT_TRUE(Asset->SetParentEditorOnly(Base.Get()));
	for (DMaterialInterface* Parent : std::array<DMaterialInterface*, 2>{Base.Get(), Asset.Get()})
	{
		for (FName Name : {FName("Amount"), FName("Tint")})
		{
			const auto* Definition = Parent->FindParameterDefinition(Name == FName("Tint") ? EMaterialParameterType::Vector4 : EMaterialParameterType::Scalar, Name);
			ASSERT_TRUE(Definition);
			const auto Info = Definition->GetParameterInfo();
			const auto Original = Definition->Value;
			const auto Revision = Parent->GetMaterialContentRevision();
			auto Preview = std::make_shared<FMaterialParameterPreview>(Parent);
			auto Panel = MNew<MVerticalBox>({});
			std::vector<FMaterialParameterValue> Writes;
			Controls::Parameter(*Panel, *Definition, Original, [&](auto Value) {
				Writes.push_back(Value);
				return true;
			}, [](auto Message) { ADD_FAILURE() << Message; }, Preview);
			FMonaWidgetRoot Root;
			ASSERT_TRUE(Root.SetSurface({640, 180}, 1));
			ASSERT_TRUE(Root.SetContent(Panel));
			Root.Update();
			auto Drag = [&] {
				ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {40, 12}}));
				ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {80, 12}}));
				Root.Update();
			};
			ASSERT_NO_FATAL_FAILURE(Drag());
			auto* Dynamic = Preview->Resolve(Parent);
			ASSERT_TRUE(Dynamic && Dynamic->IsDynamicInstance());
			EXPECT_EQ(Dynamic->GetParent(), Parent);
			DMaterialInterface* Other = Parent == Base.Get() ? static_cast<DMaterialInterface*>(Asset.Get()) : Base.Get();
			EXPECT_EQ(Preview->Resolve(Other), Other);
			FMaterialParameterMetadata Result;
			ASSERT_TRUE(Dynamic->ResolveParameterValueByInfo(Definition->GetType(), Info, Result));
			EXPECT_NE(Result.Value, Original);
			ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {120, 12}}));
			EXPECT_EQ(Preview->Resolve(Parent), Dynamic);
			const auto First = Result.Value;
			ASSERT_TRUE(Dynamic->ResolveParameterValueByInfo(Definition->GetType(), Info, Result));
			EXPECT_NE(Result.Value, First);
			EXPECT_TRUE(Writes.empty());
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape}));
			EXPECT_EQ(Preview->Resolve(Parent), Parent);
			EXPECT_TRUE(Writes.empty());
			ASSERT_NO_FATAL_FAILURE(Drag());
			ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {80, 12}}));
			ASSERT_EQ(Writes.size(), 1u);
			if (Definition->GetType() == EMaterialParameterType::Vector4)
			{
				// Runtime vector records store floats. The editor keeps the authored double.
				EXPECT_EQ(First.GetVector4(), FVector4(double(.1f), 0, 0, 0));
				EXPECT_EQ(Writes.front().GetVector4(), FVector4(.1, 0, 0, 0));
			}
			else
			{
				EXPECT_EQ(First.GetScalar(), .1f);
				EXPECT_EQ(Writes.front(), First);
			}
			EXPECT_EQ(Preview->Resolve(Parent), Parent);
			EXPECT_EQ(Parent->GetMaterialContentRevision(), Revision);
			ASSERT_TRUE(Parent->ResolveParameterValueByInfo(Definition->GetType(), Info, Result));
			EXPECT_EQ(Result.Value, Original);
		}
	}
}

TEST_F(FMaterialSceneTests, PostProcessFadeSourcesPreserveCameraOrder)
{
	using namespace Durin;
	Durin::Testing::FPreviewSceneHarness Harness;
	TStrongObjectPtr<DMaterial> Base(NewObject<DMaterial>());
	ASSERT_NO_FATAL_FAILURE(Tests::BuildFadeMaterial(Base.Get()));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Base);
	for (const auto& Diagnostic : Base->GetMaterialResourceDiagnostics()) ADD_FAILURE() << Diagnostic.Message;
	ASSERT_TRUE(Base->GetGameThreadShaderMap());
	TStrongObjectPtr<DMaterialInstanceDynamic> First(DMaterialInstanceDynamic::Create(Base.Get()));
	TStrongObjectPtr<DMaterialInstanceDynamic> Second(DMaterialInstanceDynamic::Create(Base.Get()));
	ASSERT_TRUE(First && Second);
	const auto Result = First->SetScalarParameterValue("Amount", 1.f);
	ASSERT_TRUE(Result) << Result.error();
	ASSERT_TRUE(Second->SetScalarParameterValue("Amount", 1.f));
	ASSERT_TRUE(First->SetVectorParameterValue("Tint", FVector4(1, 0, 0, 0)));
	ASSERT_TRUE(Second->SetVectorParameterValue("Tint", FVector4(0, 1, 0, 0)));

	FPostProcessSettings Camera;
	Camera.AddBlendable(First.Get(), .25f);
	Camera.AddBlendable(Second.Get(), .5f);
	FSceneViewInitOptions Options;
	Options.CameraPostProcessSettings = &Camera;
	FSceneView View(std::move(Options));
	View.ResolvePostProcessMaterials_GameThread();
	const auto& Nodes = View.GetPostProcessMaterials();
	ASSERT_EQ(Nodes.size(), 2u);
	EXPECT_EQ(Nodes[0].Material, First->GetRenderBinding(FSceneInterface::GetDefaultFeatureLevel()));
	EXPECT_EQ(Nodes[1].Material, Second->GetRenderBinding(FSceneInterface::GetDefaultFeatureLevel()));

	FSceneViewStateReference Main, Other;
	Main.Allocate(Harness.RendererModule);
	Other.Allocate(Harness.RendererModule);
	ASSERT_TRUE(Main.GetReference() && Other.GetReference());
	FSceneViewInitOptions Persistent;
	Persistent.CameraPostProcessSettings = &Camera;
	Persistent.State = Main.GetReference();
	const auto Check = [&](float AmountValue, FVector3 TintValue) {
		FSceneView Current(Persistent);
		const auto& Materials = Current.Settings.PostProcess.Materials;
		ASSERT_EQ(Materials.size(), 1u);
		auto* Mixed = Cast<DMaterialInstanceDynamic>(Materials.front().GetMaterial_GameThread());
		ASSERT_TRUE(Mixed && Mixed != First.Get() && Mixed != Second.Get());
		EXPECT_EQ(Mixed->GetParent(), Base.Get());
		float Scalar;
		FVector3 Color;
		ASSERT_TRUE(Mixed->GetScalarParameterValue("Amount", Scalar));
		ASSERT_TRUE(Mixed->GetVectorParameterValue("Tint", Color));
		EXPECT_FLOAT_EQ(Scalar, AmountValue);
		EXPECT_EQ(Color, TintValue);
		EnqueueRenderCommand("CheckBlendedPreshader", [Proxy = Mixed->GetRenderBinding(FSceneInterface::GetDefaultFeatureLevel())](FRHICommandListImmediate&) {
			ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
		});
		FlushRenderingCommands();
	};
	Check(.625f, {.125, .5, 0.});
	const auto MainView = FSceneView(Persistent);
	const auto* MainProxy = MainView.Settings.PostProcess.Materials.front().GetBinding_GameThread();
	Persistent.State = Other.GetReference();
	std::ranges::reverse(Camera.WeightedBlendables);
	Check(.625f, {.25, .375, 0.});
	EXPECT_NE(FSceneView(Persistent).Settings.PostProcess.Materials.front().GetBinding_GameThread(), MainProxy);
	// Apply the camera last. Its dynamic child inherits Amount from a constant instance.
	TStrongObjectPtr<DMaterialInstanceConstant> Parent(NewObject<DMaterialInstanceConstant>());
	ASSERT_TRUE(Parent->SetParentEditorOnly(Base.Get()));
	ASSERT_TRUE(Parent->SetScalarParameterValue("Amount", 1.f));
	TStrongObjectPtr<DMaterialInstanceDynamic> Blue(DMaterialInstanceDynamic::Create(Parent.Get()));
	ASSERT_TRUE(Blue && Blue->SetVectorParameterValue("Tint", FVector3(0, 0, 1)));
	TStrongObjectPtr<DWorld> World(NewObject<DWorld>());
	ASSERT_TRUE(World->InitWorld());
	auto* RedVolume = World->SpawnActor<APostProcessVolume>();
	auto* GreenVolume = World->SpawnActor<APostProcessVolume>();
	ASSERT_TRUE(RedVolume && GreenVolume);
	RedVolume->SetPriority(-1.f);
	RedVolume->AddOrUpdateBlendable(First.Get(), .25f);
	GreenVolume->AddOrUpdateBlendable(Second.Get(), .5f);
	FPostProcessSettings Overlay;
	Overlay.AddBlendable(Blue.Get(), .5f);
	Persistent.PostProcessWorld = World.Get();
	Persistent.CameraPostProcessSettings = &Overlay;
	Check(.8125f, {.0625, .25, .5});
	RedVolume->SetPriority(1.f);
	Check(.8125f, {.125, .1875, .5});
	Persistent.PostProcessWorld = nullptr;
	Persistent.CameraPostProcessSettings = &Camera;
	Camera.RemoveBlendable(Second.Get());
	Persistent.State = Main.GetReference();
	Check(.25f, {.25, 0., 0.});
	Camera.AddBlendable(First.Get(), .5f);
	Check(.5f, {.5, 0., 0.}); // Amount and red both fade from zero. Their product must be .25.
	Camera.AddBlendable(First.Get(), .25f);
	Persistent.CameraPostProcessBlendWeight = .5f;
	Check(.125f, {.125, 0., 0.});
	EXPECT_EQ(FSceneView(Persistent).Settings.PostProcess.Materials.front().GetBinding_GameThread(), MainProxy);
	Other.Destroy();
	for (int Cycle = 0; Cycle < 3; ++Cycle)
	{
		FSceneView Queued(Persistent);
		Queued.ResolvePostProcessMaterials_GameThread();
		ASSERT_EQ(Queued.GetPostProcessMaterials().size(), 1u);
		const FObjectKey Key(Queued.Settings.PostProcess.Materials.front().GetMaterial_GameThread());
		EnqueueRenderCommand("ReadRetiringVolume", [&Queued](FRHICommandListImmediate&) {
			const auto* Proxy = Queued.GetPostProcessMaterials().front().Material;
			ASSERT_TRUE(Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel()));
		});
		Main.GetReference()->ClearMIDPool();
		CollectGarbage(EObjectFlags::Standalone);
		FlushRenderingCommands();
		EXPECT_FALSE(Key.ResolveObjectPtr());
		Queued.ResolvePostProcessMaterials_GameThread();
		EXPECT_TRUE(Queued.GetPostProcessMaterials().empty());
	}
	// An unused slot survives a frame and can be reused until explicitly cleared.
	const FObjectKey BeforeGap(FSceneView(Persistent).Settings.PostProcess.Materials.front().GetMaterial_GameThread());
	Persistent.CameraPostProcessBlendWeight = 0.f;
	EXPECT_TRUE(FSceneView(Persistent).Settings.PostProcess.Materials.empty());
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_TRUE(BeforeGap.ResolveObjectPtr());
	Persistent.CameraPostProcessBlendWeight = .5f;
	EXPECT_EQ(FSceneView(Persistent).Settings.PostProcess.Materials.front().GetMaterial_GameThread(), BeforeGap.ResolveObjectPtr());
	// An accepted graph replacement must retire the previous view instance even with the same parent.
	Persistent.CameraPostProcessBlendWeight = 1.f;
	Check(.25f, {.25, 0., 0.});
	const FObjectKey Previous(FSceneView(Persistent).Settings.PostProcess.Materials.front().GetMaterial_GameThread());
	auto Properties = Base->GetStaticProperties();
	Properties.bBlendableOutputAlpha = true;
	ASSERT_TRUE(Base->SetStaticProperties(Properties));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Base);
	Check(.25f, {.25, 0., 0.});
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(Previous.ResolveObjectPtr());
	Camera.AddBlendable(Second.Get());
	Properties.bIsBlendable = false;
	ASSERT_TRUE(Base->SetStaticProperties(Properties));
	const FSceneView Independent(Persistent);
	const auto& Draws = Independent.Settings.PostProcess.Materials;
	ASSERT_EQ(Draws.size(), 2u);
	float Amount;
	ASSERT_TRUE(Draws[0].GetMaterial_GameThread()->GetScalarParameterValue("Amount", Amount));
	EXPECT_FLOAT_EQ(Amount, .25f);
	ASSERT_TRUE(Draws[1].GetMaterial_GameThread()->GetScalarParameterValue("Amount", Amount));
	EXPECT_FLOAT_EQ(Amount, 1.f);
}

TEST_F(FMaterialSceneTests, SameBasePostProcessInstancesKeepDistinctStaticProperties)
{
	using namespace Durin;
	Durin::Testing::FPreviewSceneHarness Harness;
	TStrongObjectPtr<DMaterial> Base(NewObject<DMaterial>());
	ASSERT_NO_FATAL_FAILURE(Tests::BuildFadeMaterial(Base.Get()));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Base);
	TStrongObjectPtr<DMaterialInstanceConstant> Variant(NewObject<DMaterialInstanceConstant>());
	FMaterialPropertyOverrides Overrides{.bOverrideTwoSided = true, .Values = Base->GetStaticProperties()};
	Overrides.Values.bTwoSided = !Overrides.Values.bTwoSided;
	ASSERT_TRUE(Variant->SetParentAndPropertyOverrides(Base.Get(), Overrides));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Variant);

	FPostProcessSettings Camera;
	Camera.AddBlendable(Base.Get());
	Camera.AddBlendable(Variant.Get());
	FSceneViewStateReference State;
	State.Allocate(Harness.RendererModule);
	ASSERT_TRUE(State.GetReference());
	FSceneViewInitOptions Options;
	Options.State = State.GetReference();
	Options.CameraPostProcessSettings = &Camera;
	const FSceneView View(Options);
	const auto& Draws = View.Settings.PostProcess.Materials;
	ASSERT_EQ(Draws.size(), 2u);
	ASSERT_TRUE(Draws[0].GetMaterial_GameThread());
	EXPECT_EQ(Draws[0].GetMaterial_GameThread()->GetStaticProperties().bTwoSided, Base->GetStaticProperties().bTwoSided);
	ASSERT_TRUE(Draws[1].GetMaterial_GameThread());
	EXPECT_EQ(Draws[1].GetMaterial_GameThread()->GetStaticProperties().bTwoSided, Overrides.Values.bTwoSided);
}

TEST_F(FMaterialSceneTests, RejectedVolumeBlendPreservesLaterSources)
{
	using namespace Durin;
	Durin::Testing::FPreviewSceneHarness Harness;
	TStrongObjectPtr<DMaterial> Base(NewObject<DMaterial>());
	ASSERT_NO_FATAL_FAILURE(Tests::BuildFadeMaterial(Base.Get()));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Base);
	TStrongObjectPtr<DMaterialInstanceDynamic> First(DMaterialInstanceDynamic::Create(Base.Get()));
	TStrongObjectPtr<DMaterialInstanceDynamic> Second(DMaterialInstanceDynamic::Create(Base.Get()));
	ASSERT_TRUE(First && Second);
	ASSERT_TRUE(First->SetVectorParameterValue("Tint", FVector3(1, 0, 0)));
	ASSERT_TRUE(Second->SetScalarParameterValue("Amount", 1.f));
	TStrongObjectPtr<DMaterial> Interleaved(NewObject<DMaterial>());
	ASSERT_NO_FATAL_FAILURE(Tests::BuildFadeMaterial(Interleaved.Get()));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Interleaved);
	FPostProcessSettings Camera;
	Camera.AddBlendable(First.Get(), .25f);
	Camera.AddBlendable(Interleaved.Get());
	Camera.AddBlendable(Second.Get(), .5f);
	FSceneViewStateReference State;
	State.Allocate(Harness.RendererModule);
	ASSERT_TRUE(State.GetReference());
	FSceneViewInitOptions Options;
	Options.State = State.GetReference();
	Options.CameraPostProcessSettings = &Camera;
	Options.Settings.PostProcess.Materials.emplace_back(*First);
	ASSERT_EQ(FSceneView(Options).Settings.PostProcess.Materials.size(), 3u);

	// Simulate a corrupt stored override so the batch rejects a non-finite result.
	auto* Property = First->GetClass()->FindPropertyByName("VectorParameterValues");
	ASSERT_TRUE(Property);
	auto& Records = *Property->ContainerPtrToValuePtr<std::vector<FMaterialVectorParameterValue>>(First.Get());
	ASSERT_EQ(Records.size(), 1u);
	Records.front().Value.x = std::numeric_limits<float>::quiet_NaN();
	FSceneView Fallback(Options);
	Records.front().Value.x = 1.f;
	Fallback.ResolvePostProcessMaterials_GameThread();
	ASSERT_EQ(Fallback.GetPostProcessMaterials().size(), 4u);
	EXPECT_EQ(Fallback.GetPostProcessMaterials()[0].Material, First->GetRenderBinding(FSceneInterface::GetDefaultFeatureLevel()));
	EXPECT_EQ(Fallback.Settings.PostProcess.Materials[1].GetMaterial_GameThread()->GetMaterial(), Interleaved.Get());
	EXPECT_EQ(Fallback.GetPostProcessMaterials()[3].Material, First->GetRenderBinding(FSceneInterface::GetDefaultFeatureLevel()));
	float Amount;
	ASSERT_TRUE(Fallback.Settings.PostProcess.Materials[2].GetMaterial_GameThread()->GetScalarParameterValue("Amount", Amount));
	EXPECT_FLOAT_EQ(Amount, .5f);
	EXPECT_EQ(FSceneView(Options).Settings.PostProcess.Materials.size(), 3u);
	// Reject an update to an already accumulated MID. Its first partial result survives.
	auto* SecondProperty = Second->GetClass()->FindPropertyByName("ScalarParameterValues");
	ASSERT_TRUE(SecondProperty);
	auto& Scalars = *SecondProperty->ContainerPtrToValuePtr<std::vector<FMaterialScalarParameterValue>>(Second.Get());
	ASSERT_EQ(Scalars.size(), 1u);
	Scalars.front().Value = std::numeric_limits<float>::quiet_NaN();
	FSceneView Rejected(Options);
	Scalars.front().Value = 1.f;
	const auto& Draws = Rejected.Settings.PostProcess.Materials;
	ASSERT_EQ(Draws.size(), 4u);
	FVector3 Color;
	ASSERT_TRUE(Draws[0].GetMaterial_GameThread()->GetVectorParameterValue("Tint", Color));
	EXPECT_EQ(Color, FVector3(.25, 0., 0.));
	EXPECT_EQ(Draws[2].GetMaterial_GameThread(), Second.Get());
}

TEST_F(FMaterialSceneTests, RestartPlayRetiresQueuedVolumeInstances)
{
	using namespace Durin;
	Durin::Testing::FPreviewSceneHarness Harness;
	TStrongObjectPtr<DMaterial> Base(NewObject<DMaterial>());
	ASSERT_NO_FATAL_FAILURE(Tests::BuildFadeMaterial(Base.Get()));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Base);
	TStrongObjectPtr<DMaterialInstanceDynamic> Source(DMaterialInstanceDynamic::Create(Base.Get()));
	ASSERT_TRUE(Source && Source->SetScalarParameterValue("Amount", 1.f));

	auto Viewport = FSceneViewport::CreateOffscreen(nullptr);
	Harness.Engine.RegisterAuxiliarySceneViewport(Viewport);
	ASSERT_TRUE(Viewport->GetViewState());
	std::vector<FObjectKey> Instances;
	for (int Cycle = 0; Cycle < 3; ++Cycle)
	{
		TStrongObjectPtr<DWorld> World(NewObject<DWorld>());
		ASSERT_TRUE(World->InitWorld({.Type = EWorldType::PIE}));
		ASSERT_TRUE(Harness.Engine.SetWorld(World.Get()));
		auto* Volume = World->SpawnActor<APostProcessVolume>();
		ASSERT_TRUE(Volume);
		Volume->AddOrUpdateBlendable(Source.Get(), .25f);
		ASSERT_TRUE(World->TryStartPlay());
		World->SetPaused(true);
		FSceneViewInitOptions Options;
		Options.PostProcessWorld = World.Get();
		Options.State = Viewport->GetViewState();
		FSceneView View(Options);
		View.ResolvePostProcessMaterials_GameThread();
		ASSERT_EQ(View.GetPostProcessMaterials().size(), 1u);
		auto* Mixed = View.Settings.PostProcess.Materials.front().GetMaterial_GameThread();
		ASSERT_TRUE(Mixed && Mixed != Source.Get());
		Instances.emplace_back(Mixed);
		const auto* Proxy = View.GetPostProcessMaterials().front().Material;
		EnqueueRenderCommand("ReadPreviousPlayVolume", [Proxy](FRHICommandListImmediate&) {
			ASSERT_TRUE(Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel()));
		});
		ASSERT_TRUE(World->DestroyActor(Volume));
		auto* Replacement = World->SpawnActor<APostProcessVolume>();
		ASSERT_TRUE(Replacement);
		Replacement->AddOrUpdateBlendable(Source.Get(), .75f);
		const FSceneView Updated(Options);
		ASSERT_EQ(Updated.Settings.PostProcess.Materials.size(), 1u);
		float Value;
		ASSERT_TRUE(Updated.Settings.PostProcess.Materials.front().GetMaterial_GameThread()->GetScalarParameterValue("Amount", Value));
		EXPECT_FLOAT_EQ(Value, .75f);
		World->EndPlay();
		ASSERT_TRUE(Harness.Engine.SetWorld(nullptr));
		World->CleanupWorld();
	}
	// No subsequent view or state destruction should be needed to release the last MID.
	CollectGarbage(EObjectFlags::Standalone);
	FlushRenderingCommands();
	for (const auto& Key : Instances) EXPECT_FALSE(Key.ResolveObjectPtr());
	Harness.Engine.UnregisterAuxiliarySceneViewport(Viewport.get());
}

TEST_F(FMaterialSceneTests, PostProcessViewSkipsExpiredMaterialWhenSubmittedAgain)
{
	using namespace Durin;
	Durin::Testing::FPreviewSceneHarness Harness;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	FMaterialConfiguration Config{.Domain = EMaterialDomain::PostProcess};
	Config.Properties.ShadingModel = EMaterialShadingModel::Unlit;
	ASSERT_TRUE(Material->SetMaterialConfiguration(Config));
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	Camera->AddOrUpdateBlendable(Material.Get());
	FSceneView Snapshot;
	Snapshot.OverridePostProcessSettings(Camera->PostProcessSettings);
	Snapshot.ResolvePostProcessMaterials_GameThread();
	ASSERT_EQ(Snapshot.GetPostProcessMaterials().size(), 1u);
	EXPECT_EQ(Snapshot.GetPostProcessMaterials().front().Material, Material->GetRenderBinding(FSceneInterface::GetDefaultFeatureLevel()));
	const FObjectKey Key(Material.Get());
	Material.Reset();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_TRUE(Key.ResolveObjectPtr());
	Camera->PostProcessSettings.WeightedBlendables.clear();
	CollectGarbage(EObjectFlags::Standalone);
	FlushRenderingCommands();
	EXPECT_FALSE(Key.ResolveObjectPtr());
	ASSERT_EQ(Snapshot.Settings.PostProcess.Materials.size(), 1u);
	EXPECT_FALSE(Snapshot.Settings.PostProcess.Materials.front().GetBinding_GameThread());
	Snapshot.ResolvePostProcessMaterials_GameThread();
	EXPECT_TRUE(Snapshot.GetPostProcessMaterials().empty());
}

TEST_F(FMaterialSceneTests, CameraUpdatesBlendablesByIdentityAndSkipsZeroWeight)
{
	using namespace Durin;
	Durin::Testing::FPreviewSceneHarness Harness;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	TStrongObjectPtr<DMaterial> Effect(NewObject<DMaterial>());
	FMaterialConfiguration Config{.Domain = EMaterialDomain::PostProcess};
	Config.Properties.ShadingModel = EMaterialShadingModel::Unlit;
	Config.Properties.BlendableLocation = EBlendableLocation::BL_ReplacingTonemapper;
	Config.Properties.BlendablePriority = -42;
	ASSERT_TRUE(Effect->SetMaterialConfiguration(Config));
	Camera->AddOrUpdateBlendable(Effect.Get());
	Camera->AddOrUpdateBlendable(Effect.Get(), 0.f);
	ASSERT_EQ(Camera->PostProcessSettings.WeightedBlendables.size(), 1u);
	FSceneView Dest;
	Dest.OverridePostProcessSettings(Camera->PostProcessSettings);
	EXPECT_TRUE(Dest.Settings.PostProcess.Materials.empty());
	Camera->AddOrUpdateBlendable(Effect.Get(), 1.f);
	Dest.OverridePostProcessSettings(Camera->PostProcessSettings, 1.f, false);
	EXPECT_TRUE(Dest.Settings.PostProcess.Materials.empty());
	FSceneViewInitOptions Options;
	Options.CameraPostProcessSettings = &Camera->PostProcessSettings;
	FSceneView Configured(std::move(Options));
	ASSERT_EQ(Configured.Settings.PostProcess.Materials.size(), 1u);
	EXPECT_EQ(Configured.Settings.PostProcess.Materials.front().Location, Config.Properties.BlendableLocation);
	EXPECT_EQ(Configured.Settings.PostProcess.Materials.front().Priority, -42);
	FSceneView Preview;
	Preview.FeatureLevel = FSceneInterface::GetDefaultFeatureLevel();
	Preview.MaterialQualityOverride = EMaterialQualityLevel::High;
	Preview.OverridePostProcessSettings(Camera->PostProcessSettings);
	ASSERT_EQ(Preview.Settings.PostProcess.Materials.size(), 1u);
	FSceneView LowPreview;
	LowPreview.FeatureLevel = Preview.GetFeatureLevel();
	LowPreview.MaterialQualityOverride = EMaterialQualityLevel::Low;
	LowPreview.OverridePostProcessSettings(Camera->PostProcessSettings);
	ASSERT_EQ(LowPreview.Settings.PostProcess.Materials.size(), 1u);
	for (const auto* View : {&LowPreview, &Preview})
	{
		const auto Level = View->GetFeatureLevel();
		const auto Quality = *View->MaterialQualityOverride;
		Effect->CacheResourceShadersForRendering(Level, Quality, EMaterialShaderPrecompileMode::Synchronous);
		ASSERT_TRUE(Effect->GetMaterialResourceStatus(Level, Quality).IsReady())
			<< FormatMaterialProgramDiagnostics(Effect->GetMaterialResourceDiagnostics(Level, Quality));
	}
	for (const auto* View : {&Preview, &LowPreview})
	{
		const auto* Proxy = View->Settings.PostProcess.Materials.front().GetBinding_GameThread();
		ASSERT_TRUE(Proxy);
		EnqueueRenderCommand("CheckPreviewQuality", [Proxy, Level = View->GetFeatureLevel(), Quality = *View->MaterialQualityOverride](FRHICommandListImmediate&) {
			const auto* Material = Proxy->GetMaterialNoFallback(Level);
			ASSERT_TRUE(Material);
			EXPECT_EQ(Material->Configuration.Quality, Quality);
		});
	}
	FlushRenderingCommands();
	TStrongObjectPtr<DMaterial> Surface(NewObject<DMaterial>());
	Surface->OverrideBlendableSettings(Preview, 1.f);
	EXPECT_EQ(Preview.Settings.PostProcess.Materials.size(), 1u);
	Camera->RemoveBlendable(Effect.Get());
	EXPECT_TRUE(Camera->PostProcessSettings.WeightedBlendables.empty());
}
