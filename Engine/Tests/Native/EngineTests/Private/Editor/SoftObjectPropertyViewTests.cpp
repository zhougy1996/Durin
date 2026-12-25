#include "Editor/PropertyViewTestSupport.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Engine/GameMapsSettings.h"
#include "PropertyEditor/MObjectReference.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MControls.h"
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

TEST(FSoftObjectPropertyViewTests, RetainedPickerCommitsPathBeforeExplicitLoad)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	const auto Path = MakeSoftObjectPropertyViewPath("RetainedPickerAsset");
	const auto Package = Path.GetPackagePath();
	DObject* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Package, Asset));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Package));

	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DGameMapsSettings> Settings(NewObject<DGameMapsSettings>());
	auto Map = MakePropertyHandle(*Settings.Get(), "EditorStartupMap");
	ASSERT_TRUE(Map->IsEditable());
	EXPECT_EQ(Map->SetValue(Path), FPropertyAccess::Fail);
	EXPECT_TRUE(Settings->EditorStartupMap.IsNull());
	EXPECT_FALSE(History->CanUndo());
	EXPECT_EQ(FindResidentPackage(Package), nullptr);
	auto& Reflection = GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> Owner(NewObject<DPropertyViewHostTestObject>());
	FObjectPropertyEdit Binding(MakePropertyHandle(*Owner.Get(), "SoftValues", 0), *Reflection.SoftProperty);
	ASSERT_TRUE(Binding.Read());
	std::string Error;
	auto Row = MObjectReference::Create("Soft", Reflection.SoftProperty->GetExpectedClass(), *Binding.Read(),
		[&](FReferenceValue Next) { EXPECT_TRUE(Binding.Submit(Next, Error)) << Error; },
		[&] { EXPECT_TRUE(Binding.Load(Error)) << Error; },
		[](std::string Message) { ADD_FAILURE() << Message; });
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({500, 300}, 1));
	ASSERT_TRUE(Root.SetContent(Row));
	auto Refresh = [&] {
		Row->Display(*Binding.Read());
		Row->Refresh();
		Root.Update();
	};
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	Refresh();
	ASSERT_TRUE(Key(EKey::Tab) && Key(EKey::Enter));
	Refresh();
	const auto ValueButton = Root.GetFocus();
	ASSERT_TRUE(Key(EKey::Tab));
	ASSERT_TRUE(std::dynamic_pointer_cast<MEditableText>(Root.GetFocus()));
	for (char Ch : std::string_view("RetainedPickerAsset"))
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(Ch)}));
	Refresh();
	ASSERT_TRUE(Key(EKey::Tab));
	ASSERT_TRUE(std::dynamic_pointer_cast<MComboBox>(Root.GetFocus()));
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Enter));
	Refresh();
	ASSERT_EQ(Owner->SoftValues[0].ToSoftObjectPath(), Path);
	ASSERT_EQ(FindResidentPackage(Package), nullptr);
	ASSERT_TRUE(Binding.Read()->bCanLoad);
	ASSERT_TRUE(Key(EKey::Tab) && Key(EKey::Enter));
	Refresh();
	EXPECT_TRUE(Owner->SoftValues[0].IsValid());
	EXPECT_EQ(Root.GetFocus(), ValueButton);
	EXPECT_FALSE(Binding.Read()->bCanLoad);
	EXPECT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(Key(EKey::Tab) && Key(EKey::Enter));
	Refresh();
	ASSERT_TRUE(Owner->SoftValues[0].IsNull());
	EXPECT_EQ(Root.GetFocus(), ValueButton);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Owner->SoftValues[0].ToSoftObjectPath(), Path);
	ASSERT_TRUE(UnloadPackage(Package));
	ASSERT_TRUE(Testing::RemoveAssetPackagesForTests(std::array{Package}));
}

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
