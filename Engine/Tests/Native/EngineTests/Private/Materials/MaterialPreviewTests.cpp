#include "AssetSceneVulkanTest.h"
#include <gtest/gtest.h>
#include "RenderingThread.h"
#include "Asset/AssetCompilingManager.h"
#include "Materials/Material.h"
#include "MaterialRenderingTestFixture.h"
#include "ThirdParty/ImGui/imgui.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Widgets/MaterialPreview.h"
#include "MaterialAssetDefinitions.h"
#include "Materials/MaterialFunction.h"
#include "Editor/EditorEngineTestSupport.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditor.h"
#include "PostProcessSettings.h"
#include "Components/CameraComponent.h"
#include "DObject/ObjectKey.h"
#include "Engine/Actor.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/StaticMeshComponent.h"

using FMaterialSceneVulkanTests = Durin::Testing::FAssetSceneVulkanTest;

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

TEST_F(FMaterialSceneVulkanTests, ClosingRetainedToolkitReleasesMaterialAndFunctionPreviewsBeforeDestruction)
{
	Durin::Testing::FScopedMountRegistryFixture MountRegistry;
	FMaterialPreviewHarness Harness;
	Durin::Tests::FAssetThumbnailFixtureSet Fixtures;
	std::string Error;
	ASSERT_TRUE(Durin::Tests::CreateAssetThumbnailFixtures(Fixtures, Error)) << Error;
	Durin::TStrongObjectPtr<Durin::DEditorEngine> Editor(Durin::NewObject<Durin::DEditorEngine>());
	Durin::FEditorEngineTestAccess::StartEditor(*Editor);
	auto* AssetEditorSubsystem = Editor->GetEditorSubsystem<Durin::DAssetEditorSubsystem>();
	ASSERT_NE(AssetEditorSubsystem, nullptr);
	auto* Instance = AssetEditorSubsystem->OpenAssetEditor(Durin::MaterialEditor::Z_Construct_DClass_DMaterialAssetEditor(), {
		.OpenArgs = {.AssetEditors = AssetEditorSubsystem}, .Assets = {Fixtures.Material}});
	ASSERT_NE(Instance, nullptr);
	const auto Toolkit = Instance->GetToolkit();
	ASSERT_NE(Toolkit, nullptr);
	auto* Context = ImGui::CreateContext();
	auto& IO = ImGui::GetIO();
	IO.IniFilename = nullptr;
	IO.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
	IO.DisplaySize = {1280, 720};
	IO.Fonts->Build();
	ImGui::NewFrame();
	ImGui::SetNextWindowSize(IO.DisplaySize);
	Toolkit->DrawToolkit(true);
	ImGui::EndFrame();
	ImGui::DestroyContext(Context);
	ASSERT_EQ(Harness.GetPreviewWorlds().size(), 1u);

	auto* Function = Durin::NewObject<Durin::DMaterialFunction>(Fixtures.Material->GetPackage(), "RetainedFunction");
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

TEST_F(FMaterialSceneVulkanTests, MaterialPreviewDocumentsShareAssetsAcrossGarbageCollectionAndTeardown)
{
	FMaterialPreviewHarness Harness;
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

TEST_F(FMaterialSceneVulkanTests, DomainAndShadingChangesUpdatePreviewMeshMaterials)
{
	using namespace Durin;
	Testing::FScopedMountRegistryFixture MountRegistry;
	FMountPaths::InitDefaultMountPoints();
	ASSERT_TRUE(RefreshAssetRegistry());
	FMaterialPreviewHarness Harness;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FMaterialConfiguration Configuration;
	Configuration.Properties.ShadingModel = EMaterialShadingModel::Unlit;
	MaterialEditor::FMaterialPreview Preview("DomainSwitch");
	ASSERT_NO_FATAL_FAILURE(PreparePreviewMeshes());

	const auto ExpectBindings = [&](DMaterialInterface* Surface, DMaterialInterface* Bed = nullptr) {
		ASSERT_TRUE(Material->SetMaterialConfiguration(Configuration));
		Preview.SetMaterial(Material);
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

TEST_F(FMaterialSceneVulkanTests, PostProcessViewSkipsExpiredMaterialWhenSubmittedAgain)
{
	using namespace Durin;
	FMaterialPreviewHarness Harness;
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
	EXPECT_EQ(Snapshot.GetPostProcessMaterials().front().Material, Material->GetRenderProxy());
	const FObjectKey Key(Material.Get());
	Material.Reset();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_TRUE(Key.ResolveObjectPtr());
	Camera->PostProcessSettings.WeightedBlendables.clear();
	CollectGarbage(EObjectFlags::Standalone);
	FlushRenderingCommands();
	EXPECT_FALSE(Key.ResolveObjectPtr());
	ASSERT_EQ(Snapshot.Settings.PostProcess.Materials.size(), 1u);
	EXPECT_FALSE(Snapshot.Settings.PostProcess.Materials.front().GetProxy_GameThread());
	Snapshot.ResolvePostProcessMaterials_GameThread();
	EXPECT_TRUE(Snapshot.GetPostProcessMaterials().empty());
}

TEST_F(FMaterialSceneVulkanTests, CameraUpdatesBlendablesByIdentityAndSkipsZeroWeight)
{
	using namespace Durin;
	FMaterialPreviewHarness Harness;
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
	Preview.MaterialQualityOverride = EMaterialQualityLevel::High;
	Preview.OverridePostProcessSettings(Camera->PostProcessSettings);
	ASSERT_EQ(Preview.Settings.PostProcess.Materials.size(), 1u);
	EXPECT_EQ(Preview.Settings.PostProcess.Materials.front().GetProxy_GameThread(),
		Effect->GetRenderProxy(Preview.GetFeatureLevel(), EMaterialQualityLevel::High));
	TStrongObjectPtr<DMaterial> Surface(NewObject<DMaterial>());
	Surface->OverrideBlendableSettings(Preview, 1.f);
	EXPECT_EQ(Preview.Settings.PostProcess.Materials.size(), 1u);
	Camera->RemoveBlendable(Effect.Get());
	EXPECT_TRUE(Camera->PostProcessSettings.WeightedBlendables.empty());
}
