#include "Panels/DetailsPanelTargeting.h"
#include "Application/MonaApplication.h"
#include "ApplicationCoreGlobals.h"
#include "Panels/MonaDetails.h"
#include "Viewport/TransformGizmoStateTarget.h"
#include "Viewport/TransformProxy.h"
#include "PropertyEditor/ComponentNumberEdit.h"
#include "PropertyEditor/NumericPropertyEdit.h"
#include "PropertyEditor/PropertyHandle.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "LevelEditorModeTestHost.h"
#include "Components/CameraComponent.h"
#include "Components/SkyLightComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MWindow.h"
#include "Editor/EditorActorSubsystemTestSupport.h"
#include "Editor/PlayWorldCommands.h"
#include "Panels/WorldOutlinerRangeSelection.h"
#include "Panels/WorldOutlinerRowSelection.h"
#include "DObject/Package.h"
#include "DObject/PropertyChange.h"

#include "Components/ActorComponent.h"
#include "Components/SceneComponent.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "MonaImGui.h"
#include "Workspace/LevelEditorContext.h"
#include "DObject/DObjectGlobals.h"

#include <gtest/gtest.h>

namespace
{
	using namespace Durin;

	auto PickNumber(FMonaWidgetRoot& Root, FVector2f Position) -> std::shared_ptr<MNumericDrag>
	{
		for (auto Hit = Root.Pick(Position); Hit; Hit = Hit->GetParent())
			if (auto Number = std::dynamic_pointer_cast<MNumericDrag>(Hit)) return Number;
		return {};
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
	EXPECT_FALSE(ResolveSelectedSceneComponent(nullptr));
	Selection.SelectActor(Actor);
	EXPECT_FALSE(ResolveSelectedSceneComponent(&Selection));
	Selection.SelectComponent(Scene);
	EXPECT_EQ(ResolveSelectedSceneComponent(&Selection), Scene);
	EXPECT_TRUE(CanEditComponent(Scene, false));
	EXPECT_FALSE(CanEditComponent(Scene, true));
	Scene->SetCreationMethod(EComponentCreationMethod::Generated);
	EXPECT_FALSE(CanEditComponent(Scene, false));
	Scene->SetCreationMethod(EComponentCreationMethod::Instance);
	Selection.SetSelectedActors({Actor, Other}, Actor);
	EXPECT_FALSE(ResolveSelectedSceneComponent(&Selection));
}

TEST(FDetailsPanelTargetingTests, RetainedRefreshScopesPendingChangesAndFallsBackForStructure)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	TStrongObjectPtr<DCameraComponent> Other(NewObject<DCameraComponent>());
	FRetainedPropertyRefresh Rows;
	std::weak_ptr<FComponentNumberEdit> LastBinding;
	double X = 0, Y = 0, Z = 0, OtherX = 0;
	int Published = 0;
	auto Add = [&](DCameraComponent& Owner, EComponentNumber Field, double& Output) {
		auto Binding = std::make_shared<FComponentNumberEdit>(Owner, Field);
		LastBinding = Binding;
		Rows.Add(Owner, Binding, Output, [&](double Value) { Output = Value; ++Published; });
	};
	Add(*Camera.Get(), EComponentNumber::X, X);
	Add(*Camera.Get(), EComponentNumber::Y, Y);
	Add(*Camera.Get(), EComponentNumber::Z, Z);
	Add(*Other.Get(), EComponentNumber::X, OtherX);
	// Silent changes make any unintended sibling or cross-object refresh observable.
	Camera->SetRelativeLocation({1, 2, 3});
	Other->SetRelativeLocation({4, 0, 0});
	auto Member = FComponentNumberEdit(*Camera.Get(), EComponentNumber::X).GetMemberProperty();
	auto Mark = [&](EComponentNumber Field, EPropertyChangeType::Type Type = EPropertyChangeType::Interactive) {
		FComponentNumberEdit Binding(*Camera.Get(), Field);
		const FPropertyPathSegment Path[] = {{Member}, {Binding.GetLeaf()}};
		Rows.Invalidate(*Camera.Get(), {Member, Binding.GetLeaf(), Path, Type});
	};
	Mark(EComponentNumber::X);
	Mark(EComponentNumber::X);
	Mark(EComponentNumber::Z);
	ASSERT_TRUE(Rows.Refresh());
	EXPECT_EQ(Published, 2);
	EXPECT_EQ(X, 1);
	EXPECT_EQ(Y, 0);
	EXPECT_EQ(Z, 3);
	EXPECT_EQ(OtherX, 0);
	Camera->SetRelativeLocation({5, 6, 7});
	ASSERT_TRUE(Rows.Refresh());
	EXPECT_EQ(X, 1);
	const FPropertyPathSegment Path[] = {{Member}};
	Rows.Invalidate(*Camera.Get(), {Member, Member, Path});
	ASSERT_TRUE(Rows.Refresh());
	EXPECT_EQ(X, 5);
	EXPECT_EQ(Y, 6);
	EXPECT_EQ(Z, 7);
	EXPECT_EQ(OtherX, 0);
	Mark(EComponentNumber::X);
	Mark(EComponentNumber::X, EPropertyChangeType::ArrayRemove);
	ASSERT_TRUE(Rows.Refresh());
	EXPECT_EQ(OtherX, 4);
	Other->SetRelativeLocation({8, 0, 0});
	Rows.Invalidate(*Camera.Get(), {});
	Mark(EComponentNumber::X);
	ASSERT_TRUE(Rows.Refresh());
	EXPECT_EQ(OtherX, 8);
	const int Before = Published;
	ASSERT_TRUE(Rows.Refresh(Camera.Get()));
	EXPECT_EQ(Published, Before);
	Camera->SetRelativeLocation({5, 9, 7});
	Mark(EComponentNumber::X);
	ASSERT_TRUE(Rows.Refresh(Camera.Get()));
	EXPECT_EQ(Published, Before + 2);
	EXPECT_EQ(Y, 9);
	Mark(EComponentNumber::X);
	EXPECT_FALSE(LastBinding.expired());
	Rows.Clear();
	EXPECT_TRUE(LastBinding.expired());
	ASSERT_TRUE(Rows.Refresh());
	EXPECT_EQ(Published, Before + 2);
}

TEST(FDetailsPanelTargetingTests, RetainedScalarRefreshSamplesOnlyTheLiveOwner)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	TStrongObjectPtr<DVolumetricCloudComponent> Cloud(NewObject<DVolumetricCloudComponent>());
	auto Weight = FNumericPropertyEdit::BindScalar(MakePropertyHandle(*Camera.Get(), "PostProcessBlendWeight"));
	auto Priority = FNumericPropertyEdit::BindScalar(MakePropertyHandle(*Cloud.Get(), "Priority"));
	ASSERT_TRUE(Weight && Priority);
	FRetainedPropertyRefresh Rows;
	std::vector<double> Values;
	auto Publish = [&](double Value) { Values.push_back(Value); };
	Rows.Add(*Camera.Get(), Weight, 1, Publish);
	Rows.Add(*Cloud.Get(), Priority, 0, Publish);
	Camera->PostProcessBlendWeight = 0.25f;
	Cloud->SetPriority(3);
	ASSERT_TRUE(Rows.Refresh(Camera.Get()));
	EXPECT_EQ(Values, std::vector<double>{0.25});
	const auto* Field = Priority->GetMemberProperty();
	const FPropertyPathSegment Path[] = {{Field}};
	Rows.Invalidate(*Cloud.Get(), {Field, Field, Path});
	ASSERT_TRUE(Rows.Refresh(Cloud.Get()));
	EXPECT_EQ(Values, (std::vector<double>{0.25, 3}));
	ASSERT_TRUE(Rows.Refresh(Cloud.Get()));
	EXPECT_EQ(Values.size(), 2u);

	// Report steady single-row reads separately from the four-row interaction fixture.
	if (const auto* PathName = std::getenv("DURIN_MONA_ROWS"))
	{
		std::ofstream Out(std::string(PathName) + ".scalars.csv", std::ios::out | std::ios::noreplace);
		ASSERT_TRUE(Out);
		Out << "frame,float_us,int32_us\n";
		using Clock = std::chrono::steady_clock;
		using Microseconds = std::chrono::duration<double, std::micro>;
		auto Sample = [&](DObject* Owner) {
			const auto Start = Clock::now();
			const bool Valid = Rows.Refresh(Owner);
			const auto Time = Microseconds(Clock::now() - Start).count();
			EXPECT_TRUE(Valid);
			return Time;
		};
		for (int Frame = 0; Frame < 780; ++Frame)
		{
			const auto Float = Sample(Camera.Get());
			const auto Int = Sample(Cloud.Get());
			Out << Frame << ',' << Float << ',' << Int << '\n';
		}
		Out.close();
		ASSERT_TRUE(Out);
		EXPECT_EQ(Values.size(), 2u);
	}
}

TEST(FDetailsPanelTargetingTests, ReflectedLayoutRefreshIsPassiveAndRecoversUnavailableValues)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	TStrongObjectPtr<DVolumetricCloudComponent> Cloud(NewObject<DVolumetricCloudComponent>());
	const auto* Path = std::getenv("DURIN_MONA_ROWS");
	std::ofstream Out;
	if (Path)
	{
		Out.open(std::string(Path) + ".layout.csv", std::ios::out | std::ios::noreplace);
		ASSERT_TRUE(Out);
		Out << "owner,frame,rows,build_us,refresh_us\n";
	}
	auto Measure = [&](DSceneComponent& Owner, const char* Name) {
		using Clock = std::chrono::steady_clock;
		using Us = std::chrono::duration<double, std::micro>;
		const auto Fields = BuildComponentPropertyRows(Owner);
		FRetainedPropertyRefresh Rows;
		int Published = 0;
		for (const auto& Row : Fields)
			std::visit([&](const auto& Binding) {
				Rows.Add(Owner, Binding, Binding->Read(), [&](auto) { ++Published; });
			}, Row.Binding);
		for (int Frame = 0; Frame < (Path ? 780 : 3); ++Frame)
		{
			const auto Start = Clock::now();
			const bool Valid = Rows.Refresh(&Owner);
			const auto End = Clock::now();
			ASSERT_TRUE(Valid);
			if (!Path) continue;
			const auto BeginBuild = Clock::now();
			const auto Fresh = BuildComponentPropertyRows(Owner);
			const auto EndBuild = Clock::now();
			ASSERT_EQ(Fresh.size(), Fields.size());
			Out << Name << ',' << Frame << ',' << Fields.size() << ',' << Us(EndBuild - BeginBuild).count()
				<< ',' << Us(End - Start).count() << '\n';
		}
		EXPECT_EQ(Published, 0);
	};
	Measure(*Camera.Get(), "camera");
	Measure(*Cloud.Get(), "cloud");
	TStrongObjectPtr<DSkyLightComponent> Sky(NewObject<DSkyLightComponent>());
	Measure(*Sky.Get(), "sky");
	if (Path)
	{
		Out.close();
		ASSERT_TRUE(Out);
	}
	Camera->PostProcessBlendWeight = std::numeric_limits<float>::quiet_NaN();
	auto Weight = FNumericPropertyEdit::BindScalar(MakePropertyHandle(*Camera.Get(), "PostProcessBlendWeight"));
	ASSERT_TRUE(Weight);
	ASSERT_FALSE(Weight->Read());
	FRetainedPropertyRefresh Rows;
	Rows.Add(*Camera.Get(), Weight, {}, [](double) { ADD_FAILURE(); });
	EXPECT_TRUE(Rows.Refresh(Camera.Get()));
	Camera->PostProcessBlendWeight = 1;
	EXPECT_FALSE(Rows.Refresh(Camera.Get()));
}

TEST(FDetailsPanelTargetingTests, MixedControlsUseProductionLayoutAndTypedHistory)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "MixedRowsWorld");
	ASSERT_TRUE(World->InitWorld());
	auto* Actor = World->GetPersistentLevel()->SpawnActor<AActor>("Owner");
	ASSERT_TRUE(Actor);
	auto* Sky = Cast<DSkyLightComponent>(Actor->AddInstanceComponent(DSkyLightComponent::StaticClass(), "Sky"));
	auto* Cloud = Cast<DVolumetricCloudComponent>(Actor->AddInstanceComponent(DVolumetricCloudComponent::StaticClass(), "Cloud"));
	ASSERT_TRUE(Sky && Cloud);
	LevelEditor::FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Tests::FLevelEditorModeTestHost Host(Context);
	auto& Selection = Context.GetMutableSelectionSet();
	Selection.SelectActor(Actor);
	Selection.SelectComponent(Sky);
	bool AllowEdit = true;
	auto Details = std::make_shared<LevelEditor::FMonaDetails>(Host, BuildComponentPropertyRows, [&] { return AllowEdit; }, [](bool) {});
	auto Window = std::make_shared<MWindow>();
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({380, 240}, 1));
	ASSERT_TRUE(Root.SetContent(Window));
	Root.SetStyleSet(LevelEditor::FMonaDetails::CreateStyleSet());
	Details->Attach(Window, *History.Get());
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	const auto Fields = BuildComponentPropertyRows(*Sky);
	auto Enable = MakePropertyHandle(*Sky, "bEnabled");
	EXPECT_EQ(std::ranges::count_if(Fields, [](const auto& Row) {
		return std::holds_alternative<std::shared_ptr<FBoolPropertyEdit>>(Row.Binding);
	}), 2);
	for (const auto& Row : Fields)
	{
		EXPECT_NE(Row.Label, "TextureCube");
		EXPECT_NE(Row.Label, "bMeasureGPUTime");
	}
	std::shared_ptr<MCheckBox> Check;
	std::shared_ptr<MComboBox> Combo;
	for (const auto& Row : Fields)
	{
		ASSERT_TRUE(Key(EKey::Tab));
		if (!Check && std::holds_alternative<std::shared_ptr<FBoolPropertyEdit>>(Row.Binding))
		{
			Check = std::dynamic_pointer_cast<MCheckBox>(Root.GetFocus());
			ASSERT_TRUE(Check);
			EXPECT_TRUE(Check->IsChecked());
			ASSERT_TRUE(Key(EKey::Space));
			Details->Refresh();
			bool Enabled = true;
			ASSERT_EQ(Enable->GetValue(Enabled), FPropertyAccess::Success);
			EXPECT_FALSE(Enabled);
			EXPECT_FALSE(Check->IsChecked());
			ASSERT_TRUE(History->Undo());
			Details->Refresh();
			EXPECT_TRUE(Check->IsChecked());
			ASSERT_TRUE(History->Redo());
			Details->Refresh();
			EXPECT_FALSE(Check->IsChecked());
		}
		Combo = std::dynamic_pointer_cast<MComboBox>(Root.GetFocus());
		if (Combo) break;
	}
	ASSERT_TRUE(Check && Combo);
	auto ResizeWithFocus = [&](DObject& Owner) {
		const auto Focused = Root.GetFocus();
		const auto Count = History->GetQueueLength();
		int Changes = 0;
		auto Listener = OnObjectPropertyChanged().AddLambda([&](DObject& Changed, const FPropertyChangedEvent&) {
			if (&Changed == &Owner) ++Changes;
		});
		for (float Width : {200.f, 720.f, 380.f})
		{
			auto Theme = LevelEditor::FMonaDetails::CreateStyleSet()->Values;
			if (Width < 380) Theme.Caption.Padding += 2;
			Root.SetStyleSet(FMonaStyleSet::Create(std::move(Theme)));
			Root.SetSurface({Width, 240}, 1);
			Root.Update();
			EXPECT_EQ(Root.GetFocus(), Focused);
			EXPECT_EQ(History->GetQueueLength(), Count);
			if (&Owner == Sky) EXPECT_TRUE(Combo->IsOpen());
		}
		OnObjectPropertyChanged().Remove(Listener);
		EXPECT_EQ(Changes, 0);
	};
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Down));
	ResizeWithFocus(*Sky);
	EXPECT_EQ(Sky->GetSourceMode(), ESkyLightSourceMode::SpecifiedCube);
	ASSERT_TRUE(Key(EKey::Escape));
	ASSERT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Down));
	AllowEdit = false;
	ASSERT_TRUE(Key(EKey::Enter));
	EXPECT_FALSE(Combo->IsOpen());
	EXPECT_EQ(Sky->GetSourceMode(), ESkyLightSourceMode::SpecifiedCube);
	EXPECT_EQ(Combo->GetSelection(), 0u);
	EXPECT_EQ(History->GetQueueLength(), 1u);
	AllowEdit = true;
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Down) && Key(EKey::Enter));
	Details->Refresh();
	EXPECT_EQ(Sky->GetSourceMode(), ESkyLightSourceMode::CapturedSky);
	EXPECT_EQ(Combo->GetSelection(), 1u);
	ASSERT_EQ(History->GetQueueLength(), 2u);
	ASSERT_TRUE(History->Undo());
	Details->Refresh();
	EXPECT_EQ(Combo->GetSelection(), 0u);
	ASSERT_TRUE(History->Redo());
	Details->Refresh();
	EXPECT_EQ(Combo->GetSelection(), 1u);
	Sky->SetEnabled(true);
	Details->Refresh();
	EXPECT_TRUE(Check->IsChecked());
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Up));
	Selection.SelectComponent(Cloud);
	Details->Refresh();
	EXPECT_FALSE(Combo->IsOpen());
	EXPECT_EQ(Sky->GetSourceMode(), ESkyLightSourceMode::CapturedSky);
	const auto Distance = FNumericPropertyEdit::BindScalar(MakePropertyHandle(*Cloud, "MaximumDistance"));
	ASSERT_TRUE(Distance);
	std::shared_ptr<MNumericDrag> Drag;
	for (const auto& Row : BuildComponentPropertyRows(*Cloud))
	{
		ASSERT_TRUE(Key(EKey::Tab));
		if (Row.GetMemberProperty() != Distance->GetLeaf()) continue;
		Drag = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
		break;
	}
	ASSERT_TRUE(Drag);
	const double Before = Cloud->GetMaximumDistance();
	const auto BeforeSearch = History->GetQueueLength();
	int Writes = 0;
	auto Listener = OnObjectPropertyChanged().AddLambda([&](DObject& Changed, const FPropertyChangedEvent&) {
		if (&Changed == Cloud) ++Writes;
	});
	EXPECT_TRUE(Key(EKey::Tab));
	Root.Update();
	EXPECT_TRUE(Root.Navigate(EMonaNavigation::Previous));
	Root.Update();
	EXPECT_EQ(Root.GetFocus(), Drag);
	EXPECT_TRUE(Key(EKey::Enter));
	EXPECT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = '9'}));
	EXPECT_TRUE(Key(EKey::Escape));
	EXPECT_TRUE(Key(EKey::Enter));
	EXPECT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = '-'}));
	EXPECT_TRUE(Key(EKey::Tab));
	EXPECT_FALSE(Drag->IsEditingText());
	EXPECT_NE(Root.GetFocus(), Drag);
	EXPECT_TRUE(Root.SetFocus(Drag));
	OnObjectPropertyChanged().Remove(Listener);
	EXPECT_EQ(Writes, 0);
	EXPECT_EQ(History->GetQueueLength(), BeforeSearch);
	EXPECT_EQ(Cloud->GetMaximumDistance(), Before);
	ASSERT_TRUE(Key(EKey::Right));
	EXPECT_GT(Cloud->GetMaximumDistance(), Before);
	EXPECT_EQ(Drag->GetNumber(), Cloud->GetMaximumDistance());
	ASSERT_TRUE(History->Undo());
	Details->Refresh();
	EXPECT_EQ(Drag->GetNumber(), Before);
	ASSERT_TRUE(Key(EKey::Enter));
	for (char Ch : std::string_view("12345.000000123"))
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(Ch)}));
	ResizeWithFocus(*Cloud);
	EXPECT_TRUE(Drag->IsEditingText());
	EXPECT_EQ(Cloud->GetMaximumDistance(), Before);
	ASSERT_TRUE(Key(EKey::Tab));
	EXPECT_NE(Root.GetFocus(), Drag);
	Details->Refresh();
	EXPECT_EQ(Drag->GetNumber(), Cloud->GetMaximumDistance());
	EXPECT_NE(Drag->GetNumber(), Before);
	ASSERT_EQ(History->GetQueueLength(), 3u);
	ASSERT_TRUE(History->Undo());
	Details->Refresh();
	EXPECT_EQ(Drag->GetNumber(), Before);
	ASSERT_TRUE(History->Redo());
	Details->Refresh();
	const auto Accepted = Cloud->GetMaximumDistance();
	ASSERT_TRUE(Root.SetFocus(Drag));
	ASSERT_TRUE(Key(EKey::Enter));
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = '9'}));
	Selection.SelectComponent(Sky);
	Details->Refresh();
	EXPECT_FALSE(Drag->IsEditingText());
	EXPECT_EQ(Cloud->GetMaximumDistance(), Accepted);
	EXPECT_EQ(History->GetQueueLength(), 3u);
	Details->Close();
}

TEST(FDetailsPanelTargetingTests, RetainedScalarsUseTheSameHostForUnrelatedComponents)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "ScalarRowsWorld");
	ASSERT_TRUE(World->InitWorld());
	auto* Actor = World->GetPersistentLevel()->SpawnActor<AActor>("Owner");
	ASSERT_TRUE(Actor);
	auto* Camera = Cast<DCameraComponent>(Actor->AddInstanceComponent(DCameraComponent::StaticClass(), "Camera"));
	auto* Cloud = Cast<DVolumetricCloudComponent>(Actor->AddInstanceComponent(DVolumetricCloudComponent::StaticClass(), "Cloud"));
	ASSERT_TRUE(Camera && Cloud);
	LevelEditor::FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Tests::FLevelEditorModeTestHost Host(Context);
	auto& Selection = Context.GetMutableSelectionSet();
	Selection.SelectActor(Actor);
	Selection.SelectComponent(Camera);
	auto Details = std::make_shared<LevelEditor::FMonaDetails>(Host, BuildComponentPropertyRows, [] { return true; }, [](bool) {});
	auto Window = std::make_shared<MWindow>();
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({380, 160}, 1));
	ASSERT_TRUE(Root.SetContent(Window));
	Root.SetStyleSet(LevelEditor::FMonaDetails::CreateStyleSet());
	Details->Attach(Window, *History.Get());
	auto Focus = [&](DSceneComponent& Owner, FName Name, std::string_view Group) -> std::shared_ptr<MNumericDrag> {
		Root.Update();
		const auto Field = FNumericPropertyEdit::BindScalar(MakePropertyHandle(Owner, Name));
		for (const auto& Row : BuildComponentPropertyRows(Owner))
		{
			if (!std::visit([](const auto& Binding) { return Binding->IsEditable() && Binding->Read().has_value(); }, Row.Binding)) continue;
			Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab});
			Root.Update();
			if (Field && Row.GetMemberProperty() == Field->GetLeaf())
			{
				EXPECT_EQ(Row.Group, Group);
				return std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
			}
		}
		return {};
	};
	auto Drag = [&](const std::shared_ptr<MNumericDrag>& Control, float End) {
		for (int Y = 0; Y < 160; ++Y)
		{
			if (PickNumber(Root, {40, float(Y)}) != Control) continue;
			Root.Dispatch({EMonaInput::Down, {40, float(Y)}});
			Root.Dispatch({EMonaInput::Move, {End, float(Y)}});
			return Root.GetCapture() == Control;
		}
		return false;
	};
	Root.SetSurface({200, 160}, 1);
	auto Weight = Focus(*Camera, "PostProcessBlendWeight", "Post Process");
	ASSERT_TRUE(Weight);
	bool Visible = false;
	for (int Y = 0; Y < 160; ++Y)
		if (PickNumber(Root, {40, float(Y)}) == Weight) Visible = true;
	EXPECT_TRUE(Visible);
	Root.SetSurface({720, 160}, 1);
	Root.Update();
	EXPECT_EQ(Root.GetFocus(), Weight);
	EXPECT_EQ(History->GetQueueLength(), 0u);
	Root.SetSurface({380, 160}, 1);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Left}));
	EXPECT_FLOAT_EQ(Camera->PostProcessBlendWeight, 0.95f);
	ASSERT_TRUE(History->Undo());
	Details->Refresh();
	EXPECT_EQ(Weight->GetNumber(), 1);
	ASSERT_TRUE(Drag(Weight, 20));
	EXPECT_FLOAT_EQ(Camera->PostProcessBlendWeight, 0.75f);
	auto Palette = LevelEditor::FMonaDetails::CreateStyleSet()->Values;
	Palette.Numeric.Field.Frame.Pressed = FMonaBrush::Solid(0xff456789);
	const auto HistorySize = History->GetQueueLength();
	int Changes = 0;
	auto Listener = OnObjectPropertyChanged().AddLambda([&](DObject& Owner, const FPropertyChangedEvent&) {
		if (&Owner == Camera) ++Changes;
	});
	Root.SetStyleSet(FMonaStyleSet::Create(std::move(Palette)));
	Root.Update();
	OnObjectPropertyChanged().Remove(Listener);
	EXPECT_EQ(Changes, 0);
	EXPECT_EQ(History->GetQueueLength(), HistorySize);
	EXPECT_EQ(Root.GetCapture(), Weight);
	EXPECT_FLOAT_EQ(Camera->PostProcessBlendWeight, 0.75f);
	Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape});
	EXPECT_EQ(Camera->PostProcessBlendWeight, 1.f);
	Camera->PostProcessBlendWeight = 0.5f;
	Details->Refresh();
	EXPECT_EQ(Weight->GetNumber(), 0.5);
	ASSERT_TRUE(Drag(Weight, 20));
	Selection.SelectComponent(Cloud);
	Details->Refresh();
	EXPECT_EQ(Camera->PostProcessBlendWeight, 0.5f);
	EXPECT_FALSE(Root.GetCapture());
	auto Priority = Focus(*Cloud, "Priority", "Activation");
	ASSERT_TRUE(Priority);
	ASSERT_TRUE(Drag(Priority, 20));
	Root.Dispatch({EMonaInput::Up, {20, 20}});
	EXPECT_EQ(Cloud->GetPriority(), -5);
	EXPECT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	Details->Refresh();
	EXPECT_EQ(Priority->GetNumber(), 0);
	ASSERT_TRUE(History->Redo());
	Details->Refresh();
	EXPECT_EQ(Priority->GetNumber(), -5);
	Cloud->SetPriority(999);
	Details->Refresh();
	ASSERT_TRUE(Drag(Priority, 60));
	EXPECT_EQ(Priority->GetNumber(), 1000);
	Root.CancelInteraction();
	EXPECT_EQ(Cloud->GetPriority(), 999);
	ASSERT_TRUE(Drag(Priority, 20));
	Details->Close();
	EXPECT_EQ(Cloud->GetPriority(), 999);
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(Actor->DestroyInstanceComponent(Cloud));
	Selection.SelectComponent(Camera);
	// A readable, locked row is passive. Only the history buttons accept focus.
	struct FLockedNumber final : FNumericPropertyEdit
	{
		auto Read() const -> std::optional<double> override { return 42.; }
	};
	auto LockedLayout = [](DSceneComponent&) {
		return std::vector<FRetainedPropertyRow>{{"Group", "Locked", std::make_shared<FLockedNumber>()}};
	};
	Details = std::make_shared<LevelEditor::FMonaDetails>(Host, LockedLayout, [] { return true; }, [](bool) {});
	Details->Attach(Window, *History.Get());
	Root.Update();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
	auto Button = std::dynamic_pointer_cast<MButton>(Root.GetFocus());
	ASSERT_TRUE(Button);
	Details->Refresh();
	Root.Update();
	EXPECT_EQ(Root.GetFocus(), Button);
	for (int Y = 0; Y < 160; ++Y)
		EXPECT_FALSE(PickNumber(Root, {40, float(Y)}));
	Details->Close();
}

TEST(FDetailsPanelTargetingTests, RetainedLocationFollowsViewportGizmoAndHistory)
{
	using namespace Durin;
	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "GizmoDetailsWorld");
	ASSERT_TRUE(World->InitWorld());
	auto* Actor = World->GetPersistentLevel()->SpawnActor<AActor>("Owner");
	ASSERT_TRUE(Actor);
	auto* Parent = Cast<DSceneComponent>(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Parent"));
	ASSERT_TRUE(Parent);
	auto* Component = Cast<DSceneComponent>(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Target"));
	ASSERT_TRUE(Component);
	ASSERT_EQ(Component->GetAttachParent(), Parent);
	Parent->SetRelativeLocation({100, 10, -5});
	LevelEditor::FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Tests::FLevelEditorModeTestHost Host(Context);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	Context.GetMutableSelectionSet().SelectComponent(Component);
	auto Details = std::make_shared<LevelEditor::FMonaDetails>(Host, PropertyEditor::BuildComponentPropertyRows,
		[] { return true; }, [](bool) {});
	auto Window = std::make_shared<MWindow>();
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({380, 600}, 1));
	ASSERT_TRUE(Root.SetContent(Window));
	Root.SetStyleSet(LevelEditor::FMonaDetails::CreateStyleSet());
	Details->Attach(Window, *History.Get());
	Root.Update();
	std::array<std::shared_ptr<MNumericDrag>, 3> Axes;
	for (auto& Axis : Axes)
	{
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
		Axis = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
		ASSERT_TRUE(Axis);
	}
	auto CheckLocation = [&](FVector3 Expected) {
		Details->Refresh();
		EXPECT_EQ(Component->GetRelativeLocation(), Expected);
		for (int Axis = 0; Axis < 3; ++Axis)
			EXPECT_DOUBLE_EQ(Axes[Axis]->GetNumber(), Expected[Axis]);
	};
	TStrongObjectPtr<DTransformProxy> Proxy(NewObject<DTransformProxy>());
	TStrongObjectPtr<DTransformGizmoStateTarget> State(NewObject<DTransformGizmoStateTarget>());
	Proxy->AddComponent(Component);
	auto BeginMove = [&] {
		State->Initialize(Proxy.Get(), FTransformGizmoTransactionProvider(History.Get()), "Move component");
		return State->BeginUpdate();
	};
	ASSERT_TRUE(BeginMove());
	auto Frame = Proxy->GetTransform();
	const FVector3 Offset{4, -2, 1};
	Frame.Translation += Offset;
	Proxy->SetTransform(Frame);
	CheckLocation(Offset);
	State->CancelUpdate();
	CheckLocation(FVector3(0));
	EXPECT_EQ(History->GetQueueLength(), 0u);

	ASSERT_TRUE(BeginMove());
	Proxy->SetTransform(Frame);
	// Release before the panel has seen the final motion.
	ASSERT_TRUE(State->EndUpdate());
	CheckLocation(Offset);
	ASSERT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	CheckLocation(FVector3(0));
	ASSERT_TRUE(History->Redo());
	CheckLocation(Offset);
	Parent->SetRelativeLocation({200, 30, 0});
	CheckLocation(Offset);
	Details->Close();
}

TEST(FDetailsPanelTargetingTests, RetainedRowsFollowSelectionHistoryAndWindowLifetime)
{
	using namespace Durin;
	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "RetainedDetailsWorld");
	ASSERT_TRUE(World->InitWorld());
	auto* Actor = World->GetPersistentLevel()->SpawnActor<AActor>("CameraOwner");
	ASSERT_TRUE(Actor);
	auto* Camera = Cast<DCameraComponent>(Actor->AddInstanceComponent(DCameraComponent::StaticClass(), "PreviewCamera"));
	ASSERT_TRUE(Camera);
	auto* Replacement = Cast<DSceneComponent>(Actor->AddInstanceComponent(DSceneComponent::StaticClass(), "Replacement"));
	ASSERT_TRUE(Replacement);
	LevelEditor::FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Tests::FLevelEditorModeTestHost Host(Context);
	auto& Selection = Context.GetMutableSelectionSet();
	Selection.SelectActor(Actor);
	Selection.SelectComponent(Camera);
	int Prepared = 0;
	auto Details = std::make_shared<LevelEditor::FMonaDetails>(Host, PropertyEditor::BuildComponentPropertyRows,
		[&] { return ++Prepared > 1; }, [](bool) {});
	auto Window = std::make_shared<MWindow>();
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({380, 600}, 1));
	ASSERT_TRUE(Root.SetContent(Window));
	Root.SetStyleSet(LevelEditor::FMonaDetails::CreateStyleSet());
	Details->Attach(Window, *History.Get());
	auto Initial = Root.Update();
	Details->Refresh();
	EXPECT_EQ(Root.Update(), Initial);
	auto Tab = [&] { return Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}); };
	ASSERT_TRUE(Tab());
	auto X = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	ASSERT_TRUE(X);
	// A refused handoff must leave both controls and history untouched.
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Right}));
	EXPECT_EQ(X->GetNumber(), 0);
	EXPECT_EQ(History.Get()->GetQueueLength(), 0u);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Right}));
	EXPECT_DOUBLE_EQ(Camera->GetRelativeLocation().x, 0.1);
	EXPECT_EQ(Prepared, 2);
	ASSERT_TRUE(Tab());
	auto Y = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	ASSERT_TRUE(Y);
	Y->SetNumber(42);
	Details->Refresh();
	EXPECT_EQ(Y->GetNumber(), 42);
	ASSERT_TRUE(History.Get()->Undo());
	Details->Refresh();
	EXPECT_EQ(X->GetNumber(), 0);
	EXPECT_EQ(Y->GetNumber(), 0);
	Y->SetNumber(42);
	ASSERT_TRUE(History.Get()->Redo());
	Details->Refresh();
	EXPECT_EQ(Y->GetNumber(), 0);
	EXPECT_DOUBLE_EQ(X->GetNumber(), 0.1);
	// A preview from a second editor must reach X through the notification alone.
	PropertyEditor::FComponentNumberEdit External(*Camera, PropertyEditor::EComponentNumber::X);
	std::string Error;
	ASSERT_TRUE(External.Begin(Error)) << Error;
	Y->SetNumber(42);
	ASSERT_TRUE(External.Preview(3.25, Error)) << Error;
	Details->Refresh();
	EXPECT_DOUBLE_EQ(X->GetNumber(), 3.25);
	EXPECT_EQ(Y->GetNumber(), 42);
	ASSERT_TRUE(External.Finish(false, Error)) << Error;
	Details->Refresh();
	EXPECT_DOUBLE_EQ(X->GetNumber(), 0.1);
	auto OtherView = PropertyEditor::MakePropertyHandle(*Camera, "RelativeLocation");
	for (double Value : {-2.125, 0.1})
	{
		ASSERT_EQ(OtherView->SetValue(FVector3(Value, 0, 0), PropertyEditor::EPropertyValueSetFlags::NotTransactable),
			PropertyEditor::FPropertyAccess::Success);
		Details->Refresh();
		EXPECT_DOUBLE_EQ(X->GetNumber(), Value);
		EXPECT_EQ(Y->GetNumber(), 0);
	}
	EXPECT_EQ(History.Get()->GetQueueLength(), 1u);
	ASSERT_TRUE(Tab() && Tab());
	const float Original = Camera->GetFieldOfViewDegrees();
	auto Fov = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	ASSERT_TRUE(Fov);
	Camera->SetFieldOfViewDegrees(Original - 5.f);
	Details->Refresh();
	EXPECT_DOUBLE_EQ(Fov->GetNumber(), Original - 5.f);
	Camera->SetFieldOfViewDegrees(Original);
	Details->Refresh();
	EXPECT_DOUBLE_EQ(Fov->GetNumber(), Original);
	EXPECT_EQ(History.Get()->GetQueueLength(), 1u);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Right}));
	EXPECT_FLOAT_EQ(Camera->GetFieldOfViewDegrees(), Original + 0.1f);

	auto StartDrag = [&] {
		for (int Y = 0; Y < 600; ++Y)
		{
			if (PickNumber(Root, {10, float(Y)}) != X) continue;
			Root.Dispatch({EMonaInput::Down, {10, float(Y)}});
			Root.Dispatch({EMonaInput::Move, {50, float(Y)}});
			return Root.GetCapture() == X;
		}
		return false;
	};
	for (bool Escape : {true, false})
	{
		ASSERT_TRUE(StartDrag());
		if (Escape) Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape});
		else Root.CancelInteraction();
		Root.Dispatch({EMonaInput::Up, {50, 20}});
		Details->Refresh();
		EXPECT_FALSE(Root.GetCapture());
		EXPECT_DOUBLE_EQ(Camera->GetRelativeLocation().x, 0.1);
		EXPECT_DOUBLE_EQ(X->GetNumber(), 0.1);
		EXPECT_EQ(History.Get()->GetQueueLength(), 2u);
	}
	ASSERT_TRUE(StartDrag());
	EXPECT_DOUBLE_EQ(Camera->GetRelativeLocation().x, 1.1);
	// Change the target between the last preview and release, before the next UI tick.
	Selection.SelectComponent(Replacement);
	Root.Dispatch({EMonaInput::Up, {90, 20}});
	EXPECT_EQ(Replacement->GetRelativeLocation(), FVector3(0));
	Details->Refresh();
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_DOUBLE_EQ(Camera->GetRelativeLocation().x, 0.1);
	Root.Dispatch({EMonaInput::Up, {80, 20}});
	EXPECT_EQ(History.Get()->GetQueueLength(), 2u);
	Selection.SelectComponent(Camera);
	Details->Refresh();
	ASSERT_TRUE(Tab());
	X = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	ASSERT_TRUE(X && StartDrag());
	Window->RequestCloseWindow();
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_DOUBLE_EQ(Camera->GetRelativeLocation().x, 0.1);
	EXPECT_EQ(History.Get()->GetQueueLength(), 2u);
	Details->Attach(Window, *History.Get());
	ASSERT_TRUE(Tab());
	X = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	ASSERT_TRUE(X && StartDrag());
	ASSERT_TRUE(Details->Settle(true));
	Details->Refresh();
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_DOUBLE_EQ(Camera->GetRelativeLocation().x, 1.1);
	EXPECT_EQ(History.Get()->GetQueueLength(), 3u);
	ASSERT_TRUE(Tab());
	X = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	ASSERT_TRUE(X && StartDrag());
	// The document can detach while a drag still owns capture.
	Context.SynchronizeWorld(nullptr);
	Details->Refresh();
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_FALSE(Tab());
	EXPECT_DOUBLE_EQ(Camera->GetRelativeLocation().x, 1.1);
	Root.Dispatch({EMonaInput::Up, {90, 20}});
	EXPECT_EQ(History.Get()->GetQueueLength(), 3u);
	Context.SynchronizeWorld(World);
	Selection.SelectActor(Actor);
	Selection.SelectComponent(Camera);
	Details->Refresh();
	ASSERT_TRUE(Tab());
	X = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	ASSERT_TRUE(X && StartDrag());
	ASSERT_TRUE(Details->Settle(false));
	ASSERT_TRUE(Actor->DestroyInstanceComponent(Camera));
	Selection.SelectComponent(nullptr);
	Details->Refresh();
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_FALSE(Tab());
	Root.Dispatch({EMonaInput::Up, {90, 20}});
	EXPECT_EQ(History.Get()->GetQueueLength(), 3u);
	Details->Close();
}

// A controlled CPU comparison, independent of window presentation and physical input.
TEST(FDetailsPanelTargetingTests, CompareCameraRowBuilds)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	const char* Path = std::getenv("DURIN_MONA_ROWS");
	if (!Path) GTEST_SKIP() << "Set DURIN_MONA_ROWS to a fresh CSV path for the Windows review.";
	const char* Windows = std::getenv("WINDIR");
	ASSERT_NE(Windows, nullptr);
	const auto Font = std::filesystem::path(Windows) / "Fonts" / "segoeui.ttf";
	ASSERT_TRUE(std::filesystem::exists(Font));
	std::ofstream Out(Path, std::ios::out | std::ios::noreplace);
	ASSERT_TRUE(Out);
	Out << "workload,pair,host,frame,preview_us,total_us,root_update_us,x,height,refresh_us\n";

	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	struct FRestoreApplication
	{
		std::shared_ptr<FGenericApplication> Previous = GApp;
		~FRestoreApplication() { Mona::FMonaApplication::Shutdown(); GApp = std::move(Previous); }
	} Restore;
	Mona::FMonaApplication::Create();

	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "RowReviewWorld");
	ASSERT_TRUE(World->InitWorld());
	auto* Actor = World->GetPersistentLevel()->SpawnActor<AActor>("CameraOwner");
	ASSERT_TRUE(Actor);
	auto* Camera = Cast<DCameraComponent>(Actor->AddInstanceComponent(DCameraComponent::StaticClass(), "PreviewCamera"));
	ASSERT_TRUE(Camera);
	LevelEditor::FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	Context.GetMutableSelectionSet().SelectComponent(Camera);

	const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ImContext(ImGui::CreateContext(), ImGui::DestroyContext);
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {380, 240};
	IO.DeltaTime = 1.f / 60;
	IO.IniFilename = nullptr;
	ASSERT_TRUE(IO.Fonts->AddFontFromFileTTF(Font.string().c_str(), 16));
	IO.Fonts->Build();
	auto& Style = ImGui::GetStyle();
	Style.FontSizeBase = 16;
	Style.WindowPadding = Style.ItemSpacing = {0, 0};
	Style.WindowBorderSize = 0;

	const auto Fields = BuildCustomComponentRows(*Camera);
	ASSERT_EQ(Fields.size(), 4u);
	std::array<std::shared_ptr<FNumericPropertyEdit>, 4> Numbers;
	for (size_t I = 0; I < Fields.size(); ++I)
		Numbers[I] = std::get<std::shared_ptr<FNumericPropertyEdit>>(Fields[I].Binding);
	const auto& XBinding = Numbers.front();
	FRetainedPropertyRefresh Rows;
	using FClock = std::chrono::steady_clock;
	using FMicroseconds = std::chrono::duration<double, std::micro>;
	std::string Error;
	int Writes = 0;
	double Preview = 0;
	auto Edit = [&](EMonaEdit Phase, double Value) -> std::optional<double> {
		if (Phase == EMonaEdit::Preview)
		{
			const auto Start = FClock::now();
			if (!XBinding->PreviewSlider(Value, Error)) return {};
			Preview = FMicroseconds(FClock::now() - Start).count();
			++Writes;
		}
		return Value;
	};
	std::array<std::shared_ptr<MNumericDrag>, 4> Controls;
	std::array<std::string, 4> Formats;
	auto Stack = std::make_shared<MVerticalBox>();
	for (size_t I = 0; I < Fields.size(); ++I)
	{
		auto Number = LevelEditor::MakeMonaNumber(Fields[I].Label, *Numbers[I]);
		Formats[I] = std::format("{}     %.{}f{}{}", Number.Caption, Number.Precision,
			Number.Units.empty() ? "" : " ", Number.Units);
		Controls[I] = MNumericDrag::Create(Numbers[I]->Read().value(), Number, Edit);
		Rows.Add(*Camera, Numbers[I], Controls[I]->GetNumber(),
			[Control = Controls[I]](double Current) { Control->SetNumber(Current); });
		ASSERT_TRUE(Stack->AddChild(Controls[I]));
	}
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({380, 240}, 1));
	ASSERT_TRUE(Root.SetContent(Stack));
	Root.Update();
	const float Height = Controls.front()->GetCachedDesiredSize().y;
	ASSERT_LE(Height * 4, IO.DisplaySize.y);
	Style.FramePadding = {8, (Height - 16) / 2};
	struct FSample { double Preview, Total, Update, X, Refresh; };
	for (bool Changing : {false, true})
	for (int Pair = 1; Pair <= 3; ++Pair)
	for (bool Retained : {Pair == 2, Pair != 2})
	{
		std::array<FSample, 780> Samples;
		struct FScopedListener
		{
			FDelegateHandle Handle;
			~FScopedListener() { if (Handle.IsValid()) OnObjectPropertyChanged().Remove(Handle); }
		} Listener;
		if (Retained)
			Listener.Handle = OnObjectPropertyChanged().AddLambda([&](DObject& Owner, const FPropertyChangedEvent& Event) {
				if (&Owner == Camera) Rows.Invalidate(Owner, Event);
			});
		Controls.front()->SetNumber(0);
		Root.Update();
		ASSERT_EQ(Context.GetSelectionSet().GetSelectedComponent(), Camera);
		ASSERT_EQ(Camera->GetRelativeLocation(), FVector3(0));
		if (Changing)
		{
			ASSERT_TRUE(XBinding->Begin(Error)) << Error;
		}
		// Hover, press, then reverse every 60 steps to keep the pointer inside X.
		const int Count = static_cast<int>(Samples.size());
		for (int Frame = -2; Frame <= Count; ++Frame)
		{
			const int Step = Changing ? std::clamp(Frame + 1, 0, Count) % 120 : 0;
			const int Offset = std::min(Step, 120 - Step);
			const FVector2f Position{12.f + 4.f * Offset, 12.f};
			const bool Press = Changing && Frame == -1;
			const bool Release = Changing && Frame == Count;
			if (!Retained)
			{
				IO.AddMousePosEvent(Position.x, Position.y);
				if (Press || Release) IO.AddMouseButtonEvent(0, Press);
				ImGui::NewFrame();
				ImGui::SetNextWindowPos({0, 0});
				ImGui::SetNextWindowSize(IO.DisplaySize);
				ImGui::Begin("Rows", nullptr, ImGuiWindowFlags_NoDecoration);
			}
			Writes = 0;
			Preview = 0;
			FClock::time_point Update;
			FClock::time_point BeforeRefresh;
			bool Valid = true;
			const auto Start = FClock::now();
			if (Retained)
			{
				if (Changing)
					Root.Dispatch({Press ? EMonaInput::Down : Release ? EMonaInput::Up : EMonaInput::Move, Position});
				BeforeRefresh = FClock::now();
				Valid = Rows.Refresh(Camera);
				Update = FClock::now();
				Root.Update();
			}
			else
			{
				for (size_t I = 0; I < Fields.size(); ++I)
				{
					// The direct path also needs the current permission to choose its control.
					if (!Numbers[I]->IsEditable()) continue;
					double Value = Numbers[I]->Read().value();
					ImGui::SetNextItemWidth(380);
					ImGui::PushID(static_cast<int>(I));
					if (ImGui::DragScalar("##Value", ImGuiDataType_Double, &Value, 0.025f, nullptr, nullptr, Formats[I].c_str()))
						Edit(EMonaEdit::Preview, Value);
					ImGui::PopID();
				}
			}
			const auto End = FClock::now();
			if (!Retained)
			{
				const auto Last = ImGui::GetItemRectMax();
				ImGui::End();
				ImGui::Render();
				ASSERT_FLOAT_EQ(Last.y, 4 * Height);
			}
			const double X = Camera->GetRelativeLocation().x;
			const bool Moving = Frame >= 0 && Frame < Count;
			ASSERT_EQ(Writes, int(Changing && Moving)) << Frame << " " << Error;
			ASSERT_NEAR(X, Offset * 0.1, 1e-6);
			if (Moving) Samples[Frame] = {Preview, FMicroseconds(End - Start).count(),
				Retained ? FMicroseconds(End - Update).count() : 0, X,
				Retained ? FMicroseconds(Update - BeforeRefresh).count() : 0};
			if (Retained)
			{
				ASSERT_TRUE(Valid);
				ASSERT_DOUBLE_EQ(Controls.front()->GetNumber(), X);
			}
		}
		if (Changing)
		{
			ASSERT_TRUE(XBinding->Finish(true, Error)) << Error;
			ASSERT_EQ(History->GetQueueLength(), 1u);
			ASSERT_TRUE(History->Undo());
			ASSERT_EQ(Camera->GetRelativeLocation(), FVector3(0));
			History->Reset();
		}
		for (size_t I = 0; I < Samples.size(); ++I)
		{
			const auto& S = Samples[I];
			Out << (Changing ? "drag" : "idle") << ',' << Pair << ',' << (Retained ? "retained" : "immediate")
				<< ',' << I << ',' << S.Preview << ',' << S.Total << ',';
			if (Retained) Out << S.Update;
			Out << ',' << S.X << ',' << Height << ',';
			if (Retained) Out << S.Refresh;
			Out << '\n';
		}
	}
	Out.close();
	ASSERT_TRUE(Out);
}

TEST(FDetailsPanelTargetingTests, DefaultsToActorAndPreservesRootlessActorState)
{
	auto* RootlessActor = Durin::NewObject<Durin::AActor>();
	ASSERT_NE(RootlessActor, nullptr);
	auto* LogicComponent = RootlessActor->AddInstanceComponent(Durin::DActorComponent::StaticClass(), "Logic");
	ASSERT_NE(LogicComponent, nullptr);
	ASSERT_EQ(RootlessActor->GetRootComponent(), nullptr);
	const size_t RootlessComponentCount = RootlessActor->GetComponents().size();

	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveDefaultComponent(RootlessActor), nullptr);
	EXPECT_EQ(RootlessActor->GetRootComponent(), nullptr);
	EXPECT_EQ(RootlessActor->GetComponents().size(), RootlessComponentCount);

	auto* RootComponent = Durin::Cast<Durin::DSceneComponent>(
		RootlessActor->AddInstanceComponent(Durin::DSceneComponent::StaticClass(), "Root"));
	ASSERT_NE(RootComponent, nullptr);
	EXPECT_EQ(RootlessActor->GetRootComponent(), RootComponent);
	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveDefaultComponent(RootlessActor), nullptr);
	ASSERT_TRUE(RootlessActor->DestroyInstanceComponent(RootComponent));
	EXPECT_EQ(RootlessActor->GetRootComponent(), nullptr);
	EXPECT_FALSE(RootlessActor->OwnsComponent(RootComponent));
	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveSelectedComponent(RootlessActor, RootComponent), nullptr);

	Durin::MarkObjectHierarchyAsGarbage(RootlessActor);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FDetailsPanelTargetingTests, PreservesExplicitActorSelectionAndRecoversInvalidComponents)
{
	auto* RootedActor = Durin::NewObject<Durin::AActor>();
	auto* RootComponent = Durin::Cast<Durin::DSceneComponent>(
		RootedActor->AddInstanceComponent(Durin::DSceneComponent::StaticClass(), "Root"));
	ASSERT_NE(RootComponent, nullptr);
	auto* OwnedComponent = RootedActor->AddInstanceComponent(Durin::DActorComponent::StaticClass(), "Owned");
	ASSERT_NE(OwnedComponent, nullptr);

	auto* OtherActor = Durin::NewObject<Durin::AActor>();
	auto* ForeignComponent = OtherActor->AddInstanceComponent(Durin::DActorComponent::StaticClass(), "Foreign");
	ASSERT_NE(ForeignComponent, nullptr);

	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveSelectedComponent(RootedActor, nullptr), nullptr);
	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveSelectedComponent(RootedActor, OwnedComponent), OwnedComponent);
	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveSelectedComponent(RootedActor, ForeignComponent), nullptr);
	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveSelectedComponent(OtherActor, RootComponent), nullptr);

	Durin::MarkObjectHierarchyAsGarbage(RootedActor);
	Durin::MarkObjectHierarchyAsGarbage(OtherActor);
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

TEST(FWorldOutlinerRangeSelectionTests, RangeUsesLastToggledActorEvenAfterDeselection)
{
	auto* World = Durin::NewObject<Durin::DWorld>(Durin::GetTransientPackage(), "RangeSelectionWorld");
	World->InitWorld();
	auto* Level = World->GetPersistentLevel();
	auto* A = Level->SpawnActor<Durin::AActor>("A");
	auto* B = Level->SpawnActor<Durin::AActor>("B");
	auto* C = Level->SpawnActor<Durin::AActor>("C");
	ASSERT_TRUE(A && B && C);
	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::LevelEditor::FWorldOutlinerRangeSelection Outliner(Context.GetMutableSelectionSet());
	const auto& Selection = Context.GetSelectionSet();
	Context.SynchronizeWorld(World);
	Context.GetMutableSelectionSet().SelectActor(A);
	Context.GetMutableSelectionSet().ToggleActorSelection(B);
	Context.GetMutableSelectionSet().ToggleActorSelection(B);
	ASSERT_EQ(Selection.GetPrimarySelectedActor(), A);
	Outliner.RequestRange(C);
	Outliner.ApplyPendingRange({A, B, C});
	ASSERT_EQ(Selection.GetSelectedActors().size(), 2u);
	EXPECT_EQ(Selection.GetSelectedActors()[0].Get(), B);
	EXPECT_EQ(Selection.GetSelectedActors()[1].Get(), C);
	EXPECT_EQ(Selection.GetPrimarySelectedActor(), C);

	Outliner.RequestRange(A);
	Context.GetMutableSelectionSet().SelectActor(B);
	Outliner.ApplyPendingRange({A, B, C});
	EXPECT_EQ(Selection.GetSelectedActors().size(), 1u);
	EXPECT_EQ(Selection.GetPrimarySelectedActor(), B);

	Context.SynchronizeWorld(nullptr);
	EXPECT_TRUE(Selection.GetSelectedActors().empty());
	EXPECT_EQ(Selection.GetPrimarySelectedActor(), nullptr);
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
	FPlayWorldCommands Commands(EditorHost, [&](FPlayRequest& Request)
	{
		++PrepareCalls;
		LastRequest = Request;
		Request.SourceLevel = Level;
		Request.CameraLocation = {-5.0, -5.0, 3.0};
		Request.CameraTarget = {0.0, 0.0, 0.0};
		return bAllowStart;
	}, [](std::string Error) { ADD_FAILURE() << Error; });
	Commands.GetOptions().StartLocation = EPlayStartLocation::EditorCamera;
	Commands.GetOptions().bSimulatePhysics = false;

	const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ImContext(ImGui::CreateContext(), ImGui::DestroyContext);
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {640, 480};
	IO.DeltaTime = 1.f / 60;
	IO.IniFilename = nullptr;
	IO.Fonts->Build();
	auto Press = [&](ImGuiKey Key, bool bCtrl = false)
	{
		IO.AddKeyEvent(ImGuiMod_Ctrl, bCtrl);
		IO.AddKeyEvent(Key, true);
		ImGui::NewFrame();
		Commands.ProcessShortcuts();
		ImGui::EndFrame();
		IO.AddKeyEvent(Key, false);
		IO.AddKeyEvent(ImGuiMod_Ctrl, false);
		ImGui::NewFrame();
		ImGui::EndFrame();
	};

	EXPECT_FALSE(Commands.Start());
	Press(ImGuiKey_F5);
	EXPECT_EQ(PrepareCalls, 2);
	EXPECT_FALSE(EditorHost.IsPlaying());
	Press(ImGuiKey_F5, true);
	EXPECT_EQ(PrepareCalls, 3);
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

	Press(ImGuiKey_F5);
	ASSERT_TRUE(EditorHost.IsPlaying());
	EXPECT_EQ(PrepareCalls, 5);
	EXPECT_EQ(LastRequest.StartLocation, EPlayStartLocation::EditorCamera);
	EXPECT_EQ(LastRequest.Destination, EPlayDestination::EmbeddedViewport);
	EXPECT_FALSE(Commands.IsRuntimePhysicsEnabled());

	auto* PlayWorld = EditorHost.GetPlayWorld();
	ASSERT_NE(PlayWorld, nullptr);
	int TimerCalls = 0;
	PlayWorld->GetTimerManager().SetTimer(0.1, [&] { ++TimerCalls; }, 0.1);
	const FWorldTickContext Tick{.DeltaSeconds = 0.11f};
	Press(ImGuiKey_F6);
	ASSERT_TRUE(EditorHost.IsPlaySessionPaused());
	PlayWorld->Tick(Tick);
	EXPECT_EQ(TimerCalls, 0);
	Press(ImGuiKey_F7);
	PlayWorld->Tick(Tick);
	EXPECT_EQ(TimerCalls, 1);
	PlayWorld->Tick(Tick);
	EXPECT_EQ(TimerCalls, 1);
	EXPECT_TRUE(EditorHost.IsPlaySessionPaused());
	Press(ImGuiKey_F6);
	EXPECT_FALSE(EditorHost.IsPlaySessionPaused());
	Press(ImGuiKey_F5);
	EXPECT_TRUE(EditorHost.IsPlaying());
	EditorHost.Tick(0.0f, false);
	EXPECT_FALSE(EditorHost.IsPlaying());
}
