#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/DetailCustomizationRegistry.h"
#include "PropertyEditor/PropertyHandle.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "Texture/Texture2D.h"
#include "DObject/DurinPropertyTypes.h"
#include "Components/SceneComponent.h"
#include "Components/PointLightComponent.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "PropertyEditor/DetailPanel.h"
#include "MonaImGui.h"
#include "ThirdParty/ImGui/imgui_internal.h"
#include "Widgets/MonaImGuiPropertyTable.h"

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
			Layout.AddCustomRow("Asset", [](auto&, const auto&) { return false; });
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

TEST(FSharedDetailCustomizationTests, DeduplicatesOnlyThePlacedObjectPropertyAndArrayIndex)
{
	using namespace Durin;
	TStrongObjectPtr<DFixedArrayDetailsTarget> First(NewObject<DFixedArrayDetailsTarget>());
	TStrongObjectPtr<DFixedArrayDetailsTarget> Second(NewObject<DFixedArrayDetailsTarget>());
	auto* Values = First->GetClass()->FindPropertyByName("Values");
	ASSERT_NE(Values, nullptr);
	FDetailLayoutBuilder Layout("unmatched-search");
	EXPECT_TRUE(Layout.EditCategory("Curated").AddProperty(PropertyEditor::MakePropertyHandle(*First, "Values", 1)));
	EXPECT_TRUE(Layout.ShouldDrawDefaultProperty(First.Get(), *Values, 0));
	EXPECT_FALSE(Layout.ShouldDrawDefaultProperty(First.Get(), *Values, 1));
	EXPECT_TRUE(Layout.ShouldDrawDefaultProperty(First.Get(), *Values, 2));
	EXPECT_TRUE(Layout.ShouldDrawDefaultProperty(Second.Get(), *Values, 1));
	EXPECT_EQ(Layout.GetVisibleRowCount(), 0u);
	Layout.HideCategory("Curated");
	EXPECT_FALSE(Layout.ShouldDrawDefaultProperty(First.Get(), *Values, 1));
	Layout.HideProperty(Values);
	EXPECT_FALSE(Layout.ShouldDrawDefaultProperty(First.Get(), *Values, 0));
	EXPECT_FALSE(Layout.ShouldDrawDefaultProperty(Second.Get(), *Values, 1));
	FDetailLayoutBuilder IndexedSearch("Values[1]");
	IndexedSearch.AddProperty(First.Get(), Values, 0, {.Label = "First Slot"});
	IndexedSearch.AddProperty(First.Get(), Values, 1, {.Label = "Second Slot"}, "Edge Blend");
	EXPECT_EQ(IndexedSearch.GetVisibleRowCount(), 1u);
	const auto Selected = PropertyEditor::BuildVisiblePropertyRows(IndexedSearch);
	ASSERT_EQ(Selected.size(), 2u);
	EXPECT_EQ(Selected[1].Label, "Second Slot");
	EXPECT_EQ(Selected[1].GetHandle()->GetIndexInArray(), 1u);
	for (const auto& [Search, Expected] : std::array{
		std::pair{"second slot", 1u}, std::pair{"edge blend", 1u}, std::pair{"sampling", 2u},
		std::pair{"sample counts", 2u}, std::pair{"slot edge", 1u}, std::pair{"sampling sample", 2u},
		std::pair{"values[2]", 0u}, std::pair{"", 2u}})
	{
		IndexedSearch.SetSearchText(Search);
		EXPECT_EQ(IndexedSearch.GetVisibleRowCount(), Expected) << Search;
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
	FDetailLayoutBuilder Elements;
	Elements.ApplyCustomization(First.Get(), Customization);
	const auto Whole = Elements.GetProperty("Values");
	const auto FirstElement = Elements.GetProperty("Values", 0);
	int32 Value = 0;
	EXPECT_EQ(Whole->GetValue(Value), PropertyEditor::FPropertyAccess::Fail);
	EXPECT_EQ(FirstElement->GetValue(Value), PropertyEditor::FPropertyAccess::Success);
	EXPECT_EQ(Value, 10);
	EXPECT_EQ(Whole->SetValue(99), PropertyEditor::FPropertyAccess::Fail);
	EXPECT_EQ(First->Values[0], 10);
	auto& Curated = Elements.EditCategory("Curated");
	EXPECT_FALSE(Curated.AddProperty(Elements.GetProperty("Missing")));
	EXPECT_FALSE(Curated.AddProperty(Elements.GetProperty("Values", 3)));
	EXPECT_TRUE(Curated.AddProperty(FirstElement));
	Elements.HideProperty(Elements.GetProperty("Values", 1));
	Elements.HideProperty(Elements.GetProperty("Values", 3));
	EXPECT_FALSE(Elements.ShouldDrawDefaultProperty(First.Get(), *Property, 0));
	EXPECT_FALSE(Elements.ShouldDrawDefaultProperty(First.Get(), *Property, 1));
	EXPECT_TRUE(Elements.ShouldDrawDefaultProperty(First.Get(), *Property, 2));
	Elements.AddDefaultProperties(First.Get());
	Elements.SetSearchText("Values");
	EXPECT_EQ(Elements.GetVisibleRowCount(), 2u);
	using namespace PropertyEditor;
	const auto Placed = BuildVisiblePropertyRows(Elements);
	ASSERT_EQ(Placed.size(), 4u);
	EXPECT_EQ(Placed[1].GetHandle()->GetIndexInArray(), 0u);
	EXPECT_EQ(Placed[3].GetHandle()->GetIndexInArray(), 2u);

	FDetailLayoutBuilder Hidden;
	Hidden.HideProperty(Whole);
	Hidden.AddDefaultProperties(First.Get());
	Hidden.AddDefaultProperties(Second.Get());
	Hidden.SetSearchText("Values");
	EXPECT_EQ(Hidden.GetVisibleRowCount(), 3u);
	EXPECT_FALSE(Hidden.ShouldDrawDefaultProperty(First.Get(), *Property, 2));

	FDetailLayoutBuilder Moved;
	EXPECT_TRUE(Moved.EditCategory("Curated").AddProperty(Whole));
	Moved.AddDefaultProperties(First.Get());
	Moved.SetSearchText("Values");
	EXPECT_EQ(Moved.GetVisibleRowCount(), 3u);
	const auto Group = BuildVisiblePropertyRows(Moved);
	ASSERT_EQ(Group.size(), 4u);
	const auto Count = std::get<std::shared_ptr<FCollectionPropertyEdit>>(Group.front().Binding);
	EXPECT_EQ(Count->Read(), (Durin::PropertyEditor::FCollectionSize{3, 3}));
	EXPECT_FALSE(Count->IsEditable());
	for (uint32 Index = 0; Index < 3; ++Index)
		EXPECT_EQ(Group[Index + 1].GetHandle()->GetIndexInArray(), Index);
	Moved.HideCategory("Curated");
	EXPECT_EQ(Moved.GetVisibleRowCount(), 0u);

	FDetailLayoutBuilder External;
	auto& Category = External.EditCategory("Curated");
	EXPECT_FALSE(Category.AddExternalObjectProperty(*Second, "Missing"));
	EXPECT_TRUE(Category.AddExternalObjectProperty(*Second, "Values"));
	EXPECT_TRUE(External.ShouldDrawDefaultProperty(First.Get(), *Property, 2));
	EXPECT_FALSE(External.ShouldDrawDefaultProperty(Second.Get(), *Property, 2));
	External.AddDefaultProperties(First.Get());
	External.SetSearchText("ExternalResponseSource");
	EXPECT_EQ(External.GetVisibleRowCount(), 3u);
	External.SetSearchText("DFixedArrayDetailsTarget");
	EXPECT_EQ(External.GetVisibleRowCount(), 3u);
}

TEST(FSharedDetailCustomizationTests, SharedPanelKeepsSearchAndCrossObjectDefaultRows)
{
	auto* First = Durin::NewObject<Durin::DSceneComponent>();
	auto* Second = Durin::NewObject<Durin::DSceneComponent>();
	auto* Transform = First->GetClass()->FindPropertyByName("RelativeLocation");
	ASSERT_NE(Transform, nullptr);
	ImGuiContext* ImContext = ImGui::CreateContext();
	ASSERT_NE(ImContext, nullptr);
	ImGui::GetIO().DisplaySize = {1000.0f, 800.0f};
	ImGui::GetIO().IniFilename = nullptr;
	ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
	ImGui::GetIO().Fonts->Build();
	ImGui::NewFrame();
	ImGui::SetNextWindowSize({800.0f, 700.0f});
	ImGui::Begin("Shared Details Panel Test");
	const auto View = Durin::CreateDetailView();
	View->SetObject(First);
	const auto Baseline = View->Draw({},
		{.SearchText = "RelativeLocation", .PropertyTableId = "Baseline"});
	EXPECT_TRUE(Baseline.bOwnerReady);
	EXPECT_TRUE(Baseline.bTableDrawn);
	EXPECT_EQ(Baseline.VisibleRowCount, 1u);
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
	const auto Placed = View->Draw({}, {.SearchText = "RelativeLocation", .PropertyTableId = "Placed"});
	EXPECT_EQ(Placed.VisibleRowCount, 1u);
	Layout->DeclareRows = [Second](auto& Builder) {
		const auto Handle = Durin::PropertyEditor::MakePropertyHandle(*Second, "RelativeLocation");
		EXPECT_TRUE(Builder.EditCategory("Curated").AddProperty(Handle));
	};
	const auto External = View->Draw({}, {.SearchText = "RelativeLocation", .PropertyTableId = "External"});
	EXPECT_EQ(External.VisibleRowCount, 2u);
	Layout->DeclareRows = [](auto& Builder) { Builder.HideProperty(Builder.GetProperty("RelativeLocation")); };
	const auto Hidden = View->Draw({}, {.SearchText = "RelativeLocation", .PropertyTableId = "Hidden"});
	EXPECT_EQ(Hidden.VisibleRowCount, 0u);
	ImGui::End();
	ImGui::Render();
	ImGui::DestroyContext(ImContext);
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
	Durin::FDetailLayoutBuilder Layout("Transform");
	Layout.EditCategory("Transform").AddCustomRow("Status", [](auto&, const auto&) { return false; });
	Layout.AddDefaultProperties(Component);
	EXPECT_EQ(Layout.GetVisibleRowCount(), 4u);
	EXPECT_TRUE(Layout.IsDefaultPropertySuppressed(Component, *Transform, 0));
	EXPECT_FALSE(World->HasAnyPropertyFlags(Durin::EPropertyFlags::Edit));
	EXPECT_FALSE(Layout.IsDefaultPropertySuppressed(Component, *World, 0));
	Layout.AddDefaultProperties(Component);
	EXPECT_EQ(Layout.GetVisibleRowCount(), 4u);
	Layout.HideCategory("Transform");
	EXPECT_EQ(Layout.GetVisibleRowCount(), 0u);
	Durin::FDetailLayoutBuilder Authored;
	Authored.AddDefaultProperties(Component, false);
	EXPECT_EQ(Authored.GetVisibleRowCount(), 3u);
	Durin::FDetailLayoutBuilder Hidden;
	Hidden.HideProperty(Transform);
	Hidden.AddDefaultProperties(Component, false);
	EXPECT_EQ(Hidden.GetVisibleRowCount(), 2u);
	Durin::FDetailLayoutBuilder Replacement("Rotation");
	Replacement.AddProperty(Component, Transform, 0, {.Label = "Transform"}, "Location Rotation Scale");
	Replacement.HideProperty(Transform);
	Replacement.ReplaceDefaultProperties();
	Replacement.AddDefaultProperties(Component, false);
	EXPECT_EQ(Replacement.GetVisibleRowCount(), 1u);
	Replacement.SetSearchText("");
	EXPECT_EQ(Replacement.GetVisibleRowCount(), 1u);
	Durin::FDetailLayoutBuilder WorldSearch("ComponentToWorld");
	WorldSearch.AddDefaultProperties(Component);
	EXPECT_EQ(WorldSearch.GetVisibleRowCount(), 0u);
	WorldSearch.AddProperty(Component, World, 0, {.Label = "World Space"});
	WorldSearch.SetSearchText("location rotation scale");
	EXPECT_EQ(WorldSearch.GetVisibleRowCount(), 1u);
	Durin::MarkObjectHierarchyAsGarbage(Component);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FSharedDetailCustomizationTests, CachedRowsFollowDeclarationsAndCategoryLabelChanges)
{
	Durin::FDetailLayoutBuilder Layout("Matching Label");
	auto& Category = Layout.EditCategory("Controls", "Matching Label");
	Category.AddCustomRow("unrelated", [](auto&, const auto&) { return false; });
	EXPECT_EQ(Layout.GetVisibleRowCount(), 1u);
	Layout.EditCategory("Controls", "Other Label");
	EXPECT_EQ(Layout.GetVisibleRowCount(), 0u);
	for (uint32 Index = 0; Index < 128; ++Index)
	{
		Category.AddCustomRow("Matching Label", [](auto&, const auto&) { return false; });
		EXPECT_EQ(Layout.GetVisibleRowCount(), Index + 1);
	}
	Layout.EditCategory("Controls", "Matching Label");
	EXPECT_EQ(Layout.GetVisibleRowCount(), 129u);
	Layout.HideCategory("Controls");
	EXPECT_EQ(Layout.GetVisibleRowCount(), 0u);
}

TEST(FSharedDetailCustomizationTests, NestedCategoryPathsFilterAndHideSubtrees)
{
	Durin::FDetailLayoutBuilder Layout;
	const auto Draw = [](auto&, const auto&) { return false; };
	auto& Shadows = Layout.EditCategory("Rendering|Shadows");
	Shadows.AddCustomRow("Depth Bias", Draw);
	Layout.EditCategory("Rendering|Shadows|Quality", "Shadow Quality").AddCustomRow("Samples", Draw);
	Layout.EditCategory("Rendering|Lighting").AddCustomRow("Exposure", Draw);
	Layout.EditCategory("Audio|Shadows").AddCustomRow("Sound", Draw);
	Layout.EditCategory("Rendering", "Visual Settings");
	EXPECT_EQ(&Shadows, &Layout.EditCategory("Rendering|Shadows"));
	Layout.SetSearchText("visual settings");
	EXPECT_EQ(Layout.GetVisibleRowCount(), 3u);
	Layout.SetSearchText("rendering|shadows");
	EXPECT_EQ(Layout.GetVisibleRowCount(), 2u);
	Layout.SetSearchText("samples");
	EXPECT_EQ(Layout.GetVisibleRowCount(), 1u);
	Layout.HideCategory("Rendering|Shadows");
	EXPECT_EQ(Layout.GetVisibleRowCount(), 0u);
	EXPECT_TRUE(Layout.IsCategoryHidden("Rendering|Shadows|Quality"));
	EXPECT_FALSE(Layout.IsCategoryHidden("Rendering|ShadowsExtra"));
	Layout.SetSearchText("");
	EXPECT_EQ(Layout.GetVisibleRowCount(), 2u);
	Layout.HideCategory("Rendering");
	EXPECT_EQ(Layout.GetVisibleRowCount(), 1u);
}

TEST(FSharedDetailCustomizationTests, NestedCategoryDrawingKeepsSiblingOrderAndRestoresCollapseAfterSearch)
{
	std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ImContext(ImGui::CreateContext(), &ImGui::DestroyContext);
	ASSERT_NE(ImContext, nullptr);
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {800.0f, 600.0f};
	IO.IniFilename = nullptr;
	IO.DeltaTime = 1.0f / 60.0f;
	IO.Fonts->Build();
	Durin::FDetailLayoutBuilder Layout;
	Durin::FPropertyView View;
	std::vector<int> Drawn;
	const auto Add = [&](std::string_view Path, int Row, Durin::FDetailRowSearchKeywords DynamicKeywords = {}) {
		Layout.EditCategory(Path).AddCustomRow("", [&, Row](auto&, const auto&) {
			Drawn.push_back(Row);
			return Row == 3;
		}, std::move(DynamicKeywords));
	};
	Add("Rendering|Shadows|Quality", 3, [] { return std::string("Samples"); });
	Add("Rendering|Lighting", 2);
	Add("Rendering", 1);
	Add("Audio|Shadows", 4);
	Layout.EditCategory("Rendering").SetSortOrder(-2);
	Layout.EditCategory("Rendering|Shadows").SetSortOrder(-1);
	Layout.EditCategory("Rendering").SetInitiallyCollapsed(true);
	const auto DrawFrame = [&] {
		Drawn.clear();
		bool bChanged = false;
		ImGui::NewFrame();
		ImGui::SetNextWindowSize({600.0f, 400.0f});
		ImGui::Begin("Nested Categories");
		if (Durin::MonaImGui::PropertyEdit::BeginTable("NestedRows"))
		{
			bChanged = Layout.DrawRows(View, {}).bChanged;
			Durin::MonaImGui::PropertyEdit::EndTable();
		}
		ImGui::End();
		ImGui::EndFrame();
		return bChanged;
	};
	EXPECT_FALSE(DrawFrame());
	EXPECT_EQ(Drawn, (std::vector{4}));
	Layout.SetSearchText("Rendering");
	EXPECT_TRUE(DrawFrame());
	EXPECT_EQ(Drawn, (std::vector{1, 3, 2}));
	Layout.SetSearchText("Rendering|Shadows|Quality");
	EXPECT_TRUE(DrawFrame());
	EXPECT_EQ(Drawn, (std::vector{3}));
	Layout.SetSearchText("Samples");
	EXPECT_TRUE(DrawFrame());
	EXPECT_EQ(Drawn, (std::vector{3}));
	Layout.SetSearchText("");
	EXPECT_FALSE(DrawFrame());
	EXPECT_EQ(Drawn, (std::vector{4}));
}

TEST(FSharedDetailCustomizationTests, DeferredTargetsPreserveDragReleaseEscapeAndUndoRedo)
{
	auto* Light = Durin::NewObject<Durin::DPointLightComponent>();
	auto* Intensity = Light->GetClass()->FindPropertyByName("Intensity");
	ASSERT_NE(Intensity, nullptr);
	std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ImContext(ImGui::CreateContext(), &ImGui::DestroyContext);
	ASSERT_NE(ImContext, nullptr);
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {800.0f, 600.0f};
	IO.IniFilename = nullptr;
	IO.DeltaTime = 1.0f / 60.0f;
	IO.Fonts->Build();
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	Durin::FPropertyView View;
	const Durin::FPropertyViewContext Context{};
	ASSERT_TRUE(View.HandleOwnerContext(Context, Light));
	ImVec2 Center;
	const auto Draw = [&](float ScrollY = 0.0f) {
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({0.0f, 0.0f});
		ImGui::SetNextWindowSize({600.0f, 300.0f});
		ImGui::SetNextWindowScroll({-1.0f, ScrollY});
		ImGui::Begin("Deferred Targets", nullptr, ImGuiWindowFlags_NoTitleBar);
		if (Durin::MonaImGui::PropertyEdit::BeginTable("DeferredRows"))
		{
			View.EditProperty(Context, Light, Intensity, 0, {.Label = "Intensity"});
			const ImVec2 Min = ImGui::GetItemRectMin();
			const ImVec2 Max = ImGui::GetItemRectMax();
			Center = {(Min.x + Max.x) * 0.5f, (Min.y + Max.y) * 0.5f};
			Durin::MonaImGui::PropertyEdit::EndTable();
		}
		ImGui::Dummy({0.0f, 700.0f});
		ImGui::End();
		View.EndInteractionFrame(Context);
		ImGui::EndFrame(); // Exercise widgets without rendering or a GPU backend.
	};
	const auto Value = [&] { return *Intensity->ContainerPtrToValuePtr<float>(Light); };
	const float Original = Value();
	Draw(); Draw();
	EXPECT_FALSE(View.IsEditing());
	const auto Drag = [&](float Distance) {
		IO.AddMousePosEvent(Center.x, Center.y); Draw();
		IO.AddMouseButtonEvent(ImGuiMouseButton_Left, true); Draw();
		IO.AddMousePosEvent(Center.x + Distance, Center.y); Draw(); Draw();
	};
	Drag(50.0f);
	ASSERT_TRUE(View.IsEditing());
	ASSERT_NE(Value(), Original);
	Draw(420.0f);
	EXPECT_LT(Center.y, 0.0f);
	EXPECT_TRUE(View.IsEditing());
	IO.AddMouseButtonEvent(ImGuiMouseButton_Left, false); Draw(420.0f); Draw();
	EXPECT_FALSE(View.IsEditing());
	const float Committed = Value();
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Value(), Original);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Value(), Committed);
	for (uint32 Frame = 0; Frame < 30; ++Frame) Draw(); // Avoid double-click text entry.
	Drag(40.0f);
	ASSERT_TRUE(View.IsEditing());
	const float BeforeEscape = Value();
	IO.AddKeyEvent(ImGuiKey_Escape, true); Draw();
	EXPECT_FALSE(View.IsEditing());
	EXPECT_EQ(Value(), BeforeEscape);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Value(), Committed);
	IO.AddKeyEvent(ImGuiKey_Escape, false);
	IO.AddMouseButtonEvent(ImGuiMouseButton_Left, false); Draw();
	Transactions->Reset();
	Durin::MarkObjectHierarchyAsGarbage(Light);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FSharedDetailCustomizationTests, ClippedFramedRowsPreserveTableGeometry)
{
	using namespace Durin;
	TStrongObjectPtr<DPointLightComponent> Light(NewObject<DPointLightComponent>());
	auto* Intensity = Light->GetClass()->FindPropertyByName("Intensity");
	auto* Location = Light->GetClass()->FindPropertyByName("RelativeLocation");
	ASSERT_NE(Intensity, nullptr);
	ASSERT_NE(Location, nullptr);
	std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ImContext(ImGui::CreateContext(), &ImGui::DestroyContext);
	ASSERT_NE(ImContext, nullptr);
	ImGui::GetIO().DisplaySize = {800.0f, 600.0f};
	ImGui::GetIO().IniFilename = nullptr;
	ImGui::GetIO().Fonts->Build();
	ImGui::GetStyle().FramePadding.y = 3.25f;
	ImGui::GetStyle().ItemSpacing.y = 4.5f;
	FPropertyView View;
	const auto Draw = [&](float ScrollY, bool bCaptureAllRows) {
		std::vector<float> RowPositions;
		int Skipped = 0;
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({0.0f, 0.0f});
		ImGui::SetNextWindowSize({600.0f, 200.0f});
		ImGui::SetNextWindowScroll({-1.0f, ScrollY});
		ImGui::Begin("Clipped Details Rows", nullptr, ImGuiWindowFlags_NoTitleBar);
		if (bCaptureAllRows) ImGui::OpenPopup("KeepRowsSubmitted");
		if (MonaImGui::PropertyEdit::BeginTable("Rows", {.CellPadding = {1.0f, 1.25f}}))
		{
			const float StartY = ImGui::GetCursorScreenPos().y;
			for (int Index = 0; Index < 60; ++Index)
			{
				ImGui::PushID(Index);
				FProperty* Property = Index % 2 ? Location : Intensity;
				const char* Label = Index % 3 ? "Value" : "Two\nLines";
				View.EditProperty({}, Light.Get(), Property, 0, {.Label = Label});
				const ImGuiTable* Table = ImGui::GetCurrentTable();
				RowPositions.push_back(Table->RowPosY1 - StartY);
				if (Table->CurrentColumn < 0)
				{
					EXPECT_NE(Index % 3, 0);
					EXPECT_EQ(Property, Intensity);
					++Skipped;
				}
				ImGui::PopID();
			}
			MonaImGui::PropertyEdit::EndTable();
			RowPositions.push_back(ImGui::GetCursorScreenPos().y - StartY);
		}
		if (bCaptureAllRows) ImGui::ClosePopupToLevel(0, false);
		ImGui::End();
		ImGui::EndFrame();
		return std::pair{RowPositions, Skipped};
	};
	for (int Frame = 0; Frame < 4; ++Frame) Draw(0.0f, false);
	for (const float ScrollY : {0.0f, 420.0f})
	{
		const auto [Reference, ReferenceSkipped] = Draw(ScrollY, true);
		const auto [Clipped, ClippedSkipped] = Draw(ScrollY, false);
		EXPECT_EQ(ReferenceSkipped, 0);
		EXPECT_GT(ClippedSkipped, 0);
		EXPECT_EQ(Reference, Clipped);
	}
}

TEST(FSharedDetailCustomizationTests, LazyTooltipBuildsOnlyAfterLabelHover)
{
	std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> ImContext(ImGui::CreateContext(), &ImGui::DestroyContext);
	ASSERT_NE(ImContext, nullptr);
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {800.0f, 600.0f};
	IO.IniFilename = nullptr;
	IO.DeltaTime = 0.1f;
	IO.Fonts->Build();
	uint32 Builds = 0;
	const Durin::MonaImGui::PropertyEdit::FLabelTooltip Tooltip(&Builds, [](const void* Context) {
		++*const_cast<uint32*>(static_cast<const uint32*>(Context));
		return std::string("Current metadata");
	});
	const auto Draw = [&] {
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({0.0f, 0.0f});
		ImGui::SetNextWindowSize({300.0f, 200.0f});
		ImGui::Begin("Lazy Tooltip", nullptr, ImGuiWindowFlags_NoTitleBar);
		ImGui::SetCursorScreenPos({40.0f, 40.0f});
		ImGui::TextUnformatted("Label");
		Durin::MonaImGui::PropertyEdit::ShowLabelTooltip(Tooltip);
		ImGui::End(); ImGui::EndFrame();
	};
	IO.AddMousePosEvent(700.0f, 500.0f);
	for (uint32 Frame = 0; Frame < 10; ++Frame) Draw();
	EXPECT_EQ(Builds, 0u);
	IO.AddMousePosEvent(45.0f, 45.0f);
	for (uint32 Frame = 0; Frame < 10; ++Frame) Draw();
	EXPECT_GT(Builds, 0u);
	const uint32 HoverBuilds = Builds;
	IO.AddMousePosEvent(700.0f, 500.0f); Draw();
	EXPECT_EQ(Builds, HoverBuilds);
}
