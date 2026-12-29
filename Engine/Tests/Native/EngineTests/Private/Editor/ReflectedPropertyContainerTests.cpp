#include "Editor/DetailRowTestSupport.h"
#include "PropertyEditor/PropertyHandle.h"
#include "ReflectedPropertyEditingTestSupport.h"
#include "TransactionRecordTestSupport.h"
#include "Components/VolumetricCloudComponent.h"
#include "DObject/Class.h"
#include "Math/Operations.h"
#include "Components/CameraComponent.h"
#include "DObject/ObjectDelegates.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "PropertyEditor/DetailLayoutBuilder.h"
#include "Engine/Actor.h"

TEST(FReflectedPropertyHandleTests, SecondaryRebuildRequestOnlyReplacesMatchedEditor)
{
	using namespace Durin;
	TStrongObjectPtr<DCameraComponent> A(NewObject<DCameraComponent>());
	TStrongObjectPtr<DCameraComponent> B(NewObject<DCameraComponent>());
	const std::array Layouts{CreateDetailLayoutBuilder(), CreateDetailLayoutBuilder()};
	auto AddFields = [](IDetailLayoutBuilder& Layout, DCameraComponent* Camera) {
		for (auto Name : {"bActive", "PostProcessBlendWeight"})
			Layout.AddProperty(Camera, Camera->GetClass()->FindPropertyByName(Name));
	};
	AddFields(*Layouts[0], A.Get());
	AddFields(*Layouts[1], B.Get());
	const auto Before = Tests::PropertyRows(Layouts);
	ASSERT_EQ(Before.size(), 2u);
	const auto Secondary = Layouts[1]->GetRootTreeNodes();
	ASSERT_EQ(Secondary.size(), 1u);
	ASSERT_EQ(Secondary.front()->GetChildren().size(), 2u);
	Secondary.front()->GetChildren().front()->RequestRebuildChildren();
	const auto After = Tests::PropertyRows(Layouts);
	ASSERT_EQ(After.size(), 2u);
	EXPECT_NE(Before[0].Binding, After[0].Binding);
	EXPECT_EQ(Before[1].Binding, After[1].Binding);
	const auto Again = Tests::PropertyRows(Layouts);
	ASSERT_EQ(Again.size(), 2u);
	EXPECT_EQ(After[0].Binding, Again[0].Binding);
}

TEST(FReflectedPropertyHandleTests, NestedArrayRefreshKeepsAdjacentSettingBinding)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	const auto Layout = CreateDetailLayoutBuilder();
	Layout->AddDefaultProperties(Camera.Get());
	auto Read = [&] {
		std::shared_ptr<FNumericPropertyEdit> Exposure;
		std::shared_ptr<FCollectionPropertyEdit> Count;
		for (const auto& Row : Tests::PropertyRows(Layout))
		{
			if (Row.GetMemberProperty()->NamePrivate != "PostProcessSettings") continue;
			if (const auto* Number = std::get_if<std::shared_ptr<FNumericPropertyEdit>>(&Row.Binding);
				Number && (*Number)->GetLeaf()->NamePrivate == "ExposureEV") Exposure = *Number;
			if (const auto* Collection = std::get_if<std::shared_ptr<FCollectionPropertyEdit>>(&Row.Binding);
				Collection && !(*Collection)->GetIndex()) Count = *Collection;
		}
		return std::pair{Exposure, Count};
	};
	const auto [Initial, Empty] = Read();
	ASSERT_TRUE(Initial && Empty);
	Camera->PostProcessSettings.WeightedBlendables.resize(1);
	Layout->EnsureDataIsValid();
	const auto [Unchanged, Filled] = Read();
	EXPECT_EQ(Initial, Unchanged);
	ASSERT_TRUE(Filled && Filled != Empty);
	EXPECT_FALSE(Empty->Read());
	EXPECT_EQ(Filled->Read(), (FCollectionSize{1, 1}));
	Layout->SetSearchText("Exposure EV");
	const auto [Filtered, Hidden] = Read();
	EXPECT_EQ(Initial, Filtered);
	EXPECT_FALSE(Hidden);
	Layout->SetSearchText({});
	EXPECT_EQ(Initial, Read().first);
}

TEST(FReflectedPropertyHandleTests, MultiArrayLengthsControlIndexedAccessAndBatchHistory)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FTestTransactorOwner History;
	TStrongObjectPtr<DCameraComponent> A(NewObject<DCameraComponent>());
	TStrongObjectPtr<DCameraComponent> B(NewObject<DCameraComponent>());
	auto& Left = A->PostProcessSettings.WeightedBlendables;
	auto& Right = B->PostProcessSettings.WeightedBlendables;
	Right.resize(1);
	Right[0].Weight = .25f;
	DObject* Objects[]{A.Get(), B.Get()};
	auto Settings = MakePropertyHandle(Objects, "PostProcessSettings");
	auto Field = Settings->GetChildHandle("WeightedBlendables");
	auto Array = Field->AsArray();
	ASSERT_TRUE(Array);
	EXPECT_EQ(Array->GetSize(), (FCollectionSize{0, 1}));
	EXPECT_FALSE(Array->GetNumElements());
	EXPECT_FALSE(Array->GetElement(0));
	EXPECT_FALSE(Array->Insert(0));
	EXPECT_FALSE(Array->DeleteItem(0));
	EXPECT_FALSE(Array->MoveElementTo(0, 0));
	EXPECT_EQ(History->GetQueueLength(), 0u);
	auto Count = std::make_shared<FCollectionPropertyEdit>(Field, Array, *Array->GetSize());
	std::string Error;
	std::vector<EPropertyChangeType::Type> Changes;
	const auto Listener = OnObjectPropertyChanged().AddLambda([&](DObject& Owner, const FPropertyChangedEvent& Event) {
		if (&Owner != A.Get() && &Owner != B.Get()) return;
		EXPECT_EQ(Event.LeafProperty, Field->GetProperty());
		EXPECT_EQ(Left.size(), 1u);
		EXPECT_EQ(Right.size(), 2u);
		Changes.push_back(Event.ChangeType);
	});
	const bool Added = Count->Submit(FCollectionPropertyEdit::EAction::Add, Error);
	OnObjectPropertyChanged().Remove(Listener);
	ASSERT_TRUE(Added) << Error;
	EXPECT_EQ(Changes, (std::vector<EPropertyChangeType::Type>{EPropertyChangeType::ArrayAdd, EPropertyChangeType::ArrayAdd}));
	EXPECT_FALSE(Count->Read());
	EXPECT_FALSE(Count->Submit(FCollectionPropertyEdit::EAction::Clear, Error));
	ASSERT_EQ(Array->GetSize(), (FCollectionSize{1, 2}));
	EXPECT_EQ(Right[0].Weight, .25f);
	EXPECT_EQ(Right[1].Weight, 1.f);
	EXPECT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Array->GetSize(), (FCollectionSize{0, 1}));
	ASSERT_TRUE(History->Redo());
	Changes.clear();
	const auto ClearListener = OnObjectPropertyChanged().AddLambda([&](DObject& Owner, const FPropertyChangedEvent& Event) {
		if (&Owner == A.Get() || &Owner == B.Get()) Changes.push_back(Event.ChangeType);
	});
	const auto Cleared = Array->EmptyArray();
	OnObjectPropertyChanged().Remove(ClearListener);
	ASSERT_TRUE(Cleared.value_or(false));
	EXPECT_EQ(Changes, (std::vector<EPropertyChangeType::Type>{EPropertyChangeType::ArrayClear, EPropertyChangeType::ArrayClear}));
	EXPECT_EQ(Array->GetNumElements(), 0u);
	EXPECT_FALSE(Array->EmptyArray().value());
	EXPECT_EQ(History->GetQueueLength(), 2u);
	ASSERT_TRUE(History->Undo());
	ASSERT_EQ(Array->GetSize(), (FCollectionSize{1, 2}));
	EXPECT_EQ(Right[0].Weight, .25f);
	ASSERT_TRUE(History->Redo());
	EXPECT_TRUE(Left.empty() && Right.empty());
}

TEST(FReflectedPropertyHandleTests, CommonArrayChildrenValidateCancelAndRetireOnSecondaryChanges)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FTestTransactorOwner History;
	TStrongObjectPtr<DCameraComponent> A(NewObject<DCameraComponent>());
	TStrongObjectPtr<DCameraComponent> B(NewObject<DCameraComponent>());
	auto& Left = A->PostProcessSettings.WeightedBlendables;
	auto& Right = B->PostProcessSettings.WeightedBlendables;
	Left.resize(2);
	Right.resize(2);
	Left[0].Weight = .25f;
	Right[0].Weight = .75f;
	DObject* Objects[]{A.Get(), B.Get()};
	auto Field = MakePropertyHandle(Objects, "PostProcessSettings")->GetChildHandle("WeightedBlendables");
	auto Array = Field->AsArray();
	ASSERT_TRUE(Array);
	auto Weight = Array->GetElement(0)->GetChildHandle("Weight");
	ASSERT_TRUE(Weight);
	float Value = 9;
	EXPECT_EQ(Weight->GetValue(Value), FPropertyAccess::MultipleValues);
	EXPECT_EQ(Value, 9);
	auto Edit = FNumericPropertyEdit::BindScalar(Weight);
	ASSERT_TRUE(Edit);
	std::string Error;
	ASSERT_TRUE(Edit->Begin(Error)) << Error;
	EXPECT_FALSE(Edit->Preview(2., Error));
	ASSERT_TRUE(Edit->Preview(.5, Error)) << Error;
	EXPECT_EQ(Left[0].Weight, .5f);
	EXPECT_EQ(Right[0].Weight, .5f);
	ASSERT_TRUE(Edit->Finish(false, Error)) << Error;
	EXPECT_EQ(Left[0].Weight, .25f);
	EXPECT_EQ(Right[0].Weight, .75f);
	EXPECT_EQ(History->GetQueueLength(), 0u);
	{
		FScopedTransaction Batch("Test", "Reorder common elements", A.Get());
		ASSERT_TRUE(Array->Insert(0).value_or(false));
		EXPECT_FALSE(Weight->IsEditable());
		ASSERT_TRUE(Array->MoveElementTo(1, 2).value_or(false));
		ASSERT_TRUE(Array->DeleteItem(0).value_or(false));
	}
	ASSERT_EQ(Array->GetNumElements(), 2u);
	EXPECT_EQ(Left[1].Weight, .25f);
	EXPECT_EQ(Right[1].Weight, .75f);
	ASSERT_EQ(History->GetQueueLength(), 1u);
	auto Moved = Array->GetElement(1);
	ASSERT_TRUE(History->Undo());
	EXPECT_FALSE(Moved->IsEditable());
	EXPECT_EQ(Left[0].Weight, .25f);
	EXPECT_EQ(Right[0].Weight, .75f);
	ASSERT_TRUE(History->Redo());
	auto Row = std::make_shared<FCollectionPropertyEdit>(Field, Array, *Array->GetSize(), 1);
	auto Before = Array->GetElement(1)->GetChildHandle("Weight");
	auto Secondary = MakePropertyHandle(*B.Get(), "PostProcessSettings")->GetChildHandle("WeightedBlendables")->AsArray();
	ASSERT_TRUE(Secondary->MoveElementTo(1, 0).value_or(false));
	EXPECT_FALSE(Row->Read());
	EXPECT_FALSE(Row->Submit(FCollectionPropertyEdit::EAction::Remove, Error));
	EXPECT_EQ(Before->SetValue(.5f), FPropertyAccess::Fail);
	EXPECT_EQ(Left[1].Weight, .25f);
	EXPECT_EQ(Right[0].Weight, .75f);
	auto Current = Array->GetElement(1)->GetChildHandle("Weight");
	ASSERT_EQ(Current->SetValue(.5f), FPropertyAccess::Success);
	EXPECT_EQ(Left[1].Weight, .5f);
	EXPECT_EQ(Right[1].Weight, .5f);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Left[1].Weight, .25f);
	EXPECT_EQ(Right[1].Weight, 1.f);
}

TEST(FReflectedPropertyHandleTests, ActorTagElementsUseNameHandlesAndJoinAnExistingTransaction)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FTestTransactorOwner History;
	TStrongObjectPtr<AActor> Actor(NewObject<AActor>());
	const auto Tags = MakePropertyHandle(*Actor.Get(), "Tags")->AsArray();
	ASSERT_TRUE(Tags);
	{
		FScopedTransaction Batch("Test", "Edit tags", Actor.Get());
		ASSERT_TRUE(Tags->AddItem().value_or(false));
		auto Item = Tags->GetElement(0);
		ASSERT_TRUE(Item);
		ASSERT_EQ(Item->SetValue(FName("First")), FPropertyAccess::Success);
		ASSERT_TRUE(Tags->AddItem().value_or(false));
		EXPECT_EQ(Item->SetValue(FName("Stale")), FPropertyAccess::Fail);
		ASSERT_EQ(Tags->GetElement(1)->SetValue(FName("Second")), FPropertyAccess::Success);
		ASSERT_TRUE(Tags->MoveElementTo(1, 0).value_or(false));
	}
	EXPECT_EQ(History->GetQueueLength(), 1u);
	const auto DefaultLayout = CreateDetailLayoutBuilder();
	DefaultLayout->AddDefaultProperties(Actor.Get(), false);
	const auto Rows = Durin::Tests::PropertyRows(DefaultLayout);
	std::vector<FName> Names;
	for (const auto& Row : Rows)
		if (Row.GetMemberProperty()->NamePrivate == "Tags")
			if (auto* Name = std::get_if<std::shared_ptr<FNamePropertyEdit>>(&Row.Binding))
				Names.push_back((*Name)->Read().value());
	EXPECT_EQ(Names, (std::vector<FName>{"Second", "First"}));
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Tags->GetNumElements(), 0u);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Tags->GetNumElements(), 2u);
}

TEST(FReflectedPropertyHandleTests, ArrayHandlesPreserveOrderAndRetireIndexedChildrenAcrossHistory)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FTestTransactorOwner History;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	auto Settings = MakePropertyHandle(*Camera.Get(), "PostProcessSettings");
	ASSERT_FALSE(Settings->AsArray());
	auto Field = Settings->GetChildHandle("WeightedBlendables");
	ASSERT_TRUE(Field);
	auto Array = Field->AsArray();
	ASSERT_TRUE(Array);
	auto& Entries = Camera->PostProcessSettings.WeightedBlendables;
	EXPECT_EQ(Array->GetNumElements(), 0u);
	EXPECT_FALSE(Array->GetElement(0));
	EXPECT_FALSE(Array->DeleteItem(0));
	EXPECT_FALSE(Array->Insert(1));
	EXPECT_EQ(History->GetQueueLength(), 0u);
	ASSERT_TRUE(Array->AddItem().value_or(false));
	ASSERT_EQ(Entries.size(), 1u);
	EXPECT_EQ(Entries[0].Weight, 1.f);
	ASSERT_TRUE(History->Undo());
	EXPECT_TRUE(Entries.empty());
	ASSERT_TRUE(History->Redo());
	ASSERT_EQ(Entries.size(), 1u);
	for (float Weight : {.25f, .5f, .75f})
	{
		const auto Index = Entries.size() - 1;
		auto Item = Array->GetElement(Index);
		ASSERT_TRUE(Item);
		auto Numeric = Item->GetChildHandle("Weight");
		ASSERT_TRUE(Numeric);
		ASSERT_EQ(Numeric->SetValue(Weight), FPropertyAccess::Success);
		if (Weight < .75f) ASSERT_TRUE(Array->AddItem().value_or(false));
	}
	auto Weights = [&] {
		std::vector<float> Values;
		for (const auto& Entry : Entries) Values.push_back(Entry.Weight);
		return Values;
	};
	auto Old = Field->AsArray()->GetElement(0)->GetChildHandle("Weight");
	const auto Before = History->GetQueueLength();
	EXPECT_FALSE(Array->MoveElementTo(0, 3));
	EXPECT_FALSE(Array->MoveElementTo(1, 1).value());
	EXPECT_EQ(History->GetQueueLength(), Before);
	std::vector<EPropertyChangeType::Type> Changes;
	const auto Listener = OnObjectPropertyChanged().AddLambda([&](DObject& Object, const FPropertyChangedEvent& Event) {
		if (&Object != Camera.Get()) return;
		EXPECT_EQ(Event.MemberProperty, Settings->GetProperty());
		EXPECT_EQ(Event.LeafProperty, Field->GetProperty());
		Changes.push_back(Event.ChangeType);
	});
	const auto Move = Array->MoveElementTo(0, 2);
	OnObjectPropertyChanged().Remove(Listener);
	ASSERT_TRUE(Move.value_or(false));
	EXPECT_EQ(Changes, (std::vector<EPropertyChangeType::Type>{EPropertyChangeType::ArrayMove}));
	EXPECT_EQ(Weights(), (std::vector<float>{.5f, .75f, .25f}));
	EXPECT_FALSE(Old->IsEditable());
	EXPECT_EQ(Old->SetValue(.1f), FPropertyAccess::Fail);
	EXPECT_EQ(History->GetQueueLength(), Before + 1);
	auto Moved = Array->GetElement(2)->GetChildHandle("Weight");
	ASSERT_TRUE(History->Undo());
	EXPECT_FALSE(Moved->IsEditable());
	EXPECT_EQ(Weights(), (std::vector<float>{.25f, .5f, .75f}));
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Weights(), (std::vector<float>{.5f, .75f, .25f}));
	ASSERT_TRUE(Array->Insert(1).value_or(false));
	EXPECT_EQ(Weights(), (std::vector<float>{.5f, 1.f, .75f, .25f}));
	ASSERT_TRUE(Array->DeleteItem(2).value_or(false));
	EXPECT_EQ(Weights(), (std::vector<float>{.5f, 1.f, .25f}));
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Weights(), (std::vector<float>{.5f, 1.f, .75f, .25f}));
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Weights(), (std::vector<float>{.5f, 1.f, .25f}));
}

TEST(FReflectedPropertyHandleTests, ArrayRowsUseTypedValidationAndRebuildAfterStructuralChange)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FTestTransactorOwner History;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	auto& Entries = Camera->PostProcessSettings.WeightedBlendables;
	Entries.resize(2);
	Entries[0].Weight = .25f;
	auto Field = MakePropertyHandle(*Camera.Get(), "PostProcessSettings")->GetChildHandle("WeightedBlendables");
	auto Array = Field->AsArray();
	ASSERT_TRUE(Array);
	auto Item = Array->GetElement(0);
	ASSERT_TRUE(Item);
	auto Weight = FNumericPropertyEdit::BindScalar(Item->GetChildHandle("Weight"));
	ASSERT_TRUE(Weight);
	auto Object = Item->GetChildHandle("Object");
	ASSERT_TRUE(Object);
	FObjectPropertyEdit Material(Object, *Object->GetProperty());
	auto First = std::make_shared<FCollectionPropertyEdit>(Field, Array, Array->GetSize().value(), 0);
	std::string Error;
	EXPECT_FALSE(Material.Submit(FObjectKey(Camera.Get()), Error));
	EXPECT_EQ(History->GetQueueLength(), 0u);
	ASSERT_TRUE(Weight->Begin(Error)) << Error;
	EXPECT_FALSE(Weight->Preview(2., Error));
	ASSERT_TRUE(Weight->Preview(.5, Error)) << Error;
	EXPECT_EQ(Entries[0].Weight, .5f);
	ASSERT_TRUE(Weight->Finish(false, Error)) << Error;
	EXPECT_EQ(Entries[0].Weight, .25f);
	EXPECT_EQ(History->GetQueueLength(), 0u);
	ASSERT_TRUE(First->Submit(FCollectionPropertyEdit::EAction::Down, Error)) << Error;
	EXPECT_EQ(Entries[1].Weight, .25f);
	EXPECT_FALSE(First->Submit(FCollectionPropertyEdit::EAction::Remove, Error));
	EXPECT_FALSE(Weight->Read());
	EXPECT_EQ(History->GetQueueLength(), 1u);
}

TEST(FReflectedPropertyHandleTests,
	GenericVolumetricCloudPropertyCommitsAndUndoRedoes)
{
	auto* Component = Durin::NewObject<Durin::DVolumetricCloudComponent>();
	auto* Proposal = Durin::NewObject<Durin::DVolumetricCloudComponent>();
	auto* Priority = Component->GetClass()->FindPropertyByName(
		Durin::FName("Priority"));
	ASSERT_NE(Priority, nullptr);
	EXPECT_TRUE(Durin::EnumHasAnyFlags(
		Priority->GetPropertyFlags(), Durin::EPropertyFlags::Edit));
	Proposal->SetPriority(75);
	Durin::FPropertyValueSnapshot Proposed;
	ASSERT_TRUE(Durin::CapturePropertyValue(Priority, Proposal, 0, Proposed));
	FTestTransactorOwner Transactions;
	auto Session = Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Component, Priority));
	ASSERT_TRUE(Session);
	EXPECT_TRUE(Session->SetValueFromSnapshot(Proposed, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange).has_value());
	EXPECT_TRUE(Session->CommitInteractiveChange());
	EXPECT_EQ(Component->GetPriority(), 75);
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(Component->GetPriority(), 0);
	ASSERT_TRUE(Transactions.Get()->Redo());
	EXPECT_EQ(Component->GetPriority(), 75);

	auto* BaseFrequency = static_cast<Durin::FStructProperty*>(
		Component->GetClass()->FindPropertyByName("BaseFrequency"));
	ASSERT_NE(BaseFrequency, nullptr);
	auto* BaseFrequencyX = BaseFrequency->GetStruct()->FindPropertyByName(
		Durin::FName("x"));
	ASSERT_NE(BaseFrequencyX, nullptr);
	Proposal->SetDensityMapping(
		Durin::FVector3f(2.0f, 0.25f, 0.5f),
		Proposal->GetDetailFrequency(), Proposal->GetWindOffset(),
		Proposal->GetWeatherFrequency(), Proposal->GetWeatherOffset());
	Durin::FPropertyValueSnapshot ProposedFrequency;
	ASSERT_TRUE(Durin::CapturePropertyValue(
		BaseFrequency, Proposal, 0, ProposedFrequency));
	std::shared_ptr<Durin::PropertyEditor::IPropertyHandle> FrequencySession;
	ASSERT_TRUE(FrequencySession = Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Component, BaseFrequency)
			.ForStructMember(BaseFrequencyX)));
	EXPECT_TRUE(FrequencySession->SetValueFromSnapshot(ProposedFrequency, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange).has_value());
	EXPECT_TRUE(FrequencySession->CommitInteractiveChange());
	EXPECT_EQ(Component->GetBaseFrequency(),
		Durin::FVector3f(1.0f, 0.25f, 0.5f));
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(Component->GetBaseFrequency(), Durin::FVector3f(0.00008f));
	ASSERT_TRUE(Transactions.Get()->Redo());
	EXPECT_EQ(Component->GetBaseFrequency(),
		Durin::FVector3f(1.0f, 0.25f, 0.5f));
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(Proposal);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FReflectedPropertyHandleTests, GenericHookPipelineAppliesNestedStructField)
{
	auto* Camera = Durin::NewObject<Durin::DCameraComponent>();
	auto* ProposedCamera = Durin::NewObject<Durin::DCameraComponent>();
	auto* Projection = static_cast<Durin::FStructProperty*>(Camera->GetClass()->FindPropertyByName("ProjectionSettings"));
	ASSERT_NE(Projection, nullptr);
	auto* NearClip = Projection->GetStruct()->FindPropertyByName(Durin::FName("NearClip"));
	ASSERT_NE(NearClip, nullptr);

	Durin::FCameraProjectionSettings ProposedSettings = ProposedCamera->GetProjectionSettings();
	ProposedSettings.NearClip = 4.0f;
	ProposedCamera->SetProjectionSettings(ProposedSettings);
	Durin::FPropertyValueSnapshot Proposed;
	ASSERT_TRUE(Durin::CapturePropertyValue(Projection, ProposedCamera, 0, Proposed));
	const Durin::FPropertyEditTarget Target = Durin::FPropertyEditTarget::ForMember(Camera, Projection)
		.ForStructMember(NearClip);
	auto Session = Durin::PropertyEditor::MakePropertyHandle(Target);
	ASSERT_TRUE(Session);
	EXPECT_TRUE(Session->SetValueFromSnapshot(Proposed, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange | Durin::PropertyEditor::EPropertyValueSetFlags::NotTransactable).has_value());
	EXPECT_FLOAT_EQ(Camera->GetNearClip(), 4.0f);
	EXPECT_TRUE(Session->CommitInteractiveChange());
	EXPECT_FLOAT_EQ(Camera->GetNearClip(), 4.f);

	Durin::MarkAsGarbage(Camera);
	Durin::MarkAsGarbage(ProposedCamera);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FReflectedPropertyHandleTests, RelativeTransformHookNormalizesAndRefreshesHierarchyAcrossCancel)
{
	auto* Parent = Durin::NewObject<Durin::DSceneComponent>();
	auto* Child = Durin::NewObject<Durin::DSceneComponent>();
	auto* ProposalObject = Durin::NewObject<Durin::DSceneComponent>();
	Durin::FTransform ParentTransform;
	ParentTransform.Translation = {10.0, 0.0, 0.0};
	Parent->SetRelativeTransform(ParentTransform);
	ASSERT_TRUE(Child->SetupAttachment(Parent));

	auto* Property = Child->GetClass()->FindPropertyByName(Durin::FName("RelativeRotation"));
	ASSERT_NE(Property, nullptr);
	*Property->ContainerPtrToValuePtr<Durin::FQuat>(ProposalObject) = Durin::FQuat(0.0, 0.0, 0.0, 2.0);
	Durin::FPropertyValueSnapshot Proposed;
	ASSERT_TRUE(Durin::CapturePropertyValue(Property, ProposalObject, 0, Proposed));

	auto Session = Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Child, Property));
	ASSERT_TRUE(Session);
	ASSERT_TRUE(Session->SetValueFromSnapshot(Proposed, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange | Durin::PropertyEditor::EPropertyValueSetFlags::NotTransactable).has_value());
	EXPECT_NEAR(Durin::Math::Length(Child->GetRelativeRotation()), 1.0, 1.e-8);
	EXPECT_DOUBLE_EQ(Child->GetWorldRotation().z, 1.0);
	ASSERT_TRUE(Session->CommitInteractiveChange());
	EXPECT_DOUBLE_EQ(Child->GetWorldRotation().z, 1.0);

	Child->DetachFromComponent(Durin::EDetachmentTransformRule::KeepWorld);
	Durin::MarkAsGarbage(ProposalObject);
	Durin::MarkAsGarbage(Child);
	Durin::MarkAsGarbage(Parent);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FReflectedPropertyHandleTests, CancellingElementPreviewRestoresOnlyTheEditedValue)
{
	using namespace Durin;
	auto Inner = MakeValueProperty();
	auto Array = MakeArrayProperty(*Inner);
	FArrayValueContainer Container{{3, 7, 11}};
	FManagedEditObserver Object;
	auto Target = FPropertyEditTarget::ForMember(Object.Get(), Array.get());
	Target.SnapshotContainer = &Container;
	const auto Handle = PropertyEditor::MakePropertyHandle(Target.ForArrayElement(Inner.get(), 1));
	std::shared_ptr<Durin::PropertyEditor::IPropertyHandle> Session;
	Session = Handle;
	ASSERT_TRUE(Session);
	for (int32 Value : {19, 23})
	{
		FArrayValueContainer Proposed{{3, Value, 11}};
		FPropertyValueSnapshot Snapshot;
		ASSERT_TRUE(CapturePropertyValue(Array.get(), &Proposed, 0, Snapshot));
		ASSERT_TRUE(Session->SetValueFromSnapshot(Snapshot, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange | Durin::PropertyEditor::EPropertyValueSetFlags::NotTransactable).has_value()) << Session->GetLastError();
	}
	ASSERT_EQ(Container.Values, (std::vector<int32>{3, 23, 11}));

	Container.Values.push_back(13);
	Container.Values.front() = 5;
	ASSERT_TRUE(Session->CancelInteractiveChange()) << Session->GetLastError();
	EXPECT_EQ(Container.Values, (std::vector<int32>{5, 7, 11, 13}));
	ASSERT_EQ(Object.Changes.size(), 3u);
	EXPECT_EQ(Object.Changes.back().ChangeType, EPropertyChangeType::ValueSet);
}

TEST(FReflectedPropertyHandleTests, ArrayElementUsesStableContainerSnapshotAndExactPathDuringEdit)
{
	auto Inner = MakeValueProperty();
	auto Array = MakeArrayProperty(*Inner);
	FArrayValueContainer Container{{3, 7, 11}};
	FManagedEditObserver Object;
	Durin::FPropertyEditTarget ArrayTarget = Durin::FPropertyEditTarget::ForMember(Object.Get(), Array.get());
	ArrayTarget.SnapshotContainer = &Container;
	Durin::FPropertyEditTarget ElementTarget = ArrayTarget.ForArrayElement(Inner.get(), 1);
	auto Session = Durin::PropertyEditor::MakePropertyHandle(ElementTarget);
	ASSERT_TRUE(Session);

	FArrayValueContainer FirstProposal{{3, 19, 11}};
	Durin::FPropertyValueSnapshot FirstSnapshot;
	ASSERT_TRUE(Durin::CapturePropertyValue(Array.get(), &FirstProposal, 0, FirstSnapshot));
	ASSERT_TRUE(Session->SetValueFromSnapshot(FirstSnapshot, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange | Durin::PropertyEditor::EPropertyValueSetFlags::NotTransactable).has_value());
	// Whole-container restore is allowed to move storage, but path identity must
	// keep the same continuous widget in one edit session.
	ElementTarget = ArrayTarget.ForArrayElement(Inner.get(), 1);
	FArrayValueContainer SecondProposal{{3, 23, 11}};
	Durin::FPropertyValueSnapshot SecondSnapshot;
	ASSERT_TRUE(Durin::CapturePropertyValue(Array.get(), &SecondProposal, 0, SecondSnapshot));
	ASSERT_TRUE(Session->SetValueFromSnapshot(SecondSnapshot, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange | Durin::PropertyEditor::EPropertyValueSetFlags::NotTransactable).has_value());
	ASSERT_TRUE(Session->CommitInteractiveChange());
	ASSERT_EQ(Container.Values, (std::vector<int32>{3, 23, 11}));

	ASSERT_EQ(Object.Changes.size(), 3u);
	const FCapturedChange& Commit = Object.Changes.back();
	EXPECT_EQ(Commit.MemberProperty, Array.get());
	EXPECT_EQ(Commit.LeafProperty, Inner.get());
	ASSERT_EQ(Commit.Selectors.size(), 2u);
	EXPECT_EQ(Commit.Selectors[0], Durin::EPropertyPathSelector::ArrayIndex);
	EXPECT_EQ(Commit.Indices[0], 1u);
	EXPECT_EQ(Commit.Selectors[1], Durin::EPropertyPathSelector::None);
}

TEST(FReflectedPropertyHandleTests, ArrayStructuralKindsPublishCommittedElements)
{
	auto Inner = MakeValueProperty();
	auto Array = MakeArrayProperty(*Inner);
	FArrayValueContainer Container{{4, 8, 15}};
	FManagedEditObserver Object;
	Durin::FPropertyEditTarget Target = Durin::FPropertyEditTarget::ForMember(Object.Get(), Array.get());
	Target.SnapshotContainer = &Container;
	auto CommitValues = [&](std::vector<int32> Values, Durin::EPropertyChangeType::Type ChangeType) {
		Target.ChangeType = ChangeType;
		FArrayValueContainer Proposed{std::move(Values)};
		Durin::FPropertyValueSnapshot Snapshot;
		EXPECT_TRUE(Durin::CapturePropertyValue(Array.get(), &Proposed, 0, Snapshot));
		auto Session = Durin::PropertyEditor::MakePropertyHandle(Target);
		ASSERT_TRUE(Session);
		ASSERT_TRUE(Session->SetValueFromSnapshot(Snapshot, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange | Durin::PropertyEditor::EPropertyValueSetFlags::NotTransactable).has_value());
		ASSERT_FALSE(Object.Changes.empty());
		EXPECT_EQ(Object.Changes.back().ChangeType, ChangeType | Durin::EPropertyChangeType::Interactive);
		EXPECT_TRUE(Session->CommitInteractiveChange());
		EXPECT_EQ(Object.Changes.back().ChangeType, ChangeType);
	};

	CommitValues({4, 8, 15, 16}, Durin::EPropertyChangeType::ArrayAdd);
	EXPECT_EQ(Container.Values.size(), 4u);
	CommitValues({4, 8}, Durin::EPropertyChangeType::ArrayRemove);
	EXPECT_EQ(Container.Values, (std::vector<int32>{4, 8}));
}

TEST(FReflectedPropertyHandleTests, MapEditsPreserveStableKeyPathsAndStructuralKinds)
{
	Durin::FStringProperty KeyProperty(
		Durin::FFieldVariant(), Durin::FName("Key"), Durin::EObjectFlags::NoFlags, Durin::EPropertyFlags::Edit,
		1, 0, static_cast<uint16>(sizeof(std::string)), Durin::DurinCodeGen::EPropertyGenFlags::String, nullptr
	);
	auto ValueProperty = MakeValueProperty();
	SetTestValueLifecycle<std::string>(KeyProperty);
	auto MapProperty = MakeMapProperty(KeyProperty, *ValueProperty);
	FMapValueContainer Container{{{"Alpha", 1}, {"Beta", 2}}};
	FManagedEditObserver Object;
	Durin::FPropertyEditTarget MapTarget = Durin::FPropertyEditTarget::ForMember(Object.Get(), MapProperty.get());
	MapTarget.SnapshotContainer = &Container;
	Durin::FPropertyValueSnapshot KeySnapshot;
	const std::string Alpha = "Alpha";
	ASSERT_TRUE(Durin::CapturePropertyValue(&KeyProperty, &Alpha, 0, KeySnapshot));
	Durin::FPropertyEditTarget ValueTarget = MapTarget.ForMapEntry(
		ValueProperty.get(), KeySnapshot, KeySnapshot.GetBytes()
	);
	auto ValueSession = Durin::PropertyEditor::MakePropertyHandle(ValueTarget);
	ASSERT_TRUE(ValueSession);
	FMapValueContainer ValueProposal{{{"Alpha", 9}, {"Beta", 2}}};
	Durin::FPropertyValueSnapshot ValueSnapshot;
	ASSERT_TRUE(Durin::CapturePropertyValue(MapProperty.get(), &ValueProposal, 0, ValueSnapshot));
	ASSERT_TRUE(ValueSession->SetValueFromSnapshot(ValueSnapshot, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange | Durin::PropertyEditor::EPropertyValueSetFlags::NotTransactable).has_value());
	ASSERT_TRUE(ValueSession->CommitInteractiveChange());
	ASSERT_EQ(Object.Changes.back().Selectors.size(), 2u);
	EXPECT_EQ(Object.Changes.back().Selectors[0], Durin::EPropertyPathSelector::MapKey);
	EXPECT_EQ(Object.Changes.back().MapKeyData, KeySnapshot.GetBytes());
	EXPECT_EQ(Container.Values.at("Alpha"), 9);

	auto CommitMap = [&](FStringIntMap Values, Durin::EPropertyChangeType::Type ChangeType, const std::string& PathKey) {
		Durin::FPropertyValueSnapshot StableKey;
		ASSERT_TRUE(Durin::CapturePropertyValue(&KeyProperty, &PathKey, 0, StableKey));
		Durin::FPropertyEditTarget Target = MapTarget;
		Target.ChangeType = ChangeType;
		Target.Path.back().Selector = Durin::EPropertyPathSelector::MapKey;
		Target.Path.back().MapKeyData = StableKey.GetBytes();
		FMapValueContainer Proposed{std::move(Values)};
		Durin::FPropertyValueSnapshot Snapshot;
		ASSERT_TRUE(Durin::CapturePropertyValue(MapProperty.get(), &Proposed, 0, Snapshot));
		auto Session = Durin::PropertyEditor::MakePropertyHandle(Target);
		ASSERT_TRUE(Session);
		ASSERT_TRUE(Session->SetValueFromSnapshot(Snapshot, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange | Durin::PropertyEditor::EPropertyValueSetFlags::NotTransactable).has_value());
		ASSERT_TRUE(Session->CommitInteractiveChange());
		EXPECT_EQ(Object.Changes.back().ChangeType, ChangeType);
		EXPECT_EQ(Object.Changes.back().MapKeyData, StableKey.GetBytes());
	};

	CommitMap({{"Alpha", 1}, {"Beta", 2}, {"Gamma", 3}}, Durin::EPropertyChangeType::ArrayAdd, "Gamma");
	EXPECT_TRUE(Container.Values.contains("Gamma"));
	CommitMap({{"Beta", 2}}, Durin::EPropertyChangeType::ArrayRemove, "Alpha");
	EXPECT_FALSE(Container.Values.contains("Alpha"));

	Container.Values = {{"Alpha", 1}, {"Beta", 2}};
	Durin::FPropertyEditTarget RenameTarget = MapTarget.ForMapEntry(
		&KeyProperty, KeySnapshot, KeySnapshot.GetBytes());

	auto RenameSession = Durin::PropertyEditor::MakePropertyHandle(RenameTarget);
	ASSERT_TRUE(RenameSession);
	FMapValueContainer FirstRename{{{"Renamed", 1}, {"Beta", 2}}};
	Durin::FPropertyValueSnapshot FirstRenameSnapshot;
	ASSERT_TRUE(Durin::CapturePropertyValue(MapProperty.get(), &FirstRename, 0, FirstRenameSnapshot));
	std::string RenameError;
	const bool EditResult1 = RenameSession->SetValueFromSnapshot(FirstRenameSnapshot, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange | Durin::PropertyEditor::EPropertyValueSetFlags::NotTransactable).has_value();
	RenameError = RenameSession->GetLastError();
	ASSERT_TRUE(EditResult1) << RenameError;
	const std::string Renamed = "Renamed";
	Durin::FPropertyValueSnapshot RenamedKeySnapshot;
	ASSERT_TRUE(Durin::CapturePropertyValue(&KeyProperty, &Renamed, 0, RenamedKeySnapshot));
	Durin::FPropertyEditTarget ContinuedRename = MapTarget.ForMapEntry(
		&KeyProperty, RenamedKeySnapshot, RenamedKeySnapshot.GetBytes());

	// A whole-root snapshot cannot identify which key became which. Only an
	// explicit rename advances the retained path.
	FMapValueContainer FinalRename{{{"Final", 1}, {"Beta", 2}}};
	Durin::FPropertyValueSnapshot FinalRenameSnapshot;
	ASSERT_TRUE(Durin::CapturePropertyValue(MapProperty.get(), &FinalRename, 0, FinalRenameSnapshot));
	ASSERT_TRUE(RenameSession->SetValueFromSnapshot(FinalRenameSnapshot, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange | Durin::PropertyEditor::EPropertyValueSetFlags::NotTransactable).has_value());
	ASSERT_TRUE(RenameSession->CommitInteractiveChange());
	EXPECT_TRUE(Container.Values.contains("Final"));
	EXPECT_FALSE(Container.Values.contains("Renamed"));
}

TEST(FReflectedPropertyHandleTests, CommonMapIndicesSurviveRehashButRetireOnPeerChanges)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	using Tests::ObjectState::DTransactionRecordParticipant;
	FTestTransactorOwner History;
	TStrongObjectPtr<DTransactionRecordParticipant> A(NewObject<DTransactionRecordParticipant>());
	TStrongObjectPtr<DTransactionRecordParticipant> B(NewObject<DTransactionRecordParticipant>());
	A->Values = {{"One", 1}, {"Two", 2}, {"Left", 3}};
	B->Values = {{"Two", 2}, {"One", 1}, {"Right", 4}};
	DObject* Objects[]{A.Get(), B.Get()};
	auto Root = MakePropertyHandle(Objects, "Values");
	auto Map = Root->AsMap();
	ASSERT_TRUE(Map);
	ASSERT_EQ(Map->GetNumElements(), 2u);
	auto Value = Map->GetElement(0);
	ASSERT_TRUE(Value);
	std::string Key;
	ASSERT_EQ(Value->GetKeyHandle()->GetValue(Key), FPropertyAccess::Success);
	A->Values.rehash(101);
	B->Values.rehash(211);
	int32 Number = 0;
	EXPECT_EQ(Value->GetValue(Number), FPropertyAccess::Success);
	EXPECT_EQ(Number, A->Values.at(Key));
	ASSERT_TRUE(Map->DeleteItem(0).value_or(false));
	EXPECT_FALSE(A->Values.contains(Key));
	EXPECT_FALSE(B->Values.contains(Key));
	EXPECT_EQ(A->Values.at("Left"), 3);
	EXPECT_EQ(B->Values.at("Right"), 4);
	ASSERT_TRUE(History->Undo());
	ASSERT_EQ(Map->GetNumElements(), 2u);
	FCollectionPropertyEdit Entry(Root, Map, *Map->GetSize(), 0);
	Value = Map->GetElement(0);
	ASSERT_TRUE(Value);
	ASSERT_EQ(Value->GetKeyHandle()->GetValue(Key), FPropertyAccess::Success);
	B->Values.erase(Key);
	B->Values.emplace("Left", 3);
	B->Values.emplace("Extra", 5);
	std::string Error;
	EXPECT_FALSE(Entry.Submit(FCollectionPropertyEdit::EAction::Remove, Error));
	EXPECT_EQ(Map->GetNumElements(), 2u);
	EXPECT_EQ(Value->SetValue(9), FPropertyAccess::Fail);
	EXPECT_TRUE(A->Values.contains(Key));
	EXPECT_EQ(B->Values.at("Left"), 3);
	EXPECT_EQ(History->GetQueueLength(), 1u);
}

TEST(FReflectedPropertyHandleTests, CommonMapKeysKeepOwnerValuesAndRejectPartialChanges)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	using Tests::ObjectState::DTransactionRecordParticipant;
	FTestTransactorOwner History;
	TStrongObjectPtr<DTransactionRecordParticipant> A(NewObject<DTransactionRecordParticipant>());
	TStrongObjectPtr<DTransactionRecordParticipant> B(NewObject<DTransactionRecordParticipant>());
	A->Values = {{"Shared", 1}, {"Left", 3}};
	B->Values = {{"Right", 4}, {"Extra", 5}, {"Shared", 2}};
	DObject* Objects[]{A.Get(), B.Get()};
	auto Map = MakePropertyHandle(Objects, "Values")->AsMap();
	ASSERT_TRUE(Map);
	ASSERT_EQ(Map->GetNumElements(), 1u);
	EXPECT_FALSE(Map->GetElement(1));
	auto Value = Map->GetElement(0);
	ASSERT_TRUE(Value);
	int32 Number = 99;
	EXPECT_EQ(Value->GetValue(Number), FPropertyAccess::MultipleValues);
	EXPECT_EQ(Number, 99);
	auto Key = Value->GetKeyHandle();
	ASSERT_TRUE(Key);
	ASSERT_EQ(Key->GetNumPerObjectValues(), 2u);
	std::string Name;
	ASSERT_EQ(Key->GetValue(Name), FPropertyAccess::Success);
	EXPECT_EQ(Name, "Shared");
	EXPECT_EQ(Key->SetValue(std::string("Right")), FPropertyAccess::Fail);
	EXPECT_EQ(Key->GetLastError(), "Map keys must be unique.");
	EXPECT_EQ(A->Values.at("Shared"), 1);
	EXPECT_EQ(B->Values.at("Right"), 4);
	B->bRejectNewEdits = true;
	EXPECT_FALSE(Map->DeleteItem(0));
	EXPECT_FALSE(Map->AddItem());
	B->bRejectNewEdits = false;
	EXPECT_FALSE(A->Values.contains(""));
	EXPECT_EQ(History->GetQueueLength(), 0u);

	auto Session = Key;
	ASSERT_TRUE(Session);
	ASSERT_TRUE(Session->SetValue(std::string("Preview"), Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange) == Durin::PropertyEditor::FPropertyAccess::Success);
	ASSERT_TRUE(Session->CancelInteractiveChange());
	EXPECT_EQ(A->Values.at("Shared"), 1);
	EXPECT_EQ(B->Values.at("Shared"), 2);
	EXPECT_EQ(History->GetQueueLength(), 0u);
	Session = Key;
	ASSERT_TRUE(Session);
	ASSERT_TRUE(Session->SetValue(std::string("Intermediate"), Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange) == Durin::PropertyEditor::FPropertyAccess::Success);
	ASSERT_TRUE(Session->SetValue(std::string("Final"), Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange) == Durin::PropertyEditor::FPropertyAccess::Success);
	ASSERT_TRUE(Session->CommitInteractiveChange());
	ASSERT_EQ(Key->GetValue(Name), FPropertyAccess::Success);
	EXPECT_EQ(Name, "Final");
	EXPECT_EQ(Value->SetValue(42), FPropertyAccess::Fail);
	EXPECT_EQ(A->Values.at("Final"), 1);
	EXPECT_EQ(B->Values.at("Final"), 2);
	EXPECT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(A->Values.at("Shared"), 1);
	EXPECT_EQ(B->Values.at("Shared"), 2);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Key->GetValue(Name), FPropertyAccess::Fail);

	const auto First = CreateDetailLayoutBuilder();
	const auto Second = CreateDetailLayoutBuilder();
	First->ApplyRegisteredCustomizations(A.Get());
	Second->ApplyRegisteredCustomizations(B.Get());
	First->AddDefaultProperties(A.Get(), false);
	Second->AddDefaultProperties(B.Get(), false);
	const std::array Layouts{First, Second};
	std::shared_ptr<FCollectionPropertyEdit> Entry;
	std::shared_ptr<FNumericPropertyEdit> NumberEdit;
	for (const auto& Row : Durin::Tests::PropertyRows(Layouts))
	{
		if (Row.GetMemberProperty()->NamePrivate != "Values") continue;
		if (auto* Item = std::get_if<std::shared_ptr<FCollectionPropertyEdit>>(&Row.Binding); Item && (*Item)->GetIndex())
			Entry = *Item;
		if (auto* Item = std::get_if<std::shared_ptr<FNumericPropertyEdit>>(&Row.Binding)) NumberEdit = *Item;
	}
	ASSERT_TRUE(Entry && NumberEdit);
	std::string Error;
	ASSERT_TRUE(NumberEdit->Begin(Error)) << Error;
	ASSERT_TRUE(NumberEdit->Preview(7, Error)) << Error;
	ASSERT_TRUE(NumberEdit->Finish(true, Error)) << Error;
	EXPECT_EQ(A->Values.at("Final"), 7);
	EXPECT_EQ(B->Values.at("Final"), 7);
	ASSERT_TRUE(Entry->Submit(FCollectionPropertyEdit::EAction::Remove, Error)) << Error;
	EXPECT_FALSE(Entry->Submit(FCollectionPropertyEdit::EAction::Remove, Error));
	EXPECT_FALSE(A->Values.contains("Final"));
	EXPECT_FALSE(B->Values.contains("Final"));
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(A->Values.at("Final"), 7);
	EXPECT_EQ(B->Values.at("Final"), 7);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(A->Values.at("Final"), 1);
	EXPECT_EQ(B->Values.at("Final"), 2);
	ASSERT_TRUE(Map->AddItem().value_or(false));
	EXPECT_EQ(Map->GetNumElements(), 2u);
	EXPECT_EQ(A->Values.at(""), 0);
	EXPECT_EQ(B->Values.at(""), 0);
	ASSERT_TRUE(History->Undo());
	EXPECT_FALSE(A->Values.contains(""));
	EXPECT_FALSE(B->Values.contains(""));
	ASSERT_TRUE(MakePropertyHandle(*B.Get(), "Values")->AsMap()->AddItem().value_or(false));
	EXPECT_FALSE(Map->AddItem());
	EXPECT_FALSE(A->Values.contains(""));
	EXPECT_EQ(Map->GetNumElements(), 1u);
}

TEST(FReflectedPropertyHandleTests, MapHandlesRejectCollisionsAndReplayStructuralEdits)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	using Tests::ObjectState::DTransactionRecordParticipant;
	FTestTransactorOwner History;
	TStrongObjectPtr<DTransactionRecordParticipant> Object(NewObject<DTransactionRecordParticipant>());
	auto& Values = Object->Values;
	auto Root = MakePropertyHandle(*Object.Get(), "Values");
	ASSERT_FALSE(Root->AsArray());
	ASSERT_FALSE(Root->GetKeyHandle());
	auto Map = Root->AsMap();
	ASSERT_TRUE(Map);
	EXPECT_FALSE(Map->GetElement(0));
	EXPECT_FALSE(Map->DeleteItem(0));
	ASSERT_TRUE(Map->AddItem().value_or(false));
	ASSERT_EQ(Values.at(""), 0);
	auto Value = Map->GetElement(0);
	ASSERT_TRUE(Value);
	auto Key = Value->GetKeyHandle();
	ASSERT_TRUE(Key);
	ASSERT_EQ(Value->SetValue(42), FPropertyAccess::Success);
	ASSERT_EQ(Key->SetValue(std::string("Alpha")), FPropertyAccess::Success) << Key->GetLastError();
	EXPECT_EQ(Values.at("Alpha"), 42);
	std::string Name;
	ASSERT_EQ(Key->GetValue(Name), FPropertyAccess::Success);
	EXPECT_EQ(Name, "Alpha");
	EXPECT_EQ(Value->SetValue(9), FPropertyAccess::Fail);
	ASSERT_TRUE(Map->AddItem().value_or(false));
	ASSERT_EQ(Values.at(""), 0);
	ASSERT_EQ(Map->GetNumElements(), 2u);
	auto First = Map->GetElement(0)->GetKeyHandle();
	ASSERT_EQ(First->GetValue(Name), FPropertyAccess::Success);
	const uint64 Empty = Name.empty() ? 0 : 1;
	auto EmptyKey = Map->GetElement(Empty)->GetKeyHandle();
	const auto Notifications = Object->PropertyNotifications;
	const auto Count = History->GetQueueLength();
	EXPECT_FALSE(Map->AddItem());
	EXPECT_EQ(EmptyKey->SetValue(std::string("Alpha")), FPropertyAccess::Fail);
	EXPECT_EQ(EmptyKey->GetLastError(), "Map keys must be unique.");
	EXPECT_EQ(EmptyKey->SetValue(std::string()), FPropertyAccess::Success);
	Object->bRejectNewEdits = true;
	EXPECT_FALSE(Map->DeleteItem(Empty));
	EXPECT_EQ(EmptyKey->SetValue(std::string("Beta")), FPropertyAccess::Fail);
	Object->bRejectNewEdits = false;
	EXPECT_EQ(History->GetQueueLength(), Count);
	EXPECT_EQ(Object->PropertyNotifications, Notifications);
	EXPECT_EQ(Values.at("Alpha"), 42);
	EXPECT_EQ(Values.at(""), 0);

	auto Session = EmptyKey;
	ASSERT_TRUE(Session);
	ASSERT_TRUE(Session->SetValue(std::string("Preview"), Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange) == Durin::PropertyEditor::FPropertyAccess::Success);
	EXPECT_TRUE(Values.contains("Preview"));
	ASSERT_TRUE(Session->CancelInteractiveChange());
	EXPECT_TRUE(Values.contains(""));
	EXPECT_EQ(History->GetQueueLength(), Count);

	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Values.size(), 1u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Values.at(""), 42);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Values.at("Alpha"), 42);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(EmptyKey->SetValue(std::string("Stale")), FPropertyAccess::Fail);
	ASSERT_TRUE(Map->GetElement(0)->GetKeyHandle()->GetValue(Name) == FPropertyAccess::Success);
	ASSERT_TRUE(Map->DeleteItem(Name.empty() ? 1 : 0).value_or(false));
	EXPECT_FALSE(Values.contains("Alpha"));
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Values.at("Alpha"), 42);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Values.size(), 1u);
	EXPECT_TRUE(Values.contains(""));
}

TEST(FReflectedPropertyHandleTests, RetainedMapRowsUseTypedChildrenAndRetireAfterRename)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	using Tests::ObjectState::DTransactionRecordParticipant;
	FTestTransactorOwner History;
	TStrongObjectPtr<DTransactionRecordParticipant> Object(NewObject<DTransactionRecordParticipant>());
	Object->Values.emplace("One", 1);
	std::shared_ptr<FCollectionPropertyEdit> Entry;
	std::shared_ptr<FStringPropertyEdit> Key;
	std::shared_ptr<FNumericPropertyEdit> Value;
	const auto DefaultLayout = CreateDetailLayoutBuilder();
	DefaultLayout->AddDefaultProperties(Object.Get(), false);
	for (const auto& Row : Durin::Tests::PropertyRows(DefaultLayout))
	{
		if (Row.GetMemberProperty()->NamePrivate != "Values") continue;
		if (auto* Item = std::get_if<std::shared_ptr<FCollectionPropertyEdit>>(&Row.Binding))
		{
			if ((*Item)->GetIndex()) Entry = *Item;
		}
		if (auto* Item = std::get_if<std::shared_ptr<FStringPropertyEdit>>(&Row.Binding)) Key = *Item;
		if (auto* Item = std::get_if<std::shared_ptr<FNumericPropertyEdit>>(&Row.Binding)) Value = *Item;
	}
	ASSERT_TRUE(Entry && Entry->IsMap());
	ASSERT_TRUE(Key);
	ASSERT_TRUE(Value);
	EXPECT_EQ(Key->Read(), "One");
	EXPECT_EQ(Value->Read(), 1.);
	std::string Error;
	EXPECT_FALSE(Entry->Submit(FCollectionPropertyEdit::EAction::Insert, Error));
	ASSERT_TRUE(Value->Begin(Error));
	ASSERT_TRUE(Value->Preview(7, Error));
	ASSERT_TRUE(Value->Finish(true, Error));
	ASSERT_TRUE(Key->Submit("Two", Error)) << Error;
	EXPECT_EQ(Object->Values.at("Two"), 7);
	EXPECT_FALSE(Entry->Submit(FCollectionPropertyEdit::EAction::Remove, Error));
	EXPECT_FALSE(Value->Read());
	EXPECT_TRUE(History->Undo());
	EXPECT_EQ(Object->Values.at("One"), 7);
}

TEST(FReflectedPropertyHandleTests, MapKeyHandleFollowsOnlyItsOwnGestureThroughCommit)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	using Tests::ObjectState::DTransactionRecordParticipant;
	FTestTransactorOwner History;
	TStrongObjectPtr<DTransactionRecordParticipant> Object(NewObject<DTransactionRecordParticipant>());
	Object->Values.emplace("Initial", 17);
	auto Map = MakePropertyHandle(*Object.Get(), "Values")->AsMap();
	ASSERT_TRUE(Map);
	const auto Value = Map->GetElement(0);
	ASSERT_TRUE(Value);
	auto Key = Value->GetKeyHandle();
	auto Other = Value->GetKeyHandle();
	std::weak_ptr<IPropertyHandleMap> Adapter = Map;
	Map.reset();
	EXPECT_TRUE(Adapter.expired());
	auto Session = Key;
	ASSERT_TRUE(Session);
	ASSERT_TRUE(Session->SetValue(std::string("Preview"), Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange) == Durin::PropertyEditor::FPropertyAccess::Success);
	ASSERT_TRUE(Session->SetValue(std::string("Final"), Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange) == Durin::PropertyEditor::FPropertyAccess::Success);
	ASSERT_TRUE(Session->CommitInteractiveChange());
	std::string Name;
	ASSERT_EQ(Key->GetValue(Name), FPropertyAccess::Success);
	EXPECT_EQ(Name, "Final");
	EXPECT_EQ(Other->GetValue(Name), FPropertyAccess::Fail);
	EXPECT_EQ(Object->Values.at("Final"), 17);
	EXPECT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Object->Values.at("Initial"), 17);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Key->GetValue(Name), FPropertyAccess::Fail);
}

TEST(FReflectedPropertyHandleTests, MapEntryActionsFollowKeysAcrossRehashAndJoinBatch)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	using Tests::ObjectState::DTransactionRecordParticipant;
	FTestTransactorOwner History;
	TStrongObjectPtr<DTransactionRecordParticipant> Object(NewObject<DTransactionRecordParticipant>());
	auto Map = MakePropertyHandle(*Object.Get(), "Values")->AsMap();
	ASSERT_TRUE(Map);
	std::vector<EPropertyChangeType::Type> Changes;
	const auto Listener = OnObjectPropertyChanged().AddLambda([&](DObject& Owner, const FPropertyChangedEvent& Event) {
		if (&Owner != Object.Get()) return;
		EXPECT_EQ(Event.Path.front().Selector, EPropertyPathSelector::MapKey);
		EXPECT_FALSE(Event.Path.front().MapKeyData.empty());
		Changes.push_back(Event.ChangeType);
	});
	{
		FScopedTransaction Batch("Test", "Edit map", Object.Get());
		EXPECT_TRUE(Map->AddItem().value_or(false));
		auto Value = Map->GetElement(0);
		if (Value)
		{
			EXPECT_EQ(Value->GetKeyHandle()->SetValue(std::string("Named")), FPropertyAccess::Success);
			EXPECT_TRUE(Map->AddItem().value_or(false));
			auto First = Map->GetElement(0);
			std::string Name;
			EXPECT_EQ(First->GetKeyHandle()->GetValue(Name), FPropertyAccess::Success);
			Object->Values.rehash(100);
			EXPECT_EQ(First->SetValue(7), FPropertyAccess::Success);
			EXPECT_EQ(Object->Values.at(Name), 7);
			EXPECT_TRUE(Map->DeleteItem(0).value_or(false));
			EXPECT_FALSE(Object->Values.contains(Name));
		}
	}
	OnObjectPropertyChanged().Remove(Listener);
	EXPECT_EQ(Changes, (std::vector<EPropertyChangeType::Type>{EPropertyChangeType::ArrayAdd,
		EPropertyChangeType::ValueSet, EPropertyChangeType::ArrayAdd, EPropertyChangeType::ValueSet,
		EPropertyChangeType::ArrayRemove}));
	EXPECT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	EXPECT_TRUE(Object->Values.empty());
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Object->Values.size(), 1u);
}
