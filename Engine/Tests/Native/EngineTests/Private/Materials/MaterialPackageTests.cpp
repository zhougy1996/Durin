#include "../../../MaterialTestGraph.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "NativeDObjectTestSupport.h"
#include "Texture/Texture.h"
#include "Texture/Texture2D.h"
#include "DObject/Package.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "StaticMesh/StaticMeshTestEnvironment.h"
#include "StaticMeshMaterialTestFixture.h"
#include "Asset/LoadErrors.h"
#include "Asset/AssetCompilingManager.h"
#include "Asset/Load.h"

static Durin::Testing::FStaticMeshTestEnvironments Environments;

static auto AddStaticBool(Durin::AssetForge::Builtins::FMaterialExpressionRecipe& Graph, Durin::FName Name)
	-> Durin::DMaterialExpressionStaticBool*
{
	auto* Declaration = Durin::NewObject<Durin::DMaterialExpressionStaticBool>();
	Declaration->Id = Durin::FGuid::NewGuid();
	Declaration->DeclarationId = Durin::FGuid::NewGuid();
	Declaration->Name = Name;
	Graph.Expressions.emplace_back(Declaration);
	return Declaration;
}

TEST(FMaterialPackageTests, StaticOverrideRecoversItsNameOnReparentAndTracksRename)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterial> Parent(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
	AssetForge::Builtins::FMaterialExpressionRecipe Graph;
	auto* Declaration = AddStaticBool(Graph, "Detail");
	ASSERT_TRUE(Graph.Apply(*Parent));
	auto* Property = Instance->GetClass()->FindPropertyByName("StaticParametersRuntime");
	ASSERT_NE(Property, nullptr);
	auto& Overrides = Property->ContainerPtrToValuePtr<FStaticParameterSetRuntimeData>(Instance.Get())->StaticSwitchParameters;
	Overrides.push_back({Declaration->DeclarationId, true, {}, true});
	ASSERT_TRUE(Instance->SetParentEditorOnly(Parent.Get()));
	ASSERT_EQ(Overrides.front().ParameterInfo.Name, Declaration->Name);
	Declaration->Name = "DetailEnabled";
	ASSERT_TRUE(Graph.Apply(*Parent));
	ASSERT_EQ(Overrides.size(), 1u);
	EXPECT_EQ(Overrides.front().DeclarationId, Declaration->DeclarationId);
	EXPECT_TRUE(Overrides.front().bOverride);
	EXPECT_TRUE(Overrides.front().Value);
	EXPECT_EQ(Overrides.front().ParameterInfo.Name, Declaration->Name);
	EXPECT_FALSE(Instance->ClearStaticBoolOverrideByInfo({.Name = "Detail"}));
	EXPECT_TRUE(Instance->ClearStaticBoolOverrideByInfo({.Name = "DetailEnabled"}));
}

TEST(FMaterialPackageTests, ReusingDeletedStaticSwitchNamePreservesSurvivingOverride)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterial> Parent(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
	AssetForge::Builtins::FMaterialExpressionRecipe Graph;
	auto* Survivor = AddStaticBool(Graph, "Detail");
	auto* Removed = AddStaticBool(Graph, "UseDetail");
	const FGuid RemovedId = Removed->DeclarationId;
	ASSERT_TRUE(Graph.Apply(*Parent));
	ASSERT_TRUE(Instance->SetParentEditorOnly(Parent.Get()));
	ASSERT_TRUE(Instance->SetStaticBoolOverrideByInfo({.Name = Survivor->Name}, true));
	ASSERT_TRUE(Instance->SetStaticBoolOverrideByInfo({.Name = Removed->Name}, false));

	Graph.Expressions.pop_back();
	ASSERT_TRUE(Graph.Apply(*Parent));
	Survivor->Name = "UseDetail";
	ASSERT_TRUE(Graph.Apply(*Parent));
	const auto& Overrides = Instance->GetStaticBoolOverrides();
	ASSERT_EQ(Overrides.size(), 2u);
	EXPECT_EQ(Overrides[0], (FMaterialStaticBoolOverride{Survivor->DeclarationId, true, {.Name = Survivor->Name}, true}));
	EXPECT_EQ(Overrides[1], (FMaterialStaticBoolOverride{RemovedId, false, {}, true}));
	EXPECT_FALSE(Instance->ClearOrphanedStaticBoolOverride(Survivor->DeclarationId));
	ASSERT_TRUE(Instance->ClearOrphanedStaticBoolOverride(RemovedId));
	ASSERT_EQ(Instance->GetStaticBoolOverrides().size(), 1u);
	EXPECT_TRUE(Instance->ClearStaticBoolOverrideByInfo({.Name = Survivor->Name}));
}

TEST(FMaterialPackageTests, MalformedExpressionCollectionsCannotReplaceOrLoadPackages)
{
	std::optional<Durin::UnifiedError::FError> RejectedError;
	using namespace Durin;
	const auto Root = Testing::GetTestWorkDirectory() / "MaterialExpressions";
	Testing::RemoveTestWorkDirectory(Root);
	Testing::RegisterMountPointForTests("/MaterialExpressionTests/", Root.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialExpressionTests/Base", Path));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	Testing::FMaterialTestGraph Graph;
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Graph.Parameter("Roughness")};
	ASSERT_TRUE(Graph.ApplyTo(*Material));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	FByteBuffer Bytes;
	ASSERT_TRUE(SerializeAssetPackageBytes(Material->GetPackage(), Bytes));
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(ObjectPackage::ReadPackage(Bytes, {}, Path, Linker));
	ASSERT_TRUE(UnloadPackage(Path));
	DMaterial* Loaded = nullptr;
	{
		auto LoadedValue = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	// Failed authoring saves leave the previously committed package intact.
	auto* CollectionProperty = Loaded->GetEditorOnlyData()->GetClass()->FindPropertyByName("ExpressionCollection");
	ASSERT_NE(CollectionProperty, nullptr);
	CollectionProperty->ContainerPtrToValuePtr<FMaterialExpressionCollection>(Loaded->GetEditorOnlyData())->Expressions.clear();
	Loaded->MarkPackageDirty();
	EXPECT_FALSE(SavePackage(Loaded->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Path, EAssetPackageUnloadPolicy::DiscardUnsaved));
	Loaded = nullptr;
	{
		auto LoadedValue = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
		Loaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_TRUE(UnloadPackage(Path));
	// Removing the collection leaves a root input referencing an unlisted expression.
	bool bRemovedExpressions = false;
	for (auto& Export : Linker.Exports)
		for (auto& Property : Export.Properties)
			if (Property.FieldName == "ExpressionCollection")
			{
				const auto Field = std::ranges::find(Property.Value.Properties, "Expressions", &ObjectPackage::FPropertyTag::FieldName);
				ASSERT_NE(Field, Property.Value.Properties.end());
				Field->Value.Elements.clear();
				bRemovedExpressions = true;
			}
	ASSERT_TRUE(bRemovedExpressions);
	FByteBuffer MalformedBytes, Bulk;
	ASSERT_TRUE(ObjectPackage::WritePackage(Linker, MalformedBytes, Bulk));
	ASSERT_TRUE(Bulk.empty());
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(MalformedBytes, Root / "Base.dasset"));
	Loaded = nullptr;
	const auto Rejected = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path), &RejectedError);
	Loaded = Rejected;
	EXPECT_FALSE(Rejected);
	ASSERT_TRUE(RejectedError);
	EXPECT_EQ(Loaded, nullptr);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialPackageTests, OutputModePersistsBothConnections)
{
	using namespace Durin;
	const auto Root = Testing::GetTestWorkDirectory() / "MaterialOutputModes";
	Testing::RemoveTestWorkDirectory(Root);
	Testing::RegisterMountPointForTests("/MaterialOutputModes/", Root.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialOutputModes/Base", Path));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto Graph = Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions();
	TStrongObjectPtr<DMaterialExpressionMakeMaterialAttributes> Packed(NewObject<DMaterialExpressionMakeMaterialAttributes>());
	Packed->Id = FGuid::NewGuid();
	for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
		*Packed->GetExpressionInputForProperty(Field.Property) = Graph.Outputs.Get(Field.Property).Connection;
	Graph.Expressions.emplace_back(Packed.Get());
	Graph.Outputs.Attributes = {Packed.Get()};
	Graph.Outputs.bUseMaterialAttributes = true;
	ASSERT_TRUE(Graph.Apply(*Material));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Path));
	Material = nullptr;
	{
		auto LoadedValue = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
		Material = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_TRUE(Material->UsesMaterialAttributes());
	EXPECT_EQ(Material->GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes)->GetExpressionId(), Packed->Id);
	// Write a current package with the packed connection retained but inactive.
	Graph.Outputs.bUseMaterialAttributes = false;
	ASSERT_TRUE(Graph.Apply(*Material));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Path));
	{
		auto LoadedValue = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
		Material = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_FALSE(Material->UsesMaterialAttributes());
	EXPECT_EQ(Material->GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes)->GetExpressionId(), Packed->Id);
	ASSERT_TRUE(UnloadPackage(Path));
	Testing::RemoveTestWorkDirectory(Root);
}
