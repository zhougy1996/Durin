#include "SurfaceFunctionTestSupport.h"
#include "MaterialExpressionTestFactory.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "NativePackageUnloadTestSupport.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionConstant.h"
#include "DObject/ObjectLifecycle.h"
#include "NativeTestSupport.h"
#include "Misc/MountPathTestSupport.h"
#include "Materials/MaterialInstance.h"
#include "Asset/PackageSerialization.h"
#include "DObject/PackageFormat.h"
#include "Misc/FileHelper.h"
#include "NativeDObjectTestSupport.h"
#include "DObject/Package.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Misc/UnifiedError.h"
#include "NativeAssetBuildEnvironment.h"
#include "Asset/Load.h"
#include <gtest/gtest.h>

static Durin::Testing::TAssetBuildTestEnvironments<> Environments;

TEST(FMaterialPackageTests, ReusingDeletedStaticSwitchNamePreservesSurvivingOverride)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterial> Parent(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
	auto Survivor = Testing::MakeGraphExpression<DMaterialExpressionStaticBool>();
	Survivor->DeclarationId = FGuid::NewGuid();
	Survivor->Name = "Detail";
	auto Removed = Testing::MakeGraphExpression<DMaterialExpressionStaticBool>();
	Removed->DeclarationId = FGuid::NewGuid();
	Removed->Name = "UseDetail";
	ASSERT_TRUE(Parent->SetMaterialExpressions(std::array<DMaterialExpression*, 2>{Survivor.Get(), Removed.Get()}, {}));
	ASSERT_TRUE(Instance->SetParentEditorOnly(Parent.Get()));
	ASSERT_TRUE(Instance->SetStaticBoolOverrideByInfo({.Name = Survivor->Name}, true));
	ASSERT_TRUE(Instance->SetStaticBoolOverrideByInfo({.Name = Removed->Name}, false));

	const std::array<DMaterialExpression*, 1> Remaining{Survivor.Get()};
	ASSERT_TRUE(Parent->SetMaterialExpressions(Remaining, {}));
	Survivor->Name = "UseDetail";
	ASSERT_TRUE(Parent->SetMaterialExpressions(Remaining, {}));
	FMaterialParameterMetadata Resolved;
	ASSERT_TRUE(Instance->ResolveParameterValueByInfo(EMaterialParameterType::StaticSwitch, {.Name = Survivor->Name}, Resolved));
	EXPECT_TRUE(Resolved.bHasLocalOverride);
	EXPECT_TRUE(Resolved.Value.GetStaticSwitch());
	ASSERT_TRUE(Parent->SetMaterialExpressions({}, {}));
	EXPECT_EQ(Instance->ResolveShaderResourceOwner(), Parent.Get());
	EXPECT_FALSE(Instance->ResolveParameterValueByInfo(EMaterialParameterType::StaticSwitch, {.Name = Survivor->Name}, Resolved));
	ASSERT_TRUE(Parent->SetMaterialExpressions(Remaining, {}));
	EXPECT_EQ(Instance->ResolveShaderResourceOwner(), Instance.Get());
}

TEST(FMaterialPackageTests, MalformedExpressionCollectionsCannotReplaceOrLoadPackages)
{
	std::optional<Durin::UnifiedError::FError> RejectedError;
	using namespace Durin;
	Testing::FScopedMountRegistryFixture Mounts;
	const auto Root = Testing::GetTestWorkDirectory() / "MaterialExpressions";
	Testing::RemoveTestWorkDirectory(Root);
	Testing::RegisterMountPointForTests("/MaterialExpressionTests/", Root.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialExpressionTests/Base", Path));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	auto Value = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>();
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Value.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Value.Get()}, Outputs));
	ASSERT_TRUE(SavePackage(Material->GetPackage()));
	FByteBuffer Bytes;
	ASSERT_TRUE(SerializeAssetPackageBytes(Material->GetPackage(), Bytes));
	ObjectPackage::FLinkerTables Linker;
	ASSERT_TRUE(ObjectPackage::ReadPackage(Bytes, {}, Path, Linker));
	// An unlisted child invalidates the edit but must not overwrite the saved graph.
	ASSERT_TRUE(NewObject<DMaterialExpressionScalarConstant>(Material, "Orphan"));
	Material->MarkPackageDirty();
	EXPECT_FALSE(SavePackage(Material->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Path, EAssetPackageUnloadPolicy::DiscardUnsaved));
	const auto Asset = Testing::MakePackageLeafAssetObjectPathForTests(Path);
	auto* Loaded = LoadObject<DMaterial>(Asset);
	ASSERT_TRUE(Loaded);
	EXPECT_EQ(Loaded->GetExpressionInputForProperty(EMaterialProperty::MP_Roughness)->GetExpressionId(), Value->Id);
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
	EXPECT_FALSE(LoadObject<DMaterial>(Asset, &RejectedError));
	ASSERT_TRUE(RejectedError);
	EXPECT_EQ(FindResidentPackage(Path), nullptr);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialPackageTests, OutputModePersistsBothConnections)
{
	using namespace Durin;
	Testing::FScopedMountRegistryFixture Mounts;
	const auto Root = Testing::GetTestWorkDirectory() / "MaterialOutputModes";
	Testing::RemoveTestWorkDirectory(Root);
	Testing::RegisterMountPointForTests("/MaterialOutputModes/", Root.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/MaterialOutputModes/Base", Path));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	auto Color = Testing::MakeGraphExpression<DMaterialExpressionVector3Constant>();
	auto Packed = Testing::MakeGraphExpression<DMaterialExpressionMakeMaterialAttributes>();
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_BaseColor) = {Color.Get()};
	Outputs.Attributes = {Packed.Get()};
	for (bool bPacked : {true, false})
	{
		Outputs.bUseMaterialAttributes = bPacked;
		ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 2>{Color.Get(), Packed.Get()}, Outputs));
		ASSERT_TRUE(SavePackage(Material->GetPackage()));
		ASSERT_TRUE(UnloadPackage(Path));
		Material = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
		ASSERT_TRUE(Material);
		EXPECT_EQ(Material->UsesMaterialAttributes(), bPacked);
		EXPECT_EQ(Material->GetExpressionInputForProperty(EMaterialProperty::MP_BaseColor)->GetExpressionId(), Color->Id);
		EXPECT_EQ(Material->GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes)->GetExpressionId(), Packed->Id);
	}
	ASSERT_TRUE(UnloadPackage(Path));
}

TEST(FMaterialPackageTests, LoadingCallerRebuildsSchemaFromExternalFunction)
{
	using namespace Durin;
	Testing::FScopedMountRegistryFixture Mounts;
	const auto Root = Testing::GetTestWorkDirectory() / "FunctionParameters";
	Testing::RemoveTestWorkDirectory(Root);
	Testing::RegisterMountPointForTests("/FunctionParameters/", Root.generic_string() + "/");
	FPackagePath BasePath, FunctionPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/FunctionParameters/Base", BasePath));
	ASSERT_TRUE(FPackagePath::TryCreate("/FunctionParameters/Function", FunctionPath));
	const auto Id = FGuid::NewGuid();
	FGuid SavedState;
	{
		DMaterialFunction* Function = nullptr;
		DMaterial* Base = nullptr;
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(FunctionPath, Function));
		ASSERT_TRUE(CreatePackageLeafAssetForTesting(BasePath, Base));
		ASSERT_TRUE(Testing::SetSurfaceWeight(*Function, Id, .125f));
		const auto InitialState = Function->GetStateId();
		auto* Stored = Cast<DMaterialExpressionScalarParameter>(Function->GetExpressionCollection().Expressions.front().Get());
		ASSERT_TRUE(Stored);
		ASSERT_TRUE(Stored->SetParameterValue("Weight", FMaterialParameterMetadata{.Value = FMaterialParameterValue::MakeScalar(.375f)},
			EMaterialExpressionSetParameterValueFlags::SendPostEditChangeProperty));
		SavedState = Function->GetStateId();
		EXPECT_NE(SavedState, InitialState);
		ASSERT_TRUE(SavePackage(Function->GetPackage()));
		auto Call = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
		ASSERT_TRUE(Call->SetMaterialFunction(Function));
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_Roughness) = {Call.Get(), 0, Function->GetFunctionSignature().Outputs.front().Id};
		ASSERT_TRUE(Base->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Call.Get()}, Outputs));
		ASSERT_TRUE(SavePackage(Base->GetPackage()));
	}
	ASSERT_TRUE(UnloadPackage(BasePath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(Testing::EnsurePackageNotResident(FunctionPath));
	auto* Loaded = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(BasePath));
	ASSERT_TRUE(Loaded);
	ASSERT_EQ(Loaded->GetParameterDefinitions().size(), 1u);
	const auto* Call = Cast<DMaterialExpressionFunctionCall>(Loaded->GetExpressionCollection().Expressions.front().Get());
	ASSERT_TRUE(Call);
	auto* Function = Cast<DMaterialFunction>(Call->Function.Get());
	ASSERT_TRUE(Function);
	EXPECT_EQ(Function->GetStateId(), SavedState);
	EXPECT_EQ(Loaded->GetParameterDefinitions().front().Id, Id);
	EXPECT_FLOAT_EQ(Loaded->GetParameterDefinitions().front().Value.GetScalar(), .375f);
	ASSERT_TRUE(UnloadPackage(BasePath));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(FunctionPath));
}
