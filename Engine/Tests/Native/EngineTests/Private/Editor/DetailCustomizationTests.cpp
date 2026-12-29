#include "Editor/DetailRowTestSupport.h"
#include "PropertyEditor/DetailCustomization.h"
#include "PropertyEditor/DetailCustomizationRegistry.h"
#include "PropertyEditor/PropertyHandle.h"
#include "PropertyEditor/PropertyHandleImpl.h"
#include "Engine/Actor.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "Texture/Texture2D.h"
#include "DObject/DurinPropertyTypes.h"
#include "Components/SceneComponent.h"
#include "Components/CameraComponent.h"
#include "DObject/ObjectGraphReplacement.h"
#include "Components/PointLightComponent.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "PropertyEditor/DetailLayoutBuilder.h"

#include <gtest/gtest.h>

namespace
{
	class DFixedArrayDetailsTarget : public Durin::DObject
	{
	public:
		explicit DFixedArrayDetailsTarget(const Durin::FObjectInitializer& Init) : DObject(Init) {}
		static void __DefaultConstructor(const Durin::FObjectInitializer& Init)
		{
			new (Init.GetObj()) DFixedArrayDetailsTarget(Init);
		}
		static auto StaticClass() -> Durin::DClass*
		{
			using namespace Durin;
			static auto* Class = [] {
				auto* Result = new DClass(EC_StaticConstructor, "Tests::DFixedArrayDetailsTarget",
					sizeof(DFixedArrayDetailsTarget), alignof(DFixedArrayDetailsTarget), EObjectFlags::NoFlags,
					EClassFlags::NoClassDefaultObject, EClassCastFlags::DClass, &InternalConstructor<DFixedArrayDetailsTarget>);
				Result->SetSuperStructBase(DObject::StaticClass());
				auto* ValuesProperty = new FNumericProperty(FFieldVariant(Result), "Values", EObjectFlags::NoFlags,
					EPropertyFlags::Edit, 3, STRUCT_OFFSET_UINT16(DFixedArrayDetailsTarget, Values), sizeof(int32),
					DurinCodeGen::EPropertyGenFlags::Int32, nullptr);
				const FPropertyMetadataParams Metadata{.ToolTip = "Sample counts", .Category = "Sampling"};
				ValuesProperty->SetTypedMetadata(&Metadata);
				Result->SetChildProperties(ValuesProperty);
				require(Result->Link());
				Result->Register(DClass::StaticClass, "", "DFixedArrayDetailsTarget");
				DObjectForceRegistration(Result);
				return Result;
			}();
			return Class;
		}
		int32 Values[3] = {10, 20, 30};
	};

	class FAssetDetails final : public Durin::IDetailCustomization
	{
	public:
		auto CustomizeDetails(Durin::IDetailLayoutBuilder& Layout) -> void override
		{
			Layout.AddCustomRow("Asset");
		}
	};

	// Unregisters the shared entry even when a test assertion exits early.
	struct FRegistration
	{
		Durin::FDetailCustomizationHandle Handle;
		~FRegistration() { if (Handle) Durin::FDetailCustomizationRegistry::Get().Unregister(Handle); }
	};
}

TEST(FSharedDetailCustomizationTests, ResolvesAssetInheritanceAndRejectsStaleHandles)
{
	auto& Registry = Durin::FDetailCustomizationRegistry::Get();
	auto Base = std::make_shared<FAssetDetails>();
	auto Derived = std::make_shared<FAssetDetails>();
	FRegistration BaseRegistration{Registry.RegisterDetailCustomization(Durin::DObject::StaticClass(), Base)};
	FRegistration DerivedRegistration{Registry.RegisterDetailCustomization(Durin::DTexture2D::StaticClass(), Derived)};
	ASSERT_TRUE(BaseRegistration.Handle);
	ASSERT_TRUE(DerivedRegistration.Handle);
	EXPECT_FALSE(Registry.RegisterDetailCustomization(Durin::DTexture2D::StaticClass(), Derived));
	const auto Chain = Registry.FindDetailCustomizations(Durin::DTexture2D::StaticClass());
	ASSERT_EQ(Chain.size(), 2u);
	EXPECT_EQ(Chain[0], Base);
	EXPECT_EQ(Chain[1], Derived);
	EXPECT_EQ(Registry.FindDetailCustomization(Durin::DTexture2D::StaticClass()), Derived);
	ASSERT_TRUE(Registry.Unregister(DerivedRegistration.Handle));
	EXPECT_FALSE(Registry.Unregister(DerivedRegistration.Handle));
	DerivedRegistration.Handle = {};
	EXPECT_EQ(Registry.FindDetailCustomization(Durin::DTexture2D::StaticClass()), Base);
}

namespace
{
	auto NodeOf(const std::shared_ptr<Durin::PropertyEditor::IPropertyHandle>& Handle)
	{
		using namespace Durin::PropertyEditor;
		return Handle ? static_cast<const FPropertyHandleBase&>(*Handle).GetPropertyNode() : nullptr;
	}
}

TEST(FSharedDetailCustomizationTests, CachedInlineAddressesObserveSettersAndMixedSelections)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DSceneComponent> First(NewObject<DSceneComponent>());
	TStrongObjectPtr<DSceneComponent> Second(NewObject<DSceneComponent>());
	DObject* Owners[]{First.Get(), Second.Get()};
	auto X = MakePropertyHandle(Owners, "RelativeLocation")->GetChildHandle("x");
	ASSERT_TRUE(X);
	auto Node = static_cast<const FPropertyHandleBase&>(X->GetFirstHandle()).GetPropertyNode();
	ASSERT_TRUE(Node);
	EXPECT_FALSE(Node->RequiresValidation());
	EXPECT_FALSE(Node->HasCachedReadAddress());
	double Value = 0;
	ASSERT_EQ(X->GetValue(Value), FPropertyAccess::Success);
	EXPECT_TRUE(Node->HasCachedReadAddress());
	First->SetRelativeLocation({7, 0, 0});
	EXPECT_EQ(X->GetValue(Value), FPropertyAccess::MultipleValues);
	Second->SetRelativeLocation({7, 0, 0});
	ASSERT_EQ(X->GetValue(Value), FPropertyAccess::Success);
	EXPECT_EQ(Value, 7);
	auto Fresh = MakePropertyHandle(*First.Get(), "RelativeLocation")->GetChildHandle("x");
	double Uncached = 0;
	ASSERT_EQ(Fresh->GetValue(Uncached), FPropertyAccess::Success);
	EXPECT_EQ(Value, Uncached);
}

TEST(FSharedDetailCustomizationTests, RetiredOwnerCannotBeReadThroughCachedStorage)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	const auto Layout = CreateDetailLayoutBuilder();
	FAssetDetails Customization;
	Layout->ApplyCustomization(NewObject<DSceneComponent>(), Customization);
	auto X = Layout->GetProperty("RelativeLocation")->GetChildHandle("x");
	double Value = 0;
	ASSERT_EQ(X->GetValue(Value), FPropertyAccess::Success);
	ASSERT_TRUE(NodeOf(X)->HasCachedReadAddress());
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(Layout->EnsureDataIsValid(), EPropertyDataValidationResult::ObjectInvalid);
	EXPECT_FALSE(NodeOf(X)->HasCachedReadAddress());
	EXPECT_EQ(X->GetValue(Value), FPropertyAccess::Fail);
}

TEST(FSharedDetailCustomizationTests, HistoryReplayClearsTheEntireCachedPath)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DSceneComponent> Owner(NewObject<DSceneComponent>());
	auto Location = MakePropertyHandle(*Owner.Get(), "RelativeLocation");
	auto Axis = Location->GetChildHandle("x");
	FVector3 Position;
	double Value = 0;
	ASSERT_EQ(Location->GetValue(Position), FPropertyAccess::Success);
	ASSERT_EQ(Axis->GetValue(Value), FPropertyAccess::Success);
	ASSERT_EQ(Axis->SetValue(3.0), FPropertyAccess::Success);
	ASSERT_TRUE(History.Get()->Undo());
	EXPECT_FALSE(NodeOf(Location)->HasCachedReadAddress());
	EXPECT_FALSE(NodeOf(Axis)->HasCachedReadAddress());
	ASSERT_EQ(Axis->GetValue(Value), FPropertyAccess::Success);
	EXPECT_EQ(Value, 0);
	ASSERT_TRUE(History.Get()->Redo());
	EXPECT_FALSE(NodeOf(Axis)->HasCachedReadAddress());
	ASSERT_EQ(Axis->GetValue(Value), FPropertyAccess::Success);
	EXPECT_EQ(Value, 3);
}

TEST(FSharedDetailCustomizationTests, ReinstancingRetiresCachedAddressesBeforeOwnerCollection)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DFixedArrayDetailsTarget> First(NewObject<DFixedArrayDetailsTarget>());
	TStrongObjectPtr<DFixedArrayDetailsTarget> Second(NewObject<DFixedArrayDetailsTarget>());
	const auto Layout = CreateDetailLayoutBuilder();
	FAssetDetails Customization;
	Layout->ApplyCustomization(First.Get(), Customization);
	auto Field = Layout->GetProperty("Values", 1);
	int32 Value = 0;
	ASSERT_EQ(Field->GetValue(Value), FPropertyAccess::Success);
	EXPECT_TRUE(NodeOf(Field)->HasCachedReadAddress());
	First->Values[1] = 42;
	ASSERT_EQ(Field->GetValue(Value), FPropertyAccess::Success);
	EXPECT_EQ(Value, 42);
	const FObjectReplacementMap::FEntry Entry{First.Get(), Second.Get()};
	FObjectReplacementMap Map;
	ASSERT_TRUE(Map.BuildFromObjects(std::span(&Entry, 1)));
	OnObjectsReinstanced().Broadcast(Map);
	EXPECT_FALSE(NodeOf(Field)->HasCachedReadAddress());
	EXPECT_EQ(Layout->EnsureDataIsValid(), EPropertyDataValidationResult::PropertiesChanged);
	EXPECT_EQ(Field->GetValue(Value), FPropertyAccess::Fail);
	EXPECT_EQ(Field->SetValue(7), FPropertyAccess::Fail);
	EXPECT_EQ(First->Values[1], 42);
	EXPECT_EQ(Second->Values[1], 20);
}

TEST(FSharedDetailCustomizationTests, ContainerValidationDistinguishesRelocationResizeAndReorder)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	using Result = EPropertyDataValidationResult;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	const auto Layout = CreateDetailLayoutBuilder();
	FAssetDetails Customization;
	Layout->ApplyCustomization(Camera.Get(), Customization);
	auto& Entries = Camera->PostProcessSettings.WeightedBlendables;
	Entries.resize(2);
	auto Field = Layout->GetProperty("PostProcessSettings")->GetChildHandle("WeightedBlendables");
	auto Array = Field->AsArray();
	ASSERT_TRUE(Array);
	auto Item = Array->GetElement(0);
	auto Weight = Item->GetChildHandle("Weight");
	ASSERT_TRUE(Weight);
	EXPECT_TRUE(NodeOf(Field)->RequiresValidation());
	EXPECT_TRUE(NodeOf(Item)->RequiresValidation());
	EXPECT_TRUE(NodeOf(Weight)->RequiresValidation());
	float Value = 0;
	ASSERT_EQ(Weight->GetValue(Value), FPropertyAccess::Success);
	EXPECT_FALSE(NodeOf(Weight)->HasCachedReadAddress());
	Entries.reserve(Entries.capacity() + 8);
	Entries[0].Weight = .25f;
	EXPECT_EQ(Layout->EnsureDataIsValid(), Result::DataValid);
	ASSERT_EQ(Weight->GetValue(Value), FPropertyAccess::Success);
	EXPECT_EQ(Value, .25f);
	Entries.resize(3);
	EXPECT_EQ(Layout->EnsureDataIsValid(), Result::ArraySizeChanged);
	EXPECT_EQ(Layout->EnsureDataIsValid(), Result::DataValid);
	EXPECT_EQ(Weight->GetValue(Value), FPropertyAccess::Fail);
	auto Live = Array->GetElement(0)->GetChildHandle("Weight");
	ASSERT_TRUE(Array->MoveElementTo(0, 1).value_or(false));
	EXPECT_EQ(Layout->EnsureDataIsValid(), Result::ChildrenRebuilt);
	EXPECT_EQ(Live->GetValue(Value), FPropertyAccess::Fail);
	ASSERT_EQ(Array->GetElement(1)->GetChildHandle("Weight")->GetValue(Value), FPropertyAccess::Success);
	EXPECT_EQ(Value, .25f);
}

TEST(FSharedDetailCustomizationTests, LiveArraySelectorsIgnoreTheLastPassiveCount)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DCameraComponent> Camera(NewObject<DCameraComponent>());
	const auto Layout = CreateDetailLayoutBuilder();
	FAssetDetails Customization;
	Layout->ApplyCustomization(Camera.Get(), Customization);
	auto& Entries = Camera->PostProcessSettings.WeightedBlendables;
	Entries.resize(1);
	const auto Array = Layout->GetProperty("PostProcessSettings")->GetChildHandle("WeightedBlendables")->AsArray();
	ASSERT_TRUE(Array);
	const auto First = Array->GetElement(0);
	ASSERT_TRUE(First);
	const auto Weight = First->GetChildHandle("Weight");
	ASSERT_TRUE(Weight);
	ASSERT_EQ(Layout->EnsureDataIsValid(), EPropertyDataValidationResult::DataValid);
	Entries.clear();
	EXPECT_EQ(Array->GetNumElements(), 0u);
	EXPECT_FALSE(Array->GetElement(0));
	float Value = 0;
	EXPECT_EQ(Weight->GetValue(Value), FPropertyAccess::Fail);
}

TEST(FSharedDetailCustomizationTests, LayoutOwnsNodesAndStandaloneChildrenKeepTheirRoot)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DSceneComponent> Owner(NewObject<DSceneComponent>());
	FAssetDetails Customization;
	const auto Other = CreateDetailLayoutBuilder();
	Other->ApplyCustomization(Owner.Get(), Customization);
	auto Independent = MakePropertyHandle(*Owner.Get(), "RelativeLocation")->GetChildHandle("x");
	ASSERT_TRUE(Independent);
	std::shared_ptr<IPropertyHandle> Old;
	std::weak_ptr<FItemPropertyNode> Retired;
	{
		const auto Layout = CreateDetailLayoutBuilder();
		Layout->ApplyCustomization(Owner.Get(), Customization);
		auto Parent = Layout->GetProperty("RelativeLocation");
		Old = Parent->GetChildHandle("x");
		ASSERT_TRUE(NodeOf(Old));
		Retired = NodeOf(Old);
		EXPECT_EQ(NodeOf(Old)->GetParentNodeSharedPtr(), NodeOf(Parent));
		EXPECT_EQ(NodeOf(Old), NodeOf(Layout->GetProperty("RelativeLocation")->GetChildHandle("x")));
		EXPECT_NE(NodeOf(Old), NodeOf(Other->GetProperty("RelativeLocation")->GetChildHandle("x")));
		EXPECT_NE(NodeOf(Old), NodeOf(Independent));
		auto Rotation = Layout->GetProperty("RelativeRotation");
		auto Roll = Rotation->GetChildHandle("Roll");
		auto Yaw = Rotation->GetChildHandle("Yaw");
		ASSERT_TRUE(Roll && Yaw);
		EXPECT_NE(NodeOf(Roll), NodeOf(Yaw));
		EXPECT_EQ(Roll->GetStorageProperty(), Yaw->GetStorageProperty());
		EXPECT_EQ(NodeOf(Roll), NodeOf(Layout->GetProperty("RelativeRotation")->GetChildHandle("Roll")));
	}
	EXPECT_TRUE(Retired.expired());
	double Value = 0;
	EXPECT_EQ(Old->GetValue(Value), FPropertyAccess::Fail);
	EXPECT_EQ(Old->SetValue(4.0), FPropertyAccess::Fail);
	EXPECT_EQ(Independent->GetValue(Value), FPropertyAccess::Success);
	EXPECT_EQ(Value, 0);
}

TEST(FSharedDetailCustomizationTests, ContainerBranchesShareLiveElementsAndReleaseTheirParents)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<AActor> Owner(NewObject<AActor>());
	Tests::FTestEditorTransactorOwner History;
	std::weak_ptr<FItemPropertyNode> Parent;
	std::weak_ptr<FItemPropertyNode> Element;
	{
		auto Field = MakePropertyHandle(*Owner.Get(), "Tags");
		Parent = NodeOf(Field);
		auto Array = Field->AsArray();
		ASSERT_TRUE(Array);
		ASSERT_TRUE(Array->AddItem().value_or(false));
		auto Item = Array->GetElement(0);
		ASSERT_TRUE(NodeOf(Item));
		Element = NodeOf(Item);
		EXPECT_EQ(NodeOf(Item), NodeOf(Field->AsArray()->GetElement(0)));
		EXPECT_EQ(NodeOf(Item)->GetParentNodeSharedPtr(), NodeOf(Field));
		std::weak_ptr<IPropertyHandleArray> Adapter = Array;
		Array.reset();
		EXPECT_TRUE(Adapter.expired());
		FName CurrentName;
		EXPECT_EQ(Item->GetValue(CurrentName), FPropertyAccess::Success);
		Item.reset();
		EXPECT_FALSE(Element.expired());
		Array = Field->AsArray();
		Item = Array->GetElement(0);
		EXPECT_EQ(NodeOf(Item), Element.lock());
		std::weak_ptr<IPropertyHandle> Original = Field;
		Field.reset();
		EXPECT_TRUE(Original.expired());
		ASSERT_TRUE(Array->AddItem().value_or(false));
		EXPECT_TRUE(Element.expired());
		FName Name;
		EXPECT_EQ(Item->GetValue(Name), FPropertyAccess::Fail);
		auto Current = Array->GetElement(0);
		EXPECT_NE(NodeOf(Item), NodeOf(Current));
		ASSERT_TRUE(Current);
		EXPECT_EQ(Current->GetValue(Name), FPropertyAccess::Success);
	}
	EXPECT_TRUE(Parent.expired());
	EXPECT_TRUE(Element.expired());
}

TEST(FSharedDetailCustomizationTests, GeneralCategoryFollowsSortedRootPlacement)
{
	using namespace Durin;
	TStrongObjectPtr<DFixedArrayDetailsTarget> Owner(NewObject<DFixedArrayDetailsTarget>());
	FAssetDetails Customization;
	const auto Layout = CreateDetailLayoutBuilder();
	Layout->ApplyCustomization(Owner.Get(), Customization);
	Layout->EditCategory("Explicit").AddCustomRow("Inside");
	Layout->AddCustomRow("Second");
	auto Child = Layout->CreateChildLayout();
	Child->ApplyCustomization(Owner.Get(), Customization);
	Layout->AddChildLayout(std::move(Child), "Embedded", "Child");
	Layout->AddCustomRow("Third");

	const auto Roots = GenerateDetailNodes(std::array{Layout});
	ASSERT_EQ(Roots.size(), 4u);
	EXPECT_EQ(Roots[0]->GetGroup().Label, "General");
	EXPECT_EQ(Roots[0]->GetChildren().size(), 2u);
	EXPECT_EQ(Roots[1]->GetNodeType(), EDetailNodeType::Object);
	EXPECT_EQ(Roots[2]->GetGroup().Label, "General");
	EXPECT_EQ(Roots[2]->GetChildren().size(), 1u);
	EXPECT_EQ(Roots[3]->GetGroup().Label, "Explicit");
}

TEST(FSharedDetailCustomizationTests, FilteringKeepsNestedItemsAndFixedSlotEditIdentity)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DFixedArrayDetailsTarget> Owner(NewObject<DFixedArrayDetailsTarget>());
	FAssetDetails Customization;
	const auto Layout = CreateDetailLayoutBuilder();
	Layout->ApplyCustomization(Owner.Get(), Customization);
	auto& Category = Layout->EditCategory("Parent|Nested");
	Category.SetInitiallyCollapsed(true);
	const auto Slot = Layout->GetProperty("Values", 1);
	ASSERT_TRUE(Category.AddProperty(Slot, {}, "needle"));
	Category.AddCustomRow("other");

	Layout->SetSearchText("needle");
	const auto Roots = Layout->GetRootTreeNodes();
	ASSERT_EQ(Roots.size(), 1u);
	ASSERT_EQ(Roots.front()->GetChildren().size(), 1u);
	const auto* Parent = Roots.front();
	const auto* Nested = Parent->GetChildren().front();
	EXPECT_TRUE(Nested->GetGroup().bInitiallyCollapsed);
	ASSERT_EQ(Nested->GetChildren().size(), 1u);
	const auto* Item = Nested->GetChildren().front();
	const auto* Row = Item->GetRow();
	ASSERT_NE(Row, nullptr);
	EXPECT_EQ(Row->GetArrayIndex(), 1u);
	const auto Member = Row->GetPropertyHandle();

	Layout->SetSearchText("other");
	ASSERT_EQ(Layout->GetVisibleRowCount(), 1u);
	ASSERT_EQ(Nested->GetChildren().size(), 1u);
	EXPECT_NE(Nested->GetChildren().front()->GetWidgetRow(), nullptr);
	Layout->SetSearchText({});
	const auto Tree = GenerateDetailNodes(std::array{Layout});
	ASSERT_EQ(Nested->GetChildren().size(), 2u);
	EXPECT_EQ(Nested->GetChildren().front(), Item);
	EXPECT_EQ(Item->GetRow()->GetPropertyHandle(), Member);
	ASSERT_TRUE(std::ranges::contains(Tree, Parent));
	ASSERT_EQ(Parent->GetChildren().front(), Nested);
	ASSERT_EQ(Item->GetChildren().size(), 2u);
	const auto* Element = Item->GetChildren().back()->GetPropertyEditor();
	ASSERT_NE(Element, nullptr);
	EXPECT_EQ(NodeOf(Element->GetHandle()), NodeOf(Slot));

	Layout->SetSearchText("other");
	GenerateDetailNodes(std::array{Layout});
	EXPECT_TRUE(Item->GetChildren().empty());
	Layout->SetSearchText("needle");
	GenerateDetailNodes(std::array{Layout});
	ASSERT_EQ(Nested->GetChildren().front(), Item);
	ASSERT_EQ(Item->GetChildren().size(), 2u);
	ASSERT_NE(Item->GetChildren().back()->GetPropertyEditor(), nullptr);
	EXPECT_EQ(NodeOf(Item->GetChildren().back()->GetPropertyEditor()->GetHandle()), NodeOf(Slot));
}

TEST(FSharedDetailCustomizationTests, EmbeddedLayoutsShareOwnerRootsAndRetireHandlesTogether)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	TStrongObjectPtr<DFixedArrayDetailsTarget> Owner(NewObject<DFixedArrayDetailsTarget>());
	FAssetDetails Customization;
	std::shared_ptr<IPropertyHandle> ViewHandle, RowHandle;
	{
		const auto Parent = CreateDetailLayoutBuilder();
		Parent->ApplyCustomization(Owner.Get(), Customization);
		auto Child = Parent->CreateChildLayout();
		Child->ApplyCustomization(Owner.Get(), Customization);
		Child->AddDefaultProperties(Owner.Get());
		ViewHandle = Parent->GetProperty("Values", 1);
		EXPECT_EQ(NodeOf(ViewHandle), NodeOf(Child->GetProperty("Values", 1)));
		Parent->AddChildLayout(std::move(Child), "Child");
		const auto Fields = Tests::PropertyRows(Parent);
		ASSERT_EQ(Fields.size(), 4u);
		RowHandle = Fields[2].GetHandle();
		EXPECT_EQ(NodeOf(RowHandle), NodeOf(ViewHandle));
	}
	int32 Value = 0;
	EXPECT_EQ(ViewHandle->GetValue(Value), FPropertyAccess::Fail);
	EXPECT_EQ(RowHandle->SetValue(99), FPropertyAccess::Fail);
}

TEST(FSharedDetailCustomizationTests, DeduplicatesOnlyThePlacedObjectPropertyAndArrayIndex)
{
	using namespace Durin;
	TStrongObjectPtr<DFixedArrayDetailsTarget> First(NewObject<DFixedArrayDetailsTarget>());
	TStrongObjectPtr<DFixedArrayDetailsTarget> Second(NewObject<DFixedArrayDetailsTarget>());
	auto* Values = First->GetClass()->FindPropertyByName("Values");
	ASSERT_NE(Values, nullptr);
	const auto Layout = CreateDetailLayoutBuilder("unmatched-search");
	EXPECT_TRUE(Layout->EditCategory("Curated").AddProperty(PropertyEditor::MakePropertyHandle(*First, "Values", 1)));
	EXPECT_TRUE(Layout->ShouldDrawDefaultProperty(First.Get(), *Values, 0));
	EXPECT_FALSE(Layout->ShouldDrawDefaultProperty(First.Get(), *Values, 1));
	EXPECT_TRUE(Layout->ShouldDrawDefaultProperty(First.Get(), *Values, 2));
	EXPECT_TRUE(Layout->ShouldDrawDefaultProperty(Second.Get(), *Values, 1));
	EXPECT_EQ(Layout->GetVisibleRowCount(), 0u);
	Layout->HideCategory("Curated");
	EXPECT_FALSE(Layout->ShouldDrawDefaultProperty(First.Get(), *Values, 1));
	Layout->HideProperty(Values);
	EXPECT_FALSE(Layout->ShouldDrawDefaultProperty(First.Get(), *Values, 0));
	EXPECT_FALSE(Layout->ShouldDrawDefaultProperty(Second.Get(), *Values, 1));
	const auto IndexedSearch = CreateDetailLayoutBuilder("Values[1]");
	IndexedSearch->AddProperty(First.Get(), Values, 0, {.Label = "First Slot"});
	IndexedSearch->AddProperty(First.Get(), Values, 1, {.Label = "Second Slot"}, "Edge Blend");
	EXPECT_EQ(IndexedSearch->GetVisibleRowCount(), 1u);
	const auto Selected = Durin::Tests::PropertyRows(IndexedSearch);
	ASSERT_EQ(Selected.size(), 2u);
	EXPECT_EQ(Selected[1].Label, "Second Slot");
	EXPECT_EQ(Selected[1].GetHandle()->GetIndexInArray(), 1u);
	for (const auto& [Search, Expected] : std::array{
		std::pair{"second slot", 1u}, std::pair{"edge blend", 1u}, std::pair{"sampling", 2u},
		std::pair{"sample counts", 2u}, std::pair{"slot edge", 1u}, std::pair{"sampling sample", 2u},
		std::pair{"values[2]", 0u}, std::pair{"", 2u}})
	{
		IndexedSearch->SetSearchText(Search);
		EXPECT_EQ(IndexedSearch->GetVisibleRowCount(), Expected) << Search;
	}
}

TEST(FSharedDetailCustomizationTests, PlacesAndHidesWholeFixedArraysOrIndividualElements)
{
	using namespace Durin;
	TStrongObjectPtr<DFixedArrayDetailsTarget> First(NewObject<DFixedArrayDetailsTarget>());
	TStrongObjectPtr<DFixedArrayDetailsTarget> Second(NewObject<DFixedArrayDetailsTarget>(GetTransientPackage(), "ExternalResponseSource"));
	FAssetDetails Customization;
	auto* Property = First->GetClass()->FindPropertyByName("Values");
	ASSERT_NE(Property, nullptr);
	const auto Elements = CreateDetailLayoutBuilder();
	Elements->ApplyCustomization(First.Get(), Customization);
	const auto Whole = Elements->GetProperty("Values");
	const auto FirstElement = Elements->GetProperty("Values", 0);
	int32 Value = 0;
	EXPECT_EQ(Whole->GetValue(Value), PropertyEditor::FPropertyAccess::Fail);
	EXPECT_EQ(FirstElement->GetValue(Value), PropertyEditor::FPropertyAccess::Success);
	EXPECT_EQ(Value, 10);
	EXPECT_EQ(Whole->SetValue(99), PropertyEditor::FPropertyAccess::Fail);
	EXPECT_EQ(First->Values[0], 10);
	auto& Curated = Elements->EditCategory("Curated");
	EXPECT_FALSE(Curated.AddProperty(Elements->GetProperty("Missing")));
	EXPECT_FALSE(Curated.AddProperty(Elements->GetProperty("Values", 3)));
	EXPECT_TRUE(Curated.AddProperty(FirstElement));
	Elements->HideProperty(Elements->GetProperty("Values", 1));
	Elements->HideProperty(Elements->GetProperty("Values", 3));
	EXPECT_FALSE(Elements->ShouldDrawDefaultProperty(First.Get(), *Property, 0));
	EXPECT_FALSE(Elements->ShouldDrawDefaultProperty(First.Get(), *Property, 1));
	EXPECT_TRUE(Elements->ShouldDrawDefaultProperty(First.Get(), *Property, 2));
	Elements->AddDefaultProperties(First.Get());
	Elements->SetSearchText("Values");
	EXPECT_EQ(Elements->GetVisibleRowCount(), 2u);
	using namespace PropertyEditor;
	const auto Placed = Durin::Tests::PropertyRows(Elements);
	ASSERT_EQ(Placed.size(), 4u);
	EXPECT_EQ(Placed[1].GetHandle()->GetIndexInArray(), 0u);
	EXPECT_EQ(NodeOf(Placed[1].GetHandle()), NodeOf(FirstElement));
	EXPECT_EQ(NodeOf(Whole->AsFixedArray()->GetElement(0)), NodeOf(FirstElement));
	EXPECT_NE(NodeOf(Whole), NodeOf(FirstElement));
	EXPECT_EQ(Placed[3].GetHandle()->GetIndexInArray(), 2u);

	const auto Hidden = CreateDetailLayoutBuilder();
	Hidden->HideProperty(Whole);
	Hidden->AddDefaultProperties(First.Get());
	Hidden->AddDefaultProperties(Second.Get());
	Hidden->SetSearchText("Values");
	EXPECT_EQ(Hidden->GetVisibleRowCount(), 3u);
	EXPECT_FALSE(Hidden->ShouldDrawDefaultProperty(First.Get(), *Property, 2));

	const auto Moved = CreateDetailLayoutBuilder();
	EXPECT_TRUE(Moved->EditCategory("Curated").AddProperty(Whole));
	Moved->AddDefaultProperties(First.Get());
	Moved->SetSearchText("Values");
	EXPECT_EQ(Moved->GetVisibleRowCount(), 3u);
	const auto Group = Durin::Tests::PropertyRows(Moved);
	ASSERT_EQ(Group.size(), 4u);
	const auto Count = std::get<std::shared_ptr<FCollectionPropertyEdit>>(Group.front().Binding);
	EXPECT_EQ(Count->Read(), (Durin::PropertyEditor::FCollectionSize{3, 3}));
	EXPECT_FALSE(Count->IsEditable());
	for (uint32 Index = 0; Index < 3; ++Index)
		EXPECT_EQ(Group[Index + 1].GetHandle()->GetIndexInArray(), Index);
	Moved->HideCategory("Curated");
	EXPECT_EQ(Moved->GetVisibleRowCount(), 0u);

	const auto External = CreateDetailLayoutBuilder();
	auto& Category = External->EditCategory("Curated");
	EXPECT_FALSE(Category.AddExternalObjectProperty(*Second, "Missing"));
	EXPECT_TRUE(Category.AddExternalObjectProperty(*Second, "Values"));
	EXPECT_TRUE(External->ShouldDrawDefaultProperty(First.Get(), *Property, 2));
	EXPECT_FALSE(External->ShouldDrawDefaultProperty(Second.Get(), *Property, 2));
	External->AddDefaultProperties(First.Get());
	External->SetSearchText("ExternalResponseSource");
	EXPECT_EQ(External->GetVisibleRowCount(), 3u);
	External->SetSearchText("DFixedArrayDetailsTarget");
	EXPECT_EQ(External->GetVisibleRowCount(), 3u);
}

TEST(FSharedDetailCustomizationTests, SharedPanelKeepsSearchAndCrossObjectDefaultRows)
{
	auto* First = Durin::NewObject<Durin::DSceneComponent>();
	auto* Second = Durin::NewObject<Durin::DSceneComponent>();
	auto* Transform = First->GetClass()->FindPropertyByName("RelativeLocation");
	ASSERT_NE(Transform, nullptr);
	const auto Count = [&] {
		const auto Layout = Durin::CreateDetailLayoutBuilder("RelativeLocation");
		Layout->ApplyRegisteredCustomizations(First);
		Layout->AddDefaultProperties(First);
		return Layout->GetVisibleRowCount();
	};
	EXPECT_EQ(Count(), 1u);
	class FTestLayout final : public Durin::IDetailCustomization
	{
	public:
		auto CustomizeDetails(Durin::IDetailLayoutBuilder& Builder) -> void override { DeclareRows(Builder); }
		std::function<void(Durin::IDetailLayoutBuilder&)> DeclareRows;
	};
	const auto Layout = std::make_shared<FTestLayout>();
	FRegistration Registration{Durin::FDetailCustomizationRegistry::Get().RegisterDetailCustomization(First->GetClass(), Layout)};
	EXPECT_TRUE(Registration.Handle);
	Layout->DeclareRows = [](auto& Builder) {
		EXPECT_TRUE(Builder.EditCategory("Curated").AddProperty(Builder.GetProperty("RelativeLocation")));
	};
	EXPECT_EQ(Count(), 1u);
	Layout->DeclareRows = [Second](auto& Builder) {
		const auto Handle = Durin::PropertyEditor::MakePropertyHandle(*Second, "RelativeLocation");
		EXPECT_TRUE(Builder.EditCategory("Curated").AddProperty(Handle));
	};
	EXPECT_EQ(Count(), 2u);
	Layout->DeclareRows = [](auto& Builder) { Builder.HideProperty(Builder.GetProperty("RelativeLocation")); };
	EXPECT_EQ(Count(), 0u);
	Durin::MarkObjectHierarchyAsGarbage(First);
	Durin::MarkObjectHierarchyAsGarbage(Second);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FSharedDetailCustomizationTests, DefaultsShareCategoriesAndRemainIdempotent)
{
	auto* Component = Durin::NewObject<Durin::DSceneComponent>();
	auto* Transform = Component->GetClass()->FindPropertyByName("RelativeLocation");
	auto* World = Component->GetClass()->FindPropertyByName("ComponentToWorld");
	ASSERT_NE(Transform, nullptr);
	ASSERT_NE(World, nullptr);
	const auto Layout = Durin::CreateDetailLayoutBuilder("Transform");
	Layout->EditCategory("Transform").AddCustomRow("Status");
	Layout->AddDefaultProperties(Component);
	EXPECT_EQ(Layout->GetVisibleRowCount(), 4u);
	EXPECT_TRUE(Layout->IsDefaultPropertySuppressed(Component, *Transform, 0));
	EXPECT_FALSE(World->HasAnyPropertyFlags(Durin::EPropertyFlags::Edit));
	EXPECT_FALSE(Layout->IsDefaultPropertySuppressed(Component, *World, 0));
	Layout->AddDefaultProperties(Component);
	EXPECT_EQ(Layout->GetVisibleRowCount(), 4u);
	Layout->HideCategory("Transform");
	EXPECT_EQ(Layout->GetVisibleRowCount(), 0u);
	const auto Authored = Durin::CreateDetailLayoutBuilder();
	Authored->AddDefaultProperties(Component, false);
	EXPECT_EQ(Authored->GetVisibleRowCount(), 3u);
	const auto Hidden = Durin::CreateDetailLayoutBuilder();
	Hidden->HideProperty(Transform);
	Hidden->AddDefaultProperties(Component, false);
	EXPECT_EQ(Hidden->GetVisibleRowCount(), 2u);
	const auto Replacement = Durin::CreateDetailLayoutBuilder("Rotation");
	Replacement->AddProperty(Component, Transform, 0, {.Label = "Transform"}, "Location Rotation Scale");
	Replacement->HideProperty(Transform);
	Replacement->ReplaceDefaultProperties();
	Replacement->AddDefaultProperties(Component, false);
	EXPECT_EQ(Replacement->GetVisibleRowCount(), 1u);
	Replacement->SetSearchText("");
	EXPECT_EQ(Replacement->GetVisibleRowCount(), 1u);
	const auto WorldSearch = Durin::CreateDetailLayoutBuilder("ComponentToWorld");
	WorldSearch->AddDefaultProperties(Component);
	EXPECT_EQ(WorldSearch->GetVisibleRowCount(), 0u);
	WorldSearch->AddProperty(Component, World, 0, {.Label = "World Space"});
	WorldSearch->SetSearchText("location rotation scale");
	EXPECT_EQ(WorldSearch->GetVisibleRowCount(), 1u);
	Durin::MarkObjectHierarchyAsGarbage(Component);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FSharedDetailCustomizationTests, CachedRowsFollowDeclarationsAndCategoryLabelChanges)
{
	const auto Layout = Durin::CreateDetailLayoutBuilder("Matching Label");
	auto& Category = Layout->EditCategory("Controls", "Matching Label");
	Category.AddCustomRow("unrelated");
	EXPECT_EQ(Layout->GetVisibleRowCount(), 1u);
	Layout->EditCategory("Controls", "Other Label");
	EXPECT_EQ(Layout->GetVisibleRowCount(), 0u);
	for (uint32 Index = 0; Index < 128; ++Index)
	{
		Category.AddCustomRow("Matching Label");
		EXPECT_EQ(Layout->GetVisibleRowCount(), Index + 1);
	}
	Layout->EditCategory("Controls", "Matching Label");
	EXPECT_EQ(Layout->GetVisibleRowCount(), 129u);
	Layout->HideCategory("Controls");
	EXPECT_EQ(Layout->GetVisibleRowCount(), 0u);
}

TEST(FSharedDetailCustomizationTests, NestedCategoryPathsFilterAndHideSubtrees)
{
	const auto Layout = Durin::CreateDetailLayoutBuilder();
	auto& Shadows = Layout->EditCategory("Rendering|Shadows");
	Shadows.AddCustomRow("Depth Bias");
	Layout->EditCategory("Rendering|Shadows|Quality", "Shadow Quality").AddCustomRow("Samples");
	Layout->EditCategory("Rendering|Lighting").AddCustomRow("Exposure");
	Layout->EditCategory("Audio|Shadows").AddCustomRow("Sound");
	Layout->EditCategory("Rendering", "Visual Settings");
	EXPECT_EQ(&Shadows, &Layout->EditCategory("Rendering|Shadows"));
	Layout->SetSearchText("visual settings");
	EXPECT_EQ(Layout->GetVisibleRowCount(), 3u);
	Layout->SetSearchText("rendering|shadows");
	EXPECT_EQ(Layout->GetVisibleRowCount(), 2u);
	Layout->SetSearchText("samples");
	EXPECT_EQ(Layout->GetVisibleRowCount(), 1u);
	Layout->HideCategory("Rendering|Shadows");
	EXPECT_EQ(Layout->GetVisibleRowCount(), 0u);
	EXPECT_TRUE(Layout->IsCategoryHidden("Rendering|Shadows|Quality"));
	EXPECT_FALSE(Layout->IsCategoryHidden("Rendering|ShadowsExtra"));
	Layout->SetSearchText("");
	EXPECT_EQ(Layout->GetVisibleRowCount(), 2u);
	Layout->HideCategory("Rendering");
	EXPECT_EQ(Layout->GetVisibleRowCount(), 1u);
}
