#include "Editor/PropertyViewTestSupport.h"
#include "PropertyEditor/PropertyEditSession.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/PropertyView.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "PropertyEditor/PropertyValueDraft.h"

#include "Collision/CollisionTypes.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/ShapeComponent.h"
#include "Actors/CameraActor.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include "Physics/PhysicsScene.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/MathStructs.h"
#include "DObject/Object.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/PropertyChange.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/StrongObjectPtr.h"
#include "Transactions/Transaction.h"
#include "Transactions/Transactor.h"
#include "Math/Color.h"
#include "Misc/Paths.h"
#include "Widgets/MonaImGuiPropertyTable.h"
#include "ThirdParty/ImGui/imgui_internal.h"
#include "NativeTestSupport.h"
#include "NativeDObjectTestSupport.h"

#include <gtest/gtest.h>

namespace
{
	using FPropertyViewTestTransactorOwner = Durin::Tests::FTestEditorTransactorOwner;

	auto CreatePropertyViewTestContext(ImVec2 DisplaySize = {800, 600})
	{
		std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> Context(ImGui::CreateContext(), ImGui::DestroyContext);
		auto& IO = ImGui::GetIO();
		IO.DisplaySize = DisplaySize;
		IO.DeltaTime = 1.f / 60;
		IO.IniFilename = nullptr;
		IO.Fonts->AddFontDefault();
		IO.Fonts->Build();
		return Context;
	}

	auto AssignInt32(int32 Value)
	{
		return [Value](Durin::FProperty* Field, void* Container, uint32 Index) {
			*Field->ContainerPtrToValuePtr<int32>(Container, Index) = Value;
		};
	}

	auto BeginPropertyViewHostPreview(
		Durin::FPropertyView& View,
		const Durin::FPropertyViewContext& Context,
		DPropertyViewHostTestObject& Object
	) -> bool
	{
		FPropertyViewHostTestReflection& Reflection = GetPropertyViewHostTestReflection();
		if (!View.HandleOwnerContext(Context, &Object)) return false;
		return View.SubmitPropertyValueEdit(Context,
			Durin::FPropertyEditTarget::ForMember(&Object, Reflection.Property), AssignInt32(8), true);
	}
}

TEST(FReflectedPropertyViewTests, HidesConventionalBoolPrefixFromDisplayName)
{
	using Durin::DurinCodeGen::EPropertyGenFlags;

	EXPECT_EQ(Durin::MakePropertyDisplayName("bSimulatePhysics", EPropertyGenFlags::Bool), "Simulate Physics");
	EXPECT_EQ(Durin::MakePropertyDisplayName("bUseHDR", EPropertyGenFlags::Bool), "Use HDR");
	EXPECT_EQ(Durin::MakePropertyDisplayName("border", EPropertyGenFlags::Bool), "border");
	EXPECT_EQ(Durin::MakePropertyDisplayName("b", EPropertyGenFlags::Bool), "b");
	EXPECT_EQ(Durin::MakePropertyDisplayName("GroundHeight", EPropertyGenFlags::Float), "Ground Height");
	EXPECT_EQ(Durin::MakePropertyDisplayName("URLValue", EPropertyGenFlags::String), "URL Value");
	EXPECT_EQ(Durin::MakePropertyDisplayName("bSimulatePhysics", EPropertyGenFlags::String), "b Simulate Physics");
	EXPECT_EQ(Durin::MakePropertyDisplayName("bSimulatePhysics", EPropertyGenFlags::Bool, "Simulate Physics"), "Simulate Physics");
}

TEST(FReflectedPropertyViewTests, NegatedConditionsAndUnknownFlagsKeepPermissionChecks)
{
	using namespace Durin;
	using Kind = DurinCodeGen::EPropertyGenFlags;
	DClass Type(EC_StaticConstructor, FName("FEditConditionTestObject"),
		sizeof(DPropertyViewHostTestObject), alignof(DPropertyViewHostTestObject), EObjectFlags::Transient,
		EClassFlags::Native, EClassCastFlags::DClass, nullptr);
	DPropertyViewHostTestObject Object(&Type, "ConditionOwner");
	auto Offset = [&](const auto& Member) {
		return static_cast<uint32>(reinterpret_cast<const uint8*>(&Member) - reinterpret_cast<const uint8*>(&Object));
	};
	FBoolProperty Flag(FFieldVariant(&Type), "Locked", EObjectFlags::Transient, EPropertyFlags::Edit,
		1, Offset(Object.bLockOnProposal), sizeof(bool), Kind::Bool, nullptr);
	FNumericProperty Value(FFieldVariant(&Type), "Value", EObjectFlags::Transient, EPropertyFlags::Edit,
		1, Offset(Object.Value), sizeof(int32), Kind::Int32, nullptr);
	Value.SetNext(&Flag);
	Type.SetChildProperties(&Value);
	ASSERT_EQ(Object.GetClass(), &Type);
	ASSERT_EQ(Type.FindPropertyByName("Locked"), &Flag);
	ASSERT_EQ(Type.FindPropertyByName("Value"), &Value);
	Value.SetMetaData("EditCondition", "!Locked");
	const auto Target = FPropertyEditTarget::ForMember(&Object, &Value);
	EXPECT_EQ(Target.GetEditState(), EPropertyEditState::Editable);
	Object.bLockOnProposal = true;
	EXPECT_EQ(Target.GetEditState(), EPropertyEditState::ConditionDisabled);
	Object.bLockOnProposal = false;
	Object.bEditable = false;
	EXPECT_EQ(Target.GetEditState(), EPropertyEditState::ReadOnly);
	Object.bEditable = true;
	Value.SetMetaData("EditCondition", "!Missing");
	EXPECT_EQ(Target.GetEditState(), EPropertyEditState::ReadOnly);
}

TEST(FReflectedPropertyViewTests, ExpressionsUseTypedOperandsAndUEGrouping)
{
	using namespace Durin;
	using Kind = DurinCodeGen::EPropertyGenFlags;
	using State = EPropertyEditState;
	struct DConditionOwner : DPropertyViewHostTestObject
	{
		using DPropertyViewHostTestObject::DPropertyViewHostTestObject;
		ECollisionResponse Response = ECollisionResponse::Block;
		ECollisionResponse Peer = ECollisionResponse::Ignore;
		ECollisionChannel Channel = ECollisionChannel::Pawn;
		int64 Count = -4;
		uint64 Serial = 9007199254740993ull;
		double Threshold = 1.25;
	};
	DClass Type(EC_StaticConstructor, FName("FConditionOperands"), sizeof(DConditionOwner), alignof(DConditionOwner),
		EObjectFlags::Transient, EClassFlags::Native, EClassCastFlags::DClass, nullptr);
	DConditionOwner Object(&Type, "Operands");
	auto Offset = [&](const auto& Member) {
		return static_cast<uint32>(reinterpret_cast<const uint8*>(&Member) - reinterpret_cast<const uint8*>(&Object));
	};
	const FFieldVariant Owner(&Type);
	constexpr auto Flags = EPropertyFlags::Edit;
	constexpr auto Transient = EObjectFlags::Transient;
	auto* ResponseType = FindEnumByQualifiedName("Durin::ECollisionResponse");
	auto* ChannelType = FindEnumByQualifiedName("Durin::ECollisionChannel");
	ASSERT_TRUE(ResponseType && ChannelType);
	FEnumProperty Response(Owner, "Response", Transient, Flags, 1, Offset(Object.Response), 1, Kind::Enum, nullptr, ResponseType);
	FEnumProperty Peer(Owner, "Peer", Transient, Flags, 1, Offset(Object.Peer), 1, Kind::Enum, nullptr, ResponseType);
	FEnumProperty Channel(Owner, "Channel", Transient, Flags, 1, Offset(Object.Channel), 1, Kind::Enum, nullptr, ChannelType);
	FNumericProperty Count(Owner, "Count", Transient, Flags, 1, Offset(Object.Count), sizeof(int64), Kind::Int64, nullptr);
	FNumericProperty Serial(Owner, "Serial", Transient, Flags, 1, Offset(Object.Serial), sizeof(uint64), Kind::UInt64, nullptr);
	FNumericProperty Threshold(Owner, "Threshold", Transient, Flags, 1, Offset(Object.Threshold), sizeof(double), Kind::Double, nullptr);
	FBoolProperty Flag(Owner, "Flag", Transient, Flags, 1, Offset(Object.bEditable), sizeof(bool), Kind::Bool, nullptr);
	FNumericProperty Value(Owner, "Value", Transient, Flags, 1, Offset(Object.Value), sizeof(int32), Kind::Int32, nullptr);
	Value.SetNext(&Response);
	Response.SetNext(&Peer);
	Peer.SetNext(&Channel);
	Channel.SetNext(&Count);
	Count.SetNext(&Serial);
	Serial.SetNext(&Threshold);
	Threshold.SetNext(&Flag);
	Type.SetChildProperties(&Value);
	const auto Target = FPropertyEditTarget::ForMember(&Object, &Value);
	auto Check = [&](const std::string& Text, State Expected) {
		Value.SetMetaData("EditCondition", Text);
		EXPECT_EQ(Target.GetEditState(), Expected) << Text;
	};
	Check("Flag && (Response == ECollisionResponse::Block || Count >= 0)", State::Editable);
	Check("Durin::ECollisionResponse::Ignore != Response && Peer != Response", State::Editable);
	Check("Response == Peer", State::ConditionDisabled);
	Object.Peer = Object.Response;
	Check("Response == Peer", State::Editable);
	Check("false && true || true", State::ConditionDisabled);
	Check("(false && true) || true", State::Editable);
	Check("!Flag == FALSE && !(Threshold <= 1.24)", State::Editable);
	Check("Count >= -4 && -4 == Count && Count < Threshold && 1.25e0 <= Threshold", State::Editable);
	Check("Serial > 9007199254740992.0 && Serial != 9007199254740992 && Count < Serial", State::Editable);
	Object.Serial = std::numeric_limits<uint64>::max();
	Check("Serial == 18446744073709551615 && Serial < 18446744073709551616.0", State::Editable);
	Object.Count = std::numeric_limits<int64>::min();
	Check("Count == -9223372036854775808 && -1 > Count", State::Editable);
	Value.SetMetaData("EditConditionHides", "true");
	Check("Response != ECollisionResponse::Block", State::Hidden);
	for (const auto* Text : {"Response == Channel", "Response != ECollisionChannel::Pawn", "Peer == ECollisionResponse::Bad",
		"Response < Peer", "Response == 2", "Flag == 1", "Count && Flag", "!Threshold", "Value == 0",
		"true || Missing", "false && Missing", "Count <", "(Flag", "Flag)", "Flag & true", "Count == 2.0f",
		"Serial > 18446744073709551616", "Count < -9223372036854775809", "Threshold > 1e500", "Count", "  "})
		Check(Text, State::ReadOnly);
	Check(std::string(100, '!') + "Flag", State::ReadOnly);
	Object.Threshold = std::numeric_limits<double>::quiet_NaN();
	Check("Threshold != 0", State::ReadOnly);
}

TEST(FReflectedPropertyViewTests, ArrayIndexEnumFiltersGenericArraysAndFallsBackForUnknownEnums)
{
	using namespace Durin;
	DClass TestClass(EC_StaticConstructor, FName("FEnumIndexedArrayViewTestObject"),
		sizeof(DObject), alignof(DObject), EObjectFlags::Transient,
		EClassFlags::Native, EClassCastFlags::DClass, nullptr);
	FNumericProperty Property(FFieldVariant(&TestClass), FName("Values"), EObjectFlags::Transient,
		EPropertyFlags::Edit, 8, 0, sizeof(float), DurinCodeGen::EPropertyGenFlags::Float, nullptr);
	TestClass.SetChildProperties(&Property);
	DObject Object(FObjectInitializer{.Class = &TestClass, .Name = "Object"});
	const auto CountRows = [&](std::string_view Search = {}) {
		const auto Layout = CreateDetailLayoutBuilder(Search);
		Layout->AddDefaultProperties(&Object);
		return Layout->GetVisibleRowCount();
	};
	Property.SetMetaData(FName("ArrayIndexEnum"), "Durin::ECollisionResponse");
	EXPECT_EQ(CountRows(), 3u);
	EXPECT_EQ(CountRows("Overlap"), 1u);
	EXPECT_EQ(MakePropertyLabel(Property, 1), "Overlap");
	Property.SetMetaData(FName("ArrayIndexEnum"), "Missing::Enum");
	EXPECT_EQ(CountRows(), 8u);
	EXPECT_EQ(CountRows("Values[1]"), 1u);
	EXPECT_EQ(MakePropertyLabel(Property, 1), "Values[1]");
}

TEST(FReflectedPropertyViewTests, CollisionResponsesCollapseAndRenderNamedChannels)
{
	using namespace Durin;
	auto* World = NewObject<DWorld>();
	World->InitWorld();
	auto* Actor = World->SpawnActor<ACameraActor>("Owner");
	ASSERT_NE(Actor, nullptr);
	auto* Component = Cast<DBoxComponent>(Actor->AddInstanceComponent(DBoxComponent::StaticClass(), "Box"));
	ASSERT_NE(Component, nullptr);
	Durin::FProperty* BodyInstance = Component->GetClass()->FindPropertyByName("BodyInstance");
	ASSERT_NE(BodyInstance, nullptr);
	auto* BodyStruct = static_cast<Durin::FStructProperty*>(BodyInstance)->GetStruct();
	auto* Responses = BodyStruct->FindPropertyByName("CollisionResponses");
	ASSERT_NE(Responses, nullptr);
	auto* ResponseStruct = static_cast<Durin::FStructProperty*>(Responses)->GetStruct();
	auto* Table = ResponseStruct->FindPropertyByName("ResponseToChannels");
	ASSERT_NE(Table, nullptr);
	auto* Channels = static_cast<Durin::FStructProperty*>(Table)->GetStruct()->FindPropertyByName("Responses");
	ASSERT_NE(Channels, nullptr);
	EXPECT_EQ(Channels->GetArrayDim(), 32u);
	EXPECT_EQ(Responses->GetMetaData(Durin::FName("DefaultCollapsed")), "true");
	EXPECT_EQ(Channels->GetMetaData(Durin::FName("ArrayIndexEnum")), "Durin::ECollisionChannel");
	const char* Labels[] = {"World Static", "World Dynamic", "Pawn", "Visibility", "Camera"};
	for (uint32 Index = 0; Index < 5; ++Index)
		EXPECT_EQ(Durin::MakePropertyLabel(*Channels, Index), Labels[Index]);
	const auto* ResponseEnum = static_cast<Durin::FEnumProperty*>(Channels)->GetEnum();
	ASSERT_NE(ResponseEnum, nullptr);
	EXPECT_EQ(ResponseEnum->GetValues().size(), 3u);

	auto ImContext = CreatePropertyViewTestContext();
	auto DrawFrame = [&](bool bExpandResponses) {
		ImGui::NewFrame();
		ImGui::SetNextWindowSize({600.0f, 400.0f}, ImGuiCond_Always);
		ImGui::Begin("Struct Property View Test");
		const bool bTableOpen = Durin::MonaImGui::PropertyEdit::BeginTable("StructPropertyRows");
		if (bTableOpen)
		{
			if (bExpandResponses)
			{
				ImGui::PushID(BodyInstance);
				ImGui::PushID(0);
				ImGui::PushID("##Struct");
				ImGui::PushID(Responses);
				ImGui::PushID(0);
				ImGui::GetStateStorage()->SetInt(ImGui::GetID("##Struct"), 1);
				for (int Index = 0; Index < 5; ++Index) ImGui::PopID();
			}
			Durin::FPropertyView PropertyView;
			EXPECT_FALSE(PropertyView.EditProperty({}, Component, BodyInstance));
			EXPECT_EQ(ImGui::TableGetRowIndex(), bExpandResponses ? 10 : 4);
			Durin::MonaImGui::PropertyEdit::EndTable();
		}
		ImGui::End();
		ImGui::Render();
		EXPECT_TRUE(bTableOpen);
	};
	DrawFrame(false);
	DrawFrame(true);
	ImContext.reset();

	ASSERT_TRUE(Component->SetCollisionProfileName(CollisionProfile::Trigger));
	const auto Handle = Component->GetPhysicsActorHandle();
	ASSERT_TRUE(Handle.IsValid());
	auto CheckCameraOverlap = [&](bool Expected) {
		std::vector<FOverlapResult> Overlaps;
		World->OverlapMultiByChannel(Overlaps, FCollisionShape::MakeSphere(1.0), {}, ECollisionChannel::Camera);
		EXPECT_EQ(std::ranges::any_of(Overlaps, [&](const auto& Hit) { return Hit.Component == Component; }), Expected);
		EXPECT_EQ(Component->GetPhysicsActorHandle(), Handle);
		EXPECT_EQ(World->GetPhysicsScene().GetBodyCount(), 1u);
	};
	CheckCameraOverlap(true);
	FPropertyViewTestTransactorOwner Transactions;
	FPropertyView View;
	ASSERT_TRUE(View.HandleOwnerContext({}, Component));
	const auto Camera = FPropertyEditTarget::ForMember(Component, BodyInstance)
		.ForStructMember(Responses, 0).ForStructMember(Table, 0)
		.ForStructMember(Channels, static_cast<uint32>(ECollisionChannel::Camera));
	// This path outgrows inline notification storage and ends in a static array.
	int Notifications = 0;
	const auto Listener = OnObjectPropertyChanged().AddLambda([&](DObject& Owner, const FPropertyChangedEvent& Event) {
		if (&Owner != Component || Event.LeafProperty != Channels) return;
		++Notifications;
		ASSERT_EQ(Event.Path.size(), Camera.Path.size());
		for (size_t I = 0; I < Camera.Path.size(); ++I)
		{
			EXPECT_EQ(Event.Path[I].Property, Camera.Path[I].Property);
			EXPECT_EQ(Event.Path[I].Selector, Camera.Path[I].Selector);
			EXPECT_EQ(Event.Path[I].Index, Camera.Path[I].Index);
		}
	});
	const bool bEdited = View.SubmitPropertyValueEdit({}, Camera, [](FProperty* Leaf, void* Container, uint32 Index) {
		*Leaf->ContainerPtrToValuePtr<ECollisionResponse>(Container, Index) = ECollisionResponse::Ignore;
	}, false);
	OnObjectPropertyChanged().Remove(Listener);
	ASSERT_TRUE(bEdited);
	EXPECT_EQ(Notifications, 1);
	EXPECT_TRUE(Component->GetCollisionProfileName().IsNone());
	EXPECT_EQ(Component->GetCollisionResponseToChannel(ECollisionChannel::Camera), ECollisionResponse::Ignore);
	EXPECT_EQ(Component->GetCollisionResponseToChannel(ECollisionChannel::Pawn), ECollisionResponse::Overlap);
	CheckCameraOverlap(false);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Component->GetCollisionProfileName(), CollisionProfile::Trigger);
	EXPECT_EQ(Component->GetCollisionResponseToChannel(ECollisionChannel::Camera), ECollisionResponse::Overlap);
	CheckCameraOverlap(true);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Component->GetCollisionResponseToChannel(ECollisionChannel::Camera), ECollisionResponse::Ignore);
	CheckCameraOverlap(false);

	using namespace PropertyEditor;
	const auto Layout = CreateDetailLayoutBuilder("Camera");
	Layout->AddDefaultProperties(Component);
	const auto Rows = BuildVisiblePropertyRows(*Layout);
	std::shared_ptr<FCollectionPropertyEdit> Count;
	std::shared_ptr<FEnumPropertyEdit> Slot;
	for (const auto& Row : Rows)
	{
		if (Row.GetHandle()->GetProperty() != Channels) continue;
		if (auto* Collection = std::get_if<std::shared_ptr<FCollectionPropertyEdit>>(&Row.Binding)) Count = *Collection;
		if (auto* Choice = std::get_if<std::shared_ptr<FEnumPropertyEdit>>(&Row.Binding))
		{
			EXPECT_FALSE(Slot);
			EXPECT_EQ(Row.Label, "Camera");
			Slot = *Choice;
		}
	}
	ASSERT_TRUE(Count);
	EXPECT_EQ(Count->Read(), (Durin::PropertyEditor::FCollectionSize{5, 5}));
	EXPECT_FALSE(Count->IsEditable());
	std::string Error;
	EXPECT_FALSE(Count->Submit(FCollectionPropertyEdit::EAction::Add, Error));
	ASSERT_TRUE(Slot);
	EXPECT_EQ(Slot->GetHandle()->GetIndexInArray(), static_cast<uint32>(ECollisionChannel::Camera));
	const auto Before = Transactions->GetQueueLength();
	ASSERT_TRUE(Slot->Submit({ResponseEnum, static_cast<uint64>(ECollisionResponse::Ignore)}, Error)) << Error;
	EXPECT_EQ(Transactions->GetQueueLength(), Before);
	ASSERT_TRUE(Slot->Submit({ResponseEnum, static_cast<uint64>(ECollisionResponse::Overlap)}, Error)) << Error;
	ASSERT_EQ(Transactions->GetQueueLength(), Before + 1);
	EXPECT_EQ(Component->GetCollisionResponseToChannel(ECollisionChannel::Camera), ECollisionResponse::Overlap);
	EXPECT_EQ(Component->GetCollisionResponseToChannel(ECollisionChannel::Pawn), ECollisionResponse::Overlap);
	CheckCameraOverlap(true);
	ASSERT_TRUE(Transactions->Undo());
	CheckCameraOverlap(false);
	ASSERT_TRUE(Transactions->Redo());
	CheckCameraOverlap(true);
	Transactions->Reset();
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

namespace
{
	struct FNumericGroup
	{
		Durin::FVector3f Direction{0.f};
	};

	auto NumericGroupType() -> Durin::DStruct*
	{
		using namespace Durin;
		using Number = FPropertyMetadataNumber;
		static DStruct* Type = nullptr;
		if (Type) return Type;
		Type = new DStruct(EC_StaticConstructor, "FNumericGroup", "FNumericGroup", sizeof(FNumericGroup),
			alignof(FNumericGroup), EObjectFlags::Intrinsic);
		Type->Register(DStruct::StaticClass, "/Cpp/Tests", "FNumericGroup");
		static constexpr FPropertyMetadataParams Axis{.Units = EPropertyUnit::Meters, .Step = Number::FromFloat(.25f),
			.Precision = 4, .ClampMin = Number::FromFloat(-2), .UIMax = Number::FromFloat(1)};
		static const auto Direction = DurinCodeGen::WithTypedMetadata(DurinCodeGen::FStructPropertyParams{
			"Direction", EPropertyFlags::Edit, 1, offsetof(FNumericGroup, Direction), &Z_Construct_DStruct_FVector3f}, &Axis);
		static const DurinCodeGen::FPropertyParamsBase* Fields[] = {&Direction};
		static const DurinCodeGen::FStructParams Params{[] { return Type; }, "FNumericGroup", "FNumericGroup",
			sizeof(FNumericGroup), alignof(FNumericGroup), Fields, std::size(Fields), &GetDStructOps<FNumericGroup>()};
		return DurinCodeGen::ConstructDStruct(Params);
	}

	class DNumericMetadataObject final : public DPropertyViewHostTestObject
	{
	public:
		using DPropertyViewHostTestObject::DPropertyViewHostTestObject;
		FNumericGroup Group;
		uint64 Serial = std::numeric_limits<uint64>::max() - 3;
		int64 Balance = 0;
		uint8 Level = 0;
		int16 Offset = 0;

		static void __DefaultConstructor(const Durin::FObjectInitializer& Init)
		{
			new (Init.GetObj()) DNumericMetadataObject(Init);
		}

		static auto StaticClass() -> Durin::DClass*
		{
			using namespace Durin;
			static auto* Type = [] {
				using Kind = DurinCodeGen::EPropertyGenFlags;
				using Number = FPropertyMetadataNumber;
				constexpr uint64 Max = std::numeric_limits<uint64>::max();
				auto* Class = new DClass(EC_StaticConstructor, FName("DNumericMetadataObject"), sizeof(DNumericMetadataObject),
					alignof(DNumericMetadataObject), EObjectFlags::Transient, EClassFlags::Native, EClassCastFlags::DClass,
					InternalConstructor<DNumericMetadataObject>);
				Class->SetSuperStructBase(DPropertyViewHostTestObject::StaticClass());
				Class->SetTypeNames("DNumericMetadataObject", "", "");
				DNumericMetadataObject Probe(Class, "Probe");
				auto OffsetOf = [&](const auto& Member) {
					return static_cast<uint32>(reinterpret_cast<const uint8*>(&Member) - reinterpret_cast<const uint8*>(&Probe));
				};
				auto* Group = new FStructProperty(FFieldVariant(Class), "Group", EObjectFlags::Transient,
					EPropertyFlags::Edit, 1, OffsetOf(Probe.Group), NumericGroupType());
				SetPropertyViewValueLifecycle<FNumericGroup>(*Group);
				Class->SetChildProperties(Group);
				FProperty* Previous = Group;
				auto Add = [&]<typename T>(FName Name, const T& Member, Kind Storage, FPropertyMetadataParams Meta = {}) {
					auto* Field = new FNumericProperty(FFieldVariant(Class), Name, EObjectFlags::Transient, EPropertyFlags::Edit,
						1, OffsetOf(Member), sizeof(T), Storage, nullptr);
					SetPropertyViewValueLifecycle<T>(*Field);
					Field->SetTypedMetadata(&Meta);
					Previous->SetNext(Field);
					Previous = Field;
					return Field;
				};
				Add("Serial", Probe.Serial, Kind::UInt64, {.Step = Number::FromUnsigned(2),
					.ClampMax = Number::FromUnsigned(Max), .UIMax = Number::FromUnsigned(Max - 1)});
				Add("Balance", Probe.Balance, Kind::Int64);
				Add("Level", Probe.Level, Kind::UInt8)->SetMetaData("NoSpinbox", "true");
				Add("Offset", Probe.Offset, Kind::Int16);
				Class->Register(DClass::StaticClass, "", "DNumericMetadataObject");
				DObjectForceRegistration(Class);
				return Class;
			}();
			return Type;
		}
	};

	class DLayoutTestObject final : public DPropertyViewHostTestObject
	{
	public:
		using DPropertyViewHostTestObject::DPropertyViewHostTestObject;
		int32 Values[7]{1, 2, 3, 4, 5, 6, 7};
		int64 Choice = -7;
		using FChoiceMap = std::unordered_map<int64, int32>;
		FChoiceMap Choices;
		FSoftObjectViewValue Soft;
		FWeakObjectViewValue Weak;

		static void __DefaultConstructor(const Durin::FObjectInitializer& Init)
		{
			new (Init.GetObj()) DLayoutTestObject(Init);
		}

		static auto StaticClass() -> Durin::DClass*
		{
			using namespace Durin;
			static auto* Type = [] {
				auto* Class = new DClass(EC_StaticConstructor, FName("DLayoutTestObject"), sizeof(DLayoutTestObject),
					alignof(DLayoutTestObject), EObjectFlags::Transient, EClassFlags::Native, EClassCastFlags::DClass,
					InternalConstructor<DLayoutTestObject>);
				Class->SetSuperStructBase(DPropertyViewHostTestObject::StaticClass());
				Class->SetTypeNames("DLayoutTestObject", "", "");
				DLayoutTestObject Probe(Class, "Probe");
				FProperty* Previous = nullptr;
				auto Add = [&](int Index, FName Name, const char* Group, EPropertyFlags Flags, int Count = 1) {
					const auto Offset = reinterpret_cast<const uint8*>(&Probe.Values[Index]) - reinterpret_cast<const uint8*>(&Probe);
					auto* Field = new FNumericProperty(FFieldVariant(Class), Name, EObjectFlags::Transient,
						Flags, Count, static_cast<uint16>(Offset), sizeof(int32), DurinCodeGen::EPropertyGenFlags::Int32, nullptr);
					SetPropertyViewValueLifecycle<int32>(*Field);
					const FPropertyMetadataParams Meta{.DisplayName = Group ? "Same" : "", .Category = Group ? Group : ""};
					Field->SetTypedMetadata(&Meta);
					if (Previous) Previous->SetNext(Field);
					else Class->SetChildProperties(Field);
					Previous = Field;
				};
				Add(0, "First", "A|Shared", EPropertyFlags::Edit);
				Add(1, "Second", "B|Shared", EPropertyFlags::Edit | EPropertyFlags::ReadOnly);
				Add(2, "Third", "A|Shared", EPropertyFlags::Edit);
				Add(3, "Fallback", nullptr, EPropertyFlags::Edit);
				Add(4, "Hidden", "Empty", EPropertyFlags::Edit | EPropertyFlags::Transient);
				Add(5, "Array", "Empty", EPropertyFlags::Edit, 2);
				const FName EnumName("ELayoutTestChoice");
				auto* Enum = new DEnum(EC_StaticConstructor, EnumName, EnumName, EnumName, "", true,
					DurinCodeGen::EEnumUnderlyingType::Int64, sizeof(int64),
					{{"Low", uint64(-7), "Same"}, {"High", (1ull << 54) + 1, "Same"}}, EObjectFlags::Transient);
				const auto Offset = reinterpret_cast<const uint8*>(&Probe.Choice) - reinterpret_cast<const uint8*>(&Probe);
				auto* ChoiceField = new FEnumProperty(FFieldVariant(Class), "Choice", EObjectFlags::Transient,
					EPropertyFlags::Edit, 1, static_cast<uint32>(Offset), sizeof(int64),
					DurinCodeGen::EPropertyGenFlags::Enum, nullptr, Enum);
				SetPropertyViewValueLifecycle<int64>(*ChoiceField);
				auto* Soft = new FSoftObjectProperty(FFieldVariant(Class), "Soft", EObjectFlags::Transient,
					EPropertyFlags::Edit, 1, static_cast<uint32>(reinterpret_cast<const uint8*>(&Probe.Soft)
						- reinterpret_cast<const uint8*>(&Probe)), sizeof(FSoftObjectViewValue), DObject::StaticClass(),
					&GetMutableSoftObjectViewValue, &GetConstSoftObjectViewValue);
				SetPropertyViewValueLifecycle<FSoftObjectViewValue>(*Soft);
				auto* Weak = new FWeakObjectProperty(FFieldVariant(Class), "Weak", EObjectFlags::Transient,
					EPropertyFlags::Edit | EPropertyFlags::Transient, 1, static_cast<uint32>(reinterpret_cast<const uint8*>(&Probe.Weak)
						- reinterpret_cast<const uint8*>(&Probe)), sizeof(FWeakObjectViewValue), DObject::StaticClass(),
					&GetMutableWeakObjectViewValue, &GetConstWeakObjectViewValue);
				SetPropertyViewValueLifecycle<FWeakObjectViewValue>(*Weak);
				Previous->SetNext(Soft);
				Soft->SetNext(Weak);
				Weak->SetNext(ChoiceField);
				const auto MapOffset = reinterpret_cast<const uint8*>(&Probe.Choices) - reinterpret_cast<const uint8*>(&Probe);
				auto* Map = new FMapProperty(FFieldVariant(Class), "Choices", EObjectFlags::Transient,
					EPropertyFlags::Edit, 1, static_cast<uint32>(MapOffset), sizeof(FChoiceMap),
					DurinCodeGen::EPropertyGenFlags::Map, nullptr, ResolveMapOps<FChoiceMap>());
				auto* Key = new FEnumProperty(FFieldVariant(Map), "Key", EObjectFlags::Transient,
					EPropertyFlags::None, 1, 0, sizeof(int64), DurinCodeGen::EPropertyGenFlags::Enum, nullptr, Enum);
				auto* Value = new FNumericProperty(FFieldVariant(Map), "Value", EObjectFlags::Transient,
					EPropertyFlags::None, 1, 0, sizeof(int32), DurinCodeGen::EPropertyGenFlags::Int32, nullptr);
				SetPropertyViewValueLifecycle<int64>(*Key);
				SetPropertyViewValueLifecycle<int32>(*Value);
				SetPropertyViewValueLifecycle<FChoiceMap>(*Map);
				Map->SetKeyProp(Key);
				Map->SetValueProp(Value);
				ChoiceField->SetNext(Map);
				Class->Register(DClass::StaticClass, "", "DLayoutTestObject");
				DObjectForceRegistration(Class);
				return Class;
			}();
			return Type;
		}
	};
}

TEST(FReflectedPropertyViewTests, NumericMetadataRetainsExactWidthsAndVectorAxisSettings)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FPropertyViewTestTransactorOwner History;
	TStrongObjectPtr<DNumericMetadataObject> Object(NewObject<DNumericMetadataObject>());
	const auto Rows = BuildRetainedPropertyRows(*Object.Get());
	auto Find = [&](FName Member, FName Leaf) -> std::shared_ptr<FNumericPropertyEdit> {
		for (const auto& Row : Rows)
			if (Row.GetMemberProperty()->NamePrivate == Member && Row.GetHandle()->GetProperty()->NamePrivate == Leaf)
				return std::get<std::shared_ptr<FNumericPropertyEdit>>(Row.Binding);
		return {};
	};
	auto Serial = Find("Serial", "Serial");
	ASSERT_TRUE(Serial);
	constexpr uint64 Max = std::numeric_limits<uint64>::max();
	const auto Params = Serial->GetParameters();
	EXPECT_EQ(Params.Maximum, Max);
	EXPECT_EQ(Params.SliderMaximum, Max - 1);
	EXPECT_EQ(Params.Step, 2);
	EXPECT_EQ(Serial->Read(), Max - 3);
	std::string Error;
	ASSERT_TRUE(Serial->Begin(Error));
	EXPECT_FALSE(Serial->Preview(-1, Error));
	EXPECT_FALSE(Serial->Preview(std::ldexp(1., 64), Error));
	ASSERT_TRUE(Serial->PreviewSlider(Max, Error)) << Error;
	EXPECT_EQ(Object->Serial, Max - 1);
	ASSERT_TRUE(Serial->Preview(Max, Error));
	ASSERT_TRUE(Serial->Finish(true, Error));
	EXPECT_EQ(Serial->Read(), Max);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Serial->Read(), Max - 3);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Serial->Read(), Max);
	auto Balance = Find("Balance", "Balance");
	ASSERT_TRUE(Balance && Balance->Begin(Error));
	EXPECT_FALSE(Balance->Preview(Max, Error));
	ASSERT_TRUE(Balance->Preview(std::numeric_limits<int64>::lowest(), Error));
	EXPECT_EQ(Object->Balance, std::numeric_limits<int64>::lowest());
	ASSERT_TRUE(Balance->Finish(false, Error));
	EXPECT_EQ(Object->Balance, 0);
	auto Level = Find("Level", "Level");
	ASSERT_TRUE(Level && Level->Begin(Error));
	EXPECT_FALSE(Level->GetParameters().AllowSpin);
	EXPECT_FALSE(Level->PreviewSlider(1, Error));
	EXPECT_FALSE(Level->Preview(256, Error));
	ASSERT_TRUE(Level->Preview(255, Error));
	ASSERT_TRUE(Level->Finish(true, Error));
	EXPECT_EQ(Object->Level, 255);
	auto Offset = Find("Offset", "Offset");
	ASSERT_TRUE(Offset && Offset->Begin(Error));
	EXPECT_FALSE(Offset->Preview(-32769, Error));
	ASSERT_TRUE(Offset->Preview(-32768, Error));
	ASSERT_TRUE(Offset->Finish(true, Error));
	EXPECT_EQ(Object->Offset, -32768);
	auto Axis = Find("Group", "x");
	ASSERT_TRUE(Axis);
	const auto Settings = Axis->GetParameters();
	EXPECT_EQ(Settings.Precision, 4);
	EXPECT_EQ(Settings.Step, .25);
	EXPECT_EQ(Settings.Units, "m");
	EXPECT_EQ(Settings.SliderMinimum, -2);
	EXPECT_EQ(Settings.SliderMaximum, 1);
	EXPECT_FALSE(Settings.Maximum);
	EXPECT_EQ(Axis->GetHandle()->SetValue(-3.f), FPropertyAccess::Fail);
	EXPECT_EQ(Object->Group.Direction.x, 0.f);
	ASSERT_TRUE(Axis->Begin(Error));
	ASSERT_TRUE(Axis->PreviewSlider(3, Error));
	EXPECT_EQ(Object->Group.Direction.x, 1.f);
	ASSERT_TRUE(Axis->Preview(3, Error));
	EXPECT_EQ(Object->Group.Direction.x, 3.f);
	ASSERT_TRUE(Axis->Finish(false, Error));
	EXPECT_EQ(Object->Group.Direction.x, 0.f);
}

TEST(FReflectedPropertyViewTests, NumericLayoutGroupsInheritedAndInterleavedFieldsByIdentity)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DLayoutTestObject> Object(NewObject<DLayoutTestObject>());
	const auto Rows = BuildRetainedPropertyRows(*Object.Get());
	const auto Again = BuildRetainedPropertyRows(*Object.Get());
	ASSERT_EQ(Rows.size(), 21u);
	ASSERT_EQ(Again.size(), Rows.size());
	// Fixed arrays have a count and typed slots. Empty dynamic collections keep their add actions.
	std::vector<const FProperty*> Collections;
	for (const auto& Row : Rows)
		if (std::holds_alternative<std::shared_ptr<FCollectionPropertyEdit>>(Row.Binding))
			Collections.push_back(Row.GetMemberProperty());
	const auto& Reflection = GetPropertyViewHostTestReflection();
	EXPECT_EQ(Collections, (std::vector<const FProperty*>{Reflection.SoftProperty, Reflection.ArrayProperty,
		Reflection.MapProperty, Reflection.WeakProperty, Object->GetClass()->FindPropertyByName("Choices"),
		Object->GetClass()->FindPropertyByName("Array")}));
	std::vector<FRetainedPropertyRow> Numbers;
	for (size_t I = 0; I < Rows.size(); ++I)
	{
		EXPECT_EQ(Rows[I].GetMemberProperty(), Again[I].GetMemberProperty());
		if (std::holds_alternative<std::shared_ptr<FNumericPropertyEdit>>(Rows[I].Binding)) Numbers.push_back(Rows[I]);
	}
	constexpr std::array Groups{"Numbers", "General", "A|Shared", "A|Shared", "B|Shared", "Empty|Same", "Empty|Same"};
	constexpr std::array Values{5, 4, 1, 3, 2, 6, 7};
	ASSERT_EQ(Numbers.size(), Values.size());
	for (size_t I = 0; I < Values.size(); ++I)
	{
		EXPECT_EQ(Numbers[I].GroupPath(), Groups[I]);
		EXPECT_EQ(std::get<std::shared_ptr<FNumericPropertyEdit>>(Numbers[I].Binding)->Read(), Values[I]);
	}
	EXPECT_EQ(Rows.front().GetMemberProperty(), GetPropertyViewHostTestReflection().Property);
	EXPECT_EQ(Numbers[2].Label, Numbers[4].Label);
	EXPECT_EQ(Numbers[1].Label, "Fallback");
	EXPECT_FALSE(std::get<std::shared_ptr<FNumericPropertyEdit>>(Numbers[4].Binding)->IsEditable());
	const auto Replaced = BuildRetainedPropertyRows(*Object.Get(), {{"Custom", "Override", Numbers[4].Binding}});
	ASSERT_EQ(Replaced.size(), Rows.size());
	EXPECT_EQ(Replaced.front().Label, "Override");
	EXPECT_TRUE(std::ranges::none_of(Replaced, [](const auto& Row) { return Row.GroupPath() == "B|Shared"; }));
}

TEST(FReflectedPropertyViewTests, CommonLayoutsRespectSuppressedSlotsAndKeepFixedIndices)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FPropertyViewTestTransactorOwner History;
	TStrongObjectPtr<DLayoutTestObject> A(NewObject<DLayoutTestObject>());
	TStrongObjectPtr<DLayoutTestObject> B(NewObject<DLayoutTestObject>());
	DObject* Objects[]{A.Get(), B.Get()};
	auto Handle = MakePropertyHandle(Objects, "Array");
	ASSERT_TRUE(Handle && Handle->AsFixedArray());
	auto Slot = Handle->AsFixedArray()->GetElement(1);
	ASSERT_TRUE(Slot);
	EXPECT_EQ(Slot->GetNumPerObjectValues(), 2u);
	EXPECT_EQ(Slot->GetIndexInArray(), 1u);
	ASSERT_EQ(Slot->SetValue(42), FPropertyAccess::Success);
	EXPECT_EQ(A->Values[6], 42);
	EXPECT_EQ(B->Values[6], 42);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(A->Values[6], 7);
	EXPECT_EQ(B->Values[6], 7);
	const auto First = CreateDetailLayoutBuilder();
	const auto Second = CreateDetailLayoutBuilder();
	First->ApplyRegisteredCustomizations(A.Get());
	Second->ApplyRegisteredCustomizations(B.Get());
	Second->HideProperty(MakePropertyHandle(*B.Get(), "Array", 0));
	First->AddDefaultProperties(A.Get(), false);
	Second->AddDefaultProperties(B.Get(), false);
	const IDetailLayoutBuilder* Layouts[]{First.get(), Second.get()};
	size_t Found = 0;
	for (const auto& Entry : BuildCommonDetailRows(Layouts))
	{
		const auto* Row = std::get_if<FRetainedPropertyRow>(&Entry);
		ASSERT_TRUE(Row);
		if (Row->GetMemberProperty() != Handle->GetMemberProperty() || !Row->GetHandle()->GetIndexInArray()) continue;
		EXPECT_EQ(Row->GetHandle()->GetIndexInArray(), 1u);
		EXPECT_EQ(Row->GetHandle()->GetNumPerObjectValues(), 2u);
		++Found;
	}
	EXPECT_EQ(Found, 1u);
}

TEST(FReflectedPropertyViewTests, FixedSlotsShareScalarGesturesResetAndIndexedHistory)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FPropertyViewTestTransactorOwner History;
	TStrongObjectPtr<DLayoutTestObject> Object(NewObject<DLayoutTestObject>());
	const std::array Classes{DLayoutTestObject::StaticClass()};
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	ASSERT_NE(Object->GetClass()->GetDefaultObject(), nullptr);
	auto Root = MakePropertyHandle(*Object.Get(), "Array");
	auto Fixed = Root->AsFixedArray();
	ASSERT_TRUE(Fixed);
	EXPECT_FALSE(Root->AsArray());
	EXPECT_FALSE(Root->IsEditable());
	EXPECT_FALSE(Root->GetIndexInArray());
	EXPECT_EQ(Root->SetValue(123), FPropertyAccess::Fail);
	EXPECT_FALSE(FNumericPropertyEdit::BindScalar(Root));
	EXPECT_EQ(Fixed->GetNumElements(), 2u);
	EXPECT_FALSE(Fixed->GetElement(2));
	const auto Second = Fixed->GetElement(1);
	ASSERT_TRUE(Second);
	EXPECT_EQ(Second->GetIndexInArray(), 1u);
	EXPECT_FALSE(Second->AsFixedArray());
	auto Edit = FNumericPropertyEdit::BindScalar(Second);
	ASSERT_TRUE(Edit);
	std::string Error;
	ASSERT_TRUE(Edit->Begin(Error)) << Error;
	ASSERT_TRUE(Edit->Preview(72, Error)) << Error;
	EXPECT_EQ(Object->Values[6], 72);
	ASSERT_TRUE(Edit->Finish(false, Error)) << Error;
	EXPECT_EQ(Edit->Read(), 7.);
	EXPECT_EQ(History->GetQueueLength(), 0u);
	ASSERT_EQ(Second->SetValue(19), FPropertyAccess::Success);
	EXPECT_EQ(Object->Values[5], 6);
	ASSERT_TRUE(Second->CanResetToDefault());
	ASSERT_TRUE(Second->ResetToDefault().value_or(false));
	EXPECT_EQ(Edit->Read(), 7.);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Edit->Read(), 19.);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Edit->Read(), 7.);
	Object->SetEditable(false);
	EXPECT_FALSE(Edit->IsEditable());
	EXPECT_EQ(Second->SetValue(42), FPropertyAccess::Fail);
	EXPECT_EQ(Edit->Read(), 7.);
}

TEST(FReflectedPropertyViewTests, NodeCachesPermissionUntilInvalidationButWritesValidateLive)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> Object(NewObject<DPropertyViewHostTestObject>());
	auto Handle = MakePropertyHandle(*Object.Get(), "Value");
	const auto Before = Object->EditChecks;
	for (int I = 0; I < 5; ++I) EXPECT_EQ(Handle->GetEditState(), EPropertyEditState::Editable);
	EXPECT_EQ(Object->EditChecks, Before + 1);
	Object->SetEditable(false);
	EXPECT_EQ(Handle->GetEditState(), EPropertyEditState::ReadOnly);
	EXPECT_EQ(Handle->GetEditState(), EPropertyEditState::ReadOnly);
	EXPECT_EQ(Object->EditChecks, Before + 2);

	// Simulate a reflected change and an independent policy change during submission.
	Object->bEditable = true;
	NotifyObjectPropertyChanged(*Object.Get(), {});
	EXPECT_EQ(Handle->GetEditState(), EPropertyEditState::Editable);
	EXPECT_EQ(Object->EditChecks, Before + 3);
	Object->bEditable = false;
	EXPECT_FALSE(Handle->IsEditable());
	EXPECT_EQ(Handle->SetValue(7), FPropertyAccess::Fail);
	EXPECT_EQ(Object->Value, 5);
	InvalidatePropertyEditState();
	EXPECT_EQ(Handle->GetEditState(), EPropertyEditState::ReadOnly);
}

TEST(FReflectedPropertyViewTests, RetainedReferencesPreserveAuthoredPathsAndWeakLifetime)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FPropertyViewTestTransactorOwner History;
	TStrongObjectPtr<DLayoutTestObject> Object(NewObject<DLayoutTestObject>());
	const auto Rows = BuildRetainedPropertyRows(*Object.Get());
	auto Find = [&](FName Name) -> std::shared_ptr<FObjectPropertyEdit> {
		const auto Field = Object->GetClass()->FindPropertyByName(Name);
		const auto It = std::ranges::find(Rows, Field, &FRetainedPropertyRow::GetMemberProperty);
		if (It == Rows.end()) return {};
		return std::get<std::shared_ptr<FObjectPropertyEdit>>(It->Binding);
	};
	const auto Soft = Find("Soft");
	const auto Weak = Find("Weak");
	ASSERT_TRUE(Soft && Weak);
	const auto Layout = CreateDetailLayoutBuilder("Weak");
	Layout->AddDefaultProperties(Object.Get(), false);
	const auto Filtered = BuildVisiblePropertyRows(*Layout);
	ASSERT_EQ(Filtered.size(), 4u);
	EXPECT_EQ(std::ranges::count(Filtered, Weak->GetMemberProperty(), &FRetainedPropertyRow::GetMemberProperty), 1);
	EXPECT_EQ(std::ranges::count(Filtered, GetPropertyViewHostTestReflection().WeakProperty,
		&FRetainedPropertyRow::GetMemberProperty), 3);
	const auto Path = MakeSoftObjectPropertyViewPath("NotLoaded");
	std::string Error;
	ASSERT_TRUE(Soft->Submit(Path, Error)) << Error;
	EXPECT_EQ(Object->Soft.ToSoftObjectPath(), Path);
	EXPECT_FALSE(Object->Soft.Get());
	EXPECT_FALSE(Soft->Read()->bCanLoad);
	EXPECT_TRUE(Soft->Read()->bCanClear);
	EXPECT_FALSE(Soft->Load(Error));
	EXPECT_FALSE(Soft->Submit(FWeakObjectPtr{}, Error));
	ASSERT_TRUE(Soft->Submit(FSoftObjectPath{}, Error)) << Error;
	EXPECT_FALSE(Soft->Read()->bCanClear);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(std::get<FSoftObjectPath>(Soft->Read()->Value), Path);
	ASSERT_TRUE(History->Redo());
	EXPECT_FALSE(Object->Soft.ToSoftObjectPath().IsValid());

	auto* Target = NewObject<DLayoutTestObject>();
	const FWeakObjectPtr Link(Target);
	ASSERT_TRUE(Weak->Submit(Link, Error)) << Error;
	EXPECT_EQ(Object->Weak.Get(), Target);
	ASSERT_TRUE(Weak->Submit(FWeakObjectPtr{}, Error)) << Error;
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Object->Weak.Get(), Target);
	ASSERT_TRUE(History->Redo());
	EXPECT_FALSE(Weak->Read()->bCanClear);
	Object->Weak = Target;
	FRetainedPropertyRefresh Refresh;
	std::string Label;
	Refresh.Add(*Object.Get(), Weak, Weak->Read(), [&](const FReferenceDisplay& State) { Label = State.Label; });
	MarkObjectHierarchyAsGarbage(Target);
	ASSERT_TRUE(Refresh.Refresh(Object.Get()));
	EXPECT_EQ(Label, "Expired");
	EXPECT_FALSE(Weak->Submit(Link, Error));
	ASSERT_TRUE(Weak->Submit(FWeakObjectPtr{}, Error)) << Error;
	EXPECT_FALSE(Weak->Read()->bCanClear);
}

TEST(FReflectedPropertyViewTests, MultiMapEnumAdditionSkipsKeysUsedOnlyBySecondaryOwners)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FPropertyViewTestTransactorOwner History;
	TStrongObjectPtr<DLayoutTestObject> A(NewObject<DLayoutTestObject>());
	TStrongObjectPtr<DLayoutTestObject> B(NewObject<DLayoutTestObject>());
	B->Choices[-7] = {};
	DObject* Objects[]{A.Get(), B.Get()};
	auto Map = MakePropertyHandle(Objects, "Choices")->AsMap();
	ASSERT_TRUE(Map);
	EXPECT_EQ(Map->GetNumElements(), 0u);
	ASSERT_TRUE(Map->AddItem().value_or(false));
	EXPECT_EQ(Map->GetNumElements(), 1u);
	EXPECT_TRUE(A->Choices.contains((1ll << 54) + 1));
	EXPECT_TRUE(B->Choices.contains((1ll << 54) + 1));
	EXPECT_FALSE(Map->AddItem());
	ASSERT_TRUE(History->Undo());
	EXPECT_TRUE(A->Choices.empty());
	EXPECT_EQ(B->Choices.size(), 1u);
}

TEST(FReflectedPropertyViewTests, EnumMapAddsUnusedDeclaredKeysAndRejectsExhaustion)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FPropertyViewTestTransactorOwner History;
	TStrongObjectPtr<DLayoutTestObject> Object(NewObject<DLayoutTestObject>());
	auto Map = MakePropertyHandle(*Object.Get(), "Choices")->AsMap();
	ASSERT_TRUE(Map);
	ASSERT_TRUE(Map->AddItem().value_or(false));
	EXPECT_TRUE(Object->Choices.contains(-7));
	ASSERT_TRUE(Map->AddItem().value_or(false));
	EXPECT_TRUE(Object->Choices.contains((1ll << 54) + 1));
	EXPECT_FALSE(Map->AddItem());
	EXPECT_EQ(History->GetQueueLength(), 2u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Object->Choices.size(), 1u);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Object->Choices.size(), 2u);
}

TEST(FReflectedPropertyViewTests, EnumChoicesPreserveSignedAndSparseIdentityAcrossHistory)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FPropertyViewTestTransactorOwner History;
	TStrongObjectPtr<DLayoutTestObject> Object(NewObject<DLayoutTestObject>());
	const auto Rows = BuildRetainedPropertyRows(*Object.Get());
	const auto Choice = std::ranges::find(Rows, Object->GetClass()->FindPropertyByName("Choice"), &FRetainedPropertyRow::GetMemberProperty);
	ASSERT_NE(Choice, Rows.end());
	const auto& Binding = std::get<std::shared_ptr<FEnumPropertyEdit>>(Choice->Binding);
	const auto& Options = Binding->GetOptions();
	ASSERT_EQ(Options.size(), 2u);
	EXPECT_EQ(Options[0].Label, Options[1].Label);
	EXPECT_EQ(Binding->Read(), Options[0].Value);
	std::string Error;
	ASSERT_TRUE(Binding->Submit(Options[1].Value, Error)) << Error;
	EXPECT_EQ(Object->Choice, (1ll << 54) + 1);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Object->Choice, -7);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Binding->Read(), Options[1].Value);
	Object->Choice = -97;
	const auto Unknown = Binding->Read();
	ASSERT_TRUE(Unknown);
	EXPECT_FALSE(Binding->IndexOf(*Unknown));
	EXPECT_EQ(Binding->Display(*Unknown), "Unknown (-97)");
	EXPECT_FALSE(Binding->Submit(*Unknown, Error));
	EXPECT_EQ(Object->Choice, -97);
	EXPECT_EQ(History->GetQueueLength(), 1u);
}

TEST(FReflectedPropertyViewTests, RetainedScalarSeparatesSliderLimitsFromValidationAndRechecksAccess)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> Object(NewObject<DPropertyViewHostTestObject>());
	FPropertyViewTestTransactorOwner History;
	auto Handle = MakePropertyHandle(*Object.Get(), "Value");
	auto Binding = FNumericPropertyEdit::BindScalar(Handle);
	ASSERT_TRUE(Binding);
	const auto Row = Binding->GetParameters();
	EXPECT_EQ(Row.Minimum, 0);
	EXPECT_EQ(Row.Maximum, 10);
	std::string Error;
	ASSERT_TRUE(Binding->Begin(Error));
	ASSERT_TRUE(Binding->PreviewSlider(10, Error));
	EXPECT_EQ(Object->Value, 8);
	ASSERT_TRUE(Binding->PreviewSlider(0, Error));
	EXPECT_EQ(Object->Value, 2);
	ASSERT_TRUE(Binding->Preview(9, Error));
	EXPECT_EQ(Object->Value, 9);
	ASSERT_TRUE(Binding->Finish(false, Error));
	EXPECT_EQ(Object->Value, 5);
	const auto Rows = BuildRetainedPropertyRows(*Object.Get());
	ASSERT_EQ(Rows.size(), 10u);
	EXPECT_EQ(Rows[0].Label, "Bounded Value");
	EXPECT_EQ(Rows[0].GroupPath(), "Numbers");
	EXPECT_EQ(Rows[0].ToolTip, "A value with property-edit bounds.");
	ASSERT_TRUE(Binding->Begin(Error));
	ASSERT_TRUE(Binding->Preview(6, Error));
	Object->SetEditable(false);
	EXPECT_FALSE(Binding->Preview(7, Error));
	Error.clear();
	EXPECT_FALSE(Binding->Finish(true, Error));
	EXPECT_FALSE(Error.empty());
	EXPECT_FALSE(Binding->IsActive());
	EXPECT_EQ(Object->Value, 6);
	ASSERT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Object->Value, 5);
	const auto Locked = BuildRetainedPropertyRows(*Object.Get());
	ASSERT_EQ(Locked.size(), Rows.size());
	EXPECT_FALSE(std::get<std::shared_ptr<FNumericPropertyEdit>>(Locked.front().Binding)->IsEditable());
	EXPECT_EQ(Binding->Read(), 5);
	EXPECT_FALSE(Binding->Begin(Error));
	FRetainedPropertyRefresh Refresh;
	int Published = 0;
	Refresh.Add(*Object.Get(), Binding, 5, [&](FNumericValue) { ++Published; });
	EXPECT_TRUE(Refresh.Refresh(Object.Get()));
	Object->Value = 7;
	EXPECT_TRUE(Refresh.Refresh(Object.Get()));
	EXPECT_EQ(Published, 1);
	Object->SetEditable(true);
	EXPECT_FALSE(Refresh.Refresh(Object.Get()));
	EXPECT_TRUE(Binding->IsEditable());
	EXPECT_EQ(Binding->Read(), 7);
}

TEST(FReflectedPropertyViewTests, OwnerAndReadOnlyTransitionsKeepPublishedDragWithoutHistory)
{
	using namespace Durin;
	GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> First(NewObject<DPropertyViewHostTestObject>());
	TStrongObjectPtr<DPropertyViewHostTestObject> Second(NewObject<DPropertyViewHostTestObject>());
	FPropertyViewTestTransactorOwner History;
	for (const bool bReadOnly : {false, true})
	{
		SCOPED_TRACE(bReadOnly);
		auto* Edited = bReadOnly ? Second.Get() : First.Get();
		FPropertyView View;
		FPropertyViewContext Context{
			.bShouldTransact = false,
			.ReportPropertyError = [](std::string Error) { ADD_FAILURE() << Error; },
		};
		ASSERT_TRUE(BeginPropertyViewHostPreview(View, Context, *Edited));
		EXPECT_TRUE(View.IsEditingObject(Edited));
		EXPECT_EQ(Edited->Value, 8);
		Context.bReadOnly = bReadOnly;
		ASSERT_TRUE(View.HandleOwnerContext(Context, Second.Get()));
		EXPECT_FALSE(View.IsEditing());
		EXPECT_EQ(Edited->Value, 8);
		EXPECT_EQ(Edited->ChangeTypes, (std::vector{EPropertyChangeType::Interactive, EPropertyChangeType::ValueSet}));
		EXPECT_FALSE(History->IsActive());
		EXPECT_FALSE(History->CanUndo());
	}
}
TEST(FReflectedPropertyViewTests, SynchronousCommandJoinsBatchButQueuedWidgetCannot)
{
	using namespace Durin;
	TStrongObjectPtr<DPropertyViewHostTestObject> Object(NewObject<DPropertyViewHostTestObject>());
	FPropertyViewTestTransactorOwner History;
	const auto Target = FPropertyEditTarget::ForMember(Object.Get(), GetPropertyViewHostTestReflection().Property);
	FPropertyView View;
	ASSERT_TRUE(View.UpdatePropertyValueEdit({}, Target, {.Id = 1}, AssignInt32(6)));
	{
		FScopedTransaction Batch("Grouped edits");
		EXPECT_FALSE(View.EndInteractionFrame({}));
		EXPECT_EQ(Object->Value, 5);
		ASSERT_TRUE(View.SubmitPropertyValueEdit({}, Target, AssignInt32(7), false));
		ASSERT_TRUE(View.SubmitPropertyValueEdit({}, Target, AssignInt32(8), true));
		ASSERT_TRUE(View.EndInteractionFrame({}));
		EXPECT_TRUE(View.IsEditingTarget(Target));
		ASSERT_TRUE(View.FinishActiveEdit(nullptr, PropertyEditor::EEditEndReason::Commit));
		EXPECT_TRUE(Batch.IsRecording());
	}
	EXPECT_EQ(Object->Value, 8);
	ASSERT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Object->Value, 5);
}

TEST(FReflectedPropertyViewTests, IndependentViewsCannotBorrowAnotherDrag)
{
	using namespace Durin;
	using EEnd = MonaImGui::PropertyEdit::EPropertyInteractionEnd;
	auto& Reflection = GetPropertyViewHostTestReflection();
	for (const bool bIncomingFirst : {false, true})
	{
		SCOPED_TRACE(bIncomingFirst);
		TStrongObjectPtr<DPropertyViewHostTestObject> A(NewObject<DPropertyViewHostTestObject>());
		TStrongObjectPtr<DPropertyViewHostTestObject> B(NewObject<DPropertyViewHostTestObject>());
		FPropertyViewTestTransactorOwner History;
		FPropertyView Outgoing, Incoming;
		std::vector<std::string> Reports;
		const FPropertyViewContext Context{.ReportPropertyError = [&](std::string Error) { Reports.push_back(std::move(Error)); }};
		const auto First = FPropertyEditTarget::ForMember(A.Get(), Reflection.Property);
		const auto Next = FPropertyEditTarget::ForMember(B.Get(), Reflection.Property);
		ASSERT_TRUE(Outgoing.UpdatePropertyValueEdit(Context, First, {.Id = 1}, AssignInt32(7)));
		ASSERT_TRUE(Outgoing.EndInteractionFrame(Context));
		ASSERT_TRUE(History->IsActive());
		if (bIncomingFirst)
		{
			ASSERT_TRUE(Incoming.UpdatePropertyValueEdit(Context, Next, {.Id = 2}, AssignInt32(9)));
			EXPECT_FALSE(Incoming.EndInteractionFrame(Context));
			EXPECT_FALSE(Incoming.IsEditing());
			EXPECT_TRUE(History->IsActive());
			EXPECT_EQ(B->Value, 5);
			EXPECT_TRUE(B->ChangeTypes.empty());
			EXPECT_EQ(Reports.size(), 1u);
			Reports.clear();
		}
		ASSERT_TRUE(Outgoing.UpdatePropertyValueEdit(Context, First, {.Id = 1, .End = EEnd::Commit}, AssignInt32(8)));
		ASSERT_TRUE(Outgoing.EndInteractionFrame(Context));
		EXPECT_FALSE(History->IsActive());
		ASSERT_TRUE(Incoming.UpdatePropertyValueEdit(Context, Next, {.Id = 2}, AssignInt32(9)));
		ASSERT_TRUE(Incoming.EndInteractionFrame(Context));
		ASSERT_TRUE(Incoming.UpdatePropertyValueEdit(Context, Next, {.Id = 2, .End = EEnd::Commit}, AssignInt32(10)));
		ASSERT_TRUE(Incoming.EndInteractionFrame(Context));
		EXPECT_FALSE(History->IsActive());
		EXPECT_EQ(A->Value, 8);
		EXPECT_EQ(B->Value, 10);
		EXPECT_EQ(A->ChangeTypes, (std::vector{EPropertyChangeType::Interactive, EPropertyChangeType::Interactive, EPropertyChangeType::ValueSet}));
		EXPECT_EQ(B->ChangeTypes, A->ChangeTypes);
		EXPECT_TRUE(Reports.empty());
		EXPECT_EQ(History->GetQueueLength(), 2u);
		ASSERT_TRUE(History->Undo());
		EXPECT_EQ(B->Value, 5);
		EXPECT_EQ(A->Value, 8);
		ASSERT_TRUE(History->Undo());
		EXPECT_EQ(A->Value, 5);
		EXPECT_FALSE(History->CanUndo());
	}
}

TEST(FReflectedPropertyViewTests, CommandCannotJoinAnotherViewsDrag)
{
	using namespace Durin;
	auto& Reflection = GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> A(NewObject<DPropertyViewHostTestObject>());
	TStrongObjectPtr<DPropertyViewHostTestObject> B(NewObject<DPropertyViewHostTestObject>());
	FPropertyViewTestTransactorOwner History;
	FPropertyView Drag, Other;
	std::vector<std::string> Reports;
	const FPropertyViewContext Context{.ReportPropertyError = [&](std::string Error) { Reports.push_back(std::move(Error)); }};
	ASSERT_TRUE(BeginPropertyViewHostPreview(Drag, Context, *A));
	const auto Target = FPropertyEditTarget::ForMember(B.Get(), Reflection.Property);
	EXPECT_FALSE(Other.SubmitPropertyValueEdit(Context, Target, AssignInt32(9), false));
	EXPECT_TRUE(History->IsActive());
	EXPECT_TRUE(Drag.IsEditing());
	EXPECT_EQ(B->Value, 5);
	EXPECT_TRUE(B->ChangeTypes.empty());
	ASSERT_TRUE(Drag.SubmitPropertyValueEdit(Context, Target, AssignInt32(9), false));
	EXPECT_EQ(Reports.size(), 1u);
	EXPECT_EQ(B->Value, 9);
	EXPECT_EQ(B->ChangeTypes, (std::vector{EPropertyChangeType::ValueSet}));
	EXPECT_EQ(A->ChangeTypes, (std::vector{EPropertyChangeType::Interactive, EPropertyChangeType::ValueSet}));
	EXPECT_FALSE(History->IsActive());
	EXPECT_EQ(History->GetQueueLength(), 2u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(B->Value, 5);
	EXPECT_EQ(A->Value, 8);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(A->Value, 5);
}

TEST(FReflectedPropertyViewTests, ReadOnlyCommitEndsRecordingAndAllowsImmediateHandoff)
{
	using namespace Durin;
	auto& Reflection = GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> First(NewObject<DPropertyViewHostTestObject>());
	TStrongObjectPtr<DPropertyViewHostTestObject> Next(NewObject<DPropertyViewHostTestObject>());
	FPropertyViewTestTransactorOwner Transactions;
	FPropertyView View;
	std::vector<std::string> Reports;
	const FPropertyViewContext Context{.ReportPropertyError = [&](std::string Message) { Reports.push_back(std::move(Message)); }};
	ASSERT_TRUE(BeginPropertyViewHostPreview(View, Context, *First));
	First->SetEditable(false);
	ASSERT_TRUE(View.SubmitPropertyValueEdit(Context, FPropertyEditTarget::ForMember(Next.Get(), Reflection.Property),
		[](FProperty* Field, void* Data, uint32 Index) { *Field->ContainerPtrToValuePtr<int32>(Data, Index) = 9; }, false));
	EXPECT_EQ(Reports, (std::vector<std::string>{"The property is no longer editable."}));
	EXPECT_EQ(First->Value, 8);
	EXPECT_EQ(Next->Value, 9);
	EXPECT_FALSE(View.IsEditing());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Next->Value, 5);
	EXPECT_EQ(First->Value, 8);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(First->Value, 5);
}

TEST(FReflectedPropertyViewTests, ReleaseEscapeAndDisappearanceCommitOneDrag)
{
	using namespace Durin;
	using namespace MonaImGui::PropertyEdit;
	auto& Reflection = GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> Object(NewObject<DPropertyViewHostTestObject>());
	FPropertyViewTestTransactorOwner Transactions;
	FPropertyView View;
	int Errors = 0;
	const FPropertyViewContext Context{.ReportPropertyError = [&](std::string) { ++Errors; }};
	const auto Target = FPropertyEditTarget::ForMember(Object.Get(), Reflection.Property);
	bool bLastSucceeded = false;
	auto ImContext = CreatePropertyViewTestContext({600, 400});
	auto& IO = ImGui::GetIO();
	IO.ConfigInputTrickleEventQueue = false;
	const auto Frame = [&](int Value, bool bActive = true, bool bVisible = true) {
		ImGui::NewFrame();
		ImGui::Begin("Continuous interaction");
		if (bVisible)
		{
			const auto Interaction = FPropertyInteractionState::FromWidget(ImGui::GetID("Value"), {bActive, !bActive}, false, Value >= 0);
			std::function<void(FProperty*, void*, uint32)> Assign;
			if (Value >= 0) Assign = AssignInt32(Value);
			bLastSucceeded = View.UpdatePropertyValueEdit(Context, Target, Interaction, Assign);
		}
		EXPECT_TRUE(View.EndInteractionFrame(Context));
		ImGui::End(); ImGui::Render();
	};
	Frame(-1);
	EXPECT_TRUE(bLastSucceeded);
	EXPECT_FALSE(View.IsEditing());
	EXPECT_FALSE(Transactions->IsActive());
	Frame(-1, false);
	EXPECT_TRUE(Object->ChangeTypes.empty());
	EXPECT_FALSE(Transactions->IsActive());
	EXPECT_FALSE(Transactions->CanUndo());
	Frame(7); Frame(8);
	EXPECT_TRUE(bLastSucceeded);
	EXPECT_TRUE(View.IsEditing());
	Frame(8, false);
	EXPECT_FALSE(Transactions->IsActive());
	EXPECT_EQ(Object->ChangeTypes, (std::vector{EPropertyChangeType::Interactive, EPropertyChangeType::Interactive, EPropertyChangeType::ValueSet}));
	EXPECT_FALSE(View.IsEditing());
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(Object->Value, 5);
	EXPECT_FALSE(Transactions.Get()->CanUndo());
	Transactions.Get()->Reset();
	Frame(8);
	IO.AddKeyEvent(ImGuiKey_Escape, true);
	Frame(9, false);
	EXPECT_FALSE(Transactions->IsActive());
	EXPECT_EQ(Object->Value, 8);
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(Object->Value, 5);
	EXPECT_FALSE(View.IsEditing());
	EXPECT_FALSE(Transactions.Get()->CanUndo());
	IO.AddKeyEvent(ImGuiKey_Escape, false);
	Frame(8);
	Frame(-1, false, false);
	EXPECT_FALSE(Transactions->IsActive());
	EXPECT_EQ(Object->Value, 8);
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(Object->Value, 5);
	EXPECT_FALSE(View.IsEditing());
	EXPECT_EQ(Errors, 0);
}

TEST(FReflectedPropertyViewTests, SwitchCommitsOutgoingControlBeforeIncomingCancellation)
{
	using namespace Durin;
	auto& Reflection = GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> Object(NewObject<DPropertyViewHostTestObject>());
	FPropertyViewTestTransactorOwner Transactions;
	FPropertyView View;
	const FPropertyViewContext Context{};
	const auto Target = FPropertyEditTarget::ForMember(Object.Get(), Reflection.Property);
	ASSERT_TRUE(View.UpdatePropertyValueEdit(Context, Target, {.Id = 1}, AssignInt32(7)));
	EXPECT_EQ(Object->Value, 5);
	ASSERT_TRUE(View.EndInteractionFrame(Context));
	EXPECT_EQ(Object->Value, 7);
	ASSERT_TRUE(View.UpdatePropertyValueEdit(Context, Target, {.Id = 2}, AssignInt32(9)));
	ASSERT_TRUE(View.EndInteractionFrame(Context));
	ASSERT_TRUE(View.FinishActiveEdit(&Context, Durin::PropertyEditor::EEditEndReason::Cancel));
	EXPECT_EQ(Object->Value, 9);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Object->Value, 7);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Object->Value, 5);
	EXPECT_FALSE(Transactions->CanUndo());
}

TEST(FReflectedPropertyViewTests, PreFinalizeListenerCanCommitNestedPropertyEdit)
{
	using namespace Durin;
	auto& Reflection = GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> Object(NewObject<DPropertyViewHostTestObject>());
	FPropertyViewTestTransactorOwner Transactions;
	ASSERT_EQ(Transactions->Begin("test", "Outer"), 0);
	const auto Listener = Transactions->OnTransactionStateChanged().AddLambda([&](const FTransactionContext&, ETransactionStateEventType State) {
		if (State != ETransactionStateEventType::PreTransactionFinalized) return;
		PropertyEditor::FPropertyEditSession Edit;
		ASSERT_TRUE(Edit.Begin(Durin::PropertyEditor::MakePropertyHandle(FPropertyEditTarget::ForMember(Object.Get(), Reflection.Property)), true));
		ASSERT_TRUE(Edit.Update(7));
		ASSERT_TRUE(Edit.Commit());
	});
	EXPECT_EQ(Transactions->End(), 1);
	Transactions->OnTransactionStateChanged().Remove(Listener);
	EXPECT_EQ(Object->Value, 7);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Object->Value, 5);
	EXPECT_FALSE(Transactions->CanUndo());
}

TEST(FReflectedPropertyViewTests, FinishingPropertyEditFromTransactionCanceledIsIllegal)
{
	using namespace Durin;
	const auto FinishDuringCancel = [](bool bCommit, bool bChanged) {
		auto& Reflection = GetPropertyViewHostTestReflection();
		TStrongObjectPtr<DPropertyViewHostTestObject> Object(NewObject<DPropertyViewHostTestObject>());
		FPropertyViewTestTransactorOwner Transactions;
		PropertyEditor::FPropertyEditSession Edit;
		ASSERT_TRUE(Edit.Begin(Durin::PropertyEditor::MakePropertyHandle(FPropertyEditTarget::ForMember(Object.Get(), Reflection.Property)), true));
		ASSERT_TRUE(Edit.Update(bChanged ? 7 : Object->Value));
		ASSERT_TRUE(Transactions->IsActive());
		Transactions->OnTransactionStateChanged().AddLambda([&](const FTransactionContext&, ETransactionStateEventType State) {
			if (State != ETransactionStateEventType::TransactionCanceled) return;
			if (bCommit) Edit.Commit();
			else if (bChanged) Edit.Cancel();
			else Edit.Commit();
		});
		Transactions->Cancel();
	};
	EXPECT_DEATH(FinishDuringCancel(true, true), "cannot finish a property gesture during a protected transaction operation");
	EXPECT_DEATH(FinishDuringCancel(false, true), "cannot finish a property gesture during a protected transaction operation");
	EXPECT_DEATH(FinishDuringCancel(false, false), "cannot finish a property gesture during a protected transaction operation");
}

TEST(FReflectedPropertyViewTests, WeakObjectInspectionDistinguishesNullLiveAndExpired)
{
	Durin::FWeakObjectProperty Property(
		Durin::FFieldVariant(), Durin::FName("Weak"), Durin::EObjectFlags::Transient,
		Durin::EPropertyFlags::Edit | Durin::EPropertyFlags::Transient, 1, 0,
		sizeof(FWeakObjectViewValue), Durin::DObject::StaticClass(),
		&GetMutableWeakObjectViewValue, &GetConstWeakObjectViewValue);
	FWeakObjectViewValue Value;
	auto State = Durin::InspectWeakObject(&Property, &Value);
	EXPECT_EQ(State.State, Durin::EWeakObjectViewState::Null);

	Durin::DObject* Target = Durin::NewObject<Durin::DObject>();
	Value = Target;
	State = Durin::InspectWeakObject(&Property, &Value);
	EXPECT_EQ(State.State, Durin::EWeakObjectViewState::Live);
	EXPECT_EQ(State.Object, Target);
	EXPECT_EQ(Durin::GetWeakObjectStateLabel(State.State), "Live");

	Durin::MarkAsGarbage(Target);
	State = Durin::InspectWeakObject(&Property, &Value);
	EXPECT_EQ(State.State, Durin::EWeakObjectViewState::Expired);
	EXPECT_EQ(State.Object, nullptr);
}

TEST(FReflectedPropertyViewTests, SoftObjectPathEditsUndoRedoFixedArrayArrayAndMapValues)
{
	FPropertyViewHostTestReflection& Reflection = GetPropertyViewHostTestReflection();
	auto* ManagedObject = Durin::NewObject<DPropertyViewHostTestObject>();
	Durin::TStrongObjectPtr<Durin::DObject> ObjectRoot(ManagedObject);
	auto& Object = *ManagedObject;
	const Durin::FSoftObjectPath First = MakeSoftObjectPropertyViewPath("First");
	const Durin::FSoftObjectPath Second = MakeSoftObjectPropertyViewPath("Second");
	const Durin::FSoftObjectPath Third = MakeSoftObjectPropertyViewPath("Third");
	const Durin::FSoftObjectPath Fourth = MakeSoftObjectPropertyViewPath("Fourth");
	Object.SoftValues[1] = First;
	Object.SoftArray.emplace_back(First);
	Object.SoftMap.emplace("Alpha", FSoftObjectViewValue(First));

	FPropertyViewTestTransactorOwner Transactions;
	Durin::FPropertyView View;
	const Durin::FPropertyViewContext Context{
		};
	auto AssignPath = [](Durin::FSoftObjectPath Path) {
		return [Path = std::move(Path)](
			Durin::FProperty* Property, void* Container, uint32 ArrayIndex) {
			auto* Reference = static_cast<Durin::FSoftObjectProperty*>(Property)
				->GetSoftObjectPtr(Container, ArrayIndex);
			ASSERT_NE(Reference, nullptr);
			*Reference = Path;
		};
	};

	ASSERT_TRUE(View.SubmitPropertyValueEdit(
		Context,
		Durin::FPropertyEditTarget::ForMember(&Object, Reflection.SoftProperty, 1),
		AssignPath(Second), false));
	EXPECT_EQ(Object.SoftValues[1].ToSoftObjectPath(), Second);
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(Object.SoftValues[1].ToSoftObjectPath(), First);
	ASSERT_TRUE(Transactions.Get()->Redo());
	EXPECT_EQ(Object.SoftValues[1].ToSoftObjectPath(), Second);
	Transactions.Get()->Reset();

	const Durin::FPropertyEditTarget ArrayTarget =
		Durin::FPropertyEditTarget::ForMember(&Object, Reflection.ArrayProperty)
			.ForArrayElement(Reflection.ArrayInner, 0);
	ASSERT_TRUE(View.SubmitPropertyValueEdit(Context, ArrayTarget, AssignPath(Third), false));
	EXPECT_EQ(Object.SoftArray[0].ToSoftObjectPath(), Third);
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(Object.SoftArray[0].ToSoftObjectPath(), First);
	ASSERT_TRUE(Transactions.Get()->Redo());
	EXPECT_EQ(Object.SoftArray[0].ToSoftObjectPath(), Third);
	Transactions.Get()->Reset();

	const std::string Alpha = "Alpha";
	Durin::FPropertyValueSnapshot KeySnapshot;
	ASSERT_TRUE(Durin::CapturePropertyValue(Reflection.MapKey, &Alpha, 0, KeySnapshot));
	const Durin::FPropertyEditTarget MapTarget =
		Durin::FPropertyEditTarget::ForMember(&Object, Reflection.MapProperty)
			.ForMapEntry(Reflection.MapValue, KeySnapshot, KeySnapshot.GetBytes());
	ASSERT_TRUE(View.SubmitPropertyValueEdit(Context, MapTarget, AssignPath(Fourth), false));
	EXPECT_EQ(Object.SoftMap.at("Alpha").ToSoftObjectPath(), Fourth);
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(Object.SoftMap.at("Alpha").ToSoftObjectPath(), First);
	ASSERT_TRUE(Transactions.Get()->Redo());
	EXPECT_EQ(Object.SoftMap.at("Alpha").ToSoftObjectPath(), Fourth);
}

TEST(FReflectedPropertyViewTests, ArrayAddEditAndRemoveReplayThroughOwnerHistory)
{
	using namespace Durin;
	auto& Reflection = GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> Owner(NewObject<DPropertyViewHostTestObject>());
	const auto First = MakeSoftObjectPropertyViewPath("First");
	const auto Added = MakeSoftObjectPropertyViewPath("Added");
	Owner->SoftArray.emplace_back(First);
	FPropertyViewTestTransactorOwner Transactions;
	FPropertyView View;
	const FPropertyViewContext Context{};
	auto Member = FPropertyEditTarget::ForMember(Owner.Get(), Reflection.ArrayProperty);
	auto Resize = [&](size_t Count, EPropertyChangeType::Type ChangeType) {
		auto Target = Member;
		Target.ChangeType = ChangeType;
		return View.SubmitPropertyValueEdit(Context, Target, [Count](FProperty* Property, void* Container, uint32 ArrayIndex) {
			ASSERT_TRUE(static_cast<FArrayProperty*>(Property)->Resize(Container, Count, ArrayIndex));
		}, false);
	};
	auto ExpectArray = [&](std::vector<FSoftObjectPath> Expected) {
		ASSERT_EQ(Owner->SoftArray.size(), Expected.size());
		for (size_t Index = 0; Index < Expected.size(); ++Index)
			EXPECT_EQ(Owner->SoftArray[Index].ToSoftObjectPath(), Expected[Index]);
	};

	ASSERT_TRUE(Resize(2, EPropertyChangeType::ArrayAdd));
	ExpectArray({First, {}});
	ASSERT_TRUE(View.SubmitPropertyValueEdit(Context, Member.ForArrayElement(Reflection.ArrayInner, 1),
		[&](FProperty* Property, void* Container, uint32 ArrayIndex) {
			*static_cast<FSoftObjectProperty*>(Property)->GetSoftObjectPtr(Container, ArrayIndex) = Added;
		}, false));
	ExpectArray({First, Added});
	ASSERT_TRUE(Resize(1, EPropertyChangeType::ArrayRemove));
	ExpectArray({First});
	ASSERT_EQ(Transactions->GetQueueLength(), 3u);
	for (int Index = 0; Index < 3; ++Index)
		EXPECT_TRUE(Transactions->GetTransaction(Index)->ContainsObject(Owner.Get()));

	for (int Cycle = 0; Cycle < 2; ++Cycle)
	{
		ASSERT_TRUE(Transactions->Undo());
		ExpectArray({First, Added});
		ASSERT_TRUE(Transactions->Undo());
		ExpectArray({First, {}});
		ASSERT_TRUE(Transactions->Undo());
		ExpectArray({First});
		ASSERT_TRUE(Transactions->Redo());
		ExpectArray({First, {}});
		ASSERT_TRUE(Transactions->Redo());
		ExpectArray({First, Added});
		ASSERT_TRUE(Transactions->Redo());
		ExpectArray({First});
	}
}

TEST(FReflectedPropertyViewTests, MapKeyInteractionRetainsIdentityAndCommitsHiddenOrEscapedEdits)
{
	using namespace Durin;
	auto& Reflection = GetPropertyViewHostTestReflection();
	enum class ECase { Enter, Escape, Hidden, Duplicate, Erased, ErasedByHook, Reordered, LateDuplicate, Disappeared };
	for (auto Case : {ECase::Enter, ECase::Escape, ECase::Hidden, ECase::Duplicate,
		ECase::Erased, ECase::ErasedByHook, ECase::Reordered, ECase::LateDuplicate, ECase::Disappeared})
	{
		TStrongObjectPtr<DPropertyViewHostTestObject> Object(NewObject<DPropertyViewHostTestObject>());
		SCOPED_TRACE(static_cast<int>(Case));
		const auto Original = MakeSoftObjectPropertyViewPath("Original");
		const auto Sibling = MakeSoftObjectPropertyViewPath("Sibling");
		Object->SoftMap["Alpha"] = Original;
		if (Case == ECase::Duplicate) Object->SoftMap["Reserved"] = Sibling;
		std::vector<std::string> Errors;
		FPropertyViewTestTransactorOwner Transactions;
		FPropertyView View;
		const FPropertyViewContext Context{.ReportPropertyError = [&](std::string Error) {
			Errors.push_back(std::move(Error));
		}};
		auto ImContext = CreatePropertyViewTestContext({900, 600});
		auto& IO = ImGui::GetIO();
		IO.ConfigInputTrickleEventQueue = false;
		IO.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
		bool bSettled = false;
		bool bChanged = false;
		const auto Frame = [&](bool bVisible = true, const std::function<void()>& BeforeSettlement = {}) {
			ImGui::NewFrame();
			ImGui::SetNextWindowSize({800, 500});
			ImGui::Begin("Map interaction");
			if (bVisible && MonaImGui::PropertyEdit::BeginTable("MapRows"))
			{
				ImGui::SetNextItemOpen(true, ImGuiCond_Always);
				View.EditProperty(Context, Object.Get(), Reflection.MapProperty);
				MonaImGui::PropertyEdit::EndTable();
			}
			if (BeforeSettlement) BeforeSettlement();
			bChanged = false;
			bSettled = View.EndInteractionFrame(Context, &bChanged);
			ImGui::End(); ImGui::Render();
		};
		const auto FocusKey = [&] {
			Frame();
			auto* Window = ImGui::FindWindowByName("Map interaction");
			ImGui::FocusWindow(Window);
			ImGui::NavInitWindow(Window, true);
			Frame();
			for (int Attempt = 0; Attempt < 24 && (GImGui->ActiveId == 0 || !ImGui::GetInputTextState(GImGui->ActiveId)
				|| std::string_view(GImGui->InputTextState.GetText()) != "Alpha"); ++Attempt)
			{
				IO.AddKeyEvent(ImGuiKey_Tab, true); Frame();
				IO.AddKeyEvent(ImGuiKey_Tab, false); Frame();
			}
			ASSERT_NE(GImGui->ActiveId, 0u);
			ASSERT_NE(ImGui::GetInputTextState(GImGui->ActiveId), nullptr);
			EXPECT_STREQ(GImGui->InputTextState.TextA.Data, "Alpha");
		};
		const auto TypeKey = [&](const char* Name, const std::function<void()>& BeforeSettlement = {}) {
			IO.AddKeyEvent(IO.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl, true); IO.AddKeyEvent(ImGuiKey_A, true); Frame();
			IO.AddKeyEvent(ImGuiKey_A, false); IO.AddKeyEvent(IO.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl, false);
			IO.AddInputCharactersUTF8(Name);
			Frame(true, BeforeSettlement);
		};
		Frame(); Frame(); FocusKey();
		TypeKey("Beta", [&] {
			ASSERT_TRUE(Object->SoftMap.contains("Alpha"));
			EXPECT_FALSE(Object->SoftMap.contains("Beta"));
			if (Case == ECase::Erased) Object->SoftMap.erase("Alpha");
			Object->bEraseKeyOnProposal = Case == ECase::ErasedByHook;
			if (Case == ECase::Erased || Case == ECase::Reordered)
			{
				Object->SoftMap["Other"] = Sibling;
				Object->SoftMap.rehash(128);
			}
			if (Case == ECase::LateDuplicate) Object->SoftMap["Beta"] = Sibling;
		});
		if (Case == ECase::Erased || Case == ECase::ErasedByHook || Case == ECase::LateDuplicate)
		{
			EXPECT_FALSE(bChanged);
			EXPECT_EQ(bSettled, Case == ECase::LateDuplicate);
			ASSERT_EQ(Errors.size(), 1u);
			if (Case == ECase::ErasedByHook)
			{
				EXPECT_EQ(Errors.front(), "The property container changed during the edit.");
				EXPECT_TRUE(Object->SoftMap.empty());
			}
			else if (Case == ECase::Erased)
			{
				EXPECT_NE(Errors.front().find("map key is unavailable"), std::string::npos);
				EXPECT_EQ(Object->SoftMap.size(), 1u);
				EXPECT_EQ(Object->SoftMap.at("Other").ToSoftObjectPath(), Sibling);
			}
			else
			{
				EXPECT_EQ(Errors.front(), "Map keys must be unique.");
				EXPECT_EQ(Object->SoftMap.at("Alpha").ToSoftObjectPath(), Original);
				EXPECT_EQ(Object->SoftMap.at("Beta").ToSoftObjectPath(), Sibling);
			}
			Frame(false);
			EXPECT_FALSE(View.IsEditing());
			EXPECT_FALSE(Transactions->IsActive());
			EXPECT_FALSE(Transactions->CanUndo());
			continue;
		}
		ASSERT_TRUE(bSettled && bChanged);
		EXPECT_EQ(Object->SoftMap.at("Beta").ToSoftObjectPath(), Original);
		if (Case == ECase::Disappeared)
		{
			Object->SoftMap.erase("Beta");
			Object->SoftMap["Other"] = Sibling;
			Frame();
			EXPECT_FALSE(View.IsEditing());
			EXPECT_FALSE(Transactions->IsActive());
			EXPECT_EQ(Object->SoftMap.at("Other").ToSoftObjectPath(), Sibling);
			EXPECT_TRUE(Errors.empty());
			continue;
		}
		if (Case == ECase::Reordered)
		{
			Object->SoftMap["Alpha"] = Sibling;
			const auto Map = FPropertyEditTarget::ForMember(Object.Get(), Reflection.MapProperty);
			for (const std::string Name : {"Alpha", "Beta"})
			{
				FPropertyValueSnapshot Key;
				ASSERT_TRUE(CapturePropertyValue(Reflection.MapKey, &Name, 0, Key));
				EXPECT_EQ(View.IsEditingTarget(Map.ForMapEntry(Reflection.MapKey, Key, Key.GetBytes())), Name == "Beta");
			}
		}
		Frame();
		TypeKey("Gamma", [&] { EXPECT_TRUE(Object->SoftMap.contains("Beta")); });
		ASSERT_TRUE(bSettled && bChanged);
		if (Case == ECase::Reordered) EXPECT_EQ(Object->SoftMap.at("Alpha").ToSoftObjectPath(), Sibling);
		EXPECT_TRUE(View.IsEditing());
		if (Case == ECase::Duplicate)
		{
			TypeKey("Reserved");
			EXPECT_TRUE(bSettled);
			EXPECT_FALSE(bChanged);
			EXPECT_EQ(Errors, (std::vector<std::string>{"Map keys must be unique."}));
			EXPECT_EQ(Object->SoftMap.at("Reserved").ToSoftObjectPath(), Sibling);
			EXPECT_EQ(Object->SoftMap.at("Gamma").ToSoftObjectPath(), Original);
			EXPECT_TRUE(View.IsEditing());
			TypeKey("Delta");
			ASSERT_TRUE(bSettled && bChanged);
			// Selecting the rejected text can resubmit it before the replacement arrives.
			for (const auto& Error : Errors) EXPECT_EQ(Error, "Map keys must be unique.");
			Errors.clear();
		}
		if (Case == ECase::Hidden) Frame(false);
		else
		{
			const auto Key = Case == ECase::Escape ? ImGuiKey_Escape : ImGuiKey_Enter;
			IO.AddKeyEvent(Key, true); Frame();
			IO.AddKeyEvent(Key, false); Frame();
		}
		const auto* Final = Case == ECase::Duplicate ? "Delta" : "Gamma";
		EXPECT_TRUE(Errors.empty());
		EXPECT_FALSE(View.IsEditing());
		EXPECT_EQ(Object->SoftMap.at(Final).ToSoftObjectPath(), Original);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(Object->SoftMap.at("Alpha").ToSoftObjectPath(), Original);
		EXPECT_FALSE(Transactions->CanUndo());
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_EQ(Object->SoftMap.at(Final).ToSoftObjectPath(), Original);
		EXPECT_FALSE(Transactions->CanRedo());
		if (Case == ECase::Reordered) EXPECT_EQ(Object->SoftMap.at("Other").ToSoftObjectPath(), Sibling);
	}
}

TEST(FReflectedPropertyViewTests, IntegerGestureReturningToOriginalPublishesOneFinalNotification)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	auto& Reflection = GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> Object(NewObject<DPropertyViewHostTestObject>());
	FPropertyViewTestTransactorOwner Transactions;
	FPropertyEditSession Control;
	ASSERT_TRUE(Control.Begin(MakePropertyHandle(*Object, Reflection.Property->NamePrivate), true));
	EXPECT_TRUE(Object->ChangeTypes.empty());
	ASSERT_TRUE(Control.Update(8));
	ASSERT_TRUE(Control.Update(5));
	ASSERT_TRUE(Control.Commit());
	EXPECT_EQ(Object->ChangeTypes, (std::vector<EPropertyChangeType::Type>{
		EPropertyChangeType::Interactive, EPropertyChangeType::Interactive, EPropertyChangeType::ValueSet}));
	EXPECT_EQ(Object->TransactionEvents, 0);
	EXPECT_EQ(Transactions->GetQueueLength(), 0u);
	EXPECT_FALSE(Transactions->CanUndo());
}

TEST(FReflectedPropertyViewTests, NumberAndTextHandoffHasTheSameUndoBoundariesInBothDrawOrders)
{
	using namespace Durin;
	auto& Reflection = GetPropertyViewHostTestReflection();
	for (bool bCustomScalar : {false, true})
	for (bool bTextFirst : {false, true})
	{
		SCOPED_TRACE(bCustomScalar);
		SCOPED_TRACE(bTextFirst);
		TStrongObjectPtr<DPropertyViewHostTestObject> Object(NewObject<DPropertyViewHostTestObject>());
		FPropertyViewTestTransactorOwner Transactions;
		FPropertyView View;
		const FPropertyViewContext Context{.ReportPropertyError = [](std::string Error) { ADD_FAILURE() << Error; }};
		auto ImContext = CreatePropertyViewTestContext();
		auto& IO = ImGui::GetIO();
		IO.ConfigInputTrickleEventQueue = false;
		const auto Number = PropertyEditor::MakePropertyHandle(FPropertyEditTarget::ForMember(Object.Get(), Reflection.Property));
		ImVec2 NumberPos, TextPos;
		const auto Draw = [&](bool bHandoff = false) {
			ImGui::NewFrame();
			// Release the numeric text input before either row can consume the new field's character.
			if (bHandoff) ImGui::ClearActiveID();
			ImGui::SetNextWindowSize({600, 300});
			ImGui::Begin("Control handoff");
			if (MonaImGui::PropertyEdit::BeginTable("Rows"))
			{
				const auto Row = [&](FProperty* Property, ImVec2& Position) {
					if (bCustomScalar && Property == Reflection.Property)
					{
						int32 Value = 0;
						ASSERT_EQ(Number->GetValue(Value), PropertyEditor::FPropertyAccess::Success);
						MonaImGui::PropertyEdit::BeginRow("Number");
						const bool bChanged = ImGui::DragInt("##Custom", &Value);
						EXPECT_TRUE(View.EditItem(Context, Number, bChanged, Value));
						MonaImGui::PropertyEdit::EndRow();
					}
					else View.EditProperty(Context, Object.Get(), Property);
					const auto Min = ImGui::GetItemRectMin(), Max = ImGui::GetItemRectMax();
					Position = {(Min.x + Max.x) * .5f, (Min.y + Max.y) * .5f};
				};
				if (bTextFirst) Row(Reflection.TextProperty, TextPos);
				Row(Reflection.Property, NumberPos);
				if (!bTextFirst) Row(Reflection.TextProperty, TextPos);
				MonaImGui::PropertyEdit::EndTable();
			}
			if (bHandoff)
			{
				EXPECT_TRUE(View.IsEditingTarget(FPropertyEditTarget::ForMember(Object.Get(), Reflection.Property)));
				EXPECT_TRUE(Object->Text.empty());
			}
			EXPECT_TRUE(View.EndInteractionFrame(Context));
			ImGui::End(); ImGui::Render();
		};
		Draw(); Draw();
		IO.AddMousePosEvent(NumberPos.x, NumberPos.y);
		IO.AddKeyEvent(IO.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl, true);
		IO.AddMouseButtonEvent(ImGuiMouseButton_Left, true); Draw();
		IO.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
		IO.AddKeyEvent(IO.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl, false); Draw();
		IO.AddInputCharactersUTF8("7"); Draw();
		ASSERT_EQ(Object->Value, 7);
		IO.AddMousePosEvent(TextPos.x, TextPos.y);
		IO.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
		IO.AddInputCharactersUTF8("x"); Draw(true);
		ASSERT_EQ(Object->Text, "x");
		EXPECT_EQ(std::ranges::count(Object->ChangeTypes, EPropertyChangeType::ValueSet), 1);
		EXPECT_TRUE(View.IsEditingTarget(FPropertyEditTarget::ForMember(Object.Get(), Reflection.TextProperty)));
		IO.AddMouseButtonEvent(ImGuiMouseButton_Left, false); Draw();
		IO.AddKeyEvent(ImGuiKey_Enter, true); Draw();
		IO.AddKeyEvent(ImGuiKey_Enter, false); Draw();
		ASSERT_FALSE(View.IsEditing());
		EXPECT_EQ(std::ranges::count(Object->ChangeTypes, EPropertyChangeType::ValueSet), 2);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_TRUE(Object->Text.empty());
		EXPECT_EQ(Object->Value, 7);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(Object->Value, 5);
		EXPECT_FALSE(Transactions->CanUndo());
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_EQ(Object->Value, 7);
		EXPECT_TRUE(Object->Text.empty());
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_EQ(Object->Text, "x");
	}
}

TEST(FReflectedPropertyViewTests, ViewDestructionFinalizesPublishedDragWithoutAnotherFrame)
{
	using namespace Durin;
	GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> Object(NewObject<DPropertyViewHostTestObject>());
	FPropertyViewTestTransactorOwner Transactions;
	{
		FPropertyView View;
		ASSERT_TRUE(BeginPropertyViewHostPreview(View, {}, *Object.Get()));
		ASSERT_TRUE(Transactions->IsActive());
	}
	EXPECT_FALSE(Transactions->IsActive());
	EXPECT_EQ(Object->Value, 8);
	EXPECT_EQ(Object->ChangeTypes, (std::vector{EPropertyChangeType::Interactive, EPropertyChangeType::ValueSet}));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Object->Value, 5);
	EXPECT_FALSE(Transactions->CanUndo());
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Object->Value, 8);
}

TEST(FReflectedPropertyViewTests, WidgetHandoffKeepsFinalValueAndOnlyLastIncomingEdit)
{
	using namespace Durin;
	using EEnd = MonaImGui::PropertyEdit::EPropertyInteractionEnd;
	auto& Reflection = GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> First(NewObject<DPropertyViewHostTestObject>());
	TStrongObjectPtr<DPropertyViewHostTestObject> Second(NewObject<DPropertyViewHostTestObject>());
	TStrongObjectPtr<DPropertyViewHostTestObject> Skipped(NewObject<DPropertyViewHostTestObject>());
	FPropertyViewTestTransactorOwner Transactions;
	FPropertyView View;
	const auto A = FPropertyEditTarget::ForMember(First.Get(), Reflection.Property);
	const auto B = FPropertyEditTarget::ForMember(Second.Get(), Reflection.Property);
	const auto C = FPropertyEditTarget::ForMember(Skipped.Get(), Reflection.Property);
	ASSERT_TRUE(View.UpdatePropertyValueEdit({}, A, {.Id = 7}, AssignInt32(6)));
	ASSERT_TRUE(View.EndInteractionFrame({}));

	ASSERT_TRUE(View.UpdatePropertyValueEdit({}, C, {.Id = 8, .End = EEnd::Commit}, AssignInt32(9)));
	ASSERT_TRUE(View.UpdatePropertyValueEdit({}, A, {.Id = 7, .End = EEnd::Commit}, AssignInt32(7)));
	ASSERT_TRUE(View.UpdatePropertyValueEdit({}, B, {.Id = 7}, AssignInt32(8)));
	ASSERT_TRUE(View.EndInteractionFrame({}));
	EXPECT_EQ(First->Value, 7);
	EXPECT_EQ(Second->Value, 8);
	EXPECT_EQ(Skipped->Value, 5);

	ASSERT_TRUE(View.UpdatePropertyValueEdit({}, B, {.Id = 7}));
	ASSERT_TRUE(View.EndInteractionFrame({}));
	EXPECT_TRUE(View.IsEditingTarget(B));
	ASSERT_TRUE(View.UpdatePropertyValueEdit({}, B, {.Id = 7, .End = EEnd::Commit}));
	ASSERT_TRUE(View.EndInteractionFrame({}));
	EXPECT_FALSE(View.IsEditing());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Second->Value, 5);
	EXPECT_EQ(First->Value, 7);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(First->Value, 5);
	EXPECT_FALSE(Transactions->CanUndo());
}

TEST(FReflectedPropertyViewTests, ReentrantSettlementBlocksIncomingControl)
{
	using namespace Durin::PropertyEditor;
	using EEnd = Durin::MonaImGui::PropertyEdit::EPropertyInteractionEnd;
	enum class ECase { FinishDuringInput, FinishDuringClose };
	for (const auto Case : {ECase::FinishDuringInput, ECase::FinishDuringClose})
	{
		SCOPED_TRACE(static_cast<int>(Case));
		TPropertyControlFrame<int, int, int> Frame;
		int Starts = 0;
		std::vector<EEditEndReason> Ends;
		const auto RequestFinish = [&] {
			EXPECT_FALSE(Frame.Finish(EEditEndReason::Cancel, [](auto) { ADD_FAILURE(); return false; }));
		};
		const auto Settle = [&] {
			return Frame.EndFrame(
				[&](int, int) { ++Starts; return true; },
				[&](int Value) {
					if (Value == 2 && Case == ECase::FinishDuringInput) RequestFinish();
					return true;
				},
				[&](EEditEndReason Reason) {
					Ends.push_back(Reason);
					if (Starts == 1 && Case == ECase::FinishDuringClose) RequestFinish();
					return true;
				});
		};
		Frame.Observe(1, 1, EEnd::None, 1);
		ASSERT_TRUE(Settle());
		Frame.Observe(1, 1, EEnd::Commit, 2);
		Frame.Observe(2, 2, EEnd::None, 3);
		EXPECT_FALSE(Settle());
		EXPECT_EQ(Starts, 1);
		ASSERT_EQ(Ends.size(), 1u);
		EXPECT_EQ(Ends.front(), Case == ECase::FinishDuringClose ? EEditEndReason::Commit : EEditEndReason::Cancel);
		EXPECT_FALSE(Frame.IsActive());
		ASSERT_TRUE(Settle());
		EXPECT_EQ(Starts, 1);
		Frame.Observe(2, 2, EEnd::Commit, 4);
		EXPECT_TRUE(Settle());
		EXPECT_EQ(Starts, 2);
		EXPECT_FALSE(Frame.IsActive());
	}
}

TEST(FReflectedPropertyViewTests, QueuedInputCannotWriteIntoReplacementRecording)
{
	using namespace Durin;
	auto& Reflection = GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> Object(NewObject<DPropertyViewHostTestObject>());
	FPropertyViewTestTransactorOwner Transactions;
	FPropertyView View;
	std::vector<std::string> Reports;
	const FPropertyViewContext Context{.ReportPropertyError = [&](std::string Error) { Reports.push_back(std::move(Error)); }};
	const auto Target = FPropertyEditTarget::ForMember(Object.Get(), Reflection.Property);
	const auto Queue = [&](int32 Value) {
		return View.UpdatePropertyValueEdit(Context, Target, {.Id = 7}, AssignInt32(Value));
	};
	ASSERT_TRUE(Queue(7));
	ASSERT_TRUE(View.EndInteractionFrame(Context));
	ASSERT_EQ(Object->Value, 7);
	ASSERT_TRUE(Queue(9));
	Transactions->Cancel();
	Object->Value = 8;
	{
		FScopedTransaction Replacement("Replacement");
		bool bChanged = false;
		EXPECT_FALSE(View.SubmitPropertyValueEdit(Context, Target, AssignInt32(11), false));
		EXPECT_FALSE(View.EndInteractionFrame(Context, &bChanged));
		EXPECT_FALSE(bChanged);
		EXPECT_FALSE(View.IsEditing());
		EXPECT_EQ(Object->Value, 8);
		EXPECT_TRUE(Replacement.IsOutstanding());
		EXPECT_EQ(Reports, (std::vector<std::string>{"The property transaction is no longer active."}));
	}
	EXPECT_FALSE(Transactions->IsActive());
	ASSERT_TRUE(Queue(10));
	ASSERT_TRUE(View.EndInteractionFrame(Context));
	EXPECT_EQ(Object->Value, 10);
	// The next frame omits the widget and closes the new gesture.
	ASSERT_TRUE(View.EndInteractionFrame(Context));
	EXPECT_FALSE(Transactions->IsActive());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Object->Value, 8);
}

TEST(FReflectedPropertyViewTests, CustomWidgetReusedIdAndSynchronousCommandRespectQueuedValues)
{
	using namespace Durin;
	auto& Reflection = GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> First(NewObject<DPropertyViewHostTestObject>());
	TStrongObjectPtr<DPropertyViewHostTestObject> Second(NewObject<DPropertyViewHostTestObject>());
	FPropertyViewTestTransactorOwner Transactions;
	FPropertyView View;
	const FPropertyViewContext Context{.ReportPropertyError = [](std::string Error) { ADD_FAILURE() << Error; }};
	const auto A = FPropertyEditTarget::ForMember(First.Get(), Reflection.Property);
	const auto B = FPropertyEditTarget::ForMember(Second.Get(), Reflection.Property);
	EXPECT_FALSE(View.UpdatePropertyValueEdit(Context, A, {}, AssignInt32(6)));
	ASSERT_TRUE(View.UpdatePropertyValueEdit(Context, A, {.Id = 7}, AssignInt32(6)));
	EXPECT_EQ(First->Value, 5);
	bool bChanged = false;
	ASSERT_TRUE(View.EndInteractionFrame(Context, &bChanged));
	EXPECT_TRUE(bChanged);
	ASSERT_TRUE(View.UpdatePropertyValueEdit(Context, B, {.Id = 7}, AssignInt32(8)));
	ASSERT_TRUE(View.EndInteractionFrame(Context));
	EXPECT_EQ(First->Value, 6);
	EXPECT_EQ(Second->Value, 8);
	ASSERT_TRUE(View.UpdatePropertyValueEdit(Context, B, {.Id = 7}, AssignInt32(9)));
	ASSERT_TRUE(View.SubmitPropertyValueEdit(Context, A, AssignInt32(10), false));
	EXPECT_FALSE(View.IsEditing());
	EXPECT_EQ(Second->Value, 9);
	EXPECT_EQ(First->Value, 10);
	bChanged = false;
	EXPECT_TRUE(View.EndInteractionFrame(Context, &bChanged));
	EXPECT_TRUE(bChanged);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(First->Value, 6);
	EXPECT_EQ(Second->Value, 9);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Second->Value, 5);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(First->Value, 5);
	EXPECT_FALSE(Transactions->CanUndo());
}

TEST(FReflectedPropertyViewTests, MixedWidgetHandoffCommitsTwoEntriesInBothDrawOrders)
{
	using namespace Durin;
	using namespace MonaImGui::PropertyEdit;
	auto& Reflection = GetPropertyViewHostTestReflection();
	for (bool bNumberOutgoing : {false, true})
	for (bool bCustomFirst : {false, true})
	{
		SCOPED_TRACE(bNumberOutgoing);
		SCOPED_TRACE(bCustomFirst);
		TStrongObjectPtr<DPropertyViewHostTestObject> Object(NewObject<DPropertyViewHostTestObject>());
		FPropertyViewTestTransactorOwner Transactions;
		auto ImContext = CreatePropertyViewTestContext();
		auto& IO = ImGui::GetIO();
		IO.ConfigInputTrickleEventQueue = false;
		FPropertyView View;
		const FPropertyViewContext Context{.ReportPropertyError = [](std::string Error) { ADD_FAILURE() << Error; }};
		const auto Text = FPropertyEditTarget::ForMember(Object.Get(), Reflection.TextProperty);
		ImVec2 Position;
		const auto Draw = [&](const char* Value = nullptr, bool bCommit = false) {
			ImGui::NewFrame();
			ImGui::SetNextWindowSize({600, 300});
			ImGui::Begin("Mixed handoff");
			const auto Custom = [&] {
				if (!Value) return;
				const auto State = FPropertyInteractionState::FromWidget(ImGui::GetID("Custom"), {!bCommit, bCommit}, false, true);
				EXPECT_TRUE(View.UpdatePropertyValueEdit(Context, Text, State,
					[Owned = std::string(Value)](FProperty* Field, void* Container, uint32 Index) {
						*Field->ContainerPtrToValuePtr<std::string>(Container, Index) = Owned;
					}));
			};
			if (bCustomFirst) Custom();
			if (BeginTable("Mixed rows"))
			{
				View.EditProperty(Context, Object.Get(), Reflection.Property);
				const auto Min = ImGui::GetItemRectMin(), Max = ImGui::GetItemRectMax();
				Position = {(Min.x + Max.x) * .5f, (Min.y + Max.y) * .5f};
				EndTable();
			}
			if (!bCustomFirst) Custom();
			EXPECT_TRUE(View.EndInteractionFrame(Context));
			ImGui::End(); ImGui::Render();
		};
		Draw(); Draw();
		IO.AddMousePosEvent(Position.x, Position.y);
		IO.AddKeyEvent(IO.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl, true);
		IO.AddMouseButtonEvent(ImGuiMouseButton_Left, true); Draw();
		IO.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
		IO.AddKeyEvent(IO.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl, false); Draw();
		if (bNumberOutgoing) IO.AddInputCharactersUTF8("1");
		Draw(bNumberOutgoing ? nullptr : "a");
		ASSERT_TRUE(View.IsEditing());
		EXPECT_EQ(Object->Value, bNumberOutgoing ? 1 : 5);
		EXPECT_EQ(Object->Text, bNumberOutgoing ? "" : "a");
		IO.AddInputCharactersUTF8(bNumberOutgoing ? "0" : "7");
		Draw("ab", true);
		const int32 FinalNumber = bNumberOutgoing ? 10 : 7;
		EXPECT_EQ(Object->Value, FinalNumber);
		EXPECT_EQ(Object->Text, "ab");
		IO.AddKeyEvent(ImGuiKey_Enter, true); Draw();
		IO.AddKeyEvent(ImGuiKey_Enter, false); Draw();
		ASSERT_FALSE(View.IsEditing());
		using EPropertyChangeType::Interactive;
		using EPropertyChangeType::ValueSet;
		const auto Check = [&](int32 Number, const char* String) {
			EXPECT_EQ(Object->Value, Number);
			EXPECT_EQ(Object->Text, String);
		};
		EXPECT_EQ(Object->ChangeTypes, (std::vector{Interactive, Interactive, ValueSet, Interactive, ValueSet}));
		Check(FinalNumber, "ab");
		ASSERT_TRUE(Transactions->Undo());
		Check(bNumberOutgoing ? 10 : 5, bNumberOutgoing ? "" : "ab");
		ASSERT_TRUE(Transactions->Undo());
		Check(5, "");
		EXPECT_FALSE(Transactions->CanUndo());
		ASSERT_TRUE(Transactions->Redo());
		Check(bNumberOutgoing ? 10 : 5, bNumberOutgoing ? "" : "ab");
		ASSERT_TRUE(Transactions->Redo());
		Check(FinalNumber, "ab");
		EXPECT_FALSE(Transactions->CanRedo());
	}
}

TEST(FReflectedPropertyViewTests, ColorPickerHandoffToIntegerHasTheSameHistoryInBothDrawOrders)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	using EEnd = Durin::MonaImGui::PropertyEdit::EPropertyInteractionEnd;
	auto& Reflection = GetPropertyViewHostTestReflection();
	const FLinearColor Preview{0.25f, 0.5f, 0.75f};
	const FLinearColor Committed{0.75f, 0.25f, 0.5f};
	for (bool bDrawIncomingFirst : {false, true})
	{
		SCOPED_TRACE(bDrawIncomingFirst);
		TStrongObjectPtr<DDirectionalLightComponent> Light(NewObject<DDirectionalLightComponent>(
			Durin::GetTransientPackage(), bDrawIncomingFirst ? "LightIncomingFirst" : "LightOutgoingFirst"));
		TStrongObjectPtr<DPropertyViewHostTestObject> Object(NewObject<DPropertyViewHostTestObject>(
			Durin::GetTransientPackage(), bDrawIncomingFirst ? "NumberIncomingFirst" : "NumberOutgoingFirst"));
		FPropertyViewTestTransactorOwner Transactions;
		const auto* ColorProperty = Light->GetClass()->FindPropertyByName("Color");
		ASSERT_NE(ColorProperty, nullptr);
		const auto ColorTarget = FPropertyEditTarget::ForMember(Light.Get(), ColorProperty);
		const auto NumberTarget = FPropertyEditTarget::ForMember(Object.Get(), Reflection.Property);
		const auto ColorHandle = MakePropertyHandle(ColorTarget);
		FLinearColor Original;
		ASSERT_EQ(ColorHandle->GetValue(Original), Durin::PropertyEditor::FPropertyAccess::Success);
		FPropertyView View;
		const FPropertyViewContext Context{.ReportPropertyError = [](std::string Error) { ADD_FAILURE() << Error; }};
		const auto Picker = [&](FLinearColor Value, EEnd End) {
			return View.UpdatePropertyValueEdit(Context, ColorTarget,
				{1, MonaImGui::PropertyEdit::EPropertyInteractionBoundary::Popup, End},
				[Value](FProperty* Field, void* Data, uint32 Index) {
					*Field->ContainerPtrToValuePtr<FLinearColor>(Data, Index) = Value;
				});
		};
		ASSERT_TRUE(Picker(Preview, EEnd::None));
		ASSERT_TRUE(View.EndInteractionFrame(Context));
		ASSERT_TRUE(View.IsEditing());

		const auto DrawPicker = [&] { EXPECT_TRUE(Picker(Committed, EEnd::Commit)); };
		const auto DrawNumber = [&] {
			EXPECT_TRUE(View.UpdatePropertyValueEdit(Context, NumberTarget, {.Id = 2, .End = EEnd::Commit},
				[](FProperty* Field, void* Data, uint32 Index) { *Field->ContainerPtrToValuePtr<int32>(Data, Index) = 9; }));
		};
		if (bDrawIncomingFirst) { DrawNumber(); DrawPicker(); }
		else { DrawPicker(); DrawNumber(); }
		EXPECT_EQ(Object->Value, 5);
		ASSERT_TRUE(View.EndInteractionFrame(Context));
		EXPECT_FALSE(View.IsEditing());

		FLinearColor Color;
		ASSERT_EQ(ColorHandle->GetValue(Color), Durin::PropertyEditor::FPropertyAccess::Success);
		EXPECT_EQ(Color, Committed);
		EXPECT_EQ(Object->Value, 9);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(Object->Value, 5);
		ASSERT_EQ(ColorHandle->GetValue(Color), Durin::PropertyEditor::FPropertyAccess::Success);
		EXPECT_EQ(Color, Committed);
		ASSERT_TRUE(Transactions->Undo());
		ASSERT_EQ(ColorHandle->GetValue(Color), Durin::PropertyEditor::FPropertyAccess::Success);
		EXPECT_EQ(Color, Original);
		EXPECT_FALSE(Transactions->CanUndo());
		ASSERT_TRUE(Transactions->Redo());
		ASSERT_TRUE(Transactions->Redo());
		ASSERT_EQ(ColorHandle->GetValue(Color), Durin::PropertyEditor::FPropertyAccess::Success);
		EXPECT_EQ(Color, Committed);
		EXPECT_EQ(Object->Value, 9);
		EXPECT_FALSE(Transactions->CanRedo());
	}
}

TEST(FReflectedPropertyViewTests, ReflectedIntegerHandleReadsAndWritesInOneTransaction)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DPropertyViewHostTestObject> Object(NewObject<DPropertyViewHostTestObject>());
	FPropertyViewTestTransactorOwner Transactions;
	const auto Layout = CreateDetailLayoutBuilder();
	Layout->ApplyRegisteredCustomizations(Object.Get());
	EXPECT_FALSE(Layout->GetProperty("UnknownMember")->IsEditable());
	const auto Reflected = Layout->GetProperty(GetPropertyViewHostTestReflection().Property->NamePrivate);
	IPropertyHandle& Handle = *Reflected;
	int32 Value = 0;
	ASSERT_EQ(Handle.GetValue(Value), Durin::PropertyEditor::FPropertyAccess::Success);
	EXPECT_EQ(Value, 5);
	EXPECT_TRUE(Handle.IsEditable());
	EXPECT_EQ(Handle.SetValue(8), Durin::PropertyEditor::FPropertyAccess::Success);
	ASSERT_EQ(Handle.GetValue(Value), Durin::PropertyEditor::FPropertyAccess::Success);
	EXPECT_EQ(Value, 8);
	EXPECT_EQ(Handle.SetValue(8), Durin::PropertyEditor::FPropertyAccess::Success);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Object->Value, 5);
	EXPECT_FALSE(Transactions->CanUndo());
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Object->Value, 8);
	Transactions->Reset();
	Object->ChangeTypes.clear();
	ASSERT_EQ(Handle.SetValue(1, EPropertyValueSetFlags::NotTransactable), Durin::PropertyEditor::FPropertyAccess::Success);
	EXPECT_FALSE(Transactions->CanUndo());
	{
		FScopedTransaction Gesture("Slider");
		ASSERT_EQ(Handle.SetValue(2, EPropertyValueSetFlags::InteractiveChange | EPropertyValueSetFlags::NotTransactable), Durin::PropertyEditor::FPropertyAccess::Success);
		EXPECT_TRUE(Gesture.IsOutstanding());
		EXPECT_EQ(Object->Value, 2);
		ASSERT_EQ(Handle.SetValue(2), Durin::PropertyEditor::FPropertyAccess::Success);
		ASSERT_EQ(Handle.SetValue(2), FPropertyAccess::Success);
		float IncompatibleValue = 0;
		EXPECT_EQ(Handle.GetValue(IncompatibleValue), FPropertyAccess::Fail);
		EXPECT_EQ(Object->ChangeTypes, (std::vector{EPropertyChangeType::ValueSet, EPropertyChangeType::Interactive,
			EPropertyChangeType::ValueSet}));
	}
	ASSERT_EQ(Transactions->GetQueueLength(), 1u);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Object->Value, 1);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Object->Value, 2);
}

TEST(FReflectedPropertyViewTests, NumericWidgetClampsDraggingAndManualInputWithoutErrors)
{
	using namespace Durin;
	FPropertyViewHostTestReflection& Reflection = GetPropertyViewHostTestReflection();
	const FPropertyMetadata Original = Reflection.Property->GetTypedMetadata();
	const FPropertyMetadataParams OriginalParams{
		.DisplayName = Original.DisplayName.c_str(), .ToolTip = Original.ToolTip.c_str(),
		.Category = Original.Category.c_str(), .Units = Original.Units, .Step = Original.Step,
		.Precision = Original.Precision, .ClampMin = Original.ClampMin, .ClampMax = Original.ClampMax,
		.UIMin = Original.UIMin, .UIMax = Original.UIMax,
	};
	struct FCase
	{
		FPropertyMetadataNumber Minimum;
		FPropertyMetadataNumber Maximum;
		bool bUIRange;
		int32 ExpectedMinimum;
		int32 ExpectedMaximum;
	};
	for (const FCase& Case : {
		FCase{FPropertyMetadataNumber::FromSigned(0), FPropertyMetadataNumber::FromSigned(10), false, 0, 10},
		FCase{FPropertyMetadataNumber::FromSigned(0), {}, false, 0, 105},
		FCase{{}, FPropertyMetadataNumber::FromSigned(10), false, -95, 10},
		FCase{FPropertyMetadataNumber::FromSigned(0), FPropertyMetadataNumber::FromSigned(0), false, 0, 0},
		FCase{FPropertyMetadataNumber::FromSigned(0), FPropertyMetadataNumber::FromSigned(10), true, 2, 8},
	})
	{
		FPropertyMetadataParams Metadata = OriginalParams;
		Metadata.ClampMin = Case.Minimum;
		Metadata.ClampMax = Case.Maximum;
		Metadata.UIMin = Case.bUIRange ? Original.UIMin : FPropertyMetadataNumber{};
		Metadata.UIMax = Case.bUIRange ? Original.UIMax : FPropertyMetadataNumber{};
		Reflection.Property->SetTypedMetadata(&Metadata);
		auto* Object = NewObject<DPropertyViewHostTestObject>();
		TStrongObjectPtr<DObject> ObjectRoot(Object);
		FPropertyView View;
		uint32 ErrorReports = 0;
		const FPropertyViewContext Context{
		.bShouldTransact = false,
			.ReportPropertyError = [&](std::string) { ++ErrorReports; },
		};
		auto ImContext = CreatePropertyViewTestContext();
		auto& IO = ImGui::GetIO();
		IO.ConfigInputTrickleEventQueue = false;
		IO.ConfigMacOSXBehaviors = false;
		ImVec2 WidgetPosition;
		const auto DrawFrame = [&] {
			ImGui::NewFrame();
			ImGui::SetNextWindowPos({0.0f, 0.0f});
			ImGui::SetNextWindowSize({600.0f, 300.0f});
			ImGui::Begin("Numeric Widget Bounds", nullptr, ImGuiWindowFlags_NoTitleBar);
			if (MonaImGui::PropertyEdit::BeginTable("NumericRows"))
			{
				View.EditProperty(Context, Object, Reflection.Property);
				const ImVec2 Minimum = ImGui::GetItemRectMin();
				const ImVec2 Maximum = ImGui::GetItemRectMax();
				WidgetPosition = {(Minimum.x + Maximum.x) * 0.5f, (Minimum.y + Maximum.y) * 0.5f};
				MonaImGui::PropertyEdit::EndTable();
			}
			EXPECT_TRUE(View.EndInteractionFrame(Context));
			ImGui::End();
			ImGui::Render();
		};
		DrawFrame();
		DrawFrame();
		for (const float Delta : {100.0f, -100.0f})
		{
			Object->Value = Case.ExpectedMinimum == Case.ExpectedMaximum ? 0 : 5;
			IO.AddMousePosEvent(WidgetPosition.x, WidgetPosition.y);
			// Separate clicks so ImGui does not interpret the next drag as double-click text input.
			for (int Frame = 0; Frame < 25; ++Frame) DrawFrame();
			IO.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
			DrawFrame();
			IO.AddMousePosEvent(WidgetPosition.x + Delta, WidgetPosition.y);
			DrawFrame();
			IO.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
			DrawFrame();
			EXPECT_EQ(Object->Value, Delta > 0.0f ? Case.ExpectedMaximum : Case.ExpectedMinimum);
		}
		// Ctrl-click input may exceed the softer UI range, but never the hard bounds.
		IO.AddMousePosEvent(WidgetPosition.x, WidgetPosition.y);
		IO.AddKeyEvent(ImGuiMod_Ctrl, true);
		DrawFrame();
		IO.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
		DrawFrame();
		IO.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
		IO.AddKeyEvent(ImGuiMod_Ctrl, false);
		DrawFrame();
		IO.AddInputCharactersUTF8("999");
		DrawFrame();
		IO.AddKeyEvent(ImGuiKey_Enter, true);
		DrawFrame();
		EXPECT_EQ(Object->Value, Case.Maximum.Kind == EPropertyMetadataNumericKind::None ? 999 : Case.Maximum.Signed);
		EXPECT_EQ(ErrorReports, 0u);
		EXPECT_TRUE(View.FinishActiveEdit(&Context, Durin::PropertyEditor::EEditEndReason::Commit));
	}
	Reflection.Property->SetTypedMetadata(&OriginalParams);
}

TEST(FReflectedPropertyViewTests, ColorPickerGroupsMultipleDragsAndCancelsAbandonedPreview)
{
	using namespace Durin;
	auto* Light = NewObject<DDirectionalLightComponent>();
	TStrongObjectPtr<DObject> LightRoot(Light);
	FProperty* ColorProperty = Light->GetClass()->FindPropertyByName("Color");
	ASSERT_NE(ColorProperty, nullptr);
	const auto* Color = ColorProperty->ContainerPtrToValuePtr<FLinearColor>(Light);
	const FLinearColor Original = *Color;
	FPropertyViewTestTransactorOwner Transactions;
	FPropertyView View;
	const FPropertyViewContext Context{.ReportPropertyError = [](std::string Error) { ADD_FAILURE() << Error; }};
	auto ImContext = CreatePropertyViewTestContext({1200, 900});
	auto& IO = ImGui::GetIO();
	IO.ConfigInputTrickleEventQueue = false;
	ImGui::SetColorEditOptions(ImGuiColorEditFlags_PickerHueBar);
	const auto Tint = PropertyEditor::MakePropertyHandle(FPropertyEditTarget::ForMember(Light, ColorProperty));
	bool bCustomPicker = false;
	ImGuiID PickerId = 0;
	const auto DrawFrame = [&](bool bOpenPicker = false, bool bDrawColor = true, bool bReadOnlyAtEnd = false) {
		const FLinearColor BeforeDraw = *Color;
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({0.0f, 0.0f});
		ImGui::SetNextWindowSize({600.0f, 300.0f});
		ImGui::Begin("Color Picker Session", nullptr, ImGuiWindowFlags_NoTitleBar);
		if (View.HandleOwnerContext(Context, Light) && MonaImGui::PropertyEdit::BeginTable("ColorRows"))
		{
			if (bCustomPicker || bOpenPicker)
			{
				ImGui::PushID(ColorProperty);
				ImGui::PushID(0);
			}
			if (bOpenPicker)
			{
				ImGui::PushID("Color");
				PickerId = ImGui::GetID("##Picker");
				ImGui::OpenPopup("##Picker");
				ImGui::PopID();
			}
			if (bCustomPicker && bDrawColor) EXPECT_TRUE(View.ColorPicker(Context, "Color", Tint));
			if (bCustomPicker || bOpenPicker)
			{
				ImGui::PopID();
				ImGui::PopID();
			}
			if (!bCustomPicker && bDrawColor) View.EditProperty(Context, Light, ColorProperty);
			MonaImGui::PropertyEdit::EndTable();
		}
		EXPECT_EQ(*Color, BeforeDraw);
		auto EndContext = Context;
		EndContext.bReadOnly = bReadOnlyAtEnd;
		bool bChanged = false;
		EXPECT_TRUE(View.EndInteractionFrame(EndContext, &bChanged));
		EXPECT_EQ(bChanged, BeforeDraw != *Color);
		ImGui::End();
		ImGui::Render();
	};
	const auto EditPicker = [&](float Offset) {
		const ImGuiWindow* Picker = ImGui::FindWindowByName(std::format("##Popup_{:08x}", PickerId).c_str());
		ASSERT_NE(Picker, nullptr);
		const ImVec2 Position = Picker->DC.CursorStartPos;
		IO.AddMousePosEvent(Position.x + Offset, Position.y + Offset);
		DrawFrame();
		IO.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
		DrawFrame();
		IO.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
		DrawFrame();
	};
	DrawFrame();
	DrawFrame(true);
	DrawFrame();
	EXPECT_FALSE(Transactions.Get()->IsActive());
	EditPicker(10.0f);
	const FLinearColor FirstPreview = *Color;
	EXPECT_NE(FirstPreview, Original);
	EXPECT_TRUE(Transactions.Get()->IsActive());
	EditPicker(20.0f);
	const FLinearColor FinalPreview = *Color;
	EXPECT_NE(FinalPreview, FirstPreview);
	EXPECT_TRUE(Transactions.Get()->IsActive());
	IO.AddMousePosEvent(1100.0f, 850.0f);
	DrawFrame();
	IO.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
	DrawFrame();
	IO.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
	DrawFrame();
	EXPECT_FALSE(Transactions.Get()->IsActive());
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(*Color, Original);
	EXPECT_FALSE(Transactions.Get()->CanUndo());
	ASSERT_TRUE(Transactions.Get()->Redo());
	EXPECT_EQ(*Color, FinalPreview);
	Transactions.Get()->Reset();
	bCustomPicker = true;
	IO.AddMousePosEvent(350.0f, 60.0f);
	DrawFrame();
	DrawFrame(true);
	DrawFrame();
	EditPicker(10.0f);
	EXPECT_NE(*Color, FinalPreview);
	auto* Popup = ImGui::FindWindowByName(std::format("##Popup_{:08x}", PickerId).c_str());
	ASSERT_NE(Popup, nullptr);
	ImGui::ActivateItemByID(Popup->GetID("Cancel"));
	DrawFrame();
	EXPECT_EQ(*Color, FinalPreview);
	EXPECT_FALSE(Transactions.Get()->IsActive());
	EXPECT_FALSE(Transactions.Get()->CanUndo());
	DrawFrame();
	DrawFrame(true);
	DrawFrame();
	EditPicker(10.0f);
	EXPECT_NE(*Color, FinalPreview);
	DrawFrame(false, false);
	DrawFrame(false, false);
	EXPECT_EQ(*Color, FinalPreview);
	EXPECT_FALSE(Transactions.Get()->IsActive());
	EXPECT_FALSE(Transactions.Get()->CanUndo());
	DrawFrame();
	DrawFrame(true);
	DrawFrame();
	EditPicker(10.0f);
	const auto Escaped = *Color;
	ASSERT_NE(Escaped, FinalPreview);
	IO.AddKeyEvent(ImGuiKey_Escape, true); DrawFrame();
	IO.AddKeyEvent(ImGuiKey_Escape, false); DrawFrame();
	EXPECT_FALSE(View.IsEditing());
	EXPECT_EQ(*Color, Escaped);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(*Color, FinalPreview);
	EXPECT_FALSE(Transactions->CanUndo());
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(*Color, Escaped);
	Transactions.Get()->Reset();
	DrawFrame();
	DrawFrame(true);
	DrawFrame();
	EditPicker(20.0f);
	ASSERT_NE(*Color, Escaped);
	DrawFrame(false, true, true);
	EXPECT_EQ(*Color, Escaped);
	EXPECT_FALSE(View.IsEditing());
	EXPECT_FALSE(Transactions->IsActive());
	EXPECT_FALSE(Transactions->CanUndo());
}

TEST(FReflectedPropertyViewTests, PickerCancellationRestoresColorAndPreservesOuterUndo)
{
	using namespace Durin;
	TStrongObjectPtr<DDirectionalLightComponent> Light(NewObject<DDirectionalLightComponent>());
	const auto Color = PropertyEditor::MakePropertyHandle(*Light, "Color");
	const auto Intensity = PropertyEditor::MakePropertyHandle(*Light, "Intensity");
	FLinearColor Original;
	float BeforeIntensity = 0;
	ASSERT_EQ(Color->GetValue(Original), PropertyEditor::FPropertyAccess::Success);
	ASSERT_EQ(Intensity->GetValue(BeforeIntensity), PropertyEditor::FPropertyAccess::Success);
	FPropertyViewTestTransactorOwner History;
	{
		FScopedTransaction Outer("Edit light");
		ASSERT_EQ(Intensity->SetValue(BeforeIntensity + 1.f), PropertyEditor::FPropertyAccess::Success);
		PropertyEditor::FPropertyEditSession Picker;
		ASSERT_TRUE(Picker.Begin(Color, true, true));
		ASSERT_TRUE(Picker.Update(FLinearColor(.25f, .5f, .75f, 1.f)));
		ASSERT_TRUE(Picker.Cancel());
		EXPECT_TRUE(History->IsActive());
		FLinearColor Restored;
		ASSERT_EQ(Color->GetValue(Restored), PropertyEditor::FPropertyAccess::Success);
		EXPECT_EQ(Restored, Original);
	}
	ASSERT_TRUE(History->Undo());
	float RestoredIntensity = 0;
	ASSERT_EQ(Intensity->GetValue(RestoredIntensity), PropertyEditor::FPropertyAccess::Success);
	EXPECT_EQ(RestoredIntensity, BeforeIntensity);
	EXPECT_FALSE(History->CanUndo());
}

TEST(FReflectedPropertyViewTests, SingleValueSubmissionCreatesOneUndoRedoEntry)
{
	using namespace Durin;
	auto& Reflection = GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> Object(NewObject<DPropertyViewHostTestObject>());
	FPropertyViewTestTransactorOwner Transactions;
	FPropertyView View;
	const auto Target = FPropertyEditTarget::ForMember(Object.Get(), Reflection.Property);

	ASSERT_TRUE(View.SubmitPropertyValueEdit({}, Target,
		[](FProperty* Property, void* Container, uint32 Index) {
			*Property->ContainerPtrToValuePtr<int32>(Container, Index) = 8;
		}, false));
	EXPECT_EQ(Object->Value, 8);
	EXPECT_EQ(Object->ChangeTypes, (std::vector{EPropertyChangeType::ValueSet}));
	EXPECT_FALSE(View.IsEditing());
	EXPECT_FALSE(Transactions.Get()->IsActive());

	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(Object->Value, 5);
	EXPECT_FALSE(Transactions.Get()->CanUndo());
	ASSERT_TRUE(Transactions.Get()->Redo());
	EXPECT_EQ(Object->Value, 8);
	EXPECT_FALSE(Transactions.Get()->CanRedo());
}

TEST(FReflectedPropertyViewTests, SingleSubmissionRechecksEditabilityAfterProposal)
{
	using namespace Durin;
	auto& Reflection = GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> Object(NewObject<DPropertyViewHostTestObject>());
	FPropertyViewTestTransactorOwner Transactions;
	FPropertyView View;
	std::string Error;
	const FPropertyViewContext Context{.ReportPropertyError = [&](std::string Message) { Error = std::move(Message); }};
	Object->bLockOnProposal = true;
	EXPECT_FALSE(View.SubmitPropertyValueEdit(Context, FPropertyEditTarget::ForMember(Object.Get(), Reflection.Property),
		[](FProperty* Property, void* Container, uint32 Index) {
			*Property->ContainerPtrToValuePtr<int32>(Container, Index) = 8;
		}, false));
	EXPECT_EQ(Error, "The property is no longer editable.");
	EXPECT_EQ(Object->Value, 5);
	EXPECT_TRUE(Object->ChangeTypes.empty());
	EXPECT_FALSE(Transactions.Get()->CanUndo());
}

TEST(FReflectedPropertyViewTests, InvalidBoundedEditDoesNotMutateOrCreateTransaction)
{
	FPropertyViewHostTestReflection& Reflection = GetPropertyViewHostTestReflection();
	auto* ManagedObject = Durin::NewObject<DPropertyViewHostTestObject>();
	Durin::TStrongObjectPtr<Durin::DObject> ObjectRoot(ManagedObject);
	auto& Object = *ManagedObject;
	FPropertyViewTestTransactorOwner Transactions;
	Durin::FPropertyView View;
	uint32 ErrorReports = 0;
	const Durin::FPropertyViewContext Context{
		.ReportPropertyError = [&](std::string) { ++ErrorReports; },
	};

	EXPECT_FALSE(View.SubmitPropertyValueEdit(
		Context,
		Durin::FPropertyEditTarget::ForMember(&Object, Reflection.Property),
		[](Durin::FProperty* Property, void* Container, uint32 ArrayIndex) {
			*Property->ContainerPtrToValuePtr<int32>(Container, ArrayIndex) = 11;
		}, false));
	EXPECT_EQ(Object.Value, 5);
	EXPECT_EQ(ErrorReports, 1u);
	EXPECT_FALSE(Transactions.Get()->Undo());
}

TEST(FReflectedPropertyViewTests, TargetValidationOwnsRejectedPathAndBounds)
{
	using namespace Durin;
	auto& Reflection = GetPropertyViewHostTestReflection();
	auto* Object = NewObject<DPropertyViewHostTestObject>();
	TStrongObjectPtr<DObject> Root(Object);
	const auto MissingOwner = FPropertyEditTarget{}.Validate();
	ASSERT_FALSE(MissingOwner);
	EXPECT_EQ(MissingOwner.error().Code, EPropertyEditPathError::MissingOwner);
	auto Target = FPropertyEditTarget::ForMember(Object, Reflection.Property);
	ASSERT_TRUE(Target.Validate());
	Target.SnapshotArrayIndex = Reflection.Property->GetArrayDim();
	const auto Bounds = Target.Validate();
	ASSERT_FALSE(Bounds);
	EXPECT_EQ(Bounds.error().Code, EPropertyEditPathError::SnapshotIndex);
	EXPECT_EQ(Bounds.error().Actual, Reflection.Property->GetArrayDim());
	EXPECT_EQ(Bounds.error().Expected, Reflection.Property->GetArrayDim());
	EXPECT_EQ(Bounds.error().Owner, FObjectKey(Object));
	EXPECT_EQ(Bounds.error().Snapshot, Reflection.Property->NamePrivate.ToString());
	Target.SnapshotArrayIndex = 0;
	Target.SnapshotContainer = nullptr;
	const auto MissingStorage = Target.Validate();
	ASSERT_FALSE(MissingStorage);
	EXPECT_EQ(MissingStorage.error().Code, EPropertyEditPathError::IncompleteTarget);
	EXPECT_FALSE(MissingStorage.error().HasSnapshotContainer);
	Target.SnapshotContainer = Object;
	Target.Path.clear();
	const auto Endpoints = Target.Validate();
	ASSERT_FALSE(Endpoints);
	EXPECT_EQ(Endpoints.error().Code, EPropertyEditPathError::Endpoints);
	Target = FPropertyEditTarget::ForMember(Object, Reflection.Property);
	Target.Path.push_back({});
	Target.Path.push_back(Target.Path.front());
	const auto EmptySegment = Target.Validate();
	ASSERT_FALSE(EmptySegment);
	EXPECT_EQ(EmptySegment.error().Code, EPropertyEditPathError::EmptySegment);
	EXPECT_EQ(EmptySegment.error().PathIndex, 1u);
	Target = FPropertyEditTarget::ForMember(Object, Reflection.Property);
	Target.Path.front().MapKeyData = {std::byte{0x2a}};
	const auto RejectedKey = Target.Validate();
	ASSERT_FALSE(RejectedKey);
	EXPECT_EQ(RejectedKey.error().Code, EPropertyEditPathError::UnexpectedKeyData);
	EXPECT_EQ(RejectedKey.error().PathIndex, 0u);
	EXPECT_EQ(RejectedKey.error().Actual, 1u);
	Target = {};
	ASSERT_EQ(RejectedKey.error().Path.size(), 1u);
	EXPECT_EQ(RejectedKey.error().Path.front().Property, Reflection.Property->NamePrivate.ToString());
	ASSERT_EQ(RejectedKey.error().Path.front().KeyData.size(), 1u);
	EXPECT_EQ(RejectedKey.error().Path.front().KeyData.front(), std::byte{0x2a});
	EXPECT_TRUE(Bounds.error().HasSnapshotContainer);
	EXPECT_EQ(Object->Value, 5);
}

TEST(FReflectedPropertyViewTests, DraftRetainsInitializationAndRestoreCausesAcrossRetry)
{
	using namespace Durin;
	auto& Reflection = GetPropertyViewHostTestReflection();
	auto* Object = NewObject<DPropertyViewHostTestObject>();
	TStrongObjectPtr<DObject> Root(Object);
	auto Target = FPropertyEditTarget::ForMember(Object, Reflection.Property);
	Target.SnapshotContainer = nullptr;
	FPropertyValueDraft Missing(Target);
	ASSERT_FALSE(Missing.IsValid());
	FPropertyValueSnapshotPayload Payload;
	const auto MissingCapture = Missing.Capture(Payload);
	ASSERT_FALSE(MissingCapture);
	EXPECT_EQ(MissingCapture.error().Code, EPropertyValueDraftError::MissingRoot);
	EXPECT_EQ(MissingCapture.error().Root, Reflection.Property->NamePrivate.ToString());
	EXPECT_FALSE(MissingCapture.error().HasContainer);
	Target.SnapshotContainer = Object;
	FPropertyValueDraft Draft(Target);
	ASSERT_TRUE(Draft.IsValid());
	ASSERT_TRUE(Draft.Capture(Payload));
	const auto Rejected = Draft.Restore(FPropertyValueSnapshotPayload{});
	ASSERT_FALSE(Rejected);
	EXPECT_EQ(Rejected.error().Code, EPropertyValueDraftError::Restore);
	ASSERT_TRUE(Rejected.error().SnapshotCause.has_value());
	EXPECT_EQ(Rejected.error().SnapshotCause->Code, EPropertySnapshotError::IncompatibleType);
	EXPECT_EQ(Rejected.error().SnapshotCause->Operation, EPropertySnapshotOperation::Restore);
	EXPECT_TRUE(Draft.IsValid());
	ASSERT_TRUE(Draft.Restore(Payload));
	FPropertyValueSnapshot Snapshot;
	EXPECT_TRUE(Draft.Capture(Snapshot));
	EXPECT_EQ(Rejected.error().SnapshotCause->Code, EPropertySnapshotError::IncompatibleType);
	EXPECT_EQ(Rejected.error().Root, Reflection.Property->NamePrivate.ToString());
	EXPECT_EQ(Object->Value, 5);
}

TEST(FReflectedPropertyViewTests, SessionDiagnosticsAreOptionalAndSurviveRetry)
{
	using namespace Durin;
	Durin::PropertyEditor::FPropertyEditSession Session;
	EXPECT_TRUE(Session.Commit());

	std::string MissingError;
	EXPECT_FALSE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle({}), false, false, &MissingError));
	EXPECT_EQ(MissingError, "The edit target has no owning object.");

	auto& Reflection = GetPropertyViewHostTestReflection();
	TStrongObjectPtr<DPropertyViewHostTestObject> Object(NewObject<DPropertyViewHostTestObject>());
	const auto Target = FPropertyEditTarget::ForMember(Object.Get(), Reflection.Property);
	ASSERT_TRUE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle(Target), false));

	std::string ActiveError;
	EXPECT_FALSE(Session.Begin(Durin::PropertyEditor::MakePropertyHandle(Target), false, false, &ActiveError));
	EXPECT_EQ(ActiveError, "The property edit session is unavailable or already active.");

	std::string InvalidError;
	EXPECT_FALSE(Session.Update(FPropertyValueSnapshot{}, &InvalidError));
	EXPECT_FALSE(InvalidError.empty());
	EXPECT_EQ(Object->Value, 5);
	EXPECT_TRUE(Session.IsActive());

	Object->Value = 6;
	FPropertyValueSnapshot Proposed;
	ASSERT_TRUE(CapturePropertyValue(Reflection.Property, Object.Get(), 0, Proposed));
	Object->Value = 5;
	const auto Rejection = InvalidError;
	ASSERT_TRUE(Session.Update(Proposed, &InvalidError));
	EXPECT_EQ(InvalidError, Rejection);
	ASSERT_TRUE(Session.Commit());
	EXPECT_FALSE(Session.IsActive());
	EXPECT_EQ(Object->Value, 6);
}
