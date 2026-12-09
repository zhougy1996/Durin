#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/DetailCustomizationRegistry.h"
#include "DObject/Class.h"
#include "DObject/ObjectLifecycle.h"
#include "Texture/Texture2D.h"
#include "EngineTestSupport.h"
#include "DObject/DurinPropertyTypes.h"
#include "Components/SceneComponent.h"
#include "Components/PointLightComponent.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "PropertyEditor/DetailPanel.h"
#include "MonaImGui.h"
#include "Widgets/MonaImGuiPropertyTable.h"

#include <gtest/gtest.h>

namespace
{
	// Records asset dispatch through the host-independent customization interface.
	class FAssetDetails final : public Durin::IDetailCustomization
	{
	public:
		explicit FAssetDetails(bool bAddProperty = false) : bAddProperty(bAddProperty) {}
		auto CustomizeDetails(Durin::IDetailLayoutBuilder& Layout) -> void override
		{
			Object = Layout.GetObject();
			Host = Layout.GetHostContext();
			if (bAddProperty)
				Layout.EditCategory("Texture", "Texture Settings").AddProperty(Object,
					Object->GetClass()->FindPropertyByName("bSRGB"));
			else Layout.AddCustomRow("Asset", [](auto&, const auto&) { return false; });
		}
		bool bAddProperty;
		Durin::DObject* Object = nullptr;
		Durin::IDetailHostContext* Host = nullptr;
	};

	// Unregisters the shared entry even when a test assertion exits early.
	struct FRegistration
	{
		Durin::FDetailCustomizationHandle Handle;
		~FRegistration() { if (Handle) Durin::FDetailCustomizationRegistry::Get().Unregister(Handle); }
	};
}

TEST(FSharedDetailCustomizationTests, CustomizesTextureAssetWithoutLevelEditorHost)
{
	InitializeDObjectSystem();
	auto* Texture = Durin::NewObject<Durin::DTexture2D>();
	ASSERT_NE(Texture, nullptr);
	auto* Property = Texture->GetClass()->FindPropertyByName("bSRGB");
	ASSERT_NE(Property, nullptr);
	auto Details = std::make_shared<FAssetDetails>(true);
	FRegistration Registration{Durin::FDetailCustomizationRegistry::Get().RegisterDetailCustomization(Texture->GetClass(), Details)};
	ASSERT_TRUE(Registration.Handle);
	Durin::FDetailLayoutBuilder Layout("Texture Settings");
	Layout.ApplyRegisteredCustomizations(Texture);
	EXPECT_EQ(Details->Object, Texture);
	EXPECT_EQ(Details->Host, nullptr);
	EXPECT_EQ(Layout.GetVisibleRowCount(), 1u);
	EXPECT_FALSE(Layout.IsPropertyHidden(*Property));
	EXPECT_TRUE(Layout.IsDefaultPropertyPlaced(Texture, *Property, 0));
	Durin::MarkObjectHierarchyAsGarbage(Texture);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FSharedDetailCustomizationTests, ResolvesAssetInheritanceAndRejectsStaleHandles)
{
	InitializeDObjectSystem();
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
	InitializeDObjectSystem();
	auto* First = Durin::NewObject<Durin::DTexture2D>();
	auto* Second = Durin::NewObject<Durin::DTexture2D>();
	// A synthetic descriptor exercises fixed-array placement without touching object storage.
	Durin::FNumericProperty Values(Durin::FFieldVariant(First->GetClass()), Durin::FName("Values"),
		Durin::EObjectFlags::Transient, Durin::EPropertyFlags::Edit, 3, 0, sizeof(int32),
		Durin::DurinCodeGen::EPropertyGenFlags::Int32, nullptr);
	Durin::FDetailLayoutBuilder Layout("unmatched-search");
	Layout.EditCategory("Curated").AddProperty(First, &Values, 1);
	EXPECT_FALSE(Layout.IsPropertyHidden(Values));
	EXPECT_TRUE(Layout.ShouldDrawDefaultProperty(First, Values, 0));
	EXPECT_FALSE(Layout.ShouldDrawDefaultProperty(First, Values, 1));
	EXPECT_TRUE(Layout.ShouldDrawDefaultProperty(First, Values, 2));
	EXPECT_TRUE(Layout.ShouldDrawDefaultProperty(Second, Values, 1));
	EXPECT_EQ(Layout.GetVisibleRowCount(), 0u);
	Layout.HideCategory("Curated");
	EXPECT_FALSE(Layout.ShouldDrawDefaultProperty(First, Values, 1));
	Layout.HideProperty(&Values);
	EXPECT_FALSE(Layout.ShouldDrawDefaultProperty(First, Values, 0));
	EXPECT_FALSE(Layout.ShouldDrawDefaultProperty(Second, Values, 1));
	Durin::FDetailLayoutBuilder IndexedSearch("Values[1]");
	IndexedSearch.AddProperty(First, &Values, 0, {.Label = "First Slot"});
	IndexedSearch.AddProperty(First, &Values, 1, {.Label = "Second Slot"});
	EXPECT_EQ(IndexedSearch.GetVisibleRowCount(), 1u);
	Durin::MarkObjectHierarchyAsGarbage(First);
	Durin::MarkObjectHierarchyAsGarbage(Second);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FSharedDetailCustomizationTests, SharedPanelKeepsSearchAndCrossObjectDefaultRows)
{
	InitializeDObjectSystem();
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
	Layout->DeclareRows = [&](auto& Builder) { Builder.EditCategory("Curated").AddProperty(First, Transform); };
	const auto Placed = View->Draw({}, {.SearchText = "RelativeLocation", .PropertyTableId = "Placed"});
	EXPECT_EQ(Placed.VisibleRowCount, 1u);
	Layout->DeclareRows = [&](auto& Builder) { Builder.AddProperty(Second, Transform); };
	const auto External = View->Draw({}, {.SearchText = "RelativeLocation", .PropertyTableId = "External"});
	EXPECT_EQ(External.VisibleRowCount, 2u);
	Layout->DeclareRows = [&](auto& Builder) { Builder.HideProperty(Transform); };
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
	InitializeDObjectSystem();
	auto* Component = Durin::NewObject<Durin::DSceneComponent>();
	auto* Transform = Component->GetClass()->FindPropertyByName("RelativeLocation");
	auto* World = Component->GetClass()->FindPropertyByName("ComponentToWorld");
	ASSERT_NE(Transform, nullptr);
	ASSERT_NE(World, nullptr);
	Durin::FDetailLayoutBuilder Layout("Transform");
	Layout.EditCategory("Transform").AddCustomRow("Status", [](auto&, const auto&) { return false; });
	Layout.AddDefaultProperties(Component);
	EXPECT_EQ(Layout.GetVisibleRowCount(), 4u);
	EXPECT_TRUE(Layout.IsDefaultPropertyPlaced(Component, *Transform, 0));
	EXPECT_FALSE(World->HasAnyPropertyFlags(Durin::EPropertyFlags::Edit));
	EXPECT_FALSE(Layout.IsDefaultPropertyPlaced(Component, *World, 0));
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
	Durin::FDetailLayoutBuilder WorldSearch("ComponentToWorld");
	WorldSearch.AddDefaultProperties(Component);
	EXPECT_EQ(WorldSearch.GetVisibleRowCount(), 0u);
	Durin::MarkObjectHierarchyAsGarbage(Component);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FSharedDetailCustomizationTests, CachedRowsFollowDeclarationsAndCategoryLabelChanges)
{
	Durin::FDetailLayoutBuilder Layout("Matching Label");
	EXPECT_EQ(Layout.GetSearchText(), "Matching Label");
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

TEST(FSharedDetailCustomizationTests, DeferredTargetsPreserveDragReleaseEscapeAndUndoRedo)
{
	InitializeDObjectSystem();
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
	const auto Draw = [&] {
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({0.0f, 0.0f});
		ImGui::SetNextWindowSize({600.0f, 300.0f});
		ImGui::Begin("Deferred Targets", nullptr, ImGuiWindowFlags_NoTitleBar);
		if (Durin::MonaImGui::PropertyEdit::BeginTable("DeferredRows"))
		{
			View.EditProperty(Context, Light, Intensity);
			const ImVec2 Min = ImGui::GetItemRectMin();
			const ImVec2 Max = ImGui::GetItemRectMax();
			Center = {(Min.x + Max.x) * 0.5f, (Min.y + Max.y) * 0.5f};
			Durin::MonaImGui::PropertyEdit::EndTable();
		}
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
	IO.AddMouseButtonEvent(ImGuiMouseButton_Left, false); Draw(); Draw();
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
