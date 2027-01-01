#include "../MonaTestDrag.h"
#include "Editor/PropertyViewTestSupport.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Engine/GameMapsSettings.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "PropertyEditor/MObjectReference.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MEditableText.h"
#include "PropertyEditor/PropertyReference.h"
#include "Asset/PackageSerialization.h"
#include "Asset/MAssetDragDrop.h"
#include "Asset/Load.h"
#include "Asset/Mutation.h"
#include "Asset/Redirector.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "NativePackageUnloadTestSupport.h"

#include <gtest/gtest.h>

namespace
{
	auto OpenReferenceMenu(Durin::FMonaWidgetRoot& Root, std::string_view Query) -> void
	{
		using namespace Durin;
		auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
		Root.Update();
		ASSERT_TRUE(Key(EKey::Tab) && Key(EKey::Enter));
		Root.Update();
		ASSERT_TRUE(std::dynamic_pointer_cast<MEditableText>(Root.GetFocus()));
		for (char Ch : Query)
			ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(Ch)}));
		Root.Update();
		ASSERT_EQ(Root.GetMenuCount(), 1u);
	}
}

TEST(FSoftObjectPropertyViewTests, ReferenceActionsUseExactAssetsWithoutLoadingAndRejectInvalidInput)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	const auto Path = MakeSoftObjectPropertyViewPath("ActionTarget");
	const auto Package = Path.GetPackagePath();
	DObject* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Package, Asset));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Package));
	Tests::FTestEditorTransactorOwner History;
	auto& Reflection = GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> Owner(NewObject<DPropertyViewHostTestObject>());
	FObjectPropertyEdit Binding(MakePropertyHandle(*Owner.Get(), "SoftValues", 0), *Reflection.SoftProperty);
	std::string Error, Text, Revealed;
	auto Row = MNew<MObjectReference>({.Label = "Reference", .Required = DObject::StaticClass(), .Initial = *Binding.Read(),
		.Assign = [&](FReferenceValue Next) { return Binding.Submit(Next, Error); },
		.Error = [&](std::string Message) { Error = std::move(Message); }, .Actions = {
			.SelectedAssets = [&] { return std::vector{Path.GetAssetPath()}; },
			.RevealAsset = [&](std::string_view Value) { Revealed = Value; return true; },
			.Copy = [&](const std::string& Value) { Text = Value; return true; },
			.Paste = [&] { return std::optional{Text}; }}});
	Durin::Tests::FMonaTestDrag Gesture;
	auto& Root = Gesture.Destination;
	ASSERT_TRUE(Root.SetSurface({500, 300}, 1));
	ASSERT_TRUE(Root.SetContent(Row));
	auto Refresh = [&] { Row->Display(*Binding.Read()); Root.Update(); };
	auto Key = [&](EKey Code, EKeyModFlags Mods = EKeyModFlags::None) {
		return Root.Dispatch({EMonaInput::KeyDown, {}, Code, 0, Mods});
	};
	Refresh();
	ASSERT_TRUE(Key(EKey::Tab) && Key(EKey::Tab));
	ASSERT_EQ(Root.GetFocus()->GetName(), FName("Use Selected"));
	const auto Use = Root.GetFocus();
	ASSERT_TRUE(Key(EKey::Tab) && Key(EKey::Tab));
	ASSERT_EQ(Root.GetFocus()->GetName(), FName("ReferenceActions"));
	const auto Actions = Root.GetFocus();
	for (float Width : {170.f, 500.f})
	{
		ASSERT_TRUE(Root.SetSurface({Width, 300}, 1));
		Root.Update();
		ASSERT_EQ(Root.GetFocus(), Actions);
		const auto Geometry = Actions->GetArrangedGeometry();
		EXPECT_TRUE(Geometry.IsArranged());
		EXPECT_EQ(Geometry.Bounds, Geometry.Clip);
		EXPECT_GT(Geometry.GetLocalSize().x, 0);
		if (Width == 170.f)
		{
			ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Enter));
			Refresh();
			ASSERT_EQ(Owner->SoftValues[0].ToSoftObjectPath(), Path) << Error;
		}
	}
	Use->RequestFocus();
	ASSERT_TRUE(Key(EKey::Tab) && Key(EKey::Enter));
	EXPECT_EQ(Revealed, Path.ToString());
	ASSERT_TRUE(Key(EKey::C, EKeyModFlags::Control));
	EXPECT_EQ(Text, Path.ToString());
	EXPECT_EQ(History->GetQueueLength(), 1u);
	Text = "invalid";
	ASSERT_TRUE(Key(EKey::V, EKeyModFlags::Control));
	EXPECT_FALSE(Error.empty());
	EXPECT_EQ(History->GetQueueLength(), 1u);
	EXPECT_EQ(Owner->SoftValues[0].ToSoftObjectPath(), Path);
	Text = "None";
	ASSERT_TRUE(Key(EKey::V, EKeyModFlags::Control));
	Refresh();
	EXPECT_TRUE(Owner->SoftValues[0].IsNull());
	Text = Path.ToString();
	ASSERT_TRUE(Key(EKey::V, EKeyModFlags::Control));
	EXPECT_EQ(Owner->SoftValues[0].ToSoftObjectPath(), Path);
	ASSERT_TRUE(History->Undo());
	Refresh();
	ASSERT_TRUE(Owner->SoftValues[0].IsNull());
	bool Live = true;
	auto Start = [&] {
		ASSERT_TRUE(Gesture.Start(std::make_shared<FAssetDragDropOp>(Path.GetAssetPath(), [&] { return Live; })));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {10, 10}}));
		EXPECT_TRUE(Owner->SoftValues[0].IsNull());
		EXPECT_FALSE(FindResidentPackage(Package));
	};
	ASSERT_NO_FATAL_FAILURE(Start());
	Root.CancelDragDrop();
	EXPECT_TRUE(Owner->SoftValues[0].IsNull());
	ASSERT_TRUE(Gesture.Start(std::make_shared<FAssetCollectionDragDropOp>(
		std::vector{Path.GetAssetPath()}, [] { return true; })));
	Root.Dispatch({EMonaInput::Move, {10, 10}});
	Root.Dispatch({EMonaInput::Up, {10, 10}});
	EXPECT_TRUE(Owner->SoftValues[0].IsNull());
	ASSERT_NO_FATAL_FAILURE(Start());
	Live = false;
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {10, 10}}));
	EXPECT_TRUE(Owner->SoftValues[0].IsNull());
	Live = true;
	ASSERT_NO_FATAL_FAILURE(Start());
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {10, 10}}));
	EXPECT_EQ(Owner->SoftValues[0].ToSoftObjectPath(), Path);
	EXPECT_FALSE(FindResidentPackage(Package));
	ASSERT_TRUE(History->Undo());
	EXPECT_TRUE(Owner->SoftValues[0].IsNull());
	ASSERT_TRUE(Testing::RemoveAssetPackagesForTests(std::array{Package}));
}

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
	auto Row = MNew<MObjectReference>({.Label = "Soft", .Required = Reflection.SoftProperty->GetReferencedClass(), .Initial = *Binding.Read(),
		.Assign = [&](FReferenceValue Next) { return Binding.Submit(Next, Error); }, .Load = [&] { EXPECT_TRUE(Binding.Load(Error)) << Error; },
		.Error = [](std::string Message) { ADD_FAILURE() << Message; }});
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({500, 300}, 1));
	ASSERT_TRUE(Root.SetContent(Row));
	auto Refresh = [&] {
		Row->Display(*Binding.Read());
		Root.Update();
	};
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	Refresh();
	ASSERT_TRUE(Key(EKey::Tab));
	const auto ValueButton = Root.GetFocus();
	const auto ClosedSize = Row->GetCachedDesiredSize();
	ASSERT_TRUE(Key(EKey::Enter));
	Refresh();
	ASSERT_TRUE(std::dynamic_pointer_cast<MEditableText>(Root.GetFocus()));
	EXPECT_EQ(Row->GetCachedDesiredSize(), ClosedSize);
	ASSERT_TRUE(Key(EKey::Escape));
	Refresh();
	EXPECT_EQ(Root.GetFocus(), ValueButton);
	ASSERT_TRUE(Key(EKey::Enter));
	Refresh();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {2, 2}}));
	EXPECT_EQ(Root.GetMenuCount(), 0u);
	ValueButton->RequestFocus();
	EXPECT_FALSE(History->CanUndo());
	EXPECT_TRUE(Owner->SoftValues[0].IsNull());
	ASSERT_TRUE(Key(EKey::Enter));
	Refresh();
	ASSERT_EQ(Root.GetMenuCount(), 1u);
	ASSERT_TRUE(std::dynamic_pointer_cast<MEditableText>(Root.GetFocus()));
	for (char Ch : std::string_view("RetainedPickerAsset"))
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(Ch)}));
	Refresh();
	ASSERT_TRUE(Key(EKey::Enter));
	EXPECT_EQ(Root.GetMenuCount(), 0u);
	Refresh();
	ASSERT_EQ(Owner->SoftValues[0].ToSoftObjectPath(), Path);
	ASSERT_EQ(FindResidentPackage(Package), nullptr);
	ASSERT_TRUE(Binding.Read()->bCanLoad);
	ASSERT_TRUE(Key(EKey::Tab) && Key(EKey::Enter) && Key(EKey::Enter));
	Refresh();
	EXPECT_TRUE(Owner->SoftValues[0].IsValid());
	EXPECT_EQ(Root.GetFocus(), ValueButton);
	EXPECT_FALSE(Binding.Read()->bCanLoad);
	EXPECT_EQ(Binding.Read()->Label, Path.GetAssetPath().GetAssetName());
	EXPECT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(Key(EKey::Tab) && Key(EKey::Enter) && Key(EKey::Enter));
	Refresh();
	ASSERT_TRUE(Owner->SoftValues[0].IsNull());
	EXPECT_EQ(Root.GetFocus(), ValueButton);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Owner->SoftValues[0].ToSoftObjectPath(), Path);
	ASSERT_TRUE(UnloadPackage(Package));
	ASSERT_TRUE(Binding.Read());
	EXPECT_TRUE(Binding.Read()->bCanLoad);
	ASSERT_TRUE(Testing::RemoveAssetPackagesForTests(std::array{Package}));
}

TEST(FSoftObjectPropertyViewTests, WeakPickerChecksCurrentRowBeforeLoadingAndCommitsThroughHistory)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	const auto Path = MakeSoftObjectPropertyViewPath("WeakPickerTarget");
	const auto Package = Path.GetPackagePath();
	DObject* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Package, Asset));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Package));
	Tests::FTestEditorTransactorOwner History;
	auto& Reflection = GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> Owner(NewObject<DPropertyViewHostTestObject>());
	FObjectPropertyEdit Binding(MakePropertyHandle(*Owner.Get(), "WeakValues", 1), *Reflection.WeakProperty);
	ASSERT_TRUE(Binding.Read());
	bool Current = false;
	std::string Error;
	auto Row = MNew<MObjectReference>({.Label = "Weak", .Required = DObject::StaticClass(), .Initial = *Binding.Read(),
		.Assign = [&](FReferenceValue Next) { return Binding.Submit(Next, Error); },
		.Error = [](std::string Message) { ADD_FAILURE() << Message; },
		.IsCurrent = [&] { return Current; }});
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({500, 300}, 1));
	ASSERT_TRUE(Root.SetContent(Row));
	auto Refresh = [&] { Row->Display(*Binding.Read()); Root.Update(); };
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	Refresh();
	ASSERT_TRUE(Key(EKey::Tab));
	const auto Value = Root.GetFocus();
	ASSERT_TRUE(Key(EKey::Enter));
	Refresh();
	for (char Ch : std::string_view("weakpickertarget"))
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(Ch)}));
	Refresh();
	ASSERT_TRUE(Key(EKey::Enter));
	EXPECT_FALSE(FindResidentPackage(Package));
	EXPECT_FALSE(History->CanUndo());
	Current = true;
	ASSERT_TRUE(Key(EKey::Enter));
	Refresh();
	ASSERT_TRUE(Owner->WeakValues[1].Get()) << Error;
	EXPECT_EQ(Owner->WeakValues[1].Get()->GetObjectPath(), Path.ToString());
	EXPECT_FALSE(Owner->WeakValues[0].Get());
	EXPECT_EQ(Root.GetFocus(), Value);
	EXPECT_EQ(History->GetQueueLength(), 1u);
	Current = false;
	ASSERT_TRUE(Key(EKey::Tab) && Key(EKey::Enter) && Key(EKey::Enter));
	EXPECT_TRUE(Owner->WeakValues[1].Get());
	EXPECT_EQ(History->GetQueueLength(), 1u);
	Current = true;
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Enter));
	Refresh();
	EXPECT_FALSE(Owner->WeakValues[1].Get());
	ASSERT_TRUE(History->Undo());
	EXPECT_TRUE(Owner->WeakValues[1].Get());
	ASSERT_TRUE(History->Redo());
	EXPECT_FALSE(Owner->WeakValues[1].Get());
	ASSERT_TRUE(History->Undo());
	// Transaction records retain replay targets independently of the weak field.
	History->Reset();
	ASSERT_TRUE(Owner->WeakValues[1].Get());
	const auto Unloaded = UnloadPackage(Package);
	ASSERT_TRUE(Unloaded) << Unloaded.error().ToString();
	Refresh();
	EXPECT_EQ(Binding.Read()->Label, "Expired");
	EXPECT_TRUE(Binding.Read()->bCanClear);
	ASSERT_TRUE(Testing::RemoveAssetPackagesForTests(std::array{Package}));
}

TEST(FSoftObjectPropertyViewTests, RemovedCatalogEntryCannotCommitFromAnOpenSoftMenu)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	const auto Package = MakeSoftObjectPropertyViewPath("PickerRemoved").GetPackagePath();
	DObject* Asset = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Package, Asset));
	ASSERT_TRUE(SavePackage(Asset->GetPackage()));
	ASSERT_TRUE(UnloadPackage(Package));
	std::string Error;
	auto Row = MNew<MObjectReference>({.Label = "Soft", .Required = DObject::StaticClass(), .Initial = {FSoftObjectPath{}, "None"},
		.Assign = [](FReferenceValue) { ADD_FAILURE() << "Stale selection reached the property"; return false; },
		.Error = [&](std::string Message) { Error = std::move(Message); }});
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({500, 300}, 1));
	ASSERT_TRUE(Root.SetContent(Row));
	ASSERT_NO_FATAL_FAILURE(OpenReferenceMenu(Root, "PickerRemoved"));
	ASSERT_TRUE(Testing::RemoveAssetPackagesForTests(std::array{Package}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	EXPECT_FALSE(Error.empty());
	EXPECT_FALSE(FindResidentPackage(Package));
}

TEST(FSoftObjectPropertyViewTests, ActorChoicesPreserveHardIdentityAndSoftSubobjectPath)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	const auto Package = MakeSoftObjectPropertyViewPath("PickerMap").GetPackagePath();
	DWorld* World = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Package, World));
	ASSERT_TRUE(World->InitWorld());
	auto* Owner = World->GetPersistentLevel()->SpawnActor<AActor>("Owner");
	auto* First = World->GetPersistentLevel()->SpawnActor<AActor>("PickedActorFirst");
	ASSERT_TRUE(First);
	auto* Target = World->GetPersistentLevel()->SpawnActor<AActor>("PickedActor");
	ASSERT_TRUE(Owner && Target);
	auto Pick = [&](FReferenceValue& Value) {
		auto Row = MNew<MObjectReference>({.Label = "Actor", .Required = AActor::StaticClass(), .Initial = {Value, "None"},
			.Assign = [&](FReferenceValue Next) { Value = Next; return true; },
			.Error = [](std::string Message) { ADD_FAILURE() << Message; }, .ContextActor = TObjectKey<AActor>(Owner)});
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({500, 300}, 1));
		ASSERT_TRUE(Root.SetContent(Row));
		ASSERT_NO_FATAL_FAILURE(OpenReferenceMenu(Root, "pickedactor"));
		if (std::holds_alternative<FSoftObjectPath>(Value))
		{
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Down}));
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
		}
		else
		{
			const auto Search = Root.GetFocus()->GetArrangedGeometry().Bounds;
			const FVector2f Point{Search.Min.x + 30, Search.Max.y + 25};
			ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Point}));
			Root.Update();
			ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, Point}));
		}
		EXPECT_EQ(Root.GetMenuCount(), 0u);
	};
	FReferenceValue Hard = FObjectKey{};
	FReferenceValue Soft = FSoftObjectPath{};
	ASSERT_NO_FATAL_FAILURE(Pick(Hard));
	ASSERT_NO_FATAL_FAILURE(Pick(Soft));
	EXPECT_EQ(std::get<FObjectKey>(Hard).ResolveObjectPtr(), First);
	EXPECT_EQ(std::get<FSoftObjectPath>(Soft).ToString(), Target->GetObjectPath());

	auto& Reflection = GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> Host(NewObject<DPropertyViewHostTestObject>());
	Host->WeakValues[0] = Target;
	auto Binding = std::make_shared<FObjectPropertyEdit>(MakePropertyHandle(*Host.Get(), "WeakValues", 0), *Reflection.WeakProperty);
	auto Initial = Binding->Read();
	ASSERT_TRUE(Initial);
	EXPECT_EQ(Initial->Label, Target->GetActorLabel());
	ASSERT_TRUE(Target->SetActorLabel("Camera View"));
	ASSERT_TRUE(Binding->Read());
	EXPECT_EQ(Binding->Read()->Label, "Camera View");
	World->CleanupWorld();
	ASSERT_TRUE(UnloadPackage(Package, EAssetPackageUnloadPolicy::DiscardUnsaved));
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
