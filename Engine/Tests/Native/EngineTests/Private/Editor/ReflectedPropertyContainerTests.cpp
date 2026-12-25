#include "PropertyEditor/PropertyEditSession.h"
#include "ReflectedPropertyEditingTestSupport.h"
#include "Components/VolumetricCloudComponent.h"
#include "DObject/Class.h"
#include "Math/Operations.h"
#include "Components/CameraComponent.h"
#include "DObject/ObjectDelegates.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "Engine/Actor.h"

TEST(FReflectedPropertyEditSessionTests, ActorTagElementsUseNameHandlesAndJoinAnExistingTransaction)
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
	const auto Rows = BuildRetainedPropertyRows(*Actor.Get());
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

TEST(FReflectedPropertyEditSessionTests, ArrayHandlesPreserveOrderAndRetireIndexedChildrenAcrossHistory)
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

TEST(FReflectedPropertyEditSessionTests, ArrayRowsUseTypedValidationAndRebuildAfterStructuralChange)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FTestTransactorOwner History;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	auto& Entries = Camera->PostProcessSettings.WeightedBlendables;
	Entries.resize(2);
	Entries[0].Weight = .25f;
	const auto Rows = BuildRetainedPropertyRows(*Camera.Get());
	std::shared_ptr<FNumericPropertyEdit> Weight;
	std::shared_ptr<FObjectPropertyEdit> Material;
	std::shared_ptr<FArrayPropertyEdit> First;
	FRetainedPropertyRefresh Refresh;
	for (const auto& Row : Rows)
	{
		if (auto* Item = std::get_if<std::shared_ptr<FArrayPropertyEdit>>(&Row.Binding))
		{
			Refresh.Add(*Camera.Get(), *Item, (*Item)->Read(), [](uint64) {});
			if ((*Item)->GetIndex() == 0) First = *Item;
		}
		if (!Row.GroupPath().ends_with("Post Process Materials|[0]")) continue;
		if (Row.Label == "Weight") Weight = std::get<std::shared_ptr<FNumericPropertyEdit>>(Row.Binding);
		if (Row.Label == "Material") Material = std::get<std::shared_ptr<FObjectPropertyEdit>>(Row.Binding);
	}
	ASSERT_TRUE(Weight && Material && First);
	std::string Error;
	EXPECT_FALSE(Material->Submit(FObjectKey(Camera.Get()), Error));
	EXPECT_EQ(History->GetQueueLength(), 0u);
	ASSERT_TRUE(Weight->Begin(Error)) << Error;
	EXPECT_FALSE(Weight->Preview(2., Error));
	ASSERT_TRUE(Weight->Preview(.5, Error)) << Error;
	EXPECT_EQ(Entries[0].Weight, .5f);
	ASSERT_TRUE(Weight->Finish(false, Error)) << Error;
	EXPECT_EQ(Entries[0].Weight, .25f);
	EXPECT_TRUE(Refresh.RefreshVisibleOwners());
	EXPECT_EQ(History->GetQueueLength(), 0u);
	ASSERT_TRUE(First->Submit(FArrayPropertyEdit::EAction::Down, Error)) << Error;
	EXPECT_EQ(Entries[1].Weight, .25f);
	EXPECT_FALSE(Refresh.RefreshVisibleOwners());
	EXPECT_FALSE(First->Submit(FArrayPropertyEdit::EAction::Remove, Error));
	EXPECT_FALSE(Weight->Read());
	EXPECT_EQ(History->GetQueueLength(), 1u);
}

TEST(FReflectedPropertyEditSessionTests,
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
	Durin::PropertyEditor::FPropertyEditSession Session;
	ASSERT_TRUE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Component, Priority)), true));
	EXPECT_TRUE(Session.Update(Proposed));
	EXPECT_TRUE(Session.Commit());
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
	Durin::PropertyEditor::FPropertyEditSession FrequencySession;
	ASSERT_TRUE(FrequencySession.Begin(Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Component, BaseFrequency)
			.ForStructMember(BaseFrequencyX)), true));
	EXPECT_TRUE(FrequencySession.Update(ProposedFrequency));
	EXPECT_TRUE(FrequencySession.Commit());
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

TEST(FReflectedPropertyEditSessionTests, GenericHookPipelineAppliesNestedStructField)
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
	Durin::PropertyEditor::FPropertyEditSession Session;
	ASSERT_TRUE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle(Target), false));
	EXPECT_TRUE(Session.Update(Proposed));
	EXPECT_FLOAT_EQ(Camera->GetNearClip(), 4.0f);
	EXPECT_TRUE(Session.Cancel());
	EXPECT_FLOAT_EQ(Camera->GetNearClip(), 4.f);

	Durin::MarkAsGarbage(Camera);
	Durin::MarkAsGarbage(ProposedCamera);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FReflectedPropertyEditSessionTests, RelativeTransformHookNormalizesAndRefreshesHierarchyAcrossCancel)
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

	Durin::PropertyEditor::FPropertyEditSession Session;
	ASSERT_TRUE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Child, Property)), false));
	ASSERT_TRUE(Session.Update(Proposed));
	EXPECT_NEAR(Durin::Math::Length(Child->GetRelativeRotation()), 1.0, 1.e-8);
	EXPECT_DOUBLE_EQ(Child->GetWorldRotation().z, 1.0);
	ASSERT_TRUE(Session.Cancel());
	EXPECT_DOUBLE_EQ(Child->GetWorldRotation().z, 1.0);

	Child->DetachFromComponent(Durin::EDetachmentTransformRule::KeepWorld);
	Durin::MarkAsGarbage(ProposalObject);
	Durin::MarkAsGarbage(Child);
	Durin::MarkAsGarbage(Parent);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FReflectedPropertyEditSessionTests, CancellingElementPreviewRestoresOnlyTheEditedValue)
{
	using namespace Durin;
	auto Inner = MakeValueProperty();
	auto Array = MakeArrayProperty(*Inner);
	FArrayValueContainer Container{{3, 7, 11}};
	FManagedEditObserver Object;
	auto Target = FPropertyEditTarget::ForMember(Object.Get(), Array.get());
	Target.SnapshotContainer = &Container;
	const auto Handle = PropertyEditor::MakePropertyHandle(Target.ForArrayElement(Inner.get(), 1));
	PropertyEditor::FPropertyEditSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Begin(Handle, false, true));
	for (int32 Value : {19, 23})
	{
		FArrayValueContainer Proposed{{3, Value, 11}};
		FPropertyValueSnapshot Snapshot;
		ASSERT_TRUE(CapturePropertyValue(Array.get(), &Proposed, 0, Snapshot));
		ASSERT_TRUE(Session.Update(Snapshot, &Error)) << Error;
	}
	ASSERT_EQ(Container.Values, (std::vector<int32>{3, 23, 11}));

	Container.Values.push_back(13);
	Container.Values.front() = 5;
	ASSERT_TRUE(Session.Cancel(&Error)) << Error;
	EXPECT_EQ(Container.Values, (std::vector<int32>{5, 7, 11, 13}));
	EXPECT_FALSE(Session.HasPreview());
	ASSERT_EQ(Object.Changes.size(), 3u);
	EXPECT_EQ(Object.Changes.back().ChangeType, EPropertyChangeType::ValueSet);
}

TEST(FReflectedPropertyEditSessionTests, ArrayElementUsesStableContainerSnapshotAndExactPathDuringEdit)
{
	auto Inner = MakeValueProperty();
	auto Array = MakeArrayProperty(*Inner);
	FArrayValueContainer Container{{3, 7, 11}};
	FManagedEditObserver Object;
	Durin::FPropertyEditTarget ArrayTarget = Durin::FPropertyEditTarget::ForMember(Object.Get(), Array.get());
	ArrayTarget.SnapshotContainer = &Container;
	Durin::FPropertyEditTarget ElementTarget = ArrayTarget.ForArrayElement(Inner.get(), 1);
	Durin::PropertyEditor::FPropertyEditSession Session;
	ASSERT_TRUE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle(ElementTarget), false));

	FArrayValueContainer FirstProposal{{3, 19, 11}};
	Durin::FPropertyValueSnapshot FirstSnapshot;
	ASSERT_TRUE(Durin::CapturePropertyValue(Array.get(), &FirstProposal, 0, FirstSnapshot));
	ASSERT_TRUE(Session.Update(FirstSnapshot));
	// Whole-container restore is allowed to move storage, but path identity must
	// keep the same continuous widget in one edit session.
	ElementTarget = ArrayTarget.ForArrayElement(Inner.get(), 1);
	EXPECT_TRUE(Session.MatchesTarget(ElementTarget));
	FArrayValueContainer SecondProposal{{3, 23, 11}};
	Durin::FPropertyValueSnapshot SecondSnapshot;
	ASSERT_TRUE(Durin::CapturePropertyValue(Array.get(), &SecondProposal, 0, SecondSnapshot));
	ASSERT_TRUE(Session.Update(SecondSnapshot));
	ASSERT_TRUE(Session.Commit());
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

TEST(FReflectedPropertyEditSessionTests, ArrayStructuralKindsPublishCommittedElements)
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
		Durin::PropertyEditor::FPropertyEditSession Session;
		ASSERT_TRUE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle(Target), false));
		ASSERT_TRUE(Session.Update(Snapshot));
		ASSERT_FALSE(Object.Changes.empty());
		EXPECT_EQ(Object.Changes.back().ChangeType, ChangeType | Durin::EPropertyChangeType::Interactive);
		EXPECT_TRUE(Session.Commit());
		EXPECT_EQ(Object.Changes.back().ChangeType, ChangeType);
	};

	CommitValues({4, 8, 15, 16}, Durin::EPropertyChangeType::ArrayAdd);
	EXPECT_EQ(Container.Values.size(), 4u);
	CommitValues({4, 8}, Durin::EPropertyChangeType::ArrayRemove);
	EXPECT_EQ(Container.Values, (std::vector<int32>{4, 8}));
}

TEST(FReflectedPropertyEditSessionTests, MapEditsPreserveStableKeyPathsAndStructuralKinds)
{
	Durin::FStringProperty KeyProperty(
		Durin::FFieldVariant(), Durin::FName("Key"), Durin::EObjectFlags::NoFlags, Durin::EPropertyFlags::Edit,
		1, 0, static_cast<uint16>(sizeof(std::string)), Durin::DurinCodeGen::EPropertyGenFlags::String, nullptr
	);
	auto ValueProperty = MakeValueProperty();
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
	Durin::PropertyEditor::FPropertyEditSession ValueSession;
	ASSERT_TRUE(ValueSession.Begin(Durin::PropertyEditor::MakePropertyHandle(ValueTarget), false));
	FMapValueContainer ValueProposal{{{"Alpha", 9}, {"Beta", 2}}};
	Durin::FPropertyValueSnapshot ValueSnapshot;
	ASSERT_TRUE(Durin::CapturePropertyValue(MapProperty.get(), &ValueProposal, 0, ValueSnapshot));
	ASSERT_TRUE(ValueSession.Update(ValueSnapshot));
	ASSERT_TRUE(ValueSession.Commit());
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
		Durin::PropertyEditor::FPropertyEditSession Session;
		ASSERT_TRUE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle(Target), false));
		ASSERT_TRUE(Session.Update(Snapshot));
		ASSERT_TRUE(Session.Commit());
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

	Durin::PropertyEditor::FPropertyEditSession RenameSession;
	ASSERT_TRUE(RenameSession.Begin(Durin::PropertyEditor::MakePropertyHandle(RenameTarget), false));
	FMapValueContainer FirstRename{{{"Renamed", 1}, {"Beta", 2}}};
	Durin::FPropertyValueSnapshot FirstRenameSnapshot;
	ASSERT_TRUE(Durin::CapturePropertyValue(MapProperty.get(), &FirstRename, 0, FirstRenameSnapshot));
	std::string RenameError;
	const bool EditResult1 = RenameSession.Update(FirstRenameSnapshot, &RenameError);
	ASSERT_TRUE(EditResult1) << RenameError;
	const std::string Renamed = "Renamed";
	Durin::FPropertyValueSnapshot RenamedKeySnapshot;
	ASSERT_TRUE(Durin::CapturePropertyValue(&KeyProperty, &Renamed, 0, RenamedKeySnapshot));
	Durin::FPropertyEditTarget ContinuedRename = MapTarget.ForMapEntry(
		&KeyProperty, RenamedKeySnapshot, RenamedKeySnapshot.GetBytes());

	// A whole-root snapshot cannot identify which key became which. Only an
	// explicit rename advances the retained path.
	EXPECT_FALSE(RenameSession.MatchesTarget(ContinuedRename));
	FMapValueContainer FinalRename{{{"Final", 1}, {"Beta", 2}}};
	Durin::FPropertyValueSnapshot FinalRenameSnapshot;
	ASSERT_TRUE(Durin::CapturePropertyValue(MapProperty.get(), &FinalRename, 0, FinalRenameSnapshot));
	ASSERT_TRUE(RenameSession.Update(FinalRenameSnapshot));
	ASSERT_TRUE(RenameSession.Commit());
	EXPECT_TRUE(Container.Values.contains("Final"));
	EXPECT_FALSE(Container.Values.contains("Renamed"));
}
