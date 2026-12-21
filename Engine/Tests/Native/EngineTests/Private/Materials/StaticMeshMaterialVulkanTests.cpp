#include "VulkanRenderingTest.h"
#include "NativeDObjectTestSupport.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Asset/Load.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "StaticMesh/StaticMeshMaterialBinding.h"
#include "StaticMeshMaterialTestFixture.h"

using FStaticMeshSceneVulkanTests = Durin::Testing::FVulkanRenderingTest;

TEST_F(FStaticMeshSceneVulkanTests, FixedRowAssignmentRoundTripsByIndex)
{
	FRenderSceneHarness Harness;
	const std::filesystem::path Root = Durin::Testing::GetTestWorkDirectory() / "StaticMeshSlotEndToEnd";
	Durin::Testing::RemoveTestWorkDirectory(Root);
	Durin::Testing::RegisterMountPointForTests("/StaticMeshSlotEndToEnd/", Root.generic_string() + "/");

	Durin::FPackagePath MeshPath;
	Durin::FPackagePath MaterialPath;
	Durin::FPackagePath ComponentPath;
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/StaticMeshSlotEndToEnd/Mesh", MeshPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/StaticMeshSlotEndToEnd/RedOverride", MaterialPath));
	ASSERT_TRUE(Durin::FPackagePath::TryCreate("/StaticMeshSlotEndToEnd/Component", ComponentPath));
	const std::filesystem::path BaseSource = std::filesystem::path(DURIN_TEST_DATA_DIR) / "MultiSection.gltf";
	const std::filesystem::path MutableSource = Root / "Models/Mesh.gltf";
	std::filesystem::create_directories(MutableSource.parent_path());
	std::filesystem::copy_file(BaseSource, MutableSource,
		std::filesystem::copy_options::overwrite_existing);
	Durin::Testing::TFactoryImportResult<Durin::DStaticMesh> Import = Durin::AssetForge::Builtins::ImportStaticMeshForTest(MutableSource.generic_string(), MeshPath.ToString());
	ASSERT_TRUE(Import) << Import.Message;
	const Durin::FMeshMaterialSlotDefinition* RedSlot =
		Import.Asset->FindMaterialSlot(Durin::FName("Red"));
	ASSERT_NE(RedSlot, nullptr);
	const uint32 RedIndex = static_cast<uint32>(
		RedSlot - Import.Asset->GetMaterialSlots().data());

	Durin::DMaterial* Material = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(MaterialPath, Material));
	ASSERT_TRUE(SetBindingProgram(*Material));
	Material->SetVectorParameterValue(Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.85, 0.15, 0.1));
	ASSERT_TRUE(Durin::SavePackage(Material->GetPackage()));
	(void)Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	Durin::DStaticMeshComponent* Component = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(ComponentPath, Component));
	Component->SetStaticMesh(Import.Asset);
	Durin::LevelEditor::FStaticMeshMaterialSlotDetailsModel Model(Component);
	const auto RedEntry = std::ranges::find(
		Model.GetCurrentEntries(), RedIndex, &Durin::LevelEditor::FStaticMeshMaterialSlotDetailsEntry::SlotIndex);
	ASSERT_NE(RedEntry, Model.GetCurrentEntries().end());
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	Durin::FPropertyView PropertyView;
	std::string EditError;
	const Durin::FPropertyViewContext Context{
		.ReportPropertyError = [&EditError](std::string Error) { EditError = std::move(Error); }};
	ASSERT_TRUE(Model.AssignMaterial(PropertyView, Context, *RedEntry, Material));
	ASSERT_TRUE(EditError.empty());
	ASSERT_TRUE(Durin::SavePackage(Component->GetPackage()));
	Transactions->Reset();

	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(ComponentPath));
	Material = nullptr;
	const auto MaterialUnload =
		Durin::Testing::EnsurePackageNotResident(MaterialPath);
	ASSERT_TRUE(MaterialUnload) << MaterialUnload.error();
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(MeshPath));
	Component = nullptr;
	{
		auto LoadedValue = Durin::LoadObject<Durin::DStaticMeshComponent>(Durin::Testing::MakePackageLeafAssetObjectPathForTests(ComponentPath), Durin::EObjectLoadFlags::NoWarn);
		Component = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(Component, nullptr);
	ASSERT_NE(Component->GetStaticMesh(), nullptr);
	(void)Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	ASSERT_EQ(Component->GetMaterial(RedIndex)->GetPackage()->GetPackagePath(), MaterialPath.ToString());
	WriteStaticMeshSlotVariant(
		MutableSource, R"({ "name": "Blue" }, { "name": "Red" })");
	const auto Reimport = Durin::AssetForge::Builtins::ReimportStaticMesh(*Component->GetStaticMesh());
	ASSERT_FALSE(Reimport);
	EXPECT_FALSE(Reimport.Message.empty());
	ASSERT_TRUE(RebuildMaterialSlotFixture(*Component->GetStaticMesh(), MutableSource));
	ASSERT_EQ(Component->GetStaticMesh()->GetMaterialIndex(Durin::FName("Red")), RedIndex);
	EXPECT_EQ(Component->GetStaticMesh()->GetMaterialSlot(RedIndex)->SourceMaterialIndex, 1u);
	const auto& ReimportedSections =
		Component->GetStaticMesh()->GetRenderData()->LODResources[0].Sections;
	ASSERT_EQ(ReimportedSections.size(), 4u);
	EXPECT_EQ(ReimportedSections[0].MaterialSlotIndex, 1u);
	EXPECT_EQ(ReimportedSections[1].MaterialSlotIndex, RedIndex);
	EXPECT_EQ(Component->GetMaterial(RedIndex)->GetPackage()->GetPackagePath(), MaterialPath.ToString());
	auto* RenderComponent = Harness.CreateStaticMeshComponent("ReimportRenderComponent");
	RenderComponent->SetStaticMesh(Component->GetStaticMesh());
	ASSERT_TRUE(RenderComponent->SetMaterial(RedIndex, Component->GetMaterial(RedIndex)));
	const FMaterialSlotsSnapshot Rendered = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(Rendered.MaterialProxies.size(), 2u);
	EXPECT_EQ(Rendered.MaterialProxies[RedIndex],
		Component->GetMaterial(RedIndex)->GetRenderProxy(Harness.Scene->GetFeatureLevel()));
	RenderComponent->UnregisterComponent();
	ASSERT_TRUE(RenderComponent->ResetMaterial(RedIndex));
	RenderComponent->SetStaticMesh(nullptr);

	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(ComponentPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(MaterialPath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(
		MeshPath,
		Durin::EAssetPackageUnloadPolicy::DiscardUnsaved));
}
