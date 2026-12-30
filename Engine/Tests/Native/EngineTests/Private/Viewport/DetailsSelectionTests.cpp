#include "Editor/DetailRowTestSupport.h"
#include "MonaPublicationChecks.h"
#include "Panels/DetailsPanelTargeting.h"
#include "Math/Operations.h"
#include "Framework/Commands/InputBindingManager.h"
#include "Widgets/MListView.h"
#include "Widgets/MTreeView.h"
#include "Widgets/MControls.h"
#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/MonaDetailsView.h"
#include "PropertyEditor/DetailRowLayout.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "PropertyEditor/PropertyHandle.h"
#include "Actors/SceneOutlinerDragDrop.h"
#include "EditorSupportDelegates.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Components/CameraComponent.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SkyLightComponent.h"
#include "WorldPartition/WorldPartitionStreamingSourceComponent.h"
#include "Texture/TextureCube.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MColorPicker.h"
#include "Widgets/MTableView.h"
#include "Editor/EditorActorSubsystemTestSupport.h"
#include "Editor/PlayWorldCommands.h"
#include "Panels/WorldOutlinerHierarchy.h"
#include "Panels/WorldOutlinerRowSelection.h"
#include "Panels/WorldOutlinerTreeSelection.h"
#include "Actors/SceneOutlinerDropTarget.h"
#include "Workspace/ActorHierarchyDropTarget.h"
#include "DObject/Package.h"

#include "Components/ActorComponent.h"
#include "Components/SceneComponent.h"
#include "DObject/Property.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Framework/Commands/UICommandList.h"
#include "Workspace/LevelEditorContext.h"
#include "DObject/DObjectGlobals.h"

#include <gtest/gtest.h>

namespace
{
	using namespace Durin;

	template<typename T>
	auto FindControl(FMonaWidgetRoot& Root, auto Matches) -> std::shared_ptr<T>
	{
		std::set<std::weak_ptr<MWidget>, std::owner_less<>> Visited;
		while (Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}))
		{
			const auto Focus = Root.GetFocus();
			if (!Focus || !Visited.emplace(Focus).second) break;
			if (auto Field = std::dynamic_pointer_cast<T>(Focus); Field && Matches(*Field)) return Field;
		}
		return {};
	}

	auto BuildComponentLayout(DSceneComponent& Component)
	{
		const auto Layout = CreateDetailLayoutBuilder();
		Layout->ApplyRegisteredCustomizations(&Component);
		Layout->AddDefaultProperties(&Component, false);
		return Layout;
	}
}

TEST(FDetailsPanelTargetingTests, RetainedComponentRequiresSingleExplicitEditableSelection)
{
	using namespace Durin;
	using namespace LevelEditor::DetailsPanelTargeting;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "ComponentRowSelection");
	ASSERT_TRUE(World->InitWorld());
	auto* Level = World->GetPersistentLevel();
	auto* Actor = Level->SpawnActor<AActor>("Owner");
	auto* Other = Level->SpawnActor<AActor>("Other");
	ASSERT_TRUE(Actor && Other);
	auto* Scene = Cast<DSceneComponent>(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Scene"));
	ASSERT_TRUE(Scene);
	LevelEditor::FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	auto& Selection = Context.GetMutableSelectionSet();
	EXPECT_FALSE(ResolveTarget(nullptr, false).SceneComponent());
	Selection.SelectActor(Actor);
	EXPECT_EQ(ResolveTarget(&Selection, false).Actor.ResolveObjectPtr(), Actor);
	EXPECT_FALSE(ResolveTarget(&Selection, false).SceneComponent());
	Selection.SelectComponent(Scene);
	EXPECT_EQ(ResolveTarget(&Selection, false).SceneComponent(), Scene);
	EXPECT_FALSE(ResolveTarget(&Selection, false).bReadOnly);
	EXPECT_TRUE(ResolveTarget(&Selection, true).bReadOnly);
	Scene->SetCreationMethod(EComponentCreationMethod::Generated);
	EXPECT_TRUE(ResolveTarget(&Selection, false).bReadOnly);
	Scene->SetCreationMethod(EComponentCreationMethod::Instance);
	Selection.SetSelectedActors({Actor, Other}, Actor);
	EXPECT_TRUE(ResolveTarget(&Selection, false).bMultiple);
}

TEST(FDetailsPanelTargetingTests, ObjectReferenceRejectsInvalidTargetsAndSupportsUndo)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "ReferenceDetailsWorld");
	ASSERT_TRUE(World->InitWorld());
	auto* Actor = World->GetPersistentLevel()->SpawnActor<AActor>("Owner");
	ASSERT_TRUE(Actor);
	auto* Sky = Cast<DSkyLightComponent>(Actor->AddInstanceComponent(DSkyLightComponent::StaticClass(), "Sky"));
	ASSERT_TRUE(Sky);
	TStrongObjectPtr<DTextureCube> First(NewObject<DTextureCube>());
	TStrongObjectPtr<DTextureCube> Second(NewObject<DTextureCube>());
	const auto Layout = BuildComponentLayout(*Sky);
	auto Fields = Durin::Tests::PropertyRows(Layout);
	const auto It = std::ranges::find(Fields, Sky->GetClass()->FindPropertyByName("TextureCube"), &FDetailPropertyBinding::GetMemberProperty);
	ASSERT_NE(It, Fields.end());
	auto Binding = std::get<std::shared_ptr<FObjectPropertyEdit>>(It->Binding);
	ASSERT_TRUE(std::get<FObjectKey>(Binding->Read()->Value).IsNull());
	std::string Error;
	EXPECT_FALSE(Binding->Submit(FObjectKey(Actor), Error));
	EXPECT_FALSE(Error.empty());
	auto* Retired = NewObject<DTextureCube>();
	const FObjectKey Stale(Retired);
	MarkObjectHierarchyAsGarbage(Retired);
	ASSERT_FALSE(Stale.ResolveObjectPtr());
	EXPECT_FALSE(Binding->Submit(Stale, Error));
	EXPECT_FALSE(History->CanUndo());
	ASSERT_TRUE(Binding->Submit(FObjectKey(First.Get()), Error)) << Error;
	ASSERT_TRUE(Binding->Submit(FObjectKey(Second.Get()), Error)) << Error;
	EXPECT_EQ(Sky->GetTextureCube(), Second.Get());
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(std::get<FObjectKey>(Binding->Read()->Value), FObjectKey(First.Get()));
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(History->GetQueueLength(), 2u);

	ASSERT_TRUE(It->GetHandle()->CanResetToDefault());
	ASSERT_TRUE(It->GetHandle()->ResetToDefault().value_or(false));
	EXPECT_FALSE(Sky->GetTextureCube());
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Sky->GetTextureCube(), Second.Get());
}

TEST(FDetailsPanelTargetingTests, ConditionsGateWritesAndResetAtSubmission)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DDirectionalLightComponent> Light(NewObject<DDirectionalLightComponent>());
	auto Index = MakePropertyHandle(*Light.Get(), "AtmosphereSunLightIndex");
	auto Strength = MakePropertyHandle(*Light.Get(), "CloudShadowStrength");
	EXPECT_EQ(Strength->GetEditState(), EPropertyEditState::Hidden);
	EXPECT_EQ(Strength->SetValue(0.5f), FPropertyAccess::Fail);
	Light->SetCastCloudShadows(true);
	ASSERT_EQ(Strength->GetEditState(), EPropertyEditState::Editable);
	EXPECT_FALSE(Strength->CanResetToDefault());
	ASSERT_EQ(Strength->SetValue(0.5f), FPropertyAccess::Success);
	ASSERT_TRUE(Strength->CanResetToDefault());
	Light->SetCastCloudShadows(false);
	EXPECT_FALSE(Strength->CanResetToDefault());
	EXPECT_FALSE(Strength->ResetToDefault().has_value());
	Light->SetAtmosphereSunLight(false, 0);
	EXPECT_EQ(Index->GetEditState(), EPropertyEditState::ConditionDisabled);
	EXPECT_FALSE(Index->IsEditable());
	EXPECT_EQ(Index->SetValue(1), FPropertyAccess::Fail);
	Light->SetCastCloudShadows(true);
	ASSERT_TRUE(Strength->ResetToDefault().value_or(false));
	EXPECT_FALSE(Strength->ResetToDefault().value_or(true));
	EXPECT_EQ(History->GetQueueLength(), 2u);
	ASSERT_TRUE(History->Undo());
	float Value = 0;
	ASSERT_EQ(Strength->GetValue(Value), FPropertyAccess::Success);
	EXPECT_EQ(Value, 0.5f);
	ASSERT_TRUE(History->Redo());
	ASSERT_EQ(Strength->GetValue(Value), FPropertyAccess::Success);
	EXPECT_EQ(Value, 1.f);
	auto Toggle = MakePropertyHandle(*Light.Get(), "bCastCloudShadows");
	ASSERT_TRUE(Toggle->ResetToDefault().value_or(false));
	EXPECT_EQ(Strength->GetEditState(), EPropertyEditState::Hidden);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Strength->GetEditState(), EPropertyEditState::Editable);
}

TEST(FDetailsPanelTargetingTests, ModifiedFilterTracksHiddenConditionsAndUndo)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DDirectionalLightComponent> Light(NewObject<DDirectionalLightComponent>());
	auto View = CreateDetailView({.CustomizeLayout = [](IDetailLayoutBuilder& Layout) {
		Layout.ReplaceDefaultProperties();
		Layout.EditCategory("Cloud").AddProperty(Layout.GetProperty("CloudShadowStrength"));
	}});
	View->SetObject(Light.Get());
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({585, 500}, 1));
	ASSERT_TRUE(Root.SetContent(View->AsWidget()));
	auto Refresh = [&] { Root.TickWidgets(); Root.Update(); };
	Refresh();
	auto Modified = FindControl<MButton>(Root, [](auto& Button) { return Button.GetName() == FName("Modified"); });
	ASSERT_TRUE(Modified);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	auto FindStrength = [&] {
		Refresh();
		View->FocusSearch();
		return FindControl<MNumericDrag>(Root, [](auto&) { return true; });
	};
	Light->SetCastCloudShadows(true);
	EXPECT_FALSE(FindStrength());
	auto Strength = MakePropertyHandle(*Light.Get(), "CloudShadowStrength");
	ASSERT_EQ(Strength->SetValue(0.5f), FPropertyAccess::Success);
	ASSERT_TRUE(FindStrength());
	Light->SetCastCloudShadows(false);
	EXPECT_FALSE(FindStrength());
	Light->SetCastCloudShadows(true);
	ASSERT_TRUE(FindStrength());
	ASSERT_TRUE(History->Undo());
	EXPECT_FALSE(FindStrength());
	ASSERT_TRUE(History->Redo());
	ASSERT_TRUE(FindStrength());
	View->Close();
}

TEST(FDetailsPanelTargetingTests, CombinedTransformResetUsesEachDefaultAndOneUndoPerGroup)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DSceneComponent> A(NewObject<DSceneComponent>());
	TStrongObjectPtr<DSceneComponent> B(NewObject<DSceneComponent>());
	A->SetFlags(EObjectFlags::Transactional);
	B->SetFlags(EObjectFlags::Transactional);
	const auto ScaleA = A->GetRelativeScale3D();
	const auto ScaleB = B->GetRelativeScale3D();
	const auto RotationA = A->GetRelativeRotation();
	const auto RotationB = B->GetRelativeRotation();
	A->SetRelativeScale3D({-2, 3, 4});
	B->SetRelativeScale3D({7, 5, 1});
	A->SetRelativeRotation(Math::MakeQuaternionFromEulerDegrees({13., -11., 23.}));
	const auto Rotated = A->GetRelativeRotation();
	DObject* Objects[]{A.Get(), B.Get()};
	auto Scale = MakePropertyHandle(Objects, "RelativeScale3D");
	auto Rotation = MakePropertyHandle(Objects, "RelativeRotation");
	ASSERT_TRUE(Scale && Rotation);
	ASSERT_TRUE(Scale->CanResetToDefault());
	ASSERT_TRUE(Scale->ResetToDefault().value_or(false));
	EXPECT_EQ(A->GetRelativeScale3D(), ScaleA);
	EXPECT_EQ(B->GetRelativeScale3D(), ScaleB);
	EXPECT_EQ(A->GetRelativeRotation(), Rotated);
	EXPECT_FALSE(Scale->CanResetToDefault());
	EXPECT_FALSE(Scale->ResetToDefault().value_or(true));
	ASSERT_TRUE(Rotation->ResetToDefault().value_or(false));
	EXPECT_EQ(A->GetRelativeRotation(), RotationA);
	EXPECT_EQ(B->GetRelativeRotation(), RotationB);
	ASSERT_EQ(History->GetQueueLength(), 2u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(A->GetRelativeRotation(), Rotated);
	EXPECT_EQ(A->GetRelativeScale3D(), ScaleA);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(A->GetRelativeScale3D(), FVector3(-2, 3, 4));
	EXPECT_EQ(B->GetRelativeScale3D(), FVector3(7, 5, 1));
}

TEST(FDetailsPanelTargetingTests, SkyRefreshConditionRechecksTheLiveOwnerBeforePublishing)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DSkyLightComponent> Sky(NewObject<DSkyLightComponent>());
	TStrongObjectPtr<DSkyLightComponent> Other(NewObject<DSkyLightComponent>());
	auto Interval = MakePropertyHandle(*Sky.Get(), "RefreshInterval");
	auto OtherInterval = MakePropertyHandle(*Other.Get(), "RefreshInterval");
	EXPECT_EQ(Interval->GetEditState(), EPropertyEditState::ConditionDisabled);
	Sky->SetSource(ESkyLightSourceMode::CapturedSky, nullptr);
	ASSERT_TRUE(Interval->IsEditable());
	EXPECT_FALSE(OtherInterval->IsEditable());
	ASSERT_EQ(Interval->SetValue(2.f), FPropertyAccess::Success);
	ASSERT_TRUE(Interval->CanResetToDefault());
	auto Automatic = MakePropertyHandle(*Sky.Get(), "bAutomaticRefresh");
	ASSERT_EQ(Automatic->SetValue(false), FPropertyAccess::Success);
	EXPECT_EQ(Interval->GetEditState(), EPropertyEditState::ConditionDisabled);
	EXPECT_EQ(Interval->SetValue(3.f), FPropertyAccess::Fail);
	EXPECT_FALSE(Interval->ResetToDefault().has_value());
	EXPECT_EQ(History->GetQueueLength(), 2u);
	auto Check = [&](float Expected, bool Enabled) {
		float Value = 0;
		ASSERT_EQ(Interval->GetValue(Value), FPropertyAccess::Success);
		EXPECT_EQ(Value, Expected);
		EXPECT_EQ(Interval->IsEditable(), Enabled);
	};
	Check(2.f, false);
	ASSERT_TRUE(History->Undo());
	Check(2.f, true);
	ASSERT_TRUE(History->Undo());
	Check(1.f, true);
	ASSERT_TRUE(History->Redo());
	Check(2.f, true);
	ASSERT_TRUE(History->Redo());
	Check(2.f, false);
}

TEST(FDetailsPanelTargetingTests, RetainedProjectionHonorsLayoutTransientPolicy)
{
	using namespace Durin;
	TStrongObjectPtr<DSkyLightComponent> Light(NewObject<DSkyLightComponent>());
	const auto* Field = Light->GetClass()->FindPropertyByName("bMeasureGPUTime");
	ASSERT_NE(Field, nullptr);
	auto HasDiagnostic = [&](bool IncludeTransient) {
		auto Layout = CreateDetailLayoutBuilder();
		Layout->AddDefaultProperties(Light.Get(), IncludeTransient);
		return std::ranges::any_of(Durin::Tests::PropertyRows(Layout),
			[Field](const auto& Row) { return Row.GetMemberProperty() == Field; });
	};
	EXPECT_TRUE(HasDiagnostic(true));
	EXPECT_FALSE(HasDiagnostic(false));
}

TEST(FDetailsPanelTargetingTests, PropertyMenuScrollsPastDisabledEntriesAndRetiresWithItsRow)
{
	using namespace Durin;
	TStrongObjectPtr<DDirectionalLightComponent> Light(NewObject<DDirectionalLightComponent>());
	std::string Copied;
	auto View = CreateDetailView({.BuildHeader = [&](const auto&) {
		return FDetailsViewHeader{.ReferenceActions = {
			.Copy = [&](const std::string& Text) { Copied = Text; return true; },
			.Paste = [] { return std::optional<std::string>{}; }}};
	}});
	View->SetObject(Light.Get());
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({360, 900}, 1));
	Root.SetPopupWorkArea(FMonaRect{{0, 0}, {360, 100}});
	ASSERT_TRUE(Root.SetContent(View->AsWidget()));
	Root.TickWidgets();
	Root.Update();
	auto Picker = FindControl<MColorPicker>(Root, [](auto&) { return true; });
	ASSERT_TRUE(Picker);
	auto Open = [&] {
		const auto Bounds = Picker->GetArrangedGeometry().Clip;
		const auto Point = (Bounds.Min + Bounds.Max) * .5f;
		Root.Dispatch({EMonaInput::RightDown, Point});
		Root.Dispatch({EMonaInput::RightUp, Point});
		Root.Update();
		ASSERT_EQ(Root.GetMenuCount(), 1u);
		const auto Popup = Root.GetPopupLayer().Bounds;
		EXPECT_LE(Popup.Max.y - Popup.Min.y, 80.f);
	};
	ASSERT_NO_FATAL_FAILURE(Open());
	Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Down});
	Root.Update();
	Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter});
	EXPECT_FALSE(Copied.empty());
	EXPECT_EQ(Root.GetFocus(), Picker);
	ASSERT_NO_FATAL_FAILURE(Open());
	View->SetObject(nullptr);
	Root.TickWidgets();
	Root.Update();
	EXPECT_EQ(Root.GetMenuCount(), 0u);
}

TEST(FDetailsPanelTargetingTests, ColorPreviewPreservesHiddenAlphaAndEscapeRestoresWithoutHistory)
{
	using namespace Durin;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DDirectionalLightComponent> Light(NewObject<DDirectionalLightComponent>());
	Light->SetFlags(EObjectFlags::Transactional);
	const FLinearColor Original(1, 1, 1, .375f);
	auto Color = PropertyEditor::MakePropertyHandle(*Light.Get(), "Color");
	ASSERT_TRUE(Color);
	ASSERT_EQ(Color->SetValue(Original), PropertyEditor::FPropertyAccess::Success);
	const auto Count = History->GetQueueLength();
	FLinearColor Current;
	auto View = CreateDetailView({});
	View->SetObject(Light.Get());
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({210, 900}, 1));
	Root.SetPopupWorkArea(FMonaRect{{0, 0}, {210, 900}});
	ASSERT_TRUE(Root.SetContent(View->AsWidget()));
	auto Refresh = [&] { Root.TickWidgets(); Root.Update(); };
	Refresh();
	auto Picker = FindControl<MColorPicker>(Root, [](auto&) { return true; });
	ASSERT_TRUE(Picker);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	Refresh();
	ASSERT_EQ(Root.GetMenuCount(), 1u);
	const auto Bounds = Root.GetPopupLayer().Bounds;
	ASSERT_LE(Bounds.Max.x, 210.f);
	const auto Point = Bounds.Min + FVector2f{70, 50};
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Point}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, Point}));
	Refresh();
	ASSERT_EQ(Color->GetValue(Current), PropertyEditor::FPropertyAccess::Success);
	EXPECT_NE(Current, Original);
	EXPECT_EQ(Current.A, Original.A);
	EXPECT_EQ(Root.GetPopupLayer().Bounds.Min, Bounds.Min);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape}));
	Refresh();
	EXPECT_EQ(Root.GetMenuCount(), 0u);
	ASSERT_EQ(Color->GetValue(Current), PropertyEditor::FPropertyAccess::Success);
	EXPECT_EQ(Current, Original);
	EXPECT_EQ(History->GetQueueLength(), Count);
}

TEST(FDetailsPanelTargetingTests, ContainerResizePreservesSiblingDraftAndSubscription)
{
	using namespace Durin;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	Camera->SetFlags(EObjectFlags::Transactional);
	auto& Settings = Camera->PostProcessSettings;
	Settings.ExposureEV = 3.25f;
	auto View = CreateDetailView({});
	View->SetObject(Camera.Get());
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({640, 900}, 1));
	ASSERT_TRUE(Root.SetContent(View->AsWidget()));
	auto Refresh = [&] { Root.TickWidgets(); Root.Update(); };
	Refresh();
	auto Exposure = FindControl<MNumericDrag>(Root, [](auto& Number) { return Number.GetNumber() == 3.25; });
	ASSERT_TRUE(Exposure);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	Refresh();
	ASSERT_TRUE(Exposure->IsEditingText());
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = '8'}));
	const auto Focus = Root.GetFocus();
	Settings.WeightedBlendables.resize(1);
	Refresh();
	ASSERT_TRUE(Exposure->IsMounted());
	EXPECT_TRUE(Exposure->IsEditingText());
	EXPECT_EQ(Root.GetFocus(), Focus);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	Refresh();
	EXPECT_EQ(Settings.ExposureEV, 8.f);
	EXPECT_EQ(Exposure->GetNumber(), 8.);
	auto Actions = FindControl<SMenuAnchor>(Root, [](auto& Menu) { return Menu.GetName() == FName("ArrayElementActions"); });
	ASSERT_TRUE(Actions);
	Settings.WeightedBlendables.clear();
	Refresh();
	EXPECT_FALSE(Actions->IsMounted());
	EXPECT_TRUE(Exposure->IsMounted());
	ASSERT_TRUE(History->Undo());
	Refresh();
	EXPECT_TRUE(Exposure->IsMounted());
	EXPECT_EQ(Exposure->GetNumber(), 3.25);
	Durin::Tests::CheckMonaUpdates(Root, [&](int I) {
		EXPECT_TRUE(Root.SetFocus(Exposure));
		EXPECT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, I % 2 ? EKey::Left : EKey::Right}));
		return FVector2f{640, 900};
	}, [&](int I) {
		EXPECT_EQ(Settings.ExposureEV, Exposure->GetNumber());
		if (I % 2) EXPECT_NEAR(Settings.ExposureEV, 3.25, .001);
		else EXPECT_GT(Settings.ExposureEV, 3.25);
	});
	View->Close();
}

TEST(FDetailsPanelTargetingTests, ScrollingAwayCancelsDragAndRemountReadsCurrentValue)
{
	using namespace Durin;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	Camera->SetFlags(EObjectFlags::Transactional);
	auto& Settings = Camera->PostProcessSettings;
	Settings.ExposureEV = 3.25f;
	Settings.WeightedBlendables.resize(64);
	auto View = CreateDetailView({});
	View->SetObject(Camera.Get());
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({585, 500}, 1));
	ASSERT_TRUE(Root.SetContent(View->AsWidget()));
	Root.TickWidgets();
	Root.Update();
	auto Exposure = FindControl<MNumericDrag>(Root, [](auto& Number) { return Number.GetNumber() == 3.25; });
	ASSERT_TRUE(Exposure);
	std::shared_ptr<MTreeView> Tree;
	for (auto Parent = Exposure->GetParent(); Parent && !Tree; Parent = Parent->GetParent())
		Tree = std::dynamic_pointer_cast<MTreeView>(Parent);
	ASSERT_TRUE(Tree);
	Root.Update();
	const auto Point = Exposure->GetArrangedGeometry().Clip.Min + FVector2f{5, 5};
	Root.Dispatch({EMonaInput::Down, Point});
	Root.Dispatch({EMonaInput::Move, Point + FVector2f{30, 0}});
	ASSERT_TRUE(Root.GetCapture());
	ASSERT_NE(Settings.ExposureEV, 3.25f);
	Tree->SetScrollOffset(Tree->GetScrollMetrics().MaxOffset());
	Root.Update();
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_EQ(Settings.ExposureEV, 3.25f);
	EXPECT_EQ(History->GetQueueLength(), 0u);
	EXPECT_FALSE(Exposure->IsMounted());
	std::weak_ptr<MNumericDrag> Released = Exposure;
	Exposure.reset();
	EXPECT_TRUE(Released.expired());
	Settings.ExposureEV = 2.75f;
	Tree->SetScrollOffset(0);
	Root.Update();
	View->FocusSearch();
	Root.Update();
	EXPECT_TRUE(FindControl<MNumericDrag>(Root, [](auto& Number) { return Number.GetNumber() == 2.75; }));
	View->Close();
}

TEST(FDetailsPanelTargetingTests, RebuildAndSearchPreserveSiblingFocusAndRetireStaleActions)
{
	using namespace Durin;
	TStrongObjectPtr<DSceneComponent> Component(NewObject<DSceneComponent>());
	IDetailLayoutBuilder* Layout = nullptr;
	std::shared_ptr<MWidget> First, Second;
	std::function<bool()> Current;
	auto View = CreateDetailView({.CustomizeLayout = [&](IDetailLayoutBuilder& Builder) {
		Layout = &Builder;
		auto& Category = Builder.EditCategory("Probe");
		Category.AddCustomRow("Keep").WholeRowContent([&](const FDetailWidgetContext& Context) {
			return First = Context.Button("Keep", [] {});
		});
		Category.AddCustomRow("Other").WholeRowContent([&](const FDetailWidgetContext& Context) {
			Current = Context.IsCurrent;
			return Second = Context.Button("Other", [] {});
		});
	}});
	View->SetObject(Component.Get());
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({640, 900}, 1));
	ASSERT_TRUE(Root.SetContent(View->AsWidget()));
	auto Refresh = [&] { Root.TickWidgets(); Root.Update(); };
	Refresh();
	ASSERT_TRUE(Layout && First && Second);
	const auto Roots = Layout->GetFilteredRootTreeNodes();
	const auto Category = std::ranges::find_if(Roots, [](const auto& Node) { return Node->GetGroup().Label == "Probe"; });
	ASSERT_NE(Category, Roots.end());
	FDetailTreeNodes Children;
	(*Category)->GetChildren(Children);
	ASSERT_EQ(Children.size(), 2u);
	auto Target = Children.back();
	const auto Retired = Current;
	ASSERT_TRUE(Retired());
	First->RequestFocus();
	Target->RequestRebuildChildren();
	Target->RequestRebuildChildren();
	Refresh();
	ASSERT_TRUE(Second->IsMounted());
	EXPECT_FALSE(Retired());
	EXPECT_TRUE(Current());
	EXPECT_EQ(Root.GetFocus(), First);
	View->FocusSearch();
	Root.Update();
	auto Search = std::dynamic_pointer_cast<ITextInputMethodContext>(Root.GetFocus());
	ASSERT_TRUE(Search);
	Search->SetMarkedText("中文", {2});
	Refresh();
	EXPECT_TRUE(Second->IsMounted());
	Search->CancelComposition();
	Search->SetMarkedText("k", {1});
	const auto BeforeFilter = Current;
	Search->CommitText("k");
	Refresh();
	EXPECT_FALSE(Second->IsMounted());
	EXPECT_FALSE(BeforeFilter());
	EXPECT_TRUE(First->IsMounted());
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Backspace}));
	Refresh();
	EXPECT_TRUE(Current());
	EXPECT_FALSE(BeforeFilter());
	EXPECT_TRUE(Second->IsMounted());
	View->Close();
}


TEST(FDetailsPanelTargetingTests, CustomRowsAreRealizedOnlyInsideExpandedViewport)
{
	using namespace Durin;
	TStrongObjectPtr<DSceneComponent> Owner(NewObject<DSceneComponent>());
	int Created = 0;
	std::function<bool()> Current;
	auto View = CreateDetailView({.CustomizeLayout = [&](IDetailLayoutBuilder& Layout) {
		Layout.ReplaceDefaultProperties();
		auto& Group = Layout.EditCategory("Large");
		Group.SetInitiallyCollapsed(true);
		for (int I = 0; I < 500; ++I)
			Group.AddCustomRow("Entry").WholeRowContent([&](const FDetailWidgetContext& Context) {
				++Created;
				Current = Context.IsCurrent;
				return Context.Button("Entry", [] {});
			});
	}});
	View->SetObject(Owner.Get());
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({585, 500}, 1));
	ASSERT_TRUE(Root.SetContent(View->AsWidget()));
	auto Refresh = [&] { Root.TickWidgets(); Root.Update(); };
	Refresh();
	EXPECT_EQ(Created, 0);
	View->FocusSearch();
	Root.Update();
	auto Heading = FindControl<MButton>(Root, [](auto& Button) { return Button.GetName() == FName("DetailsGroup"); });
	ASSERT_TRUE(Heading);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	Refresh();
	ASSERT_GT(Created, 0);
	EXPECT_LT(Created, 500);
	ASSERT_TRUE(Root.SetFocus(Heading));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	Refresh();
	EXPECT_FALSE(Current());
	View->Close();
}

TEST(FDetailsPanelTargetingTests, DuplicateRowsRetireTogetherWhenSelectionChangesBeforeLayout)
{
	using namespace Durin;
	TStrongObjectPtr<DSceneComponent> First(NewObject<DSceneComponent>());
	TStrongObjectPtr<DSceneComponent> Second(NewObject<DSceneComponent>());
	std::array<std::function<bool()>, 2> Current;
	std::array<std::weak_ptr<MWidget>, 2> Controls;
	auto View = CreateDetailView({.CustomizeLayout = [&](IDetailLayoutBuilder& Layout) {
		Layout.ReplaceDefaultProperties();
		auto& Group = Layout.EditCategory("Probe");
		for (size_t I = 0; I < Controls.size(); ++I)
			Group.AddCustomRow("Same").WholeRowContent([&, I](const FDetailWidgetContext& Context) {
				Current[I] = Context.IsCurrent;
				auto Control = Context.Button("Same", [] {});
				Controls[I] = Control;
				return Control;
			});
	}});
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({585, 500}, 1));
	ASSERT_TRUE(Root.SetContent(View->AsWidget()));
	View->SetObject(First.Get());
	Root.TickWidgets();
	Root.Update();
	auto A = Controls[0].lock(), B = Controls[1].lock();
	ASSERT_TRUE(A && B && A != B && A->IsMounted() && B->IsMounted());
	const auto Previous = Current;
	ASSERT_TRUE(Previous[0]() && Previous[1]());
	View->ForceRefresh();
	Root.TickWidgets();
	View->SetObject(Second.Get());
	EXPECT_FALSE(Previous[0]());
	EXPECT_FALSE(Previous[1]());
	Root.TickWidgets();
	Root.Update();
	EXPECT_FALSE(A->IsMounted());
	EXPECT_FALSE(B->IsMounted());
	ASSERT_TRUE(Current[0]() && Current[1]());
	View->Close();
	EXPECT_FALSE(Current[0]());
	EXPECT_FALSE(Current[1]());
}

TEST(FDetailsPanelTargetingTests, CategoryExpansionSurvivesDetailsRebuild)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DSceneComponent> Component(NewObject<DSceneComponent>());
	auto View = CreateDetailView({});
	View->SetObject(Component.Get());
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({640, 900}, 1));
	ASSERT_TRUE(Root.SetContent(View->AsWidget()));
	auto Refresh = [&] {
		Root.TickWidgets();
		Root.Update();
	};
	auto ToggleCategory = [&] {
		View->FocusSearch();
		Root.Update();
		ASSERT_TRUE(FindControl<MButton>(Root, [](auto& Button) { return Button.GetName() == FName("DetailsGroup"); }));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
		Refresh();
	};
	auto HasTransform = [&] {
		return FindControl<MNumericDrag>(Root, [](auto&) { return true; }) != nullptr;
	};
	Refresh();
	ASSERT_TRUE(HasTransform());
	ToggleCategory();
	EXPECT_FALSE(HasTransform());
	View->ForceRefresh();
	Refresh();
	EXPECT_FALSE(HasTransform());
	ToggleCategory();
	EXPECT_TRUE(HasTransform());
	View->Close();
}

TEST(FDetailsPanelTargetingTests, TransformAxesStayAlignedAcrossWidthsAndValueChanges)
{
	using namespace Durin;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DSceneComponent> Scene(NewObject<DSceneComponent>());
	Scene->SetFlags(EObjectFlags::Transactional);
	Scene->SetRelativeLocationAndRotation({0, 12, 0}, Math::MakeQuaternionFromEulerDegrees({0, -45, 0}));
	Scene->SetRelativeScale3D({1, 2, 1});
	auto View = CreateDetailView({});
	View->SetObject(Scene.Get());
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({410, 900}, 1));
	ASSERT_TRUE(Root.SetContent(View->AsWidget()));
	Root.TickWidgets();
	Root.Update();
	auto FindAxis = [&](double Value) {
		return FindControl<MNumericDrag>(Root, [Value](auto& Field) { return std::abs(Field.GetNumber() - Value) < .001; });
	};
	auto Location = FindAxis(12);
	auto Rotation = FindAxis(-45);
	auto Scale = FindAxis(2);
	ASSERT_TRUE(Location);
	ASSERT_TRUE(Rotation);
	ASSERT_TRUE(Scale);
	auto Left = [](const auto& Field) { return Field->GetArrangedGeometry().Bounds.Min.x; };
	const auto Initial = Left(Location);
	auto FindReset = [&] {
		return FindControl<MButton>(Root, [](auto& Button) { return Button.GetName() == FName("ResetToDefault"); });
	};
	ASSERT_TRUE(Root.SetFocus(Location));
	auto LocationReset = FindReset();
	ASSERT_TRUE(LocationReset);
	ASSERT_TRUE(Root.SetFocus(Rotation));
	auto RotationReset = FindReset();
	ASSERT_TRUE(RotationReset);
	ASSERT_NE(LocationReset, RotationReset);
	Scene->SetRelativeLocation({-123456.75, 12, 0});
	Root.TickWidgets();
	Root.Update();
	auto X = FindAxis(-123456.75);
	ASSERT_TRUE(X);
	for (float Width : {410.f, 310.f, 300.f, 240.f, 310.f, 410.f})
	{
		ASSERT_TRUE(Root.SetSurface({Width, 900}, 1));
		Root.TickWidgets();
		Root.Update();
		for (const auto& Field : {X, Location, Rotation, Scale})
			ASSERT_TRUE(Field->GetArrangedGeometry().IsArranged());
		EXPECT_FLOAT_EQ(Left(Location), Left(Rotation));
		EXPECT_FLOAT_EQ(Left(Location), Left(Scale));
		EXPECT_FLOAT_EQ(Left(LocationReset), Left(RotationReset));
		EXPECT_GE(Left(LocationReset), Location->GetArrangedGeometry().Bounds.Max.x);
		if (Width <= 300) EXPECT_FLOAT_EQ(Left(Location), Left(X));
		else EXPECT_GT(Left(Location), Left(X));
		if (Width <= 310) EXPECT_FLOAT_EQ(Left(X->GetParent()), PropertyEditor::DetailContentInset);
		if (Width == 310) EXPECT_LT(Left(Location), Initial);
		if (Width == 410) EXPECT_FLOAT_EQ(Left(Location), Initial);
	}

	// Resizing during a drag must keep capture and finish stacking without another resize.
	const auto Point = Location->GetArrangedGeometry().Clip.Min + FVector2f{5, 5};
	Root.Dispatch({EMonaInput::Down, Point});
	Root.Dispatch({EMonaInput::Move, Point + FVector2f{25, 0}});
	ASSERT_TRUE(Root.GetCapture());
	ASSERT_TRUE(Root.SetSurface({240, 900}, 1));
	Root.TickWidgets();
	Root.Update();
	ASSERT_TRUE(Root.GetCapture());
	Root.Dispatch({EMonaInput::Up, Point + FVector2f{25, 0}});
	Root.TickWidgets();
	Root.Update();
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_FLOAT_EQ(Left(Location), Left(X));
	EXPECT_FLOAT_EQ(Left(Location), Left(Rotation));
	EXPECT_FLOAT_EQ(Left(Location), Left(Scale));
	View->Close();
}

TEST(FDetailsPanelTargetingTests, MixedAxisReusesTheMountedFieldAcrossCommitAndUndo)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DSceneComponent> A(NewObject<DSceneComponent>());
	TStrongObjectPtr<DSceneComponent> B(NewObject<DSceneComponent>());
	A->SetFlags(EObjectFlags::Transactional);
	B->SetFlags(EObjectFlags::Transactional);
	B->SetRelativeLocation({5, 0, 0});
	DObject* Objects[]{A.Get(), B.Get()};
	auto View = CreateDetailView({});
	View->SetObjects(Objects);
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({640, 900}, 1));
	ASSERT_TRUE(Root.SetContent(View->AsWidget()));
	auto Refresh = [&] {
		Root.TickWidgets();
		Root.Update();
	};
	Refresh();
	auto Field = FindControl<MNumericDrag>(Root, [](auto& Number) { return Number.IsUndetermined(); });
	ASSERT_TRUE(Field);
	// Zero matches the first owner and the mixed field's type placeholder.
	// It must still be committed to the other owner through the UI transaction.
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	Refresh();
	ASSERT_TRUE(Field->IsEditingText());
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = '0'}));
	// Reflow the component grid with a draft in progress, then commit on the same field.
	const auto Wide = Field->GetArrangedGeometry().Bounds.Min;
	ASSERT_TRUE(Root.SetSurface({240, 900}, 1));
	Refresh();
	EXPECT_TRUE(Field->IsEditingText());
	EXPECT_LT(Field->GetArrangedGeometry().Bounds.Min.x, Wide.x);
	ASSERT_TRUE(Root.SetSurface({640, 900}, 1));
	Refresh();
	EXPECT_TRUE(Field->IsEditingText());
	EXPECT_FLOAT_EQ(Field->GetArrangedGeometry().Bounds.Min.x, Wide.x);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	Refresh();
	ASSERT_TRUE(Field->IsMounted());
	EXPECT_FALSE(Field->IsUndetermined());
	EXPECT_EQ(Field->GetNumber(), 0.);
	EXPECT_EQ(B->GetRelativeLocation().x, 0.);
	EXPECT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	Refresh();
	ASSERT_TRUE(Field->IsMounted());
	EXPECT_TRUE(Field->IsUndetermined());
	EXPECT_EQ(A->GetRelativeLocation().x, 0.);
	EXPECT_EQ(B->GetRelativeLocation().x, 5.);
	View->Close();
}

TEST(FDetailsPanelTargetingTests, PanelHandoffCancelsSliderBeforePointerRelease)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DSceneComponent> Component(NewObject<DSceneComponent>());
	Component->SetFlags(EObjectFlags::Transactional);
	Component->SetRelativeLocation({37, 0, 0});
	DObject* Objects[]{Component.Get()};
	auto View = CreateDetailView({});
	View->SetObjects(Objects);
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({640, 900}, 1));
	ASSERT_TRUE(Root.SetContent(View->AsWidget()));
	Root.TickWidgets();
	Root.Update();
	auto Field = FindControl<MNumericDrag>(Root, [](auto& Number) { return Number.GetNumber() == 37.; });
	ASSERT_TRUE(Field);
	const auto Bounds = Field->GetArrangedGeometry().Bounds;
	const auto Start = (Bounds.Min + Bounds.Max) * .5f;
	const auto End = Start + FVector2f{24, 0};
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Start}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, End}));
	ASSERT_NE(Component->GetRelativeLocation().x, 37.);
	// Level settles the active transaction before the widget loses capture.
	ASSERT_TRUE(View->FinishActiveEdit(false));
	EXPECT_EQ(Component->GetRelativeLocation().x, 37.);
	Root.Dispatch({EMonaInput::Up, End});
	EXPECT_EQ(Component->GetRelativeLocation().x, 37.);
	EXPECT_EQ(History->GetQueueLength(), 0u);

	Root.TickWidgets();
	Root.Update();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Start}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, End}));
	ASSERT_NE(Component->GetRelativeLocation().x, 37.);
	View->Close();
	Root.Update();
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_EQ(Component->GetRelativeLocation().x, 37.);
	EXPECT_EQ(History->GetQueueLength(), 0u);
}

TEST(FDetailsPanelTargetingTests, SecondaryOwnerNotificationsUpdateMixedChoicesInPlace)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	using FSource = DWorldPartitionStreamingSourceComponent;
	TStrongObjectPtr<FSource> A(NewObject<FSource>());
	TStrongObjectPtr<FSource> B(NewObject<FSource>());
	A->SetFlags(EObjectFlags::Transactional);
	B->SetFlags(EObjectFlags::Transactional);
	B->bForce2D = true;
	B->TargetState = EStreamingSourceTargetState::Loaded;
	DObject* Objects[]{A.Get(), B.Get()};
	auto View = CreateDetailView({});
	View->SetObjects(Objects);
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({640, 900}, 1));
	ASSERT_TRUE(Root.SetContent(View->AsWidget()));
	auto Refresh = [&] {
		Root.TickWidgets();
		Root.Update();
	};
	Refresh();
	auto Check = FindControl<MCheckBox>(Root, [](auto& Box) { return Box.IsUndetermined(); });
	ASSERT_TRUE(Check);
	Root.SetFocus({});
	auto Combo = FindControl<MComboBox>(Root, [](auto& Box) { return !Box.GetSelection(); });
	ASSERT_TRUE(Combo);
	auto Flag = MakePropertyHandle(*B.Get(), "bForce2D");
	auto Mode = MakePropertyHandle(*B.Get(), "TargetState");
	auto FirstMode = MakePropertyHandle(*A.Get(), "TargetState");
	ASSERT_TRUE(Flag && Mode && FirstMode);
	auto Common = FirstMode->Read<FPropertyEnumValue>().Common();
	ASSERT_TRUE(Common);
	ASSERT_EQ(Flag->SetValue(false), FPropertyAccess::Success);
	ASSERT_EQ(Mode->SetValue(*Common), FPropertyAccess::Success);
	Refresh();
	ASSERT_TRUE(Check->IsMounted() && Combo->IsMounted());
	EXPECT_FALSE(Check->IsUndetermined());
	EXPECT_FALSE(Check->IsChecked());
	EXPECT_TRUE(Combo->GetSelection());
	ASSERT_TRUE(History->Undo());
	ASSERT_TRUE(History->Undo());
	Refresh();
	EXPECT_TRUE(Check->IsMounted() && Check->IsUndetermined());
	EXPECT_TRUE(Combo->IsMounted() && !Combo->GetSelection());
	View->Close();
}

TEST(FDetailsPanelTargetingTests, ValueEditorsRespectRowRetirementAndReadOnlyProjection)
{
	using namespace Durin;
	Tests::FTestEditorTransactorOwner History;
	using FSource = DWorldPartitionStreamingSourceComponent;
	TStrongObjectPtr<FSource> A(NewObject<FSource>());
	TStrongObjectPtr<FSource> B(NewObject<FSource>());
	A->SetFlags(EObjectFlags::Transactional);
	B->SetFlags(EObjectFlags::Transactional);
	B->bForce2D = true;
	DObject* Objects[]{A.Get(), B.Get()};
	bool ReadOnly = false;
	int Writes = 0;
	auto View = CreateDetailView({
		.IsReadOnly = [&] { return ReadOnly; },
		.PrepareWrite = [&] { ++Writes; return true; }
	});
	View->SetObjects(Objects);
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({640, 900}, 1));
	ASSERT_TRUE(Root.SetContent(View->AsWidget()));
	auto Refresh = [&] {
		Root.TickWidgets();
		Root.Update();
		Root.SetFocus({});
	};
	auto FindMixed = [&] { return FindControl<MCheckBox>(Root, [](auto& Box) { return Box.IsUndetermined(); }); };
	Refresh();
	auto Old = FindMixed();
	ASSERT_TRUE(Old);

	// An input can reach the old widget before the next tick replaces it.
	View->ForceRefresh();
	ASSERT_TRUE(Old->IsMounted());
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Space}));
	EXPECT_EQ(Writes, 0);
	EXPECT_TRUE(B->bForce2D);

	ReadOnly = true;
	Refresh();
	EXPECT_FALSE(Old->IsMounted());
	EXPECT_FALSE(FindMixed());
	EXPECT_FALSE(FindControl<MNumericDrag>(Root, [](auto&) { return true; }));

	ReadOnly = false;
	Refresh();
	ASSERT_TRUE(FindMixed());
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Space}));
	EXPECT_EQ(Writes, 1);
	EXPECT_FALSE(B->bForce2D);
	EXPECT_EQ(History->GetQueueLength(), 1u);
	View->Close();
}

TEST(FDetailsPanelTargetingTests, DetailsRefreshFollowsMountedVisibleBranch)
{
	using namespace Durin;
	int Builds = 0;
	const auto View = CreateDetailView({.BuildHeader = [&](const auto&) {
		++Builds;
		return FDetailsViewHeader{};
	}});
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({380, 600}, 1));
	auto Panel = MNew<MVerticalBox>({});
	Panel->AddChild(View->AsWidget());
	ASSERT_TRUE(Root.SetContent(Panel));
	Root.TickWidgets();
	EXPECT_EQ(Builds, 1);
	Panel->SetCollapsed(true);
	View->ForceRefresh();
	View->ForceRefresh();
	Root.TickWidgets();
	EXPECT_EQ(Builds, 1);
	Panel->SetCollapsed(false);
	Root.TickWidgets();
	Root.TickWidgets();
	EXPECT_EQ(Builds, 2);
	View->Close();
}

TEST(FDetailsPanelTargetingTests, ClosingViewCancelsRemainingDeferredActions)
{
	using namespace Durin;
	const auto View = CreateDetailView({});
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({380, 600}, 1));
	ASSERT_TRUE(Root.SetContent(View->AsWidget()));
	bool Closed = false;
	View->EnqueueDeferredAction([&] {
		View->Close();
		Closed = true;
	});
	View->EnqueueDeferredAction([] { ADD_FAILURE() << "Action executed after close"; });
	Root.TickWidgets();
	EXPECT_TRUE(Closed);
}

TEST(FDetailsPanelTargetingTests, DefaultsToActorAndPreservesRootlessActorState)
{
	auto* RootlessActor = Durin::NewObject<Durin::AActor>();
	ASSERT_NE(RootlessActor, nullptr);
	auto* LogicComponent = RootlessActor->AddInstanceComponent(Durin::DActorComponent::StaticClass(), "Logic");
	ASSERT_NE(LogicComponent, nullptr);
	ASSERT_EQ(RootlessActor->GetRootComponent(), nullptr);

	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveSelectedComponent(RootlessActor, nullptr), nullptr);
	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveSelectedComponent(RootlessActor, LogicComponent), LogicComponent);

	auto* RootComponent = Durin::Cast<Durin::DSceneComponent>(
		RootlessActor->AddInstanceComponent(Durin::DSceneComponent::StaticClass(), "Root"));
	ASSERT_NE(RootComponent, nullptr);
	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveSelectedComponent(RootlessActor, nullptr), nullptr);
	auto* OtherActor = Durin::NewObject<Durin::AActor>();
	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveSelectedComponent(OtherActor, RootComponent), nullptr);
	Durin::MarkObjectHierarchyAsGarbage(OtherActor);

	ASSERT_TRUE(RootlessActor->DestroyInstanceComponent(RootComponent));
	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveSelectedComponent(RootlessActor, RootComponent), nullptr);

	Durin::MarkObjectHierarchyAsGarbage(RootlessActor);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FLevelEditorContextSelectionTests, ActorSelectionDefaultsToActorAndClearsExplicitComponentTarget)
{
	auto* World = Durin::NewObject<Durin::DWorld>(Durin::GetTransientPackage(), "SharedSelectionWorld");
	EXPECT_TRUE(World->InitWorld());
	auto* Level = World->GetPersistentLevel();
	auto* Actor = Level->SpawnActor<Durin::AActor>("SelectedActor");
	ASSERT_NE(Actor, nullptr);
	auto* RootComponent = Durin::Cast<Durin::DSceneComponent>(
		Actor->AddInstanceComponent(Durin::DSceneComponent::StaticClass(), "Root"));
	ASSERT_NE(RootComponent, nullptr);
	Durin::LevelEditor::FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	EXPECT_EQ(Context.GetSelectedComponent(), nullptr);
	Context.GetMutableSelectionSet().SelectComponent(RootComponent);
	Context.GetMutableSelectionSet().SetSelectedActors({Actor}, Actor);
	EXPECT_EQ(Context.GetSelectedComponent(), nullptr);
	Context.GetMutableSelectionSet().SelectComponent(RootComponent);
	Context.GetMutableSelectionSet().ToggleActorSelection(Actor);
	EXPECT_EQ(Context.GetSelectedComponent(), nullptr);
	Context.GetMutableSelectionSet().ToggleActorSelection(Actor);
	EXPECT_EQ(Context.GetSelectedComponent(), nullptr);
	Context.GetMutableSelectionSet().SelectComponent(RootComponent);
	EXPECT_EQ(Context.GetSelectedComponent(), RootComponent);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	EXPECT_EQ(Context.GetSelectedComponent(), nullptr);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	EXPECT_EQ(Context.GetSelectedComponent(), nullptr);

	auto* RootlessActor = Level->SpawnActor<Durin::AActor>("RootlessSelectedActor");
	ASSERT_NE(RootlessActor, nullptr);
	Context.GetMutableSelectionSet().SelectActor(RootlessActor);
	EXPECT_EQ(Context.GetSelectedComponent(), nullptr);
}

TEST(FLevelEditorContextSelectionTests, SharesComponentAndRepairsTypedSubElementSelection)
{
	auto* World = Durin::NewObject<Durin::DWorld>(Durin::GetTransientPackage(), "SharedSelectionWorld");
	EXPECT_TRUE(World->InitWorld());
	auto* Level = World->GetPersistentLevel();
	auto* Actor = Level->SpawnActor<Durin::AActor>("SelectedActor");
	ASSERT_NE(Actor, nullptr);
	auto* Component = Actor->AddInstanceComponent(Durin::DActorComponent::StaticClass(), "SelectedComponent");
	ASSERT_NE(Component, nullptr);
	Durin::LevelEditor::FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	const Durin::LevelEditor::FEditorSubElementSelection Element{Durin::LevelEditor::EEditorSubElementKind::Point, 3};
	Context.ElementSelection.Select(Component, Element);
	Context.SynchronizeWorld(World);
	EXPECT_EQ(Context.GetSelectedComponent(), Component);
	EXPECT_EQ(Context.ElementSelection.GetPrimary(), Element);
	ASSERT_TRUE(Actor->DestroyInstanceComponent(Component));
	Context.SynchronizeWorld(World);
	EXPECT_EQ(Context.GetSelectedComponent(), nullptr);
	EXPECT_FALSE(Context.ElementSelection.GetPrimary().IsValid());
}

TEST(FWorldOutlinerHierarchyTests, CoalescesMembershipAndRejectsRetiredIds)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	using ERefresh = FWorldOutlinerHierarchy::ERefresh;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "OutlinerChangeWorld");
	World->InitWorld();
	auto* Level = World->GetPersistentLevel();
	FWorldOutlinerHierarchy Source;
	ASSERT_EQ(Source.Refresh(Level), ERefresh::Full);
	EXPECT_EQ(Source.Refresh(Level), ERefresh::None);
	auto* A = Level->SpawnActor<AActor>("First");
	auto* B = Level->SpawnActor<AActor>("Second");
	ASSERT_TRUE(A && B);
	ASSERT_EQ(Source.Refresh(Level), ERefresh::Incremental);
	const auto Id = Source.FindId(A);
	ASSERT_NE(Id, 0u);
	Source.SetExpanded(Id, true);
	Source.SetFilter("final");
	ASSERT_TRUE(A->SetActorLabel("Temporary"));
	ASSERT_TRUE(A->SetActorLabel("Final"));
	ASSERT_TRUE(Level->RemoveActor(B));
	EXPECT_EQ(Source.Refresh(Level), ERefresh::Incremental);
	EXPECT_EQ(Source.Refresh(Level), ERefresh::None);
	EXPECT_EQ(Source.Resolve(Id), A);
	EXPECT_EQ(Source.FindId(B), 0u);
	EXPECT_TRUE(Source.GetModel().IsExpanded(Id));
	EXPECT_EQ(Source.GetModel().GetFilter(), "final");
	ASSERT_EQ(Source.GetModel().GetNodes().size(), 1u);
	EXPECT_EQ(Source.GetModel().GetNodes().front().Name, "Final");
	EXPECT_TRUE(Source.GetModel().IsNodeVisible(0));
	FEditorSupportDelegates::ActorHierarchyChanged.Broadcast(*Level, FActorHierarchyChange{});
	ASSERT_EQ(Source.Refresh(Level), ERefresh::Full);
	EXPECT_EQ(Source.FindId(A), Id);
	Source.SetFilter({});
	EXPECT_TRUE(Source.GetModel().IsExpanded(Id));
	ASSERT_TRUE(Level->RemoveActor(A));
	ASSERT_EQ(Source.Refresh(Level), ERefresh::Incremental);
	EXPECT_EQ(Source.Resolve(Id), nullptr);
	ASSERT_TRUE(Level->AddActor(A));
	ASSERT_EQ(Source.Refresh(Level), ERefresh::Incremental);
	const auto Readded = Source.FindId(A);
	ASSERT_NE(Readded, 0u);
	EXPECT_NE(Readded, Id);
	EXPECT_EQ(Source.Resolve(Id), nullptr);
	EXPECT_FALSE(Source.GetModel().IsExpanded(Readded));
	ASSERT_TRUE(A->SetActorLabel("Pending"));
	EXPECT_EQ(Source.Refresh(nullptr), ERefresh::Full);
	EXPECT_TRUE(Source.GetModel().GetNodes().empty());
	EXPECT_EQ(Source.Refresh(nullptr), ERefresh::None);
}

TEST(FWorldOutlinerHierarchyTests, ReplacementBeforeDrainCannotInheritRetiredRow)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	TStrongObjectPtr<DWorld> World(NewObject<DWorld>(GetTransientPackage(), "OutlinerReplacementWorld"));
	World->InitWorld();
	auto* Level = World->GetPersistentLevel();
	auto* Actor = Level->SpawnActor<AActor>("Original");
	ASSERT_TRUE(Actor);
	ASSERT_TRUE(Actor->SetActorLabel("Twin"));
	const TObjectKey<AActor> Original(Actor);
	FWorldOutlinerHierarchy Source;
	Source.Refresh(Level);
	const auto OldId = Source.FindId(Actor);
	ASSERT_NE(OldId, 0u);
	Source.SetExpanded(OldId, true);
	auto Snapshot = Source.GetTreeSource();
	ASSERT_TRUE(Level->RemoveActor(Actor));
	MarkObjectHierarchyAsGarbage(Actor);
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_EQ(Original.ResolveObjectPtr(), nullptr);
	auto* Replacement = Level->SpawnActor<AActor>("Replacement");
	ASSERT_TRUE(Replacement);
	ASSERT_TRUE(Replacement->SetActorLabel("Twin"));
	EXPECT_EQ(Source.Resolve(OldId), nullptr);
	Source.Refresh(Level);
	const auto NewId = Source.FindId(Replacement);
	ASSERT_NE(NewId, 0u);
	EXPECT_NE(NewId, OldId);
	EXPECT_FALSE(Snapshot->IsCurrent());
	EXPECT_EQ(Source.Resolve(OldId), nullptr);
	EXPECT_EQ(Source.Resolve(NewId), Replacement);
	EXPECT_FALSE(Source.GetModel().IsExpanded(NewId));
	EXPECT_EQ(Source.GetModel().GetNodes().size(), 1u);
}

TEST(FWorldOutlinerHierarchyTests, EmptySearchAndLevelReplacementPublishOnce)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	Tests::FActorEditorFixture Editor;
	auto* Level = Editor.GetWorld()->GetPersistentLevel();
	auto* Other = NewObject<DWorld>(GetTransientPackage(), "OtherOutlinerWorld");
	Other->InitWorld();
	auto* Next = Other->GetPersistentLevel();
	auto* A = Level->SpawnActor<AActor>("Twin");
	auto* B = Next->SpawnActor<AActor>("Twin");
	ASSERT_TRUE(A && B);
	FWorldOutlinerHierarchy Source;
	auto Tree = MNew<MTreeView>({.ItemHeight = 20, .OnGenerateRow = [](FMonaListItemId, std::shared_ptr<MWidget>) {
		return MNew<MTableRowBase>({});
	}});
	FMonaWidgetRoot Root;
	Root.SetSurface({120, 100}, 1);
	Root.SetContent(Tree);
	const auto Publish = [&](DLevel* Current, std::string_view Filter, size_t ExpectedRows) {
		Source.Refresh(Current);
		Source.SetFilter(Filter);
		ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
		Root.Update();
		ASSERT_EQ(Tree->GetItemsSource()->GetItems().size(), ExpectedRows);
		EXPECT_EQ(Source.Refresh(Current), FWorldOutlinerHierarchy::ERefresh::None);
		Source.SetFilter(Filter);
		EXPECT_TRUE(Source.RequestTreeRefresh(*Tree));
		EXPECT_FALSE(Tree->IsTreeRefreshPending());
	};
	Publish(Level, {}, 2);
	const FMonaListItemId Old{Source.FindId(A)};
	EXPECT_EQ(Tree->GetItemsSource()->FindIndex(Old), 1);
	Publish(Level, "no matching actor", 1);
	EXPECT_FALSE(Tree->GetItemsSource()->FindIndex(Old));
	Publish(Level, {}, 2);
	EXPECT_EQ(Tree->GetItemsSource()->FindIndex(Old), 1);
	auto Snapshot = Source.GetTreeSource();
	Publish(Next, {}, 2);
	EXPECT_FALSE(Snapshot->IsCurrent());
	EXPECT_EQ(Source.Resolve(Old.Value), nullptr);
	EXPECT_FALSE(Tree->GetItemsSource()->FindIndex(Old));
	EXPECT_EQ(Tree->GetItemsSource()->FindIndex({Source.FindId(B)}), 1);
	Publish(nullptr, {}, 0);
	EXPECT_TRUE(Tree->GetTreeItemsSource()->GetRoots().empty());
}

TEST(FWorldOutlinerHierarchyTests, FolderHistoryReplacesOnlyRetiredRowIdentities)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	Tests::FActorEditorFixture Editor;
	auto* Level = Editor.GetWorld()->GetPersistentLevel();
	auto* Actor = Level->SpawnActor<AActor>("FolderMember");
	ASSERT_NE(Actor, nullptr);
	FWorldOutlinerHierarchy Source;
	Source.Refresh(Level);
	const FMonaListItemId ActorId{Source.FindId(Actor)};
	const auto LevelId = Source.GetTreeSource()->GetRoots().front();
	const std::array Members{Actor};
	const auto Folder = Editor.GetActorEditor()->CreateActorFolder(*Level, {}, Members, {false});
	ASSERT_TRUE(Folder.IsValid());
	EXPECT_EQ(Source.Refresh(Level), FWorldOutlinerHierarchy::ERefresh::Incremental);
	auto Tree = Source.GetTreeSource();
	ASSERT_TRUE(Tree->GetInfo(ActorId));
	const auto FolderId = Tree->GetInfo(ActorId)->Parent;
	ASSERT_NE(FolderId, LevelId);
	ASSERT_TRUE(Tree->GetInfo(FolderId));
	EXPECT_EQ(Tree->GetInfo(FolderId)->Parent, LevelId);
	ASSERT_TRUE(Editor.GetTransactions()->Undo());
	EXPECT_EQ(Source.Refresh(Level), FWorldOutlinerHierarchy::ERefresh::Incremental);
	Tree = Source.GetTreeSource();
	ASSERT_TRUE(Tree->GetInfo(ActorId));
	EXPECT_EQ(Tree->GetInfo(ActorId)->Parent, LevelId);
	EXPECT_FALSE(Tree->GetInfo(FolderId));
	ASSERT_TRUE(Editor.GetTransactions()->Redo());
	EXPECT_EQ(Source.Refresh(Level), FWorldOutlinerHierarchy::ERefresh::Incremental);
	Tree = Source.GetTreeSource();
	ASSERT_TRUE(Tree->GetInfo(ActorId));
	EXPECT_NE(Tree->GetInfo(ActorId)->Parent, FolderId);
	EXPECT_NE(Tree->GetInfo(ActorId)->Parent, LevelId);
}

TEST(FWorldOutlinerHierarchyTests, FolderBatchPromotesChildrenAndKeepsSurvivingRows)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	using ERefresh = FWorldOutlinerHierarchy::ERefresh;
	Tests::FActorEditorFixture Editor;
	auto* Level = Editor.GetWorld()->GetPersistentLevel();
	auto* Commands = Editor.GetActorEditor();
	auto* Actor = Level->SpawnActor<AActor>("Member");
	ASSERT_NE(Actor, nullptr);
	FWorldOutlinerHierarchy Source;
	Source.Refresh(Level);
	const FMonaListItemId ActorId{Source.FindId(Actor)};
	const auto LevelId = Source.GetTreeSource()->GetRoots().front();
	const auto Outer = Commands->CreateActorFolder(*Level, {}, {}, {false});
	const std::array Members{Actor};
	const auto Inner = Commands->CreateActorFolder(*Level, Outer, Members, {false});
	const auto Child = Commands->CreateActorFolder(*Level, Inner, {}, {false});
	ASSERT_TRUE(Outer.IsValid() && Inner.IsValid() && Child.IsValid());
	ASSERT_EQ(Source.Refresh(Level), ERefresh::Incremental);
	const FMonaListItemId OuterId{Source.FindFolderId(Outer)}, InnerId{Source.FindFolderId(Inner)}, ChildId{Source.FindFolderId(Child)};
	Source.SetExpanded(Child, false);
	auto Tree = Source.GetTreeSource();
	ASSERT_TRUE(Commands->RenameActorFolder(*Level, Child, "First", {false}));
	ASSERT_TRUE(Commands->RenameActorFolder(*Level, Child, "Match", {false}));
	EXPECT_FALSE(Source.IsCurrent(Tree));
	EXPECT_EQ(Source.Refresh(Level), ERefresh::Presentation);
	EXPECT_TRUE(Source.IsCurrent(Tree));
	EXPECT_EQ(Source.GetModel().GetNodes()[Source.GetModel().FindIndex(Child)].Name, "Match");
	ASSERT_TRUE(Commands->DeleteActorFolder(*Level, Inner, {false}));
	ASSERT_EQ(Source.Refresh(Level), ERefresh::Incremental);
	Tree = Source.GetTreeSource();
	EXPECT_FALSE(Tree->GetInfo(InnerId));
	ASSERT_TRUE(Tree->GetInfo(ChildId) && Tree->GetInfo(ActorId));
	EXPECT_EQ(Tree->GetInfo(ChildId)->Parent, OuterId);
	EXPECT_EQ(Tree->GetInfo(ActorId)->Parent, OuterId);
	EXPECT_FALSE(Source.GetModel().IsExpanded(Child));
	ASSERT_TRUE(Editor.GetTransactions()->Undo());
	ASSERT_EQ(Source.Refresh(Level), ERefresh::Incremental);
	Tree = Source.GetTreeSource();
	const FMonaListItemId Restored{Source.FindFolderId(Inner)};
	EXPECT_NE(Restored, InnerId);
	ASSERT_TRUE(Tree->GetInfo(ChildId) && Tree->GetInfo(ActorId));
	EXPECT_EQ(Tree->GetInfo(ChildId)->Parent, Restored);
	EXPECT_EQ(Tree->GetInfo(ActorId)->Parent, Restored);
	Source.SetFilter("Match");
	ASSERT_TRUE(Commands->MoveActorFolder(*Level, Child, {}, {false}));
	ASSERT_EQ(Source.Refresh(Level), ERefresh::Incremental);
	Tree = Source.GetTreeSource();
	ASSERT_TRUE(Tree->GetInfo(ChildId));
	EXPECT_EQ(Tree->GetInfo(ChildId)->Parent, LevelId);
	EXPECT_FALSE(Tree->GetInfo(OuterId));
	Source.SetFilter({});
	ASSERT_TRUE(Commands->DeleteActorFolder(*Level, Outer, {false}));
	ASSERT_TRUE(Commands->DeleteActorFolder(*Level, Inner, {false}));
	ASSERT_EQ(Source.Refresh(Level), ERefresh::Incremental);
	Tree = Source.GetTreeSource();
	ASSERT_TRUE(Tree->GetInfo(ActorId));
	EXPECT_EQ(Tree->GetInfo(ActorId)->Parent, LevelId);
	EXPECT_FALSE(Tree->GetInfo(OuterId));
	EXPECT_FALSE(Tree->GetInfo(Restored));
	const auto Temporary = Commands->CreateActorFolder(*Level, {}, {}, {false});
	ASSERT_TRUE(Commands->DeleteActorFolder(*Level, Temporary, {false}));
	EXPECT_EQ(Source.Refresh(Level), ERefresh::None);
	EXPECT_TRUE(Source.IsCurrent(Tree));
	EXPECT_EQ(Source.FindFolderId(Temporary), 0u);
}

TEST(FWorldOutlinerHierarchyTests, BoundSourceExpiresOnLevelReplacementAndViewDestruction)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	Tests::FActorEditorFixture Editor;
	auto* Level = Editor.GetWorld()->GetPersistentLevel();
	auto* Actor = Level->SpawnActor<AActor>("Lifetime");
	ASSERT_TRUE(Actor);
	MTreeView::FTreeSource Retained;
	{
		FWorldOutlinerHierarchy Source;
		Source.Refresh(Level);
		auto Before = Source.GetTreeSource();
		const FMonaListItemId Id{Source.FindId(Actor)};
		ASSERT_TRUE(Before->GetInfo(Id));
		Source.Refresh(nullptr);
		EXPECT_FALSE(Before->IsCurrent());
		EXPECT_FALSE(Before->GetInfo(Id));
		Source.Refresh(Level);
		Retained = Source.GetTreeSource();
		EXPECT_TRUE(Retained->IsCurrent());
		EXPECT_FALSE(Retained->GetInfo(Id));
	}
	EXPECT_FALSE(Retained->IsCurrent());
	EXPECT_TRUE(Retained->GetRoots().empty());
}

TEST(FWorldOutlinerHierarchyTests, PublishesSearchExpansionAndReusesUnchangedSiblingOrder)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	using ERefresh = FWorldOutlinerHierarchy::ERefresh;
	Tests::FActorEditorFixture Editor;
	auto* Level = Editor.GetWorld()->GetPersistentLevel();
	auto* A = Level->SpawnActor<AActor>("Parent");
	auto* B = Level->SpawnActor<AActor>("Child");
	auto* C = Level->SpawnActor<AActor>("Other");
	ASSERT_TRUE(A && B && C);
	ASSERT_TRUE(A->AddInstanceComponent(DSceneComponent::StaticClass(), "RootA"));
	ASSERT_TRUE(B->AddInstanceComponent(DSceneComponent::StaticClass(), "RootB"));
	ASSERT_TRUE(B->AttachToActor(A));
	ASSERT_TRUE(A->SetActorLabel("Alpha"));
	ASSERT_TRUE(B->SetActorLabel("Target"));
	ASSERT_TRUE(C->SetActorLabel("Bravo"));
	FWorldOutlinerHierarchy Source;
	Source.Refresh(Level);
	const FMonaListItemId Parent{Source.FindId(A)}, Child{Source.FindId(B)};
	auto Tree = MNew<MTreeView>({.ItemHeight = 20, .OnGenerateRow = [](FMonaListItemId, std::shared_ptr<MWidget>) {
		return MNew<MTableRowBase>({});
	}});
	FMonaWidgetRoot Root;
	Root.SetSurface({120, 100}, 1);
	Root.SetContent(Tree);
	Tree->SetOnExpansionChanged([&Source, View = Tree.get()](FMonaListItemId Id, bool Expanded) {
		Source.RecordExpansion(*View, Id.Value, Expanded);
	});
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	auto First = Tree->GetTreeItemsSource();
	EXPECT_FALSE(Tree->IsItemExpanded(Parent));
	EXPECT_FALSE(Tree->GetItemsSource()->FindIndex(Child));
	ASSERT_TRUE(A->SetActorLabel("Alpha 2"));
	EXPECT_FALSE(Source.RequestTreeRefresh(*Tree));
	EXPECT_EQ(Source.Refresh(Level), ERefresh::Presentation);
	EXPECT_EQ(Source.GetTreeSource(), First);
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	EXPECT_FALSE(Tree->IsTreeRefreshPending());
	ASSERT_TRUE(A->SetActorLabel("Zulu"));
	EXPECT_EQ(Source.Refresh(Level), ERefresh::Incremental);
	EXPECT_NE(Source.GetTreeSource(), First);
	EXPECT_FALSE(First->IsCurrent());
	EXPECT_FALSE(First->GetInfo(Parent));
	EXPECT_FALSE(Tree->RequestRevealItem(Child));
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	EXPECT_EQ(Tree->GetItemsSource()->FindIndex(Parent), 2);
	Source.SetFilter("target");
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	EXPECT_TRUE(Tree->IsItemExpanded(Parent));
	EXPECT_TRUE(Tree->GetItemsSource()->FindIndex(Child));
	Source.SetFilter({});
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	EXPECT_FALSE(Tree->IsItemExpanded(Parent));
	EXPECT_FALSE(Tree->GetItemsSource()->FindIndex(Child));
	ASSERT_TRUE(Tree->SetItemExpansion(Parent, true));
	Source.SetFilter("target");
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	ASSERT_TRUE(Tree->SetItemExpansion(Parent, false));
	Source.SetFilter({});
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	EXPECT_TRUE(Tree->IsItemExpanded(Parent));
	EXPECT_TRUE(Tree->GetItemsSource()->FindIndex(Child));
}

TEST(FWorldOutlinerHierarchyTests, ExpandAllPreservesIntentWhenALeafGainsChildren)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	Tests::FActorEditorFixture Editor;
	auto* Level = Editor.GetWorld()->GetPersistentLevel();
	auto* A = Level->SpawnActor<AActor>("Parent");
	auto* B = Level->SpawnActor<AActor>("Child");
	ASSERT_TRUE(A && B);
	ASSERT_TRUE(A->AddInstanceComponent(DSceneComponent::StaticClass(), "RootA"));
	ASSERT_TRUE(B->AddInstanceComponent(DSceneComponent::StaticClass(), "RootB"));
	FWorldOutlinerHierarchy Source;
	Source.Refresh(Level);
	const FMonaListItemId Parent{Source.FindId(A)}, Child{Source.FindId(B)};
	auto Tree = MNew<MTreeView>({.ItemHeight = 20, .OnGenerateRow = [](FMonaListItemId, std::shared_ptr<MWidget>) {
		return MNew<MTableRowBase>({});
	}});
	FMonaWidgetRoot Root;
	Root.SetSurface({120, 100}, 1);
	Root.SetContent(Tree);
	Source.SetAllExpanded(true);
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	EXPECT_FALSE(Tree->IsItemExpanded(Parent));
	ASSERT_TRUE(B->AttachToActor(A));
	Source.Refresh(Level);
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	EXPECT_TRUE(Tree->IsItemExpanded(Parent));
	EXPECT_TRUE(Tree->GetItemsSource()->FindIndex(Child));
	Source.SetExpanded(Parent.Value, false);
	ASSERT_TRUE(Source.RequestTreeRefresh(*Tree));
	Root.Update();
	EXPECT_FALSE(Tree->GetItemsSource()->FindIndex(Child));
}

TEST(FSceneOutlinerDropTargetTests, ParseAndRevalidateWithoutATreeOrCachedApproval)
{
	using namespace Durin;
	using EResult = ESceneOutlinerDropCompatibility;
	struct FTarget final : ISceneOutlinerDropTarget
	{
		bool Allowed = true;
		mutable int Checks = 0, Commands = 0;
		auto ValidateDrop(const FPayload& Payload) const -> FValidation override
		{
			++Checks;
			EXPECT_TRUE(std::holds_alternative<std::vector<AActor*>>(Payload.Items));
			return {Allowed ? EResult::Compatible : EResult::ReadOnly};
		}
		auto OnDrop(const FPayload&, const FValidation&) const -> std::expected<void, std::string> override
		{
			++Commands;
			return std::unexpected("Edit interrupted");
		}
	} Target;
	Tests::FActorEditorFixture Editor;
	auto* Level = Editor.GetWorld()->GetCurrentLevel();
	ASSERT_TRUE(Level);
	auto* Actor = Level->SpawnActor<AActor>("Dragged");
	ASSERT_TRUE(Actor);
	const TObjectKey<DLevel> Key(Level);
	bool Current = true;
	FActorDragDropOp Operation(Key, {TObjectKey<AActor>(Actor)}, "Dragged", [&] { return Current; });
	EXPECT_EQ(Target.Drop(FMonaDragDropOperation{}).Result, EResult::Unsupported);
	EXPECT_EQ(Target.Drop(FActorDragDropOp(Key, {}, "")).Result, EResult::StaleSource);
	EXPECT_EQ(Target.Drop(FActorFolderDragDropOp(Key, {}, "")).Result, EResult::StaleSource);
	EXPECT_EQ(Target.Checks, 0);
	EXPECT_TRUE(Target.Preview(Operation).IsValid());
	EXPECT_EQ(Target.Commands, 0);
	Target.Allowed = false;
	const auto Denied = Target.Drop(Operation);
	EXPECT_EQ(Denied.Result, EResult::ReadOnly);
	EXPECT_EQ(Target.Checks, 2);
	EXPECT_EQ(Target.Commands, 0);
	Target.Allowed = true;
	const auto Failed = Target.Drop(Operation);
	EXPECT_EQ(Failed.Result, EResult::CommandFailed);
	EXPECT_EQ(Failed.GetText(), "Edit interrupted");
	Current = false;
	EXPECT_EQ(Target.Drop(Operation).Result, EResult::StaleSource);
	EXPECT_EQ(Target.Checks, 3);
	EXPECT_EQ(Target.Commands, 1);
}

TEST(FSceneOutlinerDropTargetTests, DeliveryRechecksAfterDetailsAndRejectsAnotherWorld)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	Tests::FActorEditorFixture Editor;
	FLevelEditorContext Context;
	Context.EditorHost = Editor.GetEditor();
	Context.SynchronizeActiveWorld();
	auto* Level = Context.GetLevel();
	auto* A = Level->SpawnActor<AActor>("Child");
	auto* B = Level->SpawnActor<AActor>("Parent");
	ASSERT_TRUE(A && B);
	for (auto* Actor : {A, B}) ASSERT_TRUE(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Root"));
	FWorldOutlinerHierarchy Hierarchy;
	Hierarchy.Refresh(Level);
	FActorHierarchyDropTarget Target(Context, TObjectKey<AActor>(B));
	auto& Selection = Context.GetMutableSelectionSet();
	Selection.SelectActor(A);
	FActorDragDropOp Drag(TObjectKey<DLevel>(Level), {TObjectKey<AActor>(A)}, "Child");
	ASSERT_TRUE(Target.Preview(Drag).IsValid());
	EXPECT_FALSE(Target.Deliver(Drag, Hierarchy, [&] {
		Selection.SelectActor(B);
		return true;
	}));
	EXPECT_FALSE(A->GetAttachParentActor());
	auto* Other = NewObject<DWorld>(GetTransientPackage(), "ForeignDragWorld");
	Other->InitWorld();
	auto* Foreign = Other->GetPersistentLevel()->SpawnActor<AActor>("Child");
	ASSERT_TRUE(Foreign);
	FActorDragDropOp WrongWorld(TObjectKey<DLevel>(Other->GetPersistentLevel()), {TObjectKey<AActor>(Foreign)}, "Child");
	EXPECT_EQ(Target.Preview(WrongWorld).Result, ESceneOutlinerDropCompatibility::WrongLevel);
	EXPECT_FALSE(Target.Deliver(WrongWorld, Hierarchy, {}));
	EXPECT_FALSE(Editor.GetTransactions()->CanUndo());
	Selection.SelectActor(A);
	ASSERT_TRUE(Target.Deliver(Drag, Hierarchy, {}));
	EXPECT_EQ(A->GetAttachParentActor(), B);
	EXPECT_TRUE(Hierarchy.GetModel().IsExpanded(Hierarchy.FindId(B)));
	ASSERT_TRUE(Editor.GetTransactions()->Undo());
	EXPECT_FALSE(A->GetAttachParentActor());
}

TEST(FSceneOutlinerDropTargetTests, HierarchyRejectsChangedSelectionAndRetiredLevel)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	using EResult = ESceneOutlinerDropCompatibility;
	Tests::FActorEditorFixture Editor;
	FLevelEditorContext Context;
	Context.EditorHost = Editor.GetEditor();
	Context.SynchronizeActiveWorld();
	auto* Level = Context.GetLevel();
	ASSERT_TRUE(Level);
	auto* Child = Level->SpawnActor<AActor>("Child");
	auto* Parent = Level->SpawnActor<AActor>("Parent");
	ASSERT_TRUE(Child && Parent);
	ASSERT_TRUE(Child->AddInstanceComponent(DSceneComponent::StaticClass(), "ChildRoot"));
	ASSERT_TRUE(Parent->AddInstanceComponent(DSceneComponent::StaticClass(), "ParentRoot"));
	FActorDragDropOp Drag(TObjectKey<DLevel>(Level), {TObjectKey<AActor>(Child)}, "Child");
	FActorHierarchyDropTarget Target(Context, TObjectKey<AActor>(Parent));
	Context.GetMutableSelectionSet().SelectActor(Child);
	EXPECT_EQ(Target.Preview(Drag).Result, EResult::Attach);
	EXPECT_FALSE(Child->GetAttachParentActor());
	Context.GetMutableSelectionSet().SelectActor(Parent);
	EXPECT_EQ(Target.Drop(Drag).Result, EResult::SelectionChanged);
	Context.SynchronizeWorld(nullptr);
	EXPECT_EQ(Target.Drop(Drag).Result, EResult::WrongLevel);
	EXPECT_FALSE(Child->GetAttachParentActor());
}

TEST(FWorldOutlinerTreeSelectionTests, ProjectsEditorSelectionWithoutFeedingRefreshBack)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	using EGesture = FWorldOutlinerTreeSelection::EGesture;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "OutlinerSelectionWorld");
	World->InitWorld();
	auto* Level = World->GetPersistentLevel();
	auto* A = Level->SpawnActor<AActor>("First");
	auto* B = Level->SpawnActor<AActor>("Second");
	auto* C = Level->SpawnActor<AActor>("Third");
	ASSERT_TRUE(A && B && C);
	FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	auto& Selection = Context.GetMutableSelectionSet();
	FWorldOutlinerHierarchy Source;
	Source.Refresh(Level);
	FWorldOutlinerTreeSelection Bridge(Selection, Source);
	const FMonaListItemId First{Source.FindId(A)}, Second{Source.FindId(B)}, Third{Source.FindId(C)};
	ASSERT_TRUE(A->AddInstanceComponent(DSceneComponent::StaticClass(), "RootA"));
	ASSERT_TRUE(B->AddInstanceComponent(DSceneComponent::StaticClass(), "RootB"));
	ASSERT_TRUE(B->AttachToActor(A));
	ASSERT_EQ(Source.Refresh(Level), FWorldOutlinerHierarchy::ERefresh::Incremental);
	const auto Snapshot = Source.GetTreeSource();
	ASSERT_TRUE(Snapshot);
	ASSERT_EQ(Snapshot->GetRoots().size(), 1u);
	ASSERT_TRUE(Snapshot->IsBound());
	ASSERT_TRUE(Snapshot->GetInfo(Second));
	EXPECT_EQ(Snapshot->GetInfo(Second)->Parent, First);
	auto Tree = MNew<MTreeView>({.ItemHeight = 20, .TreeItemsSource = Snapshot,
		.OnGenerateRow = [](FMonaListItemId, std::shared_ptr<MWidget> Row) { return Row; }});
	Tree->SetSelectionMode(EMonaSelectionMode::Multi);
	int Events = 0;
	auto Handle = Selection.OnActorSelectionApplied.AddLambda([&](AActor*) { ++Events; });
	Tree->SetOnSelectionChanged([&](const auto&, EMonaSelectInfo Info) {
		if (Info == EMonaSelectInfo::Direct) EXPECT_FALSE(Bridge.Apply(*Tree, EGesture::Clear));
	});
	Selection.SelectActor(B);
	Bridge.Synchronize(*Tree);
	EXPECT_TRUE(Tree->IsItemExpanded(First));
	EXPECT_TRUE(Tree->GetSelection().IsSelected(Second));
	Tree->SetItemExpansion(First, false);
	Bridge.Synchronize(*Tree);
	EXPECT_FALSE(Tree->IsItemExpanded(First));
	EXPECT_EQ(Selection.GetPrimarySelectedActor(), B);
	EXPECT_EQ(Tree->GetSelection().GetSelectedCount(), 0);
	EXPECT_FALSE(Bridge.Apply(*Tree, EGesture::Replace, Second));
	Tree->SetItemExpansion(First, true);
	Bridge.Synchronize(*Tree);
	EXPECT_TRUE(Tree->GetSelection().IsSelected(Second));
	EXPECT_EQ(Events, 1);
	EXPECT_EQ(Source.Refresh(Level), FWorldOutlinerHierarchy::ERefresh::None);
	EXPECT_EQ(Source.GetTreeSource(), Snapshot);
	Source.SetFilter("Third");
	EXPECT_FALSE(Bridge.Apply(*Tree, EGesture::Clear));
	ASSERT_TRUE(Tree->RefreshTree(Source.GetTreeSource()));
	Bridge.Synchronize(*Tree);
	EXPECT_EQ(Selection.GetPrimarySelectedActor(), B);
	EXPECT_EQ(Tree->GetSelection().GetSelectedCount(), 0);
	Source.SetFilter({});
	ASSERT_TRUE(Tree->RefreshTree(Source.GetTreeSource()));
	Tree->SetItemExpansion(First, true);
	Bridge.Synchronize(*Tree);
	EXPECT_TRUE(Tree->GetSelection().IsSelected(Second));
	Bridge.Apply(*Tree, EGesture::Toggle, Second);
	Bridge.Apply(*Tree, EGesture::Range, Third);
	Bridge.Synchronize(*Tree);
	EXPECT_EQ(Events, 3);
	EXPECT_EQ(Selection.GetPrimarySelectedActor(), C);
	EXPECT_TRUE(Selection.IsActorSelected(B));
	EXPECT_FALSE(Selection.IsActorSelected(A));
	Tree->SetItemExpansion(First, false);
	Bridge.Apply(*Tree, EGesture::SelectAll);
	EXPECT_EQ(Selection.GetSelectedActors().size(), 2u);
	EXPECT_FALSE(Selection.IsActorSelected(B));
	Selection.SetSelectedActors({C, A, C, nullptr}, A);
	EXPECT_EQ(Selection.GetSelectedActors().size(), 2u);
	EXPECT_EQ(Selection.GetSelectedActors().front().Get(), C);
	ASSERT_TRUE(Level->RemoveActor(A));
	EXPECT_FALSE(Bridge.Apply(*Tree, EGesture::SelectAll));
	Context.SynchronizeWorld(World);
	Source.Refresh(Level);
	ASSERT_TRUE(Tree->RefreshTree(Source.GetTreeSource()));
	Bridge.Synchronize(*Tree);
	EXPECT_EQ(Tree->GetSelection().GetSelectedCount(), 1);
	EXPECT_TRUE(Tree->GetSelection().IsSelected(Third));
	EXPECT_FALSE(Bridge.Apply(*Tree, EGesture::Replace, First));
	EXPECT_EQ(Events, 5);
	Selection.OnActorSelectionApplied.Remove(Handle);
}

TEST(FWorldOutlinerRowSelectionTests, ReplacesLocalRowsAndClearsThemWhenSharedSelectionChanges)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	Tests::FActorEditorFixture Editor;
	FLevelEditorContext Context;
	Context.SynchronizeWorld(Editor.GetWorld());
	auto* Actor = Context.GetLevel()->SpawnActor<AActor>("OutlinerSelectionActor");
	ASSERT_NE(Actor, nullptr);
	auto& Actors = Context.GetMutableSelectionSet();
	FWorldOutlinerRowSelection Rows(Actors);
	const FGuid Folder{1, 0, 0, 0};

	Rows.Select(Folder);
	EXPECT_EQ(Rows.GetSelectedFolder(), Folder);
	EXPECT_FALSE(Rows.IsLevelSelected());
	Rows.Select(FWorldOutlinerRowSelection::FLevelRoot{});
	EXPECT_TRUE(Rows.IsLevelSelected());
	EXPECT_FALSE(Rows.GetSelectedFolder().IsValid());

	Actors.SelectActor(Actor);
	EXPECT_FALSE(Rows.IsLevelSelected());
	EXPECT_FALSE(Rows.GetSelectedFolder().IsValid());
	EXPECT_EQ(Actors.GetPrimarySelectedActor(), Actor);

	Rows.Select(Folder);
	EXPECT_EQ(Rows.GetSelectedFolder(), Folder);
	EXPECT_TRUE(Actors.GetSelectedActors().empty());
	Actors.ToggleActorSelection(Actor);
	EXPECT_FALSE(Rows.GetSelectedFolder().IsValid());
	EXPECT_EQ(Actors.GetPrimarySelectedActor(), Actor);

	Rows.Select(Folder);
	Actors.SetSelectedActors({Actor});
	EXPECT_FALSE(Rows.GetSelectedFolder().IsValid());
	EXPECT_EQ(Actors.GetPrimarySelectedActor(), Actor);

	Rows.Select(FWorldOutlinerRowSelection::FLevelRoot{});
	Context.SynchronizeWorld(nullptr);
	EXPECT_FALSE(Rows.IsLevelSelected());
	EXPECT_TRUE(Actors.GetSelectedActors().empty());
}

TEST(FLevelEditorContextTests, PlaySwitchesDisplayedWorldAndClearsSelectionInBothDirections)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	Tests::FActorEditorFixture Editor;
	FLevelEditorContext Context;
	Context.EditorHost = Editor.GetEditor();
	auto* Level = Editor.GetWorld()->GetPersistentLevel();
	ASSERT_NE(Level, nullptr);
	Context.SynchronizeActiveWorld();
	ASSERT_EQ(Context.GetLevel(), Level);
	EXPECT_FALSE(Context.IsReadOnly());
	auto* Actor = Level->SpawnActor<AActor>("DocumentSelectionActor");
	ASSERT_NE(Actor, nullptr);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	std::string Error;
	ASSERT_TRUE(Context.EditorHost->StartPlaySession(Level, &Error)) << Error;
	Context.SynchronizeActiveWorld();
	auto* PlayWorld = Context.EditorHost->GetPlayWorld();
	ASSERT_NE(PlayWorld, nullptr);
	EXPECT_EQ(Context.GetWorld(), PlayWorld);
	EXPECT_EQ(Context.GetLevel(), PlayWorld->GetCurrentLevel());
	EXPECT_TRUE(Context.IsReadOnly());
	EXPECT_TRUE(Context.GetSelectedActors().empty());
	auto* PlayActor = PlayWorld->FindActorByName(Actor->GetFName());
	ASSERT_NE(PlayActor, nullptr);
	Context.GetMutableSelectionSet().SelectActor(PlayActor);
	ASSERT_EQ(Context.GetPrimarySelectedActor(), PlayActor);
	Context.EditorHost->RequestStopPlaySession();
	Context.EditorHost->Tick(0.0f, false);
	Context.SynchronizeActiveWorld();
	EXPECT_EQ(Context.GetWorld(), Editor.GetWorld());
	EXPECT_EQ(Context.GetLevel(), Level);
	EXPECT_FALSE(Context.IsReadOnly());
	EXPECT_TRUE(Context.GetSelectedActors().empty());
}

TEST(FPlayWorldCommandsTests, SharesStartOptionsAndRoutesSessionControls)
{
	using namespace Durin;
	Tests::FActorEditorFixture Editor;
	auto& EditorHost = *Editor.GetEditor();
	auto* Level = Editor.GetWorld()->GetPersistentLevel();
	ASSERT_NE(Level, nullptr);

	bool bAllowStart = false;
	int PrepareCalls = 0;
	FPlayRequest LastRequest;
	FInputBindingManager Registry;
	FPlayWorldBindings Play(Registry);
	FPlayWorldCommands Commands(EditorHost, Play, [&](FPlayRequest& Request)
	{
		++PrepareCalls;
		LastRequest = Request;
		Request.SourceLevel = Level;
		Request.CameraLocation = {-5.0, -5.0, 3.0};
		Request.CameraTarget = {0.0, 0.0, 0.0};
		return bAllowStart;
	}, [](std::string Error) { ADD_FAILURE() << Error; });
	Commands.Bind(std::make_shared<FUICommandList>());
	Commands.GetOptions().StartLocation = EPlayStartLocation::EditorCamera;
	Commands.GetOptions().bSimulatePhysics = false;

	EXPECT_FALSE(Commands.Start());
	EXPECT_TRUE(Commands.CanInvoke(&FPlayWorldBindings::Toggle));
	EXPECT_FALSE(Commands.CanInvoke(&FPlayWorldBindings::Step));
	ASSERT_TRUE(Commands.Invoke(&FPlayWorldBindings::NewWindow));
	EXPECT_EQ(LastRequest.StartLocation, EPlayStartLocation::LevelStart);
	EXPECT_EQ(LastRequest.Destination, EPlayDestination::NewWindow);
	EXPECT_FALSE(LastRequest.bSimulatePhysics);
	EXPECT_FALSE(EditorHost.IsPlaying());

	bAllowStart = true;
	ASSERT_TRUE(Commands.Start());
	EXPECT_EQ(LastRequest.StartLocation, EPlayStartLocation::EditorCamera);
	EXPECT_EQ(LastRequest.Destination, EPlayDestination::EmbeddedViewport);
	EXPECT_FALSE(Commands.IsRuntimePhysicsEnabled());
	Commands.Stop();
	EXPECT_TRUE(EditorHost.IsPlaying());
	EditorHost.Tick(0.0f, false);
	ASSERT_FALSE(EditorHost.IsPlaying());

	ASSERT_TRUE(Commands.Invoke(&FPlayWorldBindings::Toggle));
	ASSERT_TRUE(EditorHost.IsPlaying());
	EXPECT_EQ(PrepareCalls, 4);
	EXPECT_FALSE(Commands.Invoke(&FPlayWorldBindings::Step));
	EXPECT_TRUE(Commands.Invoke(&FPlayWorldBindings::Pause));
	EXPECT_TRUE(EditorHost.IsPlaySessionPaused());
	EXPECT_TRUE(Commands.CanInvoke(&FPlayWorldBindings::Step));
	EXPECT_TRUE(Commands.Invoke(&FPlayWorldBindings::Pause));
	EXPECT_FALSE(EditorHost.IsPlaySessionPaused());
	EXPECT_EQ(LastRequest.StartLocation, EPlayStartLocation::EditorCamera);
	EXPECT_EQ(LastRequest.Destination, EPlayDestination::EmbeddedViewport);
	EXPECT_FALSE(Commands.IsRuntimePhysicsEnabled());

	auto* PlayWorld = EditorHost.GetPlayWorld();
	ASSERT_NE(PlayWorld, nullptr);
	int TimerCalls = 0;
	PlayWorld->GetTimerManager().SetTimer(0.1, [&] { ++TimerCalls; }, 0.1);
	const FWorldTickContext Tick{.DeltaSeconds = 0.11f};
	ASSERT_TRUE(Commands.Invoke(&FPlayWorldBindings::Pause));
	ASSERT_TRUE(EditorHost.IsPlaySessionPaused());
	PlayWorld->Tick(Tick);
	EXPECT_EQ(TimerCalls, 0);
	ASSERT_TRUE(Commands.Invoke(&FPlayWorldBindings::Step));
	PlayWorld->Tick(Tick);
	EXPECT_EQ(TimerCalls, 1);
	PlayWorld->Tick(Tick);
	EXPECT_EQ(TimerCalls, 1);
	EXPECT_TRUE(EditorHost.IsPlaySessionPaused());
	ASSERT_TRUE(Commands.Invoke(&FPlayWorldBindings::Pause));
	EXPECT_FALSE(EditorHost.IsPlaySessionPaused());
	ASSERT_TRUE(Commands.Invoke(&FPlayWorldBindings::Toggle));
	EXPECT_TRUE(EditorHost.IsPlaying());
	EditorHost.Tick(0.0f, false);
	EXPECT_FALSE(EditorHost.IsPlaying());
}
