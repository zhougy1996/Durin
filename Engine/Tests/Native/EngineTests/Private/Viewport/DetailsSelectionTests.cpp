#include "Editor/DetailRowTestSupport.h"
#include "Panels/DetailsPanelTargeting.h"
#include "Math/Operations.h"
#include "Application/MonaInputBindingManager.h"
#include "Widgets/MWidget.h"
#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/MonaDetailsView.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "PropertyEditor/NumericPropertyEdit.h"
#include "PropertyEditor/PropertyHandle.h"
#include "Actors/SceneOutlinerDragDrop.h"
#include "EditorSupportDelegates.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Components/CameraComponent.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SkyLightComponent.h"
#include "Texture/TextureCube.h"
#include "Components/VolumetricCloudComponent.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MTableView.h"
#include "Editor/EditorActorSubsystemTestSupport.h"
#include "Editor/PlayWorldCommands.h"
#include "Panels/WorldOutlinerHierarchy.h"
#include "Panels/WorldOutlinerRangeSelection.h"
#include "Panels/WorldOutlinerRowSelection.h"
#include "Panels/WorldOutlinerTreeSelection.h"
#include "Actors/SceneOutlinerDropTarget.h"
#include "Workspace/ActorHierarchyDropTarget.h"
#include "DObject/Package.h"
#include "DObject/PropertyChange.h"

#include "Components/ActorComponent.h"
#include "Components/SceneComponent.h"
#include "DObject/Property.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Application/MonaUICommandList.h"
#include "Workspace/LevelEditorContext.h"
#include "DObject/DObjectGlobals.h"

#include <gtest/gtest.h>

namespace
{
	using namespace Durin;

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

TEST(FDetailsPanelTargetingTests, IdleScalarSkipsReadsUntilDirectChangeNotificationOrReplay)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	struct FObservedNumber final : FNumericPropertyEdit
	{
		explicit FObservedNumber(std::shared_ptr<IPropertyHandle> Axis)
		{
			Handle = std::move(Axis);
			MemberProperty = Handle->GetMemberProperty();
			Leaf = Handle->GetProperty();
		}
		mutable int Reads = 0;
		auto Read() const -> std::optional<FNumericValue> override
		{
			++Reads;
			return FNumericPropertyEdit::Read();
		}
	};
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	auto Axis = MakePropertyHandle(*Camera.Get(), "RelativeLocation")->GetChildHandle("x");
	ASSERT_TRUE(Axis);
	auto Binding = std::make_shared<FObservedNumber>(Axis);
	FRetainedPropertyRefresh Rows;
	double Display = 0;
	int Published = 0;
	Rows.Add(*Camera.Get(), Binding, Binding->Read(), [&](FNumericValue Value) {
		Display = Value.AsDouble();
		++Published;
	});
	ASSERT_TRUE(Rows.RefreshVisibleOwners());
	const auto Warm = Binding->Reads;
	for (int I = 0; I < 10; ++I) ASSERT_TRUE(Rows.RefreshVisibleOwners());
	EXPECT_EQ(Binding->Reads, Warm);
	Camera->SetRelativeLocation({17, 0, 0});
	ASSERT_TRUE(Rows.RefreshVisibleOwners());
	EXPECT_EQ(Display, 17);
	EXPECT_EQ(Published, 1);
	const auto* Member = Axis->GetMemberProperty();
	const FPropertyPathSegment Path[] = {{Member}};
	Rows.Invalidate(*Camera.Get(), {Member, Member, Path});
	ASSERT_TRUE(Rows.RefreshVisibleOwners());
	EXPECT_EQ(Published, 2);
	Rows.InvalidateAll();
	ASSERT_TRUE(Rows.RefreshVisibleOwners());
	EXPECT_EQ(Published, 3);
}

TEST(FDetailsPanelTargetingTests, RetainedRefreshScopesPendingChangesAndFallsBackForStructure)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	TStrongObjectPtr<DCameraComponent> Other(NewObject<DCameraComponent>());
	FRetainedPropertyRefresh Rows;
	std::weak_ptr<FNumericPropertyEdit> LastBinding;
	double X = 0, Y = 0, Z = 0, OtherX = 0;
	int Published = 0;
	auto Add = [&](DCameraComponent& Owner, FName Field, double& Output) {
		auto Binding = FNumericPropertyEdit::BindScalar(MakePropertyHandle(Owner, "RelativeLocation")->GetChildHandle(Field));
		ASSERT_TRUE(Binding);
		LastBinding = Binding;
		Rows.Add(Owner, Binding, Output, [&](FNumericValue Value) { Output = Value.AsDouble(); ++Published; });
	};
	Add(*Camera.Get(), "x", X);
	Add(*Camera.Get(), "y", Y);
	Add(*Camera.Get(), "z", Z);
	Add(*Other.Get(), "x", OtherX);
	// Silent changes make any unintended sibling or cross-object refresh observable.
	Camera->SetRelativeLocation({1, 2, 3});
	Other->SetRelativeLocation({4, 0, 0});
	auto Location = MakePropertyHandle(*Camera.Get(), "RelativeLocation");
	auto Member = Location->GetProperty();
	auto Mark = [&](FName Field, EPropertyChangeType::Type Type = EPropertyChangeType::Interactive) {
		auto* Leaf = Location->GetChildHandle(Field)->GetProperty();
		const FPropertyPathSegment Path[] = {{Member}, {Leaf}};
		Rows.Invalidate(*Camera.Get(), {Member, Leaf, Path, Type});
	};
	Mark("x");
	Mark("x");
	Mark("z");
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
	Mark("x");
	Mark("x", EPropertyChangeType::ArrayRemove);
	ASSERT_TRUE(Rows.Refresh());
	EXPECT_EQ(OtherX, 4);
	Other->SetRelativeLocation({8, 0, 0});
	Rows.Invalidate(*Camera.Get(), {});
	Mark("x");
	ASSERT_TRUE(Rows.Refresh());
	EXPECT_EQ(OtherX, 8);
	const int Before = Published;
	ASSERT_TRUE(Rows.Refresh(Camera.Get()));
	EXPECT_EQ(Published, Before);
	Camera->SetRelativeLocation({5, 9, 7});
	Mark("x");
	ASSERT_TRUE(Rows.Refresh(Camera.Get()));
	EXPECT_EQ(Published, Before + 2);
	EXPECT_EQ(Y, 9);
	Mark("x");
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
	auto Publish = [&](FNumericValue Value) { Values.push_back(Value.AsDouble()); };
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
		const auto Layout = BuildComponentLayout(Owner);
		const auto Fields = Durin::Tests::PropertyRows(Layout);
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
			const auto FreshLayout = BuildComponentLayout(Owner);
			const auto Fresh = Durin::Tests::PropertyRows(FreshLayout);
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
	Rows.Add(*Camera.Get(), Weight, {}, [](FNumericValue) { ADD_FAILURE(); });
	EXPECT_TRUE(Rows.Refresh(Camera.Get()));
	Camera->PostProcessBlendWeight = 1;
	EXPECT_FALSE(Rows.Refresh(Camera.Get()));
}

TEST(FDetailsPanelTargetingTests, PassiveRotationTracksSilentSetterAcrossAllChannels)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	const auto Rotation = MakePropertyHandle(*Camera.Get(), "RelativeRotation");
	FRetainedPropertyRefresh Rows;
	std::array<double, 3> Angles{};
	int Published = 0;
	const std::array Channels{"Roll", "Pitch", "Yaw"};
	for (size_t I = 0; I < Channels.size(); ++I)
	{
		const auto Binding = FNumericPropertyEdit::BindScalar(Rotation->GetChildHandle(Channels[I]));
		ASSERT_TRUE(Binding);
		Rows.Add(*Camera.Get(), Binding, Binding->Read(), [&, I](FNumericValue Value) {
			Angles[I] = Value.AsDouble();
			++Published;
		});
	}
	ASSERT_TRUE(Rows.RefreshVisibleOwners());
	EXPECT_EQ(Published, 0);
	const auto Unit = Math::MakeQuaternionFromEulerDegrees({13., 17., -32.});
	Camera->SetRelativeRotation(Unit);
	ASSERT_TRUE(Rows.RefreshVisibleOwners());
	EXPECT_EQ(Published, 3);
	EXPECT_NEAR(Angles[0], 13., 1.e-8);
	EXPECT_NEAR(Angles[1], 17., 1.e-8);
	EXPECT_NEAR(Angles[2], -32., 1.e-8);
	Camera->SetRelativeRotation(-Unit);
	ASSERT_TRUE(Rows.RefreshVisibleOwners());
	EXPECT_EQ(Published, 3);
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
	const auto It = std::ranges::find(Fields, Sky->GetClass()->FindPropertyByName("TextureCube"), &FRetainedPropertyRow::GetMemberProperty);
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
	auto Binding = FNumericPropertyEdit::BindScalar(Strength);
	ASSERT_TRUE(Binding);
	FRetainedPropertyRefresh Rows;
	Rows.Add(*Light.Get(), Binding, {}, [](FNumericValue) { ADD_FAILURE() << "Hidden field published a value"; });
	EXPECT_TRUE(Rows.RefreshVisibleOwners());
	EXPECT_EQ(Strength->SetValue(0.5f), FPropertyAccess::Fail);
	Light->SetCastCloudShadows(true);
	EXPECT_FALSE(Rows.RefreshVisibleOwners());
	ASSERT_EQ(Strength->GetEditState(), EPropertyEditState::Editable);
	EXPECT_FALSE(Strength->CanResetToDefault());
	ASSERT_EQ(Strength->SetValue(0.5f), FPropertyAccess::Success);
	ASSERT_TRUE(Strength->CanResetToDefault());
	Rows.Clear();
	Rows.Add(*Light.Get(), Binding, Binding->Read(), [](FNumericValue) {});
	Light->SetCastCloudShadows(false);
	EXPECT_FALSE(Rows.RefreshVisibleOwners());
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
	View->Tick();
	EXPECT_TRUE(Closed);
}

TEST(FDetailsPanelTargetingTests, DefaultsToActorAndPreservesRootlessActorState)
{
	auto* RootlessActor = Durin::NewObject<Durin::AActor>();
	ASSERT_NE(RootlessActor, nullptr);
	auto* LogicComponent = RootlessActor->AddInstanceComponent(Durin::DActorComponent::StaticClass(), "Logic");
	ASSERT_NE(LogicComponent, nullptr);
	ASSERT_EQ(RootlessActor->GetRootComponent(), nullptr);
	const size_t RootlessComponentCount = RootlessActor->GetComponents().size();

	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveSelectedComponent(RootlessActor, nullptr), nullptr);
	EXPECT_EQ(RootlessActor->GetRootComponent(), nullptr);
	EXPECT_EQ(RootlessActor->GetComponents().size(), RootlessComponentCount);

	auto* RootComponent = Durin::Cast<Durin::DSceneComponent>(
		RootlessActor->AddInstanceComponent(Durin::DSceneComponent::StaticClass(), "Root"));
	ASSERT_NE(RootComponent, nullptr);
	EXPECT_EQ(RootlessActor->GetRootComponent(), RootComponent);
	EXPECT_EQ(Durin::LevelEditor::DetailsPanelTargeting::ResolveSelectedComponent(RootlessActor, nullptr), nullptr);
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
	auto Tree = std::make_shared<MTreeView>(20.f, nullptr, [](FMonaListItemId, std::shared_ptr<MWidget>) {
		return std::make_shared<MTableRowBase>();
	});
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
	auto Tree = std::make_shared<MTreeView>(20.f, nullptr, [](FMonaListItemId, std::shared_ptr<MWidget>) {
		return std::make_shared<MTableRowBase>();
	});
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
	auto Tree = std::make_shared<MTreeView>(20.f, nullptr, [](FMonaListItemId, std::shared_ptr<MWidget>) {
		return std::make_shared<MTableRowBase>();
	});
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
	auto Tree = std::make_shared<MTreeView>(20.f, Snapshot,
		[](FMonaListItemId, std::shared_ptr<MWidget> Row) { return Row; });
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
	FMonaInputBindingManager Registry;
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
	Commands.Bind(std::make_shared<FMonaUICommandList>());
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
