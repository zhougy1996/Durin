#include "Editor/PropertyViewTestSupport.h"
#include "PropertyEditor/PropertyView.h"
#include "Asset/PackageSerialization.h"
#include "Asset/Load.h"
#include "Asset/Mutation.h"
#include "Asset/Redirector.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "NativePackageUnloadTestSupport.h"

#include <gtest/gtest.h>

TEST(FSoftObjectPropertyViewTests, SoftObjectStateInspectionDoesNotLoadUntilRequested)
{
	EnsureSoftObjectPropertyViewMount();
	FPropertyViewHostTestReflection& Reflection = GetPropertyViewHostTestReflection();
	DPropertyViewHostTestObject Object(Reflection.Class, Durin::FName("SoftState"));

	auto State = Durin::InspectSoftObject(Reflection.SoftProperty, &Object, 0);
	EXPECT_EQ(State.State, Durin::ESoftObjectViewState::Null);
	EXPECT_EQ(Durin::GetSoftObjectStateLabel(State.State), "Null");

	const Durin::FSoftObjectPath MissingPath = MakeSoftObjectPropertyViewPath("Missing");
	Object.SoftValues[0] = MissingPath;
	State = Durin::InspectSoftObject(Reflection.SoftProperty, &Object, 0);
	EXPECT_EQ(State.State, Durin::ESoftObjectViewState::Missing);
	const auto MissingState = State;
	EXPECT_EQ(MissingState.PropertyName, Reflection.SoftProperty->NamePrivate.ToString());
	EXPECT_EQ(MissingState.ArrayIndex, 0u);
	ASSERT_FALSE(State.AssetDiagnostic.empty());
	EXPECT_EQ(State.Error, Durin::ESoftObjectViewError::Asset);
	EXPECT_FALSE(Object.SoftValues[0].IsValid());
	Durin::DObject* LoadedObject = nullptr;
	const auto Missing = Durin::LoadSoftObjectProperty(Reflection.SoftProperty, &Object, 0, LoadedObject);
	EXPECT_FALSE(Missing);
	EXPECT_EQ(Missing.Error, Durin::EPropertySoftLoadError::Asset);
	ASSERT_FALSE(Missing.AssetDiagnostic.empty());
	EXPECT_FALSE(Missing.AssetDiagnostic.empty());
	EXPECT_EQ(Missing.Path, MissingPath);
	EXPECT_EQ(LoadedObject, nullptr);

	EXPECT_EQ(Object.SoftValues[0].ToSoftObjectPath(), MissingPath);

	const Durin::FSoftObjectPath AssetSoftPath = MakeSoftObjectPropertyViewPath("Loadable");
	const Durin::FPackagePath AssetPath = AssetSoftPath.GetPackagePath();
	Durin::DObject* Asset = nullptr;
	ASSERT_TRUE(Durin::CreatePackageLeafAssetForTesting(AssetPath, Asset));
	ASSERT_NE(Asset, nullptr);
	ASSERT_TRUE(Durin::SavePackage(Asset->GetPackage()));
	Object.SoftValues[0] = AssetSoftPath;
	State = Durin::InspectSoftObject(Reflection.SoftProperty, &Object, 0);
	EXPECT_EQ(State.State, Durin::ESoftObjectViewState::Loaded);
	EXPECT_EQ(MissingState.Path, MissingPath);
	ASSERT_FALSE(MissingState.AssetDiagnostic.empty());
	EXPECT_EQ(MissingState.Error, Durin::ESoftObjectViewError::Asset);
	EXPECT_EQ(State.LoadedObject, Asset);

	Durin::FSoftObjectProperty MismatchedProperty(
		Durin::FFieldVariant(), Durin::FName("Mismatched"), Durin::EObjectFlags::Transient,
		Durin::EPropertyFlags::Edit, 2, Reflection.SoftProperty->GetOffset(),
		sizeof(FSoftObjectViewValue), Durin::DPackage::StaticClass(),
		&GetMutableSoftObjectViewValue, &GetConstSoftObjectViewValue);
	State = Durin::InspectSoftObject(&MismatchedProperty, &Object, 0);
	EXPECT_EQ(State.State, Durin::ESoftObjectViewState::TypeMismatch);
	ASSERT_FALSE(State.AssetDiagnostic.empty());
	EXPECT_EQ(State.Error, Durin::ESoftObjectViewError::Asset);

	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	EXPECT_FALSE(Object.SoftValues[0].IsValid());
	State = Durin::InspectSoftObject(Reflection.SoftProperty, &Object, 0);
	EXPECT_EQ(State.State, Durin::ESoftObjectViewState::Unloaded);
	EXPECT_EQ(State.LoadedObject, nullptr);
	EXPECT_FALSE(Object.SoftValues[0].IsValid());

	ASSERT_TRUE(Durin::LoadSoftObjectProperty(
		Reflection.SoftProperty, &Object, 0, LoadedObject));
	ASSERT_NE(LoadedObject, nullptr);
	EXPECT_EQ(Missing.Path, MissingPath);
	EXPECT_TRUE(Object.SoftValues[0].IsValid());
	State = Durin::InspectSoftObject(Reflection.SoftProperty, &Object, 0);
	EXPECT_EQ(State.State, Durin::ESoftObjectViewState::Loaded);

	const Durin::FSoftObjectPath AliasSoftPath = MakeSoftObjectPropertyViewPath("AliasXXX");
	const Durin::FPackagePath AliasPath = AliasSoftPath.GetPackagePath();
	Durin::DAssetRedirector* Redirector = nullptr;
	ASSERT_TRUE(Durin::Testing::CreateAssetRedirectorForTests(AliasPath, AssetPath, Redirector));
	ASSERT_TRUE(Durin::SavePackage(Redirector->GetPackage()));
	Durin::TStrongObjectPtr<Durin::DObject> TargetOwner(LoadedObject);
	ASSERT_TRUE(Durin::UnloadPackage(AliasPath));
	Object.SoftValues[0] = AliasSoftPath;
	State = Durin::InspectSoftObject(Reflection.SoftProperty, &Object, 0);
	EXPECT_EQ(State.State, Durin::ESoftObjectViewState::Redirected);
	EXPECT_EQ(State.Path, AliasSoftPath);
	EXPECT_EQ(State.ResolvedPath, AssetSoftPath);
	EXPECT_EQ(State.LoadedObject, LoadedObject);
	EXPECT_EQ(State.Error, Durin::ESoftObjectViewError::None);
	EXPECT_TRUE(State.AssetDiagnostic.empty());
	EXPECT_EQ(Durin::GetSoftObjectStateLabel(State.State), "Redirected");

	TargetOwner.Reset();
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	State = Durin::InspectSoftObject(Reflection.SoftProperty, &Object, 0);
	EXPECT_EQ(State.State, Durin::ESoftObjectViewState::Redirected);
	EXPECT_EQ(State.LoadedObject, nullptr);
	EXPECT_EQ(Durin::FindResidentPackage(AliasPath), nullptr);
	ASSERT_TRUE(Durin::LoadSoftObjectProperty(
		Reflection.SoftProperty, &Object, 0, LoadedObject));
	EXPECT_EQ(LoadedObject->GetPackage()->GetPackagePath(), AssetPath.ToString());
	EXPECT_EQ(Object.SoftValues[0].ToSoftObjectPath(), AliasSoftPath);
	EXPECT_EQ(Durin::FindResidentPackage(AliasPath), nullptr);
	ASSERT_TRUE(Durin::UnloadPackage(AssetPath));
	ASSERT_TRUE(Durin::Testing::RemoveAssetPackagesForTests(std::array{AliasPath, AssetPath}));
}
