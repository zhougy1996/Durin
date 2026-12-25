#include "PropertyEditor/PropertyEditSession.h"
#include "PropertyEditor/NumericPropertyEdit.h"
#include "PropertyEditor/ComponentNumberEdit.h"
#include "Components/CameraComponent.h"
#include "Components/SceneComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "WorldPartition/WorldPartitionStreamingSourceComponent.h"
#include "Components/SkyLightComponent.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "PropertyEditor/PropertyView.h"
#include "ReflectedPropertyEditingTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/PropertyChange.h"

TEST(FReflectedPropertyEditSessionTests, ScalarHandlesPreviewAndReplayTypedMembers)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FTestTransactorOwner History;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	TStrongObjectPtr<DVolumetricCloudComponent> Cloud(NewObject<DVolumetricCloudComponent>());
	auto Check = [&]<typename T>(DObject& Owner, FName Name, T Initial, T Proposal) {
		auto Handle = MakePropertyHandle(Owner, Name);
		ASSERT_TRUE(Handle && Handle->IsEditable());
		T Current{};
		ASSERT_EQ(Handle->GetValue(Current), FPropertyAccess::Success);
		EXPECT_EQ(Current, Initial);
		FPropertyEditSession Session;
		std::string Error;
		ASSERT_TRUE(Session.Begin(Handle, true, true, &Error)) << Error;
		ASSERT_TRUE(Session.Update(Proposal, &Error)) << Error;
		ASSERT_EQ(Handle->GetValue(Current), FPropertyAccess::Success);
		EXPECT_EQ(Current, Proposal);
		ASSERT_TRUE(Session.Commit(&Error)) << Error;
		ASSERT_TRUE(History->Undo());
		ASSERT_EQ(Handle->GetValue(Current), FPropertyAccess::Success);
		EXPECT_EQ(Current, Initial);
		ASSERT_TRUE(History->Redo());
		ASSERT_EQ(Handle->GetValue(Current), FPropertyAccess::Success);
		EXPECT_EQ(Current, Proposal);
	};
	Check(*Camera.Get(), "PostProcessBlendWeight", 1.f, 0.375f);
	Check(*Cloud.Get(), "Priority", int32{0}, int32{-19});
	EXPECT_EQ(History->GetQueueLength(), 2u);
}

TEST(FReflectedPropertyEditSessionTests, DiscreteHandlesAndDoubleUseTypedHistory)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FTestTransactorOwner History;
	TStrongObjectPtr<DWorldPartitionStreamingSourceComponent> Source(NewObject<DWorldPartitionStreamingSourceComponent>());
	auto Force = MakePropertyHandle(*Source.Get(), "bForce2D");
	auto State = MakePropertyHandle(*Source.Get(), "TargetState");
	auto Radius = MakePropertyHandle(*Source.Get(), "Radius");
	const auto Rows = BuildRetainedPropertyRows(*Source.Get());
	ASSERT_EQ(Rows.size(), 5u);
	EXPECT_TRUE(std::holds_alternative<std::shared_ptr<FBoolPropertyEdit>>(Rows[1].Binding));
	EXPECT_TRUE(std::holds_alternative<std::shared_ptr<FNumericPropertyEdit>>(Rows[2].Binding));
	EXPECT_TRUE(std::holds_alternative<std::shared_ptr<FEnumPropertyEdit>>(Rows[3].Binding));
	bool Flag = true;
	ASSERT_EQ(Force->GetValue(Flag), FPropertyAccess::Success);
	EXPECT_FALSE(Flag);
	ASSERT_EQ(Force->SetValue(true), FPropertyAccess::Success);
	ASSERT_EQ(Force->SetValue(true), FPropertyAccess::Success);
	EXPECT_TRUE(Source->bForce2D);
	ASSERT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	EXPECT_FALSE(Source->bForce2D);
	ASSERT_TRUE(History->Redo());
	FPropertyEnumValue Value;
	ASSERT_EQ(State->GetValue(Value), FPropertyAccess::Success);
	ASSERT_NE(Value.Type, nullptr);
	EXPECT_EQ(Value.Value, uint64(EStreamingSourceTargetState::Activated));
	TStrongObjectPtr<DSkyLightComponent> Sky(NewObject<DSkyLightComponent>());
	FPropertyEnumValue Foreign;
	ASSERT_EQ(MakePropertyHandle(*Sky.Get(), "SourceMode")->GetValue(Foreign), FPropertyAccess::Success);
	ASSERT_EQ(Foreign.Value, uint64(EStreamingSourceTargetState::Loaded));
	ASSERT_NE(Foreign.Type, Value.Type);
	EXPECT_EQ(State->SetValue(Foreign), FPropertyAccess::Fail);
	EXPECT_EQ(Source->TargetState, EStreamingSourceTargetState::Activated);
	EXPECT_EQ(State->SetValue(FPropertyEnumValue{}), FPropertyAccess::Fail);
	EXPECT_EQ(State->SetValue(FPropertyEnumValue{Value.Type, 333}), FPropertyAccess::Fail);
	EXPECT_EQ(State->SetValue(false), FPropertyAccess::Fail);
	Value.Value = uint64(EStreamingSourceTargetState::Loaded);
	ASSERT_EQ(State->SetValue(Value), FPropertyAccess::Success);
	EXPECT_EQ(Source->TargetState, EStreamingSourceTargetState::Loaded);
	ASSERT_EQ(History->GetQueueLength(), 2u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Source->TargetState, EStreamingSourceTargetState::Activated);
	ASSERT_TRUE(History->Redo());
	const double Precise = 12345.000000123;
	ASSERT_EQ(Radius->SetValue(Precise), FPropertyAccess::Success);
	EXPECT_EQ(Source->Radius, Precise);
	TStrongObjectPtr<DVolumetricCloudComponent> Cloud(NewObject<DVolumetricCloudComponent>());
	auto Distance = FNumericPropertyEdit::BindScalar(MakePropertyHandle(*Cloud.Get(), "MaximumDistance"));
	ASSERT_TRUE(Distance);
	std::string Error;
	ASSERT_TRUE(Distance->Begin(Error));
	EXPECT_FALSE(Distance->Preview(std::numeric_limits<double>::infinity(), Error));
	ASSERT_TRUE(Distance->Preview(-5, Error));
	EXPECT_EQ(Distance->Read(), 1.);
	ASSERT_TRUE(Distance->Preview(Precise, Error));
	EXPECT_EQ(Distance->Read(), Precise);
	ASSERT_TRUE(Distance->Finish(true, Error));
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Cloud->GetMaximumDistance(), 100000.);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Cloud->GetMaximumDistance(), Precise);
	int Notices = 0;
	const auto Listener = OnObjectPropertyChanged().AddLambda([&](DObject& Owner, const FPropertyChangedEvent&) {
		if (&Owner == Source.Get()) ++Notices;
	});
	{
		FScopedTransaction Outer("Streaming settings");
		EXPECT_EQ(Force->SetValue(false), FPropertyAccess::Success);
		Value.Value = uint64(EStreamingSourceTargetState::Activated);
		EXPECT_EQ(State->SetValue(Value), FPropertyAccess::Success);
		EXPECT_TRUE(Outer.IsRecording());
	}
	OnObjectPropertyChanged().Remove(Listener);
	EXPECT_EQ(Notices, 2);
	ASSERT_TRUE(History->Undo());
	EXPECT_TRUE(Source->bForce2D);
	EXPECT_EQ(Source->TargetState, EStreamingSourceTargetState::Loaded);
}

TEST(FReflectedPropertyEditSessionTests, ScalarBindingRejectsUnsupportedFieldsAndInvalidProposals)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FTestTransactorOwner History;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	TStrongObjectPtr<DVolumetricCloudComponent> Cloud(NewObject<DVolumetricCloudComponent>());
	auto Bind = [](DObject& Owner, FName Name) {
		return FNumericPropertyEdit::BindScalar(MakePropertyHandle(Owner, Name));
	};
	EXPECT_FALSE(FNumericPropertyEdit::BindScalar(nullptr));
	EXPECT_FALSE(Bind(*Camera.Get(), "MissingProperty"));
	EXPECT_FALSE(Bind(*Camera.Get(), "bActive"));
	EXPECT_FALSE(Bind(*Camera.Get(), "RelativeLocation"));
	auto Weight = Bind(*Camera.Get(), "PostProcessBlendWeight");
	auto Priority = Bind(*Cloud.Get(), "Priority");
	ASSERT_TRUE(Weight && Priority);
	const auto FloatRow = Weight->GetParameters();
	const auto IntRow = Priority->GetParameters();
	EXPECT_EQ(FloatRow.Minimum, 0);
	EXPECT_EQ(FloatRow.Maximum, 1);
	EXPECT_EQ(FloatRow.Step, 0.05);
	EXPECT_EQ(FloatRow.Precision, 3);
	EXPECT_FALSE(IntRow.Minimum || IntRow.Maximum);
	EXPECT_EQ(IntRow.Step, 1);
	EXPECT_EQ(IntRow.Precision, 0);
	std::string Error;
	ASSERT_TRUE(Weight->Begin(Error)) << Error;
	for (double Invalid : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(),
		std::numeric_limits<double>::max()})
		EXPECT_FALSE(Weight->Preview(Invalid, Error));
	EXPECT_EQ(Weight->Read(), 1);
	ASSERT_TRUE(Weight->Preview(0.375, Error)) << Error;
	ASSERT_TRUE(Weight->Preview(1., Error)) << Error;
	ASSERT_TRUE(Weight->Finish(true, Error)) << Error;
	EXPECT_EQ(History->GetQueueLength(), 0u);

	const double Min = std::numeric_limits<int32>::min();
	const double Max = std::numeric_limits<int32>::max();
	ASSERT_TRUE(Priority->Begin(Error)) << Error;
	for (double Invalid : {Min - 1, Max + 1, -1.5})
		EXPECT_FALSE(Priority->Preview(Invalid, Error));
	EXPECT_EQ(Cloud->GetPriority(), 0);
	ASSERT_TRUE(Priority->Preview(Min, Error)) << Error;
	// The owner normalizes the draft before publication, independently of numeric metadata.
	EXPECT_EQ(Priority->Read(), -1000);
	ASSERT_TRUE(Priority->Preview(Max, Error)) << Error;
	ASSERT_TRUE(Priority->Finish(true, Error)) << Error;
	EXPECT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Priority->Read(), 0);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Priority->Read(), 1000);
	{
		auto Abandoned = Bind(*Cloud.Get(), "Priority");
		ASSERT_TRUE(Abandoned && Abandoned->Begin(Error));
		ASSERT_TRUE(Abandoned->Preview(-17, Error));
	}
	EXPECT_EQ(Priority->Read(), 1000);
	EXPECT_EQ(History->GetQueueLength(), 1u);
}

TEST(FReflectedPropertyEditSessionTests, ScalarBindingPreservesInt32AndDoesNotPinIdleOwner)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FTestTransactorOwner History;
	auto* Object = NewObject<DReflectedTransactionTestObject>();
	TStrongObjectPtr<DObject> Root(Object);
	auto Binding = FNumericPropertyEdit::BindScalar(MakePropertyHandle(*Object, "Value"));
	ASSERT_TRUE(Binding);
	std::string Error;
	ASSERT_TRUE(Binding->Begin(Error));
	for (int32 Value : {std::numeric_limits<int32>::min(), std::numeric_limits<int32>::max()})
	{
		ASSERT_TRUE(Binding->Preview(Value, Error)) << Error;
		EXPECT_EQ(Object->Value, Value);
		EXPECT_EQ(Binding->Read(), Value);
	}
	ASSERT_TRUE(Binding->Finish(false, Error));
	EXPECT_EQ(Object->Value, 0);
	EXPECT_EQ(History->GetQueueLength(), 0u);
	TWeakObjectPtr<DObject> Weak(Object);
	Root.Reset();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(Weak.IsValid());
	EXPECT_FALSE(Binding->Read());
	EXPECT_FALSE(Binding->Begin(Error));
}

TEST(FReflectedPropertyEditSessionTests, ComponentRowsDescribeBoundLeavesWithoutWidgets)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DSceneComponent> Scene(NewObject<DSceneComponent>());
	EXPECT_EQ(BuildCustomComponentRows(*Scene.Get()).size(), 3u);
	EXPECT_FALSE(FComponentNumberEdit(*Scene.Get(), EComponentNumber::FieldOfView).Read());

	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	Camera->SetRelativeLocation({1, 2, 3});
	const auto Rows = BuildCustomComponentRows(*Camera.Get());
	ASSERT_EQ(Rows.size(), 4u);
	constexpr std::array Labels{"X", "Y", "Z", "Field of view"};
	constexpr std::array Fields{EComponentNumber::X, EComponentNumber::Y, EComponentNumber::Z, EComponentNumber::FieldOfView};
	for (size_t I = 0; I < Rows.size(); ++I)
	{
		const auto& Row = Rows[I];
		FComponentNumberEdit Expected(*Camera.Get(), Fields[I]);
		const auto& Binding = std::get<std::shared_ptr<FNumericPropertyEdit>>(Row.Binding);
		const auto Params = Binding->GetParameters();
		EXPECT_EQ(Row.Label, Labels[I]);
		EXPECT_EQ(Binding->GetMemberProperty(), Expected.GetMemberProperty());
		EXPECT_EQ(Binding->GetLeaf(), Expected.GetLeaf());
		EXPECT_EQ(Binding->Read(), I == 3 ? Camera->GetFieldOfViewDegrees() : double(I + 1));
		EXPECT_NEAR(Params.Step, 0.1, 1.e-7);
		if (I == 3) break;
		EXPECT_EQ(Row.GroupPath(), Rows.front().GroupPath());
		EXPECT_EQ(Params.Precision, 3);
		EXPECT_TRUE(Params.Units.empty());
		EXPECT_FALSE(Params.Minimum || Params.Maximum);
	}
	const auto Fov = std::get<std::shared_ptr<FNumericPropertyEdit>>(Rows.back().Binding)->GetParameters();
	EXPECT_NE(Rows.back().GroupPath(), Rows.front().GroupPath());
	EXPECT_EQ(Fov.Precision, 1);
	EXPECT_EQ(Fov.Units, "deg");
	EXPECT_EQ(Fov.Minimum, 1);
	EXPECT_EQ(Fov.Maximum, 170);
}

TEST(FReflectedPropertyEditSessionTests, ComponentNumericBindingPublishesAndReadsHistory)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FTestTransactorOwner History;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	FComponentNumberEdit X(*Camera.Get(), EComponentNumber::X);
	FComponentNumberEdit Fov(*Camera.Get(), EComponentNumber::FieldOfView);
	std::string Error;
	ASSERT_TRUE(X.Begin(Error)) << Error;
	ASSERT_TRUE(X.Preview(-3.125, Error)) << Error;
	Camera->SetRelativeLocation({-3.125, 12, 0});
	ASSERT_TRUE(X.Preview(-3.75, Error)) << Error;
	EXPECT_EQ(Camera->GetRelativeLocation(), FVector3(-3.75, 12, 0));
	ASSERT_TRUE(X.Finish(false, Error)) << Error;
	EXPECT_EQ(Camera->GetRelativeLocation(), FVector3(0, 12, 0));
	EXPECT_FALSE(X.Preview(2, Error));
	ASSERT_TRUE(X.Begin(Error));
	ASSERT_TRUE(X.Preview(1, Error));
	ASSERT_TRUE(X.Preview(0, Error));
	ASSERT_TRUE(X.Finish(true, Error));
	EXPECT_EQ(History.Get()->GetQueueLength(), 0u);
	ASSERT_TRUE(X.Begin(Error));
	ASSERT_TRUE(X.Preview(100.125, Error));
	ASSERT_TRUE(X.Finish(true, Error));
	ASSERT_EQ(History.Get()->GetQueueLength(), 1u);
	ASSERT_TRUE(History.Get()->Undo());
	EXPECT_EQ(X.Read(), 0);
	ASSERT_TRUE(History.Get()->Redo());
	EXPECT_EQ(X.Read(), 100.125);
	const auto Original = Fov.Read();
	ASSERT_TRUE(Fov.Begin(Error)) << Error;
	ASSERT_TRUE(Fov.Preview(75.5, Error)) << Error;
	ASSERT_TRUE(Fov.Preview(80.25, Error)) << Error;
	ASSERT_TRUE(Fov.Finish(true, Error)) << Error;
	ASSERT_EQ(History.Get()->GetQueueLength(), 2u);
	ASSERT_TRUE(History.Get()->Undo());
	EXPECT_EQ(Fov.Read(), Original);
	ASSERT_TRUE(History.Get()->Redo());
	EXPECT_EQ(Fov.Read(), 80.25);
	{
		FComponentNumberEdit Closing(*Camera.Get(), EComponentNumber::Y);
		ASSERT_TRUE(Closing.Begin(Error));
		ASSERT_TRUE(Closing.Preview(63, Error));
	}
	EXPECT_EQ(Camera->GetRelativeLocation().y, 12);
	EXPECT_EQ(History.Get()->GetQueueLength(), 2u);
}

TEST(FReflectedPropertyEditSessionTests, CoordinatePreviewsReadFreshSiblingsAndRejectInvalidInput)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FTestTransactorOwner History;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	Camera->SetRelativeLocation({1, 2, 3});
	FComponentNumberEdit Z(*Camera.Get(), EComponentNumber::Z);
	std::string Error;
	ASSERT_TRUE(Z.Begin(Error)) << Error;
	ASSERT_TRUE(Z.Preview(4, Error)) << Error;
	Camera->SetRelativeLocation({7, 8, 4});
	EXPECT_FALSE(Z.Preview(std::numeric_limits<double>::infinity(), Error));
	EXPECT_EQ(Camera->GetRelativeLocation(), FVector3(7, 8, 4));
	ASSERT_TRUE(Z.Preview(-9.125, Error)) << Error;
	EXPECT_EQ(Camera->GetRelativeLocation(), FVector3(7, 8, -9.125));
	ASSERT_TRUE(Z.Finish(false, Error)) << Error;
	EXPECT_EQ(Camera->GetRelativeLocation(), FVector3(7, 8, 3));
	EXPECT_EQ(History->GetQueueLength(), 0u);

	FComponentNumberEdit Y(*Camera.Get(), EComponentNumber::Y);
	ASSERT_TRUE(Y.Begin(Error)) << Error;
	for (int Step = 1; Step <= 64; ++Step)
		ASSERT_TRUE(Y.Preview(Step * 0.25, Error)) << Error;
	ASSERT_TRUE(Y.Finish(true, Error)) << Error;
	ASSERT_EQ(History->GetQueueLength(), 1u);
	EXPECT_EQ(Camera->GetRelativeLocation(), FVector3(7, 16, 3));
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Camera->GetRelativeLocation(), FVector3(7, 8, 3));
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Camera->GetRelativeLocation(), FVector3(7, 16, 3));
}

TEST(FReflectedPropertyEditSessionTests, CoordinateIdentityPreservesSignedZeroAndReportsOnlyChangedPreviews)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FTestTransactorOwner History;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	FComponentNumberEdit X(*Camera.Get(), EComponentNumber::X);
	std::string Error;
	ASSERT_TRUE(X.Begin(Error)) << Error;
	std::vector<uint64> Published;
	const auto Listener = OnObjectPropertyChanged().AddLambda([&](DObject& Owner, const FPropertyChangedEvent& Event) {
		if (&Owner != Camera.Get() || Event.ChangeType != EPropertyChangeType::Interactive) return;
		ASSERT_EQ(Event.Path.size(), 2u);
		EXPECT_EQ(Event.Path.front().Property, X.GetMemberProperty());
		EXPECT_EQ(Event.Path.back().Property, X.GetLeaf());
		Published.push_back(std::bit_cast<uint64>(Camera->GetRelativeLocation().x));
	});
	for (double Value : {0., -0., -0., 0., 2., 2.})
		EXPECT_TRUE(X.Preview(Value, Error)) << Error;
	OnObjectPropertyChanged().Remove(Listener);
	EXPECT_EQ(Published, (std::vector<uint64>{
		std::bit_cast<uint64>(-0.), std::bit_cast<uint64>(0.), std::bit_cast<uint64>(2.)}));
	ASSERT_TRUE(X.Finish(true, Error)) << Error;
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(std::bit_cast<uint64>(Camera->GetRelativeLocation().x), std::bit_cast<uint64>(0.));
}

TEST(FReflectedPropertyEditSessionTests, NumericNotificationsDeferReentrantCancellationAndKeepOuterHistory)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FTestTransactorOwner History;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	FComponentNumberEdit Edit(*Camera.Get(), EComponentNumber::X);
	std::string Error;
	std::vector<EPropertyChangeType::Type> Changes;
	bool bAbort = false;
	const auto Listener = OnObjectPropertyChanged().AddLambda([&](DObject& Owner, const FPropertyChangedEvent& Event) {
		if (&Owner != Camera.Get() || Event.LeafProperty != Edit.GetLeaf()) return;
		Changes.push_back(Event.ChangeType);
		if (std::exchange(bAbort, false)) EXPECT_FALSE(Edit.Finish(false, Error));
	});
	{
		FScopedTransaction Outer("Component batch");
		EXPECT_TRUE(Edit.Begin(Error));
		EXPECT_TRUE(Edit.Preview(2, Error));
		EXPECT_TRUE(Edit.Preview(2, Error));
		EXPECT_TRUE(Edit.Preview(3, Error));
		EXPECT_TRUE(Edit.Finish(true, Error));
		EXPECT_TRUE(Outer.IsRecording());
	}
	EXPECT_EQ(Changes, (std::vector<EPropertyChangeType::Type>{
		EPropertyChangeType::Interactive, EPropertyChangeType::Interactive, EPropertyChangeType::ValueSet}));
	EXPECT_EQ(History->GetQueueLength(), 1u);
	EXPECT_TRUE(Edit.Begin(Error));
	bAbort = true;
	EXPECT_FALSE(Edit.Preview(7, Error));
	OnObjectPropertyChanged().Remove(Listener);
	EXPECT_FALSE(Edit.IsActive());
	EXPECT_EQ(Edit.Read(), 3);
	EXPECT_EQ(History->GetQueueLength(), 1u);
}

TEST(FReflectedPropertyEditSessionTests, CameraPreviewRestoresOnlyTheBoundCoordinate)
{
	using namespace Durin;
	FTestTransactorOwner History;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	auto* Projection = static_cast<FStructProperty*>(Camera->GetClass()->FindPropertyByName("ProjectionSettings"));
	auto* Location = static_cast<FStructProperty*>(Camera->GetClass()->FindPropertyByName("RelativeLocation"));
	ASSERT_TRUE(Projection && Location);
	const auto Fov = FPropertyEditTarget::ForMember(Camera.Get(), Projection)
		.ForStructMember(Projection->GetStruct()->FindPropertyByName("FieldOfViewDegrees"));
	const auto X = FPropertyEditTarget::ForMember(Camera.Get(), Location)
		.ForStructMember(Location->GetStruct()->FindPropertyByName("x"));
	PropertyEditor::FPropertyEditSession Session;
	const float Start = Camera->GetFieldOfViewDegrees();
	ASSERT_TRUE(Session.Begin(PropertyEditor::MakePropertyHandle(Fov), true, true));
	ASSERT_TRUE(Session.Update(65.5f));
	ASSERT_TRUE(Session.Update(70.5f));
	EXPECT_EQ(Camera->GetFieldOfViewDegrees(), 70.5f);
	ASSERT_TRUE(Session.Commit());
	ASSERT_EQ(History.Get()->GetQueueLength(), 1u);
	ASSERT_TRUE(History.Get()->Undo());
	EXPECT_EQ(Camera->GetFieldOfViewDegrees(), Start);
	ASSERT_TRUE(History.Get()->Redo());
	EXPECT_EQ(Camera->GetFieldOfViewDegrees(), 70.5f);

	TStrongObjectPtr<DCameraComponent> Proposal(NewObject<DCameraComponent>());
	Proposal->SetRelativeLocation({12.125, 0, 0});
	FPropertyValueSnapshot Position;
	ASSERT_TRUE(CapturePropertyValue(Location, Proposal.Get(), 0, Position));
	ASSERT_TRUE(Session.Begin(PropertyEditor::MakePropertyHandle(X), true, true));
	ASSERT_TRUE(Session.Update(Position));
	EXPECT_EQ(Camera->GetRelativeLocation().x, 12.125);
	Camera->SetRelativeLocation({12.125, 42, 0});
	ASSERT_TRUE(Session.Cancel());
	EXPECT_EQ(Camera->GetRelativeLocation(), FVector3(0, 42, 0));
	EXPECT_EQ(History.Get()->GetQueueLength(), 1u);
}

TEST(FReflectedPropertyEditSessionTests, CommitsAndUndoRedoesGuidValues)
{
	auto* Object = Durin::NewObject<DReflectedTransactionTestObject>();
	Durin::TStrongObjectPtr<Durin::DObject> ObjectRoot(Object);
	auto* Property = DReflectedTransactionTestObject::FindProperty("GuidValue");
	const Durin::FGuid Original(1, 2, 3, 4);
	const Durin::FGuid Proposed(0x00112233, 0x44556677, 0x8899aabb, 0xccddeeff);
	Object->GuidValue = Proposed;
	Durin::FPropertyValueSnapshot ProposedSnapshot;
	ASSERT_TRUE(Durin::CapturePropertyValue(Property, Object, 0, ProposedSnapshot));
	Object->GuidValue = Original;
	const Durin::FPropertyEditTarget Target =
		Durin::FPropertyEditTarget::ForMember(Object, Property);
	FTestTransactorOwner Transactions;
	Durin::PropertyEditor::FPropertyEditSession Session;
	ASSERT_TRUE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle(Target), true));
	EXPECT_TRUE(Session.Update(ProposedSnapshot));
	EXPECT_TRUE(Session.Commit());
	EXPECT_EQ(Object->GuidValue, Proposed);
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(Object->GuidValue, Original);
	ASSERT_TRUE(Transactions.Get()->Redo());
	EXPECT_EQ(Object->GuidValue, Proposed);
}

TEST(FReflectedPropertyEditSessionTests, RetiredRecordingRejectsLateInputAndFinish)
{
	enum class EAction { Input, Cancel, CommitAfterReplacement };
	auto Property = MakeValueProperty();
	FTestTransactorOwner Transactions;
	for (const auto Action : {EAction::Input, EAction::Cancel, EAction::CommitAfterReplacement})
	{
		SCOPED_TRACE(static_cast<int>(Action));
		FValueContainer Container{5};
		FManagedEditObserver Object;
		Durin::PropertyEditor::FPropertyEditSession Session;
		ASSERT_TRUE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle(MakeTarget(Object, Property.get(), Container)), true));
		ASSERT_TRUE(Session.Update(CaptureValue(Property.get(), Container, 8)));
		const auto Next = CaptureValue(Property.get(), Container, 9);
		Transactions.Get()->Cancel();
		if (Action == EAction::CommitAfterReplacement)
		{
			Container.Value = 11;
			Durin::FScopedTransaction Replacement("Replacement");
			std::string Error;
			EXPECT_FALSE(Session.Commit(&Error));
			EXPECT_EQ(Error, "The property transaction is no longer active.");
			EXPECT_TRUE(Replacement.IsOutstanding());
			EXPECT_EQ(Container.Value, 11);
		}
		else
		{
			EXPECT_FALSE(Action == EAction::Cancel ? Session.Cancel() : Session.Update(Next));
			EXPECT_EQ(Container.Value, 8);
		}
		EXPECT_FALSE(Session.IsActive());
		EXPECT_EQ(Object.Changes.size(), 1u);
	}
}

TEST(FReflectedPropertyEditSessionTests, AppliesInteractiveValuesAndCommitsOnce)
{
	auto Property = MakeValueProperty();
	FValueContainer Container{7};
	FManagedEditObserver Object;
	Durin::PropertyEditor::FPropertyEditSession Session;
	ASSERT_TRUE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle(MakeTarget(Object, Property.get(), Container)), false));
	const Durin::FPropertyValueSnapshot Proposed = CaptureValue(Property.get(), Container, 19);

	EXPECT_TRUE(Session.Update(Proposed));
	EXPECT_EQ(Container.Value, 19);
	EXPECT_TRUE(Session.Update(Proposed));
	ASSERT_EQ(Object.Changes.size(), 1u);
	EXPECT_EQ(Object.Changes[0].ChangeType, Durin::EPropertyChangeType::Interactive);
	EXPECT_TRUE(Session.Commit());
	ASSERT_EQ(Object.Changes.size(), 2u);
	EXPECT_EQ(Object.Changes[1].ChangeType, Durin::EPropertyChangeType::ValueSet);
	EXPECT_FALSE(Session.IsActive());
}

TEST(FReflectedPropertyEditSessionTests, GenericHookRejectsAndNormalizesDetachedProposalsAtomically)
{
	auto* Object = Durin::NewObject<DReflectedTransactionTestObject>();
	Durin::TStrongObjectPtr<Durin::DObject> ObjectRoot(Object);
	auto* Property = DReflectedTransactionTestObject::FindProperty("Value");
	Object->Value = 7;
	FTestTransactorOwner Transactions;
	Durin::PropertyEditor::FPropertyEditSession Session;
	ASSERT_TRUE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Object, Property)), true));

	Object->PreChange = [](Durin::FPropertyEditProposal&) -> std::expected<void, Durin::FObjectValidationError> {
		return std::unexpected(Durin::FObjectValidationError{.Code = Durin::EObjectValidationError::PropertyRejected, .PropertyReason = Durin::EPropertyEditRejection::Rejected});
	};
	std::string Error;
	Object->Value = 19;
	Durin::FPropertyValueSnapshot ProposedSnapshot;
	ASSERT_TRUE(Durin::CapturePropertyValue(Property, Object, 0, ProposedSnapshot));
	Object->Value = 7;
	const bool EditResult1 = Session.Update(ProposedSnapshot, &Error);
	EXPECT_FALSE(EditResult1);
	EXPECT_EQ(Error, "The object rejected the reflected property proposal.");
	EXPECT_EQ(Object->Value, 7);
	EXPECT_TRUE(Object->Changes.empty());
	EXPECT_FALSE(Transactions.Get()->CanUndo());

	Object->PreChange = [Property](Durin::FPropertyEditProposal& Proposal) -> std::expected<void, Durin::FObjectValidationError> {
		auto* Value = Property->ContainerPtrToValuePtr<int32>(Proposal.DraftLeafContainer, Proposal.DraftLeafArrayIndex);
		*Value = std::clamp(*Value, 0, 10);
		return {};
	};
	EXPECT_TRUE(Session.Update(ProposedSnapshot));
	EXPECT_EQ(Object->Value, 10);
	Durin::FPropertyValueSnapshot NormalizedSnapshot;
	ASSERT_TRUE(Durin::CapturePropertyValue(Property, Object, 0, NormalizedSnapshot));
	EXPECT_TRUE(Session.Update(NormalizedSnapshot));
	EXPECT_EQ(Object->Changes.size(), 1u);
	EXPECT_TRUE(Session.Commit());
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(Object->Value, 7);
	EXPECT_EQ(Object->LastProposalFlags, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange | Durin::PropertyEditor::EPropertyValueSetFlags::NotTransactable);
	ASSERT_TRUE(Transactions.Get()->Redo());
	EXPECT_EQ(Object->Value, 10);
}

TEST(FReflectedPropertyEditSessionTests, GenericHookRejectsNestedEditOfSameTarget)
{
	auto Property = MakeValueProperty();
	FValueContainer Container{2};
	FManagedEditObserver Object;
	Durin::PropertyEditor::FPropertyEditSession Session;
	ASSERT_TRUE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle(MakeTarget(Object, Property.get(), Container)), false));
	const Durin::FPropertyValueSnapshot NestedProposal = CaptureValue(Property.get(), Container, 6);
	bool bNestedSucceeded = true;
	std::string NestedError;
	Object.PreChange = [&](Durin::FPropertyEditProposal&) -> std::expected<void, Durin::FObjectValidationError> {
		const bool EditResult2 = Session.Update(NestedProposal, &NestedError);
		bNestedSucceeded = EditResult2;
		return {};
	};

	EXPECT_TRUE(Session.Update(CaptureValue(Property.get(), Container, 9)));
	EXPECT_FALSE(bNestedSucceeded);
	EXPECT_EQ(NestedError, "A reflected property hook cannot start a nested edit of the same target.");
	EXPECT_EQ(Container.Value, 9);
	EXPECT_TRUE(Session.Cancel());
}

TEST(FReflectedPropertyEditSessionTests, GeneratesDefaultDescriptionOnlyForValidTargets)
{
	Durin::PropertyEditor::FPropertyEditSession Session;
	std::string Error;
	const bool EditResult3 = Session.Begin(Durin::PropertyEditor::MakePropertyHandle({}), false, false, &Error);
	EXPECT_FALSE(EditResult3);
	EXPECT_EQ(Error, "The edit target has no owning object.");
	EXPECT_FALSE(Session.IsActive());

	auto Property = MakeValueProperty();
	FValueContainer Container{7};
	FManagedEditObserver Object;
	Durin::FPropertyEditTarget Incomplete = MakeTarget(Object, Property.get(), Container);
	Incomplete.SnapshotProperty = nullptr;
	Incomplete.SnapshotContainer = nullptr;
	const bool EditResult4 = Session.Begin(Durin::PropertyEditor::MakePropertyHandle(Incomplete), false, false, &Error);
	EXPECT_FALSE(EditResult4);
	EXPECT_EQ(Error, "The edit target is incomplete.");
	EXPECT_FALSE(Session.IsActive());

	FTestTransactorOwner Transactions;
	const bool EditResult5 = Session.Begin(Durin::PropertyEditor::MakePropertyHandle(MakeTarget(Object, Property.get(), Container)), true, false, &Error);
	ASSERT_TRUE(EditResult5) << Error;
	EXPECT_EQ(Durin::GUndo, nullptr);
	EXPECT_TRUE(Session.Cancel());
	EXPECT_TRUE(Object.Changes.empty());
	EXPECT_FALSE(Transactions.Get()->CanUndo());
}

TEST(FReflectedPropertyEditSessionTests, EndingDragKeepsLastValueAndOwnedPathData)
{
	auto Property = MakeValueProperty();
	FValueContainer Container{3};
	FManagedEditObserver Object;
	Durin::FPropertyEditTarget Target = MakeTarget(Object, Property.get(), Container);
	Target.Path[0].Index = 3;
	Durin::PropertyEditor::FPropertyEditSession Session;
	ASSERT_TRUE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle(Target), false));
	Target.Path[0].Index = 9;

	EXPECT_TRUE(Session.Update(CaptureValue(Property.get(), Container, 11)));
	EXPECT_TRUE(Session.Cancel());
	EXPECT_EQ(Container.Value, 11);
	ASSERT_EQ(Object.Changes.size(), 2u);
	ASSERT_EQ(Object.Changes[0].Indices.size(), 1u);
	EXPECT_EQ(Object.Changes[0].Indices[0], 3u);
	EXPECT_EQ(Object.Changes[1].ChangeType, Durin::EPropertyChangeType::ValueSet);
}

TEST(FReflectedPropertyEditSessionTests, RejectsMutationWithoutChangingOrNotifying)
{
	auto Property = MakeValueProperty();
	FValueContainer Container{5};
	FManagedEditObserver Object;
	Object.PreChange = [](Durin::FPropertyEditProposal&) -> std::expected<void, Durin::FObjectValidationError> {
		return std::unexpected(Durin::FObjectValidationError{.Code = Durin::EObjectValidationError::PropertyRejected, .PropertyReason = Durin::EPropertyEditRejection::Rejected});
	};
	Durin::PropertyEditor::FPropertyEditSession Session;
	std::string Error;
	const bool EditResult6 = Session.Begin(Durin::PropertyEditor::MakePropertyHandle(MakeTarget(Object, Property.get(), Container)), false, false, &Error);
	ASSERT_TRUE(EditResult6) << Error;

	const bool EditResult7 = Session.Update(CaptureValue(Property.get(), Container, 8), &Error);
	EXPECT_FALSE(EditResult7);
	EXPECT_EQ(Container.Value, 5);
	EXPECT_TRUE(Object.Changes.empty());
	EXPECT_TRUE(Session.Commit());
	EXPECT_TRUE(Object.Changes.empty());
}

TEST(FReflectedPropertyEditSessionTests, EndingDragDoesNotValidateAnotherProposal)
{
	auto Property = MakeValueProperty();
	FValueContainer Container{5};
	FManagedEditObserver Object;
	Durin::PropertyEditor::FPropertyEditSession Session;
	std::string Error;
	const bool EditResult8 = Session.Begin(Durin::PropertyEditor::MakePropertyHandle(MakeTarget(Object, Property.get(), Container)), false, false, &Error);
	ASSERT_TRUE(EditResult8) << Error;
	ASSERT_TRUE(Session.Update(CaptureValue(Property.get(), Container, 8)));

	Object.PreChange = [](Durin::FPropertyEditProposal&) -> std::expected<void, Durin::FObjectValidationError> {
		ADD_FAILURE() << "Restoring the original value must bypass proposal validation";
		return std::unexpected(Durin::FObjectValidationError{.Code = Durin::EObjectValidationError::PropertyRejected});
	};
	ASSERT_TRUE(Session.Cancel(&Error)) << Error;
	EXPECT_FALSE(Session.IsActive());
	EXPECT_EQ(Container.Value, 8);
	ASSERT_EQ(Object.Changes.size(), 2u);
	EXPECT_EQ(Object.Changes[0].ChangeType, Durin::EPropertyChangeType::Interactive);
	EXPECT_EQ(Object.Changes[1].ChangeType, Durin::EPropertyChangeType::ValueSet);
}

TEST(FReflectedPropertyEditSessionTests, RestoreFailureClosesTheGestureWithItsDiagnostic)
{
	using namespace Durin;
	FManagedEditObserver Object;
	FValueContainer Container{5};
	FProperty Property({}, "Value", EObjectFlags::NoFlags, EPropertyFlags::Edit, 1,
		offsetof(FValueContainer, Value), sizeof(int32), DurinCodeGen::EPropertyGenFlags::BulkData, nullptr);
	SetTestValueLifecycle<int32>(Property);
	const auto Serialize = [](FArchive& Ar, void* Storage) { Ar << *static_cast<int32*>(Storage); };
	Property.SetBulkDataOperations(Serialize, nullptr);
	const auto Target = MakeTarget(Object, &Property, Container);
	PropertyEditor::FPropertyEditSession Session;
	FTestTransactorOwner Transactions;
	ASSERT_TRUE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle(Target), true, true));
	ASSERT_TRUE(Session.Update(CaptureValue(&Property, Container, 8)));
	const auto FailRead = [](FArchive& Ar, void* Storage) {
		if (Ar.IsLoading()) Ar.SetError("Original value cannot be decoded");
		else Ar << *static_cast<int32*>(Storage);
	};
	Property.SetBulkDataOperations(FailRead, nullptr);
	std::string Error;
	EXPECT_FALSE(Session.Cancel(&Error));
	EXPECT_FALSE(Error.empty());
	EXPECT_FALSE(Session.IsActive());
	EXPECT_EQ(Container.Value, 8);
	EXPECT_EQ(Object.Changes.size(), 1u);
	EXPECT_FALSE(Transactions.Get()->IsActive());
	EXPECT_FALSE(Transactions.Get()->CanUndo());
	Property.SetBulkDataOperations(Serialize, nullptr);
	FPropertyView View;
	std::vector<std::string> Reports;
	const FPropertyViewContext Context{.ReportPropertyError = [&](std::string Message) { Reports.push_back(std::move(Message)); }};
	ASSERT_TRUE(View.SubmitPropertyValueEdit(Context, Target, [](FProperty* Field, void* Data, uint32 Index) {
		*Field->ContainerPtrToValuePtr<int32>(Data, Index) = 9;
	}, true));
	Property.SetBulkDataOperations(FailRead, nullptr);
	FManagedEditObserver NextObject;
	EXPECT_TRUE(View.HandleOwnerContext(Context, NextObject.Get()));
	EXPECT_FALSE(View.IsEditing());
	EXPECT_EQ(Container.Value, 9);
	EXPECT_FALSE(Transactions.Get()->IsActive());
	EXPECT_TRUE(View.HandleOwnerContext(Context, NextObject.Get()));
	EXPECT_TRUE(Reports.empty()); // Finishing an ordinary drag does not deserialize a rollback snapshot.
}

TEST(FReflectedPropertyEditSessionTests, EmitsTerminalEventAfterReturningToOriginalValue)
{
	auto Property = MakeValueProperty();
	FValueContainer Container{5};
	FManagedEditObserver Object;
	Durin::PropertyEditor::FPropertyEditSession Session;
	ASSERT_TRUE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle(MakeTarget(Object, Property.get(), Container)), false));
	ASSERT_TRUE(Session.Update(CaptureValue(Property.get(), Container, 8)));
	ASSERT_TRUE(Session.Update(CaptureValue(Property.get(), Container, 5)));

	EXPECT_TRUE(Session.Commit());
	ASSERT_EQ(Object.Changes.size(), 3u);
	EXPECT_EQ(Object.Changes[0].ChangeType, Durin::EPropertyChangeType::Interactive);
	EXPECT_EQ(Object.Changes[1].ChangeType, Durin::EPropertyChangeType::Interactive);
	EXPECT_EQ(Object.Changes[2].ChangeType, Durin::EPropertyChangeType::ValueSet);
}

TEST(FReflectedPropertyEditSessionTests, NoOpCommitAndSessionDestructionDoNotAbandonPreviewState)
{
	auto Property = MakeValueProperty();
	FValueContainer Container{13};
	FManagedEditObserver Object;
	{
		Durin::PropertyEditor::FPropertyEditSession Session;
		ASSERT_TRUE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle(MakeTarget(Object, Property.get(), Container)), false));
		EXPECT_TRUE(Session.Commit());
		EXPECT_TRUE(Object.Changes.empty());
	}

	{
		Durin::PropertyEditor::FPropertyEditSession Session;
		ASSERT_TRUE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle(MakeTarget(Object, Property.get(), Container)), false));
		EXPECT_TRUE(Session.Update(CaptureValue(Property.get(), Container, 27)));
		EXPECT_EQ(Container.Value, 27);
	}
	EXPECT_EQ(Container.Value, 27);
	ASSERT_EQ(Object.Changes.size(), 2u);
	EXPECT_EQ(Object.Changes[0].ChangeType, Durin::EPropertyChangeType::Interactive);
	EXPECT_EQ(Object.Changes[1].ChangeType, Durin::EPropertyChangeType::ValueSet);
}
