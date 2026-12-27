#include "LevelEditorModeTestHost.h"
#include "ViewportTestSupport.h"
#include "EditorStyle.h"
#include "Customizations/PostProcessVolumeVisualizer.h"
#include "Panels/DetailsPanelTargeting.h"
#include "Panels/MonaDetails.h"
#include "Editor/EditorHistoryCommands.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MWindow.h"
#include "SceneViewExtension.h"
#include "Viewport/SelectEdMode.h"
#include "Viewport/TransformProxy.h"
#include "IRendererModule.h"
#include "DObject/Package.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Editor/EditorActorSubsystemTestSupport.h"
#include "DObject/Class.h"
#include "Math/Operations.h"
#include "Actors/VolumetricCloudActor.h"
#include "Actors/SplineMeshActor.h"
#include "Components/SplineMeshComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "Components/SkyLightComponent.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "Widgets/MControls.h"
#include "StaticMesh/StaticMesh.h"
#include "VolumetricCloudDetails.h"
#include "Customizations/ActorComponentDetails.h"
#include "Customizations/SplineEditorCustomizations.h"
#include "Components/SplineComponent.h"
#include "Materials/Material.h"
#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/PropertyEditController.h"
#include "PropertyEditor/PropertyHandle.h"
#include "StaticMeshMaterialSlotDetails.h"

namespace
{
	auto GetWorldSimpleElements(const Durin::FSceneView& View,
		Durin::ESimpleElementType Type)
		-> std::vector<const Durin::FSimpleElement*>
	{
		std::vector<const Durin::FSimpleElement*> Result;
		for (const Durin::FSimpleElement& Element :
			View.SimpleElements.GetElements())
		{
			if (Element.Type == Type
				&& Element.DepthPriorityGroup
					== Durin::ESceneDepthPriorityGroup::World)
				Result.push_back(&Element);
		}
		return Result;
	}
}

TEST(FSkyLightDetailsCustomizationTests, RecaptureIsAnActionOnlyForEditableDetails)
{
	using namespace Durin;
	TStrongObjectPtr<DSkyLightComponent> Light(NewObject<DSkyLightComponent>());
	const auto Builder = CreateDetailLayoutBuilder("Recapture");
	Builder->ApplyCustomization(Light.Get(), *LevelEditor::CreateSkyLightDetailsCustomization());
	const auto Rows = PropertyEditor::BuildVisibleDetailRows(*Builder);
	ASSERT_EQ(Rows.size(), 1u);
	const auto& Row = std::get<PropertyEditor::FRetainedCustomRow>(Rows.front());
	for (const bool ReadOnly : {false, true})
	{
		auto Content = Row.Content.Create({.bReadOnly = ReadOnly, .IsCurrent = [] { return true; }});
		ASSERT_TRUE(Content.Widget);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({520, 80}, 1));
		ASSERT_TRUE(Root.SetContent(Content.Widget));
		Root.Update();
		Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab});
		if (ReadOnly) EXPECT_FALSE(Root.GetFocus());
		else
		{
			ASSERT_TRUE(Root.GetFocus());
			EXPECT_EQ(Root.GetFocus()->GetName(), FName("Recapture Sky Light"));
		}
	}
}

TEST(FVolumetricCloudDetailsCustomizationTests,
	HidesRawEligibilityAndPreservesFrozenPropertyGroups)
{
	auto* Actor = Durin::NewObject<Durin::AVolumetricCloudActor>();
	auto* Component = Actor->GetVolumetricCloudComponent();
	ASSERT_NE(Component, nullptr);
	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost Editor(Context);
	const auto Builder = Durin::LevelEditor::CreateLevelDetailLayout(Editor);
	Builder->ApplyCustomization(Component, *Durin::LevelEditor::CreateVolumetricCloudDetailsCustomization());
	Durin::FProperty* Eligibility = Component->GetClass()->FindPropertyByName(
		"EligibilityStatus");
	ASSERT_NE(Eligibility, nullptr);
	EXPECT_FALSE(Builder->ShouldDrawDefaultProperty(Component, *Eligibility, 0));
	EXPECT_EQ(Builder->GetVisibleRowCount(), 1u);
	const auto Rows = Durin::PropertyEditor::BuildVisibleDetailRows(*Builder);
	ASSERT_EQ(Rows.size(), 1u);
	const auto& Row = std::get<Durin::PropertyEditor::FRetainedCustomRow>(Rows.front());
	auto Status = Row.Content.Create({.IsCurrent = [] { return true; }});
	ASSERT_TRUE(Status.Widget && Status.Refresh && Status.Refresh());
	EXPECT_FALSE(Component->GetEligibilityStatus().empty());
	EXPECT_EQ(Row.Content.GetMultiObjectId(), "VolumetricCloud.Status");
	EXPECT_EQ(Component->GetClass()->FindPropertyByName("BaseDensityTexture")
		->GetTypedMetadata().Category, "Density Inputs");
	EXPECT_EQ(Component->GetClass()->FindPropertyByName("MinimumZ")
		->GetTypedMetadata().Category, "Layer");
	EXPECT_EQ(Component->GetClass()->FindPropertyByName("WindOffset")
		->GetTypedMetadata().Category, "Mapping and Motion");
	EXPECT_EQ(Component->GetClass()->FindPropertyByName("Extinction")
		->GetTypedMetadata().Category, "Optical Response");
	EXPECT_EQ(Component->GetClass()->FindPropertyByName("Extinction")
		->GetTypedMetadata().Precision, 6);
	EXPECT_EQ(Component->GetClass()->FindPropertyByName("LightExtinction")
		->GetTypedMetadata().Precision, 6);
	Durin::MarkObjectHierarchyAsGarbage(Actor);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FLevelEditorCustomizationRegistryTests, RejectsDuplicatesFindsBaseClassAndUnregisters)
{
	auto& Registry = Durin::LevelEditor::FLevelEditorCustomizationRegistry::Get();
	const auto ActorVisualizer = std::make_shared<FTestActorVisualizer>();
	FCustomizationGuard ActorVisualizerGuard{Registry.RegisterActorVisualizer(Durin::AActor::StaticClass(), ActorVisualizer)};
	ASSERT_TRUE(ActorVisualizerGuard.Handle);
	EXPECT_FALSE(Registry.RegisterActorVisualizer(Durin::AActor::StaticClass(), std::make_shared<FTestActorVisualizer>()));
	EXPECT_EQ(Registry.FindActorVisualizer(Durin::APlayerStart::StaticClass()), ActorVisualizer);

	const auto Visualizer = std::make_shared<FTestComponentVisualizer>();
	FCustomizationGuard VisualizerGuard{Registry.RegisterComponentVisualizer(Durin::DSceneComponent::StaticClass(), Visualizer)};
	ASSERT_TRUE(VisualizerGuard.Handle);
	EXPECT_FALSE(Registry.RegisterComponentVisualizer(Durin::DSceneComponent::StaticClass(), std::make_shared<FTestComponentVisualizer>()));
	EXPECT_EQ(Registry.FindComponentVisualizer(Durin::DCameraComponent::StaticClass()), Visualizer);

	const auto Details = std::make_shared<FTestDetailsCustomization>();
	FDetailCustomizationGuard DetailsGuard{Durin::FDetailCustomizationRegistry::Get().RegisterDetailCustomization(Durin::DSceneComponent::StaticClass(), Details)};
	ASSERT_TRUE(DetailsGuard.Handle);
	EXPECT_EQ(Durin::FDetailCustomizationRegistry::Get().FindDetailCustomization(Durin::DCameraComponent::StaticClass()), Details);
	const auto DerivedDetails = std::make_shared<FTestDetailsCustomization>();
	FDetailCustomizationGuard DerivedDetailsGuard{Durin::FDetailCustomizationRegistry::Get().RegisterDetailCustomization(Durin::DCameraComponent::StaticClass(), DerivedDetails)};
	ASSERT_TRUE(DerivedDetailsGuard.Handle);
	const auto DetailsChain = Durin::FDetailCustomizationRegistry::Get().FindDetailCustomizations(Durin::DCameraComponent::StaticClass());
	ASSERT_EQ(DetailsChain.size(), 2u);
	EXPECT_EQ(DetailsChain[0], Details);
	EXPECT_EQ(DetailsChain[1], DerivedDetails);
	ASSERT_TRUE(Durin::FDetailCustomizationRegistry::Get().Unregister(DetailsGuard.Handle));
	DetailsGuard.Handle = {};
	EXPECT_EQ(Durin::FDetailCustomizationRegistry::Get().FindDetailCustomization(Durin::DCameraComponent::StaticClass()), DerivedDetails);
}

TEST(FActorComponentDetailsTests, StaticMeshActorUsesCuratedCategoriesAndKeepsComponentSearch)
{
	auto& Registry = Durin::FDetailCustomizationRegistry::Get();
	FDetailCustomizationGuard ActorGuard{Registry.RegisterDetailCustomization(Durin::AActor::StaticClass(),
		Durin::LevelEditor::CreateActorDetailsCustomization())};
	FDetailCustomizationGuard MeshActorGuard{Registry.RegisterDetailCustomization(Durin::AStaticMeshActor::StaticClass(),
		Durin::LevelEditor::CreateStaticMeshActorDetailsCustomization())};
	ASSERT_TRUE(ActorGuard.Handle);
	ASSERT_TRUE(MeshActorGuard.Handle);
	auto* Actor = Durin::NewObject<Durin::AStaticMeshActor>();
	ASSERT_NE(Actor->GetStaticMeshComponent(), nullptr);
	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost Editor(Context);
	for (const auto& [Search, Expected] : std::array{
		std::pair{"", 7u}, std::pair{"Transform", 3u}, std::pair{"Location", 1u}, std::pair{"Pitch", 1u},
		std::pair{"Static Mesh", 2u}, std::pair{"Materials", 1u}, std::pair{"Rendering", 1u},
		std::pair{"Visible", 1u}, std::pair{"Collision", 1u}, std::pair{"Body Instance", 1u},
		std::pair{"DStaticMeshComponent", 7u}, std::pair{"OverrideMaterials", 0u},
		std::pair{"ComponentToWorld", 0u}})
	{
		const auto Builder = Durin::LevelEditor::CreateLevelDetailLayout(Editor, Search);
		Builder->ApplyRegisteredCustomizations(Actor);
		EXPECT_EQ(Builder->GetVisibleRowCount(), Expected) << Search;
		const auto Rows = Durin::PropertyEditor::BuildVisiblePropertyRows(*Builder);
		if (std::string_view(Search) == "Static Mesh")
		{
			ASSERT_EQ(Rows.size(), 1u);
			EXPECT_TRUE(std::holds_alternative<std::shared_ptr<Durin::PropertyEditor::FObjectPropertyEdit>>(Rows.front().Binding));
			EXPECT_EQ(Rows.front().Owner.Get(), Actor->GetStaticMeshComponent());
		}
		if (std::string_view(Search) == "Rendering")
		{
			ASSERT_EQ(Rows.size(), 1u);
			EXPECT_EQ(Rows.front().Owner.Get(), Actor->GetStaticMeshComponent());
			EXPECT_EQ(Rows.front().GroupPath(), "Rendering");
		}
		if (std::string_view(Search) == "Transform") EXPECT_EQ(Rows.size(), 9u);
		if (std::string_view(Search) == "Pitch")
		{
			ASSERT_EQ(Rows.size(), 1u);
			EXPECT_EQ(Rows.front().GroupPath(), "Transform|Rotation");
			EXPECT_EQ(Rows.front().Label, "Pitch");
			EXPECT_EQ(Rows.front().Owner.Get(), Actor->GetStaticMeshComponent());
		}
		EXPECT_TRUE(Builder->ShouldDrawDefaultProperty(Actor, *Actor->GetStaticMeshComponent()->GetClass()->FindPropertyByName("StaticMesh"), 0));
		EXPECT_FALSE(Builder->ShouldDrawDefaultProperty(Actor->GetStaticMeshComponent(), *Actor->GetStaticMeshComponent()->GetClass()->FindPropertyByName("StaticMesh"), 0));
	}
	Durin::MarkObjectHierarchyAsGarbage(Actor);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FActorComponentDetailsTests, CachedActorLayoutRechecksOnlyItsOwnComponentDependencies)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	auto& Registry = FDetailCustomizationRegistry::Get();
	FDetailCustomizationGuard Guard{Registry.RegisterDetailCustomization(AActor::StaticClass(), CreateActorDetailsCustomization())};
	ASSERT_TRUE(Guard.Handle);
	Tests::FActorEditorFixture Fixture;
	auto* Actor = Fixture.GetWorld()->SpawnActor<AActor>("WatchedActor");
	ASSERT_TRUE(Actor);
	auto* Component = Actor->AddInstanceComponent(DCameraComponent::StaticClass(), "Camera");
	ASSERT_TRUE(Component);
	FLevelEditorContext Context;
	Tests::FLevelEditorModeTestHost Editor(Context);
	const auto Layout = CreateLevelDetailLayout(Editor);
	Layout->ApplyRegisteredCustomizations(Actor);
	ASSERT_TRUE(Layout->IsCacheValid());
	auto* Unrelated = Fixture.GetWorld()->SpawnActor<AActor>("OtherActor");
	ASSERT_TRUE(Unrelated);
	ASSERT_TRUE(Unrelated->Rename("OtherActorRenamed"));
	EXPECT_TRUE(Layout->IsCacheValid());
	auto* Other = Actor->AddInstanceComponent(DCameraComponent::StaticClass(), "Second");
	ASSERT_TRUE(Other);
	EXPECT_FALSE(Layout->IsCacheValid());
	const auto Both = CreateLevelDetailLayout(Editor);
	Both->ApplyRegisteredCustomizations(Actor);
	ASSERT_TRUE(Other->Rename("RenamedCamera"));
	EXPECT_FALSE(Both->IsCacheValid());
	EXPECT_FALSE(Both->IsCacheValid());
}

TEST(FActorComponentDetailsTests, RetainedActorUsesSharedGroupsSearchAndComponentHistory)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	using namespace Durin::PropertyEditor;
	auto& Registry = FDetailCustomizationRegistry::Get();
	FDetailCustomizationGuard ActorGuard{Registry.RegisterDetailCustomization(AActor::StaticClass(), CreateActorDetailsCustomization())};
	FDetailCustomizationGuard ComponentGuard{Registry.RegisterDetailCustomization(DActorComponent::StaticClass(), CreateComponentDetailsCustomization())};
	ASSERT_TRUE(ActorGuard.Handle && ComponentGuard.Handle);
	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "ActorSearchWorld");
	ASSERT_TRUE(World->InitWorld());
	auto* Actor = World->GetPersistentLevel()->SpawnActor<AActor>("Rig");
	ASSERT_TRUE(Actor);
	auto Add = [&](const char* Name) {
		return Cast<DCameraComponent>(Actor->AddInstanceComponent(DCameraComponent::StaticClass(), Name));
	};
	auto* Main = Add("PrimaryLens");
	auto* Other = Add("SideLens");
	auto* Generated = Add("GeneratedLens");
	ASSERT_TRUE(Main && Other && Generated);
	Generated->SetCreationMethod(EComponentCreationMethod::Generated);
	FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	Tests::FLevelEditorModeTestHost Host(Context);
	const auto Layout = CreateLevelDetailLayout(Host);
	Layout->ApplyRegisteredCustomizations(Actor);
	Layout->AddDefaultProperties(Actor, false);
	auto Find = [&](std::string_view Query) {
		Layout->SetSearchText(Query);
		return BuildVisiblePropertyRows(*Layout);
	};
	const auto Locations = Find("relativeLocation");
	ASSERT_EQ(Locations.size(), 6u);
	EXPECT_EQ(Locations[0].GroupPath(), "Transform|Location");
	EXPECT_EQ(Locations[0].Owner.Get(), Main);
	EXPECT_TRUE(Locations[3].GroupPath().starts_with("SideLens|Transform|"));
	EXPECT_EQ(Locations[3].Owner.Get(), Other);
	EXPECT_TRUE(Find("GeneratedLens").empty());
	const auto Side = Find("sIDElens");
	ASSERT_FALSE(Side.empty());
	for (const auto& Row : Side) EXPECT_EQ(Row.Owner.Get(), Other);
	EXPECT_EQ(Find("FIELD OF VIEW").size(), 2u);
	EXPECT_EQ(Find("Post Process").size(), 8u);
	EXPECT_EQ(Find("WeightedBlendables").size(), 2u);
	const auto Near = Find("Near Clip");
	ASSERT_EQ(Near.size(), 2u);
	EXPECT_NE(Near[0].Owner.Get(), Near[1].Owner.Get());
	for (const auto& Row : Near)
	{
		EXPECT_EQ(Row.GetMemberProperty()->NamePrivate, FName("ProjectionSettings"));
		EXPECT_EQ(Row.GetHandle()->GetProperty()->NamePrivate, FName("NearClip"));
	}
	EXPECT_EQ(Find("ProjectionSettings").size(), 10u);
	EXPECT_EQ(Find("Override Exposure EV").size(), 2u);
	EXPECT_TRUE(Find("NoSuchProperty").empty());

	FEditorHistoryCommands Commands({[&] { EXPECT_TRUE(History->Undo()); }, [&] { return History->CanUndo(); }},
		{[&] { EXPECT_TRUE(History->Redo()); }, [&] { return History->CanRedo(); }});
	auto Details = std::make_shared<FMonaDetails>(Host, Context, BuildVisibleDetailRows, [] { return true; }, Commands);
	auto Window = std::make_shared<MWindow>();
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({420, 560}, 1));
	ASSERT_TRUE(Root.SetContent(Window));
	Details->Attach(Window, *History.Get());
	Details->Refresh();
	auto Refresh = [&] { Details->Refresh(); Root.Update(); };
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	Refresh();
	ASSERT_TRUE(Key(EKey::Tab) && Key(EKey::Tab));
	ASSERT_EQ(Root.GetFocus()->GetName(), FName("Search Components"));
	ASSERT_TRUE(Key(EKey::Tab));
	auto Picker = Root.GetFocus();
	ASSERT_EQ(Picker->GetName(), FName("DetailsComponents"));
	ASSERT_TRUE(Key(EKey::Tab));
	ASSERT_EQ(Root.GetFocus()->GetName(), FName("Search Details"));
	auto Search = std::dynamic_pointer_cast<MEditableText>(Root.GetFocus());
	ASSERT_TRUE(Search);
	for (const char C : std::string_view("sidelens"))
	{
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(C)}));
		Refresh();
		EXPECT_EQ(Root.GetFocus(), Search);
	}
	EXPECT_FALSE(History->CanUndo());
	ASSERT_TRUE(Key(EKey::Tab));
	auto X = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	ASSERT_TRUE(X);
	Other->SetRelativeLocation({2, 0, 0});
	Refresh();
	EXPECT_DOUBLE_EQ(X->GetNumber(), 2);
	ASSERT_TRUE(Key(EKey::Right));
	EXPECT_DOUBLE_EQ(Other->GetRelativeLocation().x, 2.1);
	EXPECT_DOUBLE_EQ(Main->GetRelativeLocation().x, 0);
	EXPECT_FALSE(Context.GetSelectedComponent());
	ASSERT_EQ(History->GetQueueLength(), 1u);
	Picker->RequestFocus();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Z, 0, EKeyModFlags::Control}));
	Refresh();
	EXPECT_DOUBLE_EQ(X->GetNumber(), 2);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Y, 0, EKeyModFlags::Control}));
	Refresh();
	EXPECT_DOUBLE_EQ(X->GetNumber(), 2.1);
	Search->RequestFocus();
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 'q'}));
	Refresh();
	EXPECT_FALSE(Window->ContainsWidget(X));
	ASSERT_TRUE(Key(EKey::Escape));
	Refresh();
	EXPECT_EQ(Search->GetText(), "sidelens");
	ASSERT_TRUE(Key(EKey::Tab));
	X = std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus());
	ASSERT_TRUE(X);
	EXPECT_DOUBLE_EQ(X->GetNumber(), 2.1);
	Other->SetCreationMethod(EComponentCreationMethod::Generated);
	EXPECT_FALSE(Layout->IsCacheValid());
	Key(EKey::Right);
	EXPECT_DOUBLE_EQ(Other->GetRelativeLocation().x, 2.1);
	Refresh();
	EXPECT_NE(Root.GetFocus(), X);
	EXPECT_EQ(History->GetQueueLength(), 1u);
}

TEST(FActorComponentDetailsTests, CustomRowsShareSearchOrderHostAdmissionAndHistory)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	using namespace Durin::PropertyEditor;
	struct FCustom final : IDetailCustomization
	{
		int Built = 0, Refreshed = 0;
		bool Enabled = true;
		std::function<bool()> Write;
		void CustomizeDetails(IDetailLayoutBuilder& Builder) override
		{
			Builder.ReplaceDefaultProperties();
			auto Weight = Builder.GetProperty("PostProcessBlendWeight");
			auto& Category = Builder.EditCategory("Lens|Controls");
			auto& Status = Category.AddCustomRow("State");
			Category.AddProperty(Weight);
			Category.AddCustomRow("Apply").IsEnabled([this] { return Enabled; }).WholeRowContent([this, Weight](const FDetailWidgetContext& Context) {
				++Built;
				Write = Context.PrepareWrite;
				return FDetailWidgetContent::Button(Context, "Apply Weight", [Weight] {
					EXPECT_EQ(Weight->SetValue(.25f), FPropertyAccess::Success);
				});
			});
			Status.ValueContent("State", [this, Weight](const FDetailWidgetContext&) {
				return FDetailWidgetContent::Text([this, Weight] {
					++Refreshed;
					float Value = 0;
					EXPECT_EQ(Weight->GetValue(Value), FPropertyAccess::Success);
					return std::to_string(Value);
				});
			});
			Builder.AddCustomRow("Empty");
			Builder.EditCategory("Hidden").AddCustomRow("Apply").WholeRowContent([](const auto&) {
				ADD_FAILURE();
				return FDetailWidgetContent{};
			});
			Builder.HideCategory("Hidden");
		}
	};
	auto Custom = std::make_shared<FCustom>();
	FDetailCustomizationGuard Guard{FDetailCustomizationRegistry::Get().RegisterDetailCustomization(DCameraComponent::StaticClass(), Custom)};
	ASSERT_TRUE(Guard.Handle);
	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "DrawerWorld");
	ASSERT_TRUE(World->InitWorld());
	auto* Actor = World->GetPersistentLevel()->SpawnActor<AActor>("Rig");
	auto* Camera = Cast<DCameraComponent>(Actor->AddInstanceComponent(DCameraComponent::StaticClass(), "Lens"));
	ASSERT_TRUE(Camera);
	FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	auto& Selection = Context.GetMutableSelectionSet();
	Selection.SelectActor(Actor);
	Selection.SelectComponent(Camera);
	Tests::FLevelEditorModeTestHost Host(Context);
	const auto Parent = CreateDetailLayoutBuilder();
	auto Child = Parent->CreateChildLayout(std::make_shared<FLevelDetailHostContext>(Host));
	Child->ApplyRegisteredCustomizations(Camera);
	Parent->AddChildLayout(Child, "Camera", "Left");
	auto Rows = BuildVisibleDetailRows(*Parent);
	ASSERT_EQ(Rows.size(), 3u);
	EXPECT_EQ(std::get<FRetainedCustomRow>(Rows.front()).Owner.Get(), Camera);
	EXPECT_EQ(std::get<FRetainedPropertyRow>(Rows[1]).GroupPath(), "Left|Lens|Controls");
	auto& Action = std::get<FRetainedCustomRow>(Rows.back());
	ASSERT_EQ(Action.Groups.size(), 3u);
	EXPECT_EQ(Action.Groups.back().Label, "Controls");
	EXPECT_EQ(Custom->Built, 0);
	auto ReadOnly = Action.Content.Create({.bReadOnly = true, .IsCurrent = [] { return true; }});
	EXPECT_TRUE(std::dynamic_pointer_cast<MLabel>(ReadOnly.Widget));
	Custom->Enabled = false;
	auto Disabled = Action.Content.Create({.IsCurrent = [] { return true; }, .PrepareWrite = [] { return true; }});
	EXPECT_TRUE(std::dynamic_pointer_cast<MLabel>(Disabled.Widget));
	EXPECT_FALSE(Custom->Write());
	Custom->Enabled = true;
	ASSERT_TRUE(Disabled.Refresh);
	EXPECT_FALSE(Disabled.Refresh());
	Parent->SetSearchText("Apply");
	ASSERT_EQ(BuildVisibleDetailRows(*Parent).size(), 1u);
	Parent->SetSearchText("Empty");
	EXPECT_TRUE(BuildVisibleDetailRows(*Parent).empty());
	FEditorHistoryCommands Commands({[&] { History->Undo(); }, [&] { return History->CanUndo(); }},
		{[&] { History->Redo(); }, [&] { return History->CanRedo(); }});
	bool Allow = false;
	auto Details = std::make_shared<FMonaDetails>(Host, Context, BuildVisibleDetailRows, [&] { return Allow; }, Commands);
	auto Window = std::make_shared<MWindow>();
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({540, 620}, 1));
	ASSERT_TRUE(Root.SetContent(Window));
	Details->Attach(Window, *History.Get());
	Details->Refresh();
	auto Refresh = [&] { Details->Refresh(); Root.Update(); };
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	Refresh();
	EXPECT_GE(Custom->Refreshed, 2);
	const auto Old = Custom->Write;
	Details->Focus();
	for (char C : std::string_view("apply"))
	{
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(C)}));
		Refresh();
	}
	ASSERT_TRUE(Key(EKey::Tab));
	ASSERT_TRUE(Root.GetFocus());
	EXPECT_EQ(Root.GetFocus()->GetName(), FName("Apply Weight"));
	ASSERT_TRUE(Key(EKey::Enter));
	EXPECT_FALSE(History->CanUndo());
	Allow = true;
	EXPECT_FALSE(Old());
	ASSERT_TRUE(Key(EKey::Enter));
	EXPECT_EQ(Camera->PostProcessBlendWeight, .25f);
	ASSERT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Camera->PostProcessBlendWeight, 1.f);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Camera->PostProcessBlendWeight, .25f);
	Selection.SelectComponent(nullptr);
	EXPECT_FALSE(Custom->Write());
	Selection.SelectComponent(Camera);
	EXPECT_TRUE(Custom->Write());
	const auto Removed = Root.GetFocus();
	ASSERT_TRUE(FDetailCustomizationRegistry::Get().Unregister(Guard.Handle));
	Guard.Handle = {};
	EXPECT_FALSE(Child->AreCustomizationsCurrent());
	EXPECT_FALSE(Custom->Write());
	Refresh();
	EXPECT_FALSE(Window->ContainsWidget(Removed));
	Details->Close();
	EXPECT_FALSE(Custom->Write());
}

TEST(FActorComponentDetailsTests, RegisteredSplineAndMaterialDrawersRejectStaleCommands)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	using namespace Durin::PropertyEditor;
	auto& Registry = FDetailCustomizationRegistry::Get();
	FDetailCustomizationGuard SplineGuard{Registry.RegisterDetailCustomization(DSplineComponent::StaticClass(), CreateSplineDetailsCustomization())};
	FDetailCustomizationGuard MeshGuard{Registry.RegisterDetailCustomization(DStaticMeshComponent::StaticClass(), CreateStaticMeshComponentDetailsCustomization())};
	ASSERT_TRUE(SplineGuard.Handle && MeshGuard.Handle);
	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "CustomComponentWorld");
	ASSERT_TRUE(World->InitWorld());
	auto* Actor = World->GetPersistentLevel()->SpawnActor<AActor>("Rig");
	auto* Spline = Cast<DSplineComponent>(Actor->AddInstanceComponent(DSplineComponent::StaticClass(), "Path"));
	auto* Mesh = Cast<DStaticMeshComponent>(Actor->AddInstanceComponent(DStaticMeshComponent::StaticClass(), "Surface"));
	ASSERT_TRUE(Spline && Mesh);
	Mesh->SetStaticMesh(DStaticMesh::CreateDebugTriangle());
	auto* Material = NewObject<DMaterial>();
	ASSERT_TRUE(Mesh->SetMaterial(0, Material));
	FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	auto& Selection = Context.GetMutableSelectionSet();
	Selection.SelectActor(Actor);
	Selection.SelectComponent(Spline);
	Tests::FLevelEditorModeTestHost Host(Context);
	FEditorHistoryCommands Commands({[&] { History->Undo(); }, [&] { return History->CanUndo(); }},
		{[&] { History->Redo(); }, [&] { return History->CanRedo(); }});
	auto Details = std::make_shared<FMonaDetails>(Host, Context, BuildVisibleDetailRows, [] { return true; }, Commands);
	auto Window = std::make_shared<MWindow>();
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({540, 620}, 1));
	ASSERT_TRUE(Root.SetContent(Window));
	Details->Attach(Window, *History.Get());
	Details->Refresh();
	auto Refresh = [&] { Details->Refresh(); Root.Update(); };
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	auto Focus = [&](FName Name) {
		for (int Step = 0; Step < 100 && Key(EKey::Tab); ++Step)
			if (Root.GetFocus() && Root.GetFocus()->GetName() == Name) return true;
		return false;
	};
	Refresh();
	const uint32 Before = Spline->GetNumSplinePoints();
	ASSERT_TRUE(Focus("Add Point"));
	const auto Old = Root.GetFocus();
	ASSERT_TRUE(Key(EKey::Enter));
	ASSERT_EQ(Spline->GetNumSplinePoints(), Before + 1);
	Key(EKey::Enter);
	EXPECT_EQ(Spline->GetNumSplinePoints(), Before + 1);
	Refresh();
	EXPECT_FALSE(Window->ContainsWidget(Old));
	ASSERT_TRUE(History->Undo());
	Refresh();
	EXPECT_EQ(Spline->GetNumSplinePoints(), Before);
	Selection.SelectComponent(Mesh);
	Refresh();
	ASSERT_TRUE(Focus("ClearMaterialOverrides"));
	ASSERT_TRUE(Key(EKey::Enter));
	EXPECT_FALSE(Mesh->GetMaterialOverride(0));
	Refresh();
	ASSERT_TRUE(History->Undo());
	Refresh();
	EXPECT_EQ(Mesh->GetMaterialOverride(0), Material);
	ASSERT_TRUE(Focus("ClearMaterialOverrides"));
	Mesh->SetStaticMesh(DStaticMesh::CreateDebugTriangle());
	Key(EKey::Enter);
	EXPECT_EQ(Mesh->GetMaterialOverride(0), Material);
	Details->Close();
}

TEST(FActorComponentDetailsTests, CommonDrawersRequireUniqueOptInAndValidateEveryOwner)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	using namespace Durin::PropertyEditor;
	FLevelEditorContext Context;
	Tests::FLevelEditorModeTestHost Host(Context);
	auto* A = NewObject<ASplineMeshActor>(GetTransientPackage(), "FirstPath");
	auto* B = NewObject<ASplineMeshActor>(GetTransientPackage(), "SecondPath");
	const auto Left = CreateLevelDetailLayout(Host);
	const auto Right = CreateLevelDetailLayout(Host);
	const IDetailLayoutBuilder* Layouts[]{Left.get(), Right.get()};
	auto Spline = CreateSplineMeshActorDetailsCustomization();
	Left->ApplyCustomization(A, *Spline);
	Right->ApplyCustomization(B, *Spline);
	Left->SetSearchText("Generated");
	Right->SetSearchText("Generated");
	auto Rows = BuildCommonDetailRows(Layouts);
	ASSERT_EQ(Rows.size(), 1u);
	auto Output = std::get<FRetainedCustomRow>(Rows.front()).Content.Create({.IsCurrent = [] { return true; }});
	auto Text = std::dynamic_pointer_cast<MLabel>(Output.Widget);
	ASSERT_TRUE(Text); // The single-owner Edit Spline button is absent.
	EXPECT_NE(Text->GetText().find("FirstPath"), std::string::npos);
	EXPECT_NE(Text->GetText().find("SecondPath"), std::string::npos);
	ASSERT_TRUE(Output.Refresh && Output.Refresh());

	bool Enabled = true;
	std::function<bool()> Write;
	auto Add = [&](IDetailLayoutBuilder& Layout, DObject& Target, bool Primary) {
		Layout.AddCustomRow("Batch").WholeRowContent([](const auto&) {
			ADD_FAILURE();
			return FDetailWidgetContent{};
		}).MultiObjectContent("Test.Batch", Target, [&](const FDetailWidgetContext& Widget) {
			EXPECT_EQ(Widget.Objects.size(), 2u);
			Write = Widget.PrepareWrite;
			return FDetailWidgetContent::Button(Widget, "Batch", [] {});
		}).IsEnabled([&, Primary] { return Primary || Enabled; });
	};
	Left->SetSearchText("Batch");
	Right->SetSearchText("Batch");
	Add(*Left, *A, true);
	EXPECT_TRUE(BuildCommonDetailRows(Layouts).empty());
	Add(*Right, *B, false);
	Rows = BuildCommonDetailRows(Layouts);
	ASSERT_EQ(Rows.size(), 1u);
	auto& Row = std::get<FRetainedCustomRow>(Rows.front()).Content;
	auto Widget = Row.Create({.IsCurrent = [] { return true; }, .PrepareWrite = [&] { Enabled = false; return true; }});
	ASSERT_TRUE(Widget.Widget && Write);
	EXPECT_FALSE(Write());
	EXPECT_FALSE(Widget.Refresh());
	Widget = Row.Create({.IsCurrent = [] { return true; }, .PrepareWrite = [] { return true; }});
	EXPECT_TRUE(std::dynamic_pointer_cast<MLabel>(Widget.Widget));
	EXPECT_FALSE(Write());
	Add(*Right, *B, false);
	EXPECT_TRUE(BuildCommonDetailRows(Layouts).empty());
}

TEST(FActorComponentDetailsTests, CommonMaterialDrawerClearsExternalComponentsInOneTransaction)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	using namespace Durin::PropertyEditor;
	auto& Registry = FDetailCustomizationRegistry::Get();
	FDetailCustomizationGuard ActorGuard{Registry.RegisterDetailCustomization(AActor::StaticClass(), CreateActorDetailsCustomization())};
	FDetailCustomizationGuard MeshGuard{Registry.RegisterDetailCustomization(AStaticMeshActor::StaticClass(), CreateStaticMeshActorDetailsCustomization())};
	ASSERT_TRUE(ActorGuard.Handle && MeshGuard.Handle);
	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>();
	ASSERT_TRUE(World->InitWorld());
	auto* A = World->SpawnActor<AStaticMeshActor>();
	auto* B = World->SpawnActor<AStaticMeshActor>();
	auto* Left = A->GetStaticMeshComponent();
	auto* Right = B->GetStaticMeshComponent();
	Left->SetStaticMesh(DStaticMesh::CreateDebugTriangle());
	Right->SetStaticMesh(DStaticMesh::CreateDebugTriangle());
	auto* First = NewObject<DMaterial>();
	auto* Second = NewObject<DMaterial>();
	ASSERT_TRUE(Left->SetMaterial(0, First));
	ASSERT_TRUE(Right->SetMaterial(0, Second));
	FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	auto& Selection = Context.GetMutableSelectionSet();
	Selection.SetSelectedActors({A, B}, A);
	Tests::FLevelEditorModeTestHost Host(Context);
	FEditorHistoryCommands Commands({[&] { History->Undo(); }, [&] { return History->CanUndo(); }},
		{[&] { History->Redo(); }, [&] { return History->CanRedo(); }});
	bool Switch = false;
	auto Details = std::make_shared<FMonaDetails>(Host, Context, BuildVisibleDetailRows, [&] {
		if (Switch) Selection.SelectActor(B);
		return true;
	}, Commands);
	auto Window = std::make_shared<MWindow>();
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({540, 620}, 1));
	ASSERT_TRUE(Root.SetContent(Window));
	Details->Attach(Window, *History.Get());
	Details->Refresh();
	auto Refresh = [&] { Details->Refresh(); Root.Update(); };
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	auto FocusClear = [&] {
		for (int Step = 0; Step < 100 && Key(EKey::Tab); ++Step)
			if (Root.GetFocus() && Root.GetFocus()->GetName() == FName("Clear All Overrides")) return true;
		return false;
	};
	Refresh();
	ASSERT_TRUE(FocusClear());
	ASSERT_TRUE(Key(EKey::Enter));
	EXPECT_FALSE(Left->GetMaterialOverride(0));
	EXPECT_FALSE(Right->GetMaterialOverride(0));
	Refresh();
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Left->GetMaterialOverride(0), First);
	EXPECT_EQ(Right->GetMaterialOverride(0), Second);
	Refresh();
	ASSERT_TRUE(FocusClear());
	Switch = true;
	Key(EKey::Enter);
	EXPECT_EQ(Left->GetMaterialOverride(0), First);
	EXPECT_EQ(Right->GetMaterialOverride(0), Second);
	Details->Close();
}

TEST(FActorComponentDetailsTests, MultiSelectionArrayRowsFollowAllOwnersAndRetireOldActions)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	using namespace Durin::PropertyEditor;
	auto& Registry = FDetailCustomizationRegistry::Get();
	FDetailCustomizationGuard ActorGuard{Registry.RegisterDetailCustomization(AActor::StaticClass(), CreateActorDetailsCustomization())};
	FDetailCustomizationGuard ComponentGuard{Registry.RegisterDetailCustomization(DActorComponent::StaticClass(), CreateComponentDetailsCustomization())};
	ASSERT_TRUE(ActorGuard.Handle && ComponentGuard.Handle);
	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>();
	ASSERT_TRUE(World->InitWorld());
	auto* A = World->SpawnActor<AActor>();
	auto* B = World->SpawnActor<AActor>();
	ASSERT_TRUE(A && B);
	auto* First = Cast<DCameraComponent>(A->AddInstanceComponent(DCameraComponent::StaticClass(), "Lens"));
	auto* Second = Cast<DCameraComponent>(B->AddInstanceComponent(DCameraComponent::StaticClass(), "Lens"));
	ASSERT_TRUE(First && Second);
	auto& Left = First->PostProcessSettings.WeightedBlendables;
	auto& Right = Second->PostProcessSettings.WeightedBlendables;
	Right.resize(1);
	FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	auto& Selection = Context.GetMutableSelectionSet();
	Selection.SetSelectedActors({A, B}, A);
	Tests::FLevelEditorModeTestHost Host(Context);
	FEditorHistoryCommands Commands({[&] { EXPECT_TRUE(History->Undo()); }, [&] { return History->CanUndo(); }},
		{[&] { EXPECT_TRUE(History->Redo()); }, [&] { return History->CanRedo(); }});
	bool ChangeSelection = false;
	auto Details = std::make_shared<FMonaDetails>(Host, Context, BuildVisibleDetailRows, [&] {
		if (ChangeSelection) Selection.SelectActor(A);
		return true;
	}, Commands);
	auto Window = std::make_shared<MWindow>();
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({540, 620}, 1));
	ASSERT_TRUE(Root.SetContent(Window));
	Details->Attach(Window, *History.Get());
	Details->Refresh();
	auto Refresh = [&] { Details->Refresh(); Root.Update(); };
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	auto Focus = [&](FName Name) {
		for (int Step = 0; Step < 40 && Key(EKey::Tab); ++Step)
			if (Root.GetFocus() && Root.GetFocus()->GetName() == Name) return true;
		return false;
	};
	Refresh();
	Details->Focus();
	ASSERT_TRUE(std::dynamic_pointer_cast<MEditableText>(Root.GetFocus()));
	for (const char C : std::string_view("WeightedBlendables"))
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(C)}));
	Refresh();
	EXPECT_FALSE(Focus("ArrayRemove"));
	ASSERT_TRUE(Focus("ArrayAdd"));
	auto Old = Root.GetFocus();
	ASSERT_TRUE(Key(EKey::Enter));
	Refresh();
	EXPECT_FALSE(Window->ContainsWidget(Old));
	EXPECT_EQ(Left.size(), 1u);
	EXPECT_EQ(Right.size(), 2u);
	ASSERT_TRUE(Focus("ArrayClear"));
	ASSERT_TRUE(Key(EKey::Enter));
	Refresh();
	EXPECT_TRUE(Left.empty() && Right.empty());
	ASSERT_TRUE(Focus("ArrayAdd"));
	ASSERT_TRUE(Key(EKey::Enter));
	Refresh();
	ASSERT_TRUE(Focus("ArrayInsert"));
	ASSERT_TRUE(Key(EKey::Enter));
	Refresh();
	EXPECT_EQ(Left.size(), 2u);
	EXPECT_EQ(Right.size(), 2u);
	ASSERT_EQ(History->GetQueueLength(), 4u);
	ASSERT_TRUE(History->Undo());
	Refresh();
	ASSERT_TRUE(Focus("ArrayRemove"));
	ChangeSelection = true;
	ASSERT_TRUE(Key(EKey::Enter));
	EXPECT_EQ(Left.size(), 1u);
	EXPECT_EQ(Right.size(), 1u);
	EXPECT_TRUE(History->CanRedo());
	Details->Close();
}

TEST(FActorComponentDetailsTests, ArrayButtonsRebuildTheFilteredFormAndUseWorkspaceHistory)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	auto* World = NewObject<DWorld>(GetTransientPackage(), "ArrayEditWorld");
	ASSERT_TRUE(World->InitWorld());
	auto* Actor = World->GetPersistentLevel()->SpawnActor<AActor>("Rig");
	ASSERT_TRUE(Actor);
	auto* Camera = Cast<DCameraComponent>(Actor->AddInstanceComponent(DCameraComponent::StaticClass(), "Lens"));
	ASSERT_TRUE(Camera);
	FLevelEditorContext Context;
	Context.SynchronizeWorld(World);
	Context.GetMutableSelectionSet().SelectActor(Actor);
	Context.GetMutableSelectionSet().SelectComponent(Camera);
	Tests::FLevelEditorModeTestHost Host(Context);
	FEditorHistoryCommands Commands({[&] { EXPECT_TRUE(History->Undo()); }, [&] { return History->CanUndo(); }},
		{[&] { EXPECT_TRUE(History->Redo()); }, [&] { return History->CanRedo(); }});
	auto Details = std::make_shared<FMonaDetails>(Host, Context, BuildVisibleDetailRows, [] { return true; }, Commands);
	auto Window = std::make_shared<MWindow>();
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({540, 620}, 1));
	ASSERT_TRUE(Root.SetContent(Window));
	Details->Attach(Window, *History.Get());
	Details->Refresh();
	auto Refresh = [&] { Details->Refresh(); Root.Update(); };
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	auto Focus = [&](FName Name) {
		for (int Step = 0; Step < 40 && Key(EKey::Tab); ++Step)
			if (Root.GetFocus() && Root.GetFocus()->GetName() == Name) return true;
		return false;
	};
	Refresh();
	Details->Focus();
	ASSERT_TRUE(std::dynamic_pointer_cast<MEditableText>(Root.GetFocus()));
	for (const char C : std::string_view("WeightedBlendables"))
	{
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(C)}));
		Refresh();
	}
	ASSERT_TRUE(Focus("ArrayAdd"));
	const auto Old = Root.GetFocus();
	ASSERT_TRUE(Key(EKey::Enter));
	Refresh();
	EXPECT_FALSE(Window->ContainsWidget(Old));
	ASSERT_EQ(Camera->PostProcessSettings.WeightedBlendables.size(), 1u);
	ASSERT_TRUE(Focus("ArrayRemove"));
	ASSERT_TRUE(Key(EKey::Enter));
	Refresh();
	EXPECT_TRUE(Camera->PostProcessSettings.WeightedBlendables.empty());
	EXPECT_EQ(History->GetQueueLength(), 2u);
	ASSERT_TRUE(History->Undo());
	Refresh();
	EXPECT_EQ(Camera->PostProcessSettings.WeightedBlendables.size(), 1u);
	ASSERT_TRUE(Focus("ArrayRemove"));
}

TEST(FActorComponentDetailsTests, CuratedActorTransformAndVisibilityPreserveUndoRedo)
{
	auto* Actor = Durin::NewObject<Durin::AStaticMeshActor>();
	auto* Component = Actor->GetStaticMeshComponent();
	ASSERT_NE(Component, nullptr);
	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost Editor(Context);
	const auto Builder = Durin::LevelEditor::CreateLevelDetailLayout(Editor);
	Builder->ApplyCustomization(Actor, *Durin::LevelEditor::CreateStaticMeshActorDetailsCustomization());
	Durin::LevelEditor::BuildActorComponentDetails(Editor, Actor, *Builder);
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	Durin::FPropertyEditController View;
	const Durin::FPropertyViewContext ViewContext{};
	auto* Transform = Component->GetClass()->FindPropertyByName("RelativeLocation");
	ASSERT_NE(Transform, nullptr);
	const auto Before = Component->GetRelativeTransform();
	ASSERT_TRUE(View.SubmitPropertyValueEdit(ViewContext, Durin::FPropertyEditTarget::ForMember(Component, Transform),
		[](Durin::FProperty* Property, void* Container, uint32 Index) {
			*Property->ContainerPtrToValuePtr<Durin::FVector3>(Container, Index) = Durin::FVector3(1.0, 2.0, 3.0);
		}, false));
	EXPECT_EQ(Component->GetRelativeTransform().Translation, Durin::FVector3(1.0, 2.0, 3.0));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Component->GetRelativeTransform().Translation, Before.Translation);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Component->GetRelativeTransform().Translation, Durin::FVector3(1.0, 2.0, 3.0));
	auto* Visible = Component->GetClass()->FindPropertyByName("bVisible");
	ASSERT_NE(Visible, nullptr);
	ASSERT_TRUE(View.SubmitPropertyValueEdit(ViewContext, Durin::FPropertyEditTarget::ForMember(Component, Visible),
		[](Durin::FProperty* Property, void* Container, uint32 Index) {
			*Property->ContainerPtrToValuePtr<bool>(Container, Index) = false;
		}, false));
	EXPECT_FALSE(*Visible->ContainerPtrToValuePtr<bool>(Component));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_TRUE(*Visible->ContainerPtrToValuePtr<bool>(Component));
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_FALSE(*Visible->ContainerPtrToValuePtr<bool>(Component));
	Transactions->Reset();
	Durin::MarkObjectHierarchyAsGarbage(Actor);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FActorComponentDetailsTests, SearchesNamedComponentsAndKeepsRootTransformSingle)
{
	auto* Actor = Durin::NewObject<Durin::AActor>();
	auto* Root = Actor->AddInstanceComponent(Durin::DSceneComponent::StaticClass(), "Root");
	ASSERT_NE(Root, nullptr);
	auto* First = Actor->AddInstanceComponent(Durin::DStaticMeshComponent::StaticClass(), "PrimaryMesh");
	auto* Second = Actor->AddInstanceComponent(Durin::DStaticMeshComponent::StaticClass(), "SecondaryMesh");
	ASSERT_NE(First, nullptr);
	ASSERT_NE(Second, nullptr);
	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost Editor(Context);
	for (const auto& [Search, Expected] : std::array{
		std::pair{"Static Mesh", 2u}, std::pair{"PrimaryMesh", 1u},
		std::pair{"RelativeLocation", 3u}, std::pair{"ComponentToWorld", 0u},
		std::pair{"no-such-property", 0u}})
	{
		const auto Builder = Durin::CreateDetailLayoutBuilder(Search);
		Durin::LevelEditor::BuildActorComponentDetails(Editor, Actor, *Builder);
		EXPECT_EQ(Builder->GetVisibleRowCount(), Expected) << Search;
	}
	Durin::MarkObjectHierarchyAsGarbage(Actor);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FActorComponentDetailsTests, CachedLayoutTracksComponentDeletionRootAndUndoRedo)
{
	using namespace Durin;
	Tests::FActorEditorFixture Fixture;
	auto* Actor = Fixture.GetWorld()->SpawnActor<AActor>("DetailsCacheActor");
	auto* First = static_cast<DSceneComponent*>(Fixture.GetActorEditor()->AddComponent(
		*Actor, DSceneComponent::StaticClass(), nullptr, {false}));
	auto* Second = static_cast<DSceneComponent*>(Fixture.GetActorEditor()->AddComponent(
		*Actor, DSceneComponent::StaticClass(), First, {false}));
	ASSERT_NE(First, nullptr);
	ASSERT_NE(Second, nullptr);
	ASSERT_EQ(Actor->GetRootComponent(), First);

	LevelEditor::FLevelEditorContext Context;
	Tests::FLevelEditorModeTestHost Editor(Context);
	auto* Location = First->GetClass()->FindPropertyByName("RelativeLocation");
	ASSERT_NE(Location, nullptr);
	class FTrackedActorCustomization final : public IDetailCustomization
	{
	public:
		auto CustomizeDetails(IDetailLayoutBuilder& Builder) -> void override { ActorLayout->CustomizeDetails(Builder); }
		auto FinalizeDetails(IDetailLayoutBuilder& Builder) -> void override
		{
			++Builds;
			ActorLayout->FinalizeDetails(Builder);
			PlacedRoot = nullptr;
			for (auto* Component : Components)
			{
				if (Builder.IsDefaultPropertySuppressed(Component, *Location, 0))
				{
					PlacedRoot = Component;
					break;
				}
			}
		}

		std::shared_ptr<IDetailCustomization> ActorLayout = LevelEditor::CreateActorDetailsCustomization();
		std::array<DSceneComponent*, 2> Components{};
		FProperty* Location = nullptr;
		const DSceneComponent* PlacedRoot = nullptr;
		uint32 Builds = 0;
	};
	const auto Customization = std::make_shared<FTrackedActorCustomization>();
	Customization->Components = {First, Second};
	Customization->Location = Location;
	FDetailCustomizationGuard Registration{FDetailCustomizationRegistry::Get().RegisterDetailCustomization(
		AActor::StaticClass(), Customization)};
	ASSERT_TRUE(Registration.Handle);
	class FSearchableComponentDetails final : public IDetailCustomization
	{
	public:
		auto CustomizeDetails(IDetailLayoutBuilder& Builder) -> void override
		{
			const auto Build = [this, Component = Builder.GetObject()](const FDetailWidgetContext&) {
				++BuiltRows[Component];
				return FDetailWidgetContent::Text([] { return "Child"; });
			};
			Builder.AddCustomRow("TestFirstChild").WholeRowContent(Build);
			Builder.AddCustomRow("TestSecondChild").WholeRowContent(Build);
		}
		std::unordered_map<DObject*, uint32> BuiltRows;
	};
	const auto ComponentDetails = std::make_shared<FSearchableComponentDetails>();
	FDetailCustomizationGuard ComponentRegistration{FDetailCustomizationRegistry::Get().RegisterDetailCustomization(
		DSceneComponent::StaticClass(), ComponentDetails)};
	ASSERT_TRUE(ComponentRegistration.Handle);
	std::shared_ptr<IDetailLayoutBuilder> Layout;
	const auto Project = [&](std::string_view Search = "RelativeLocation") {
		if (!Layout || !Layout->IsCacheValid())
		{
			Layout = LevelEditor::CreateLevelDetailLayout(Editor);
			Layout->ApplyRegisteredCustomizations(Actor);
			Layout->AddDefaultProperties(Actor);
		}
		Layout->SetSearchText(Search);
		ComponentDetails->BuiltRows.clear();
		for (const auto& Row : PropertyEditor::BuildVisibleDetailRows(*Layout))
			if (auto* Custom = std::get_if<PropertyEditor::FRetainedCustomRow>(&Row))
				Custom->Content.Create({.IsCurrent = [] { return true; }});
		return Layout->GetVisibleRowCount();
	};

	const auto UnfilteredRows = Project("");
	EXPECT_GT(UnfilteredRows, 2u);
	EXPECT_EQ(Project(), 2u);
	EXPECT_EQ(Project("No matching field"), 0u);
	EXPECT_EQ(Project(Second->GetName()), 1u);
	EXPECT_EQ(ComponentDetails->BuiltRows[Second], 2u);
	EXPECT_EQ(ComponentDetails->BuiltRows[First], 0u);
	EXPECT_EQ(Project("TestFirstChild"), 2u);
	EXPECT_EQ(ComponentDetails->BuiltRows[Second], 1u);
	EXPECT_EQ(Project(""), UnfilteredRows);
	EXPECT_EQ(Customization->Builds, 1u);
	EXPECT_EQ(Customization->PlacedRoot, First);
	ASSERT_TRUE(Fixture.GetActorEditor()->DeleteComponent(*Actor, Second, {false}));
	EXPECT_EQ(Project(), 1u);
	EXPECT_EQ(Customization->Builds, 2u);
	ASSERT_TRUE(Fixture.GetTransactions()->Undo());
	EXPECT_EQ(Project(), 2u);
	EXPECT_EQ(Customization->Builds, 3u);
	ASSERT_TRUE(Fixture.GetTransactions()->Redo());
	EXPECT_EQ(Project(), 1u);
	EXPECT_EQ(Customization->Builds, 4u);
	ASSERT_TRUE(Fixture.GetTransactions()->Undo());
	EXPECT_EQ(Project(), 2u);
	EXPECT_EQ(Customization->Builds, 5u);
	ASSERT_TRUE(Actor->SetRootComponent(Second));
	EXPECT_EQ(Project(), 2u);
	EXPECT_EQ(Customization->Builds, 6u);
	EXPECT_EQ(Customization->PlacedRoot, Second);
	EXPECT_EQ(Project(), 2u);
	EXPECT_EQ(Customization->Builds, 6u);
}

TEST(FActorComponentDetailsTests, CombinesReflectedCameraAndCustomizedMeshInActorTable)
{
	FDetailCustomizationGuard MeshGuard{Durin::FDetailCustomizationRegistry::Get().RegisterDetailCustomization(Durin::DStaticMeshComponent::StaticClass(),
		Durin::LevelEditor::CreateStaticMeshComponentDetailsCustomization())};
	ASSERT_TRUE(MeshGuard.Handle);
	auto* Actor = Durin::NewObject<Durin::AActor>();
	ASSERT_NE(Actor->AddInstanceComponent(Durin::DCameraComponent::StaticClass(), "ViewCamera"), nullptr);
	ASSERT_NE(Actor->AddInstanceComponent(Durin::DStaticMeshComponent::StaticClass(), "Mesh"), nullptr);
	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost Editor(Context);
	for (const auto& [Search, Expected] : std::array{
		// The mesh customization and the camera's nested Post Process Materials both match.
		std::pair{"View Distance", 1u}, std::pair{"Materials", 2u}, std::pair{"Post Process Materials", 1u},
		std::pair{"ProjectionSettings", 1u}, std::pair{"OverrideMaterials", 0u}})
	{
		const auto Builder = Durin::CreateDetailLayoutBuilder(Search);
		Durin::LevelEditor::BuildActorComponentDetails(Editor, Actor, *Builder);
		EXPECT_EQ(Builder->GetVisibleRowCount(), Expected) << Search;
		if (std::string_view(Search) == "Post Process Materials")
		{
			const auto Rows = Durin::PropertyEditor::BuildVisiblePropertyRows(*Builder);
			ASSERT_EQ(Rows.size(), 1u);
			const auto* Array = std::get_if<std::shared_ptr<Durin::PropertyEditor::FCollectionPropertyEdit>>(&Rows.front().Binding);
			ASSERT_TRUE(Array);
			EXPECT_EQ((*Array)->Read(), (Durin::PropertyEditor::FCollectionSize{0, 0}));
		}
	}
	const auto Builder = Durin::LevelEditor::CreateLevelDetailLayout(Editor);
	Durin::LevelEditor::BuildActorComponentDetails(Editor, Actor, *Builder);
	const auto Rows = Durin::PropertyEditor::BuildVisibleDetailRows(*Builder);
	EXPECT_EQ(Builder->GetVisibleRowCount(), 5u);
	EXPECT_TRUE(std::ranges::any_of(Rows, [](const auto& Row) {
		const auto* Custom = std::get_if<Durin::PropertyEditor::FRetainedCustomRow>(&Row);
		return Custom && Custom->Content.GetMultiObjectId() == "StaticMesh.Materials";
	}));
	Durin::MarkObjectHierarchyAsGarbage(Actor);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FActorComponentDetailsTests, ActorCustomizationSelectsOnlyOwnedPrimaryComponents)
{
	auto* Actor = Durin::NewObject<Durin::AActor>();
	auto* Primary = Actor->AddInstanceComponent(Durin::DStaticMeshComponent::StaticClass(), "Primary");
	ASSERT_NE(Primary, nullptr);
	ASSERT_NE(Actor->AddInstanceComponent(Durin::DStaticMeshComponent::StaticClass(), "Secondary"), nullptr);
	auto* Other = Durin::NewObject<Durin::AActor>();
	auto* Foreign = Other->AddInstanceComponent(Durin::DStaticMeshComponent::StaticClass(), "Foreign");
	ASSERT_NE(Foreign, nullptr);
	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost Editor(Context);
	const auto Builder = Durin::LevelEditor::CreateLevelDetailLayout(Editor, "Static Mesh");
	Builder->ApplyCustomization(Actor, *Durin::LevelEditor::CreateActorComponentDetailsCustomization([Primary](Durin::AActor*) { return Primary; }));
	Durin::LevelEditor::BuildActorComponentDetails(Editor, Actor, *Builder);
	EXPECT_EQ(Builder->GetVisibleRowCount(), 1u);
	const auto FilteredBuilder = Durin::LevelEditor::CreateLevelDetailLayout(Editor, "Static Mesh");
	const std::array Targets{Primary, Primary, Foreign};
	Durin::LevelEditor::GetLevelDetailHostContext(*FilteredBuilder).ComponentDetailsTargets.emplace(std::begin(Targets), std::end(Targets));
	Durin::LevelEditor::BuildActorComponentDetails(Editor, Actor, *FilteredBuilder);
	EXPECT_EQ(FilteredBuilder->GetVisibleRowCount(), 1u);
	const auto EmptyBuilder = Durin::LevelEditor::CreateLevelDetailLayout(Editor, "Static Mesh");
	Durin::LevelEditor::GetLevelDetailHostContext(*EmptyBuilder).ComponentDetailsTargets.emplace();
	Durin::LevelEditor::BuildActorComponentDetails(Editor, Actor, *EmptyBuilder);
	EXPECT_EQ(EmptyBuilder->GetVisibleRowCount(), 0u);
	Durin::MarkObjectHierarchyAsGarbage(Actor);
	Durin::MarkObjectHierarchyAsGarbage(Other);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FActorComponentDetailsTests, KeepsRootlessActorEmptyAndExcludesGeneratedSegments)
{
	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost Editor(Context);
	auto* Actor = Durin::NewObject<Durin::AActor>();
	const auto EmptyBuilder = Durin::CreateDetailLayoutBuilder();
	Durin::LevelEditor::BuildActorComponentDetails(Editor, Actor, *EmptyBuilder);
	EXPECT_EQ(EmptyBuilder->GetVisibleRowCount(), 0u);
	EXPECT_EQ(Actor->GetRootComponent(), nullptr);
	auto* Level = Durin::NewObject<Durin::DLevel>();
	auto* SplineActor = Level->SpawnActor<Durin::ASplineMeshActor>("GeneratedDetailsActor");
	auto* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	SplineActor->SetPathMesh(Mesh);
	SplineActor->GetSplineComponent()->SetSplinePoints({
		Durin::FSplinePoint({0.0, 0.0, 0.0}), Durin::FSplinePoint({100.0, 0.0, 0.0})});
	ASSERT_FALSE(SplineActor->FindComponentsByClass<Durin::DSplineMeshComponent>().empty());
	const auto GeneratedBuilder = Durin::CreateDetailLayoutBuilder("SplineMeshComponent");
	Durin::LevelEditor::BuildActorComponentDetails(Editor, SplineActor, *GeneratedBuilder);
	EXPECT_EQ(GeneratedBuilder->GetVisibleRowCount(), 0u);
	Durin::MarkObjectHierarchyAsGarbage(Actor);
	Durin::MarkObjectHierarchyAsGarbage(Level);
	Durin::MarkAsGarbage(Mesh);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(IDetailLayoutBuilderTests, SearchesCategoryLabelsAndMovesPropertiesOutOfDefaultRows)
{
	auto* Component = Durin::NewObject<Durin::DSceneComponent>();
	auto* Property = Component->GetClass()->FindPropertyByName("RelativeLocation");
	ASSERT_NE(Property, nullptr);
	const auto Layout = Durin::CreateDetailLayoutBuilder("Spatial Controls");
	auto& Category = Layout->EditCategory("Transform", "Spatial Controls");
	EXPECT_EQ(&Category, &Layout->EditCategory("Transform"));
	EXPECT_TRUE(Category.AddProperty(Durin::PropertyEditor::MakePropertyHandle(*Component, "RelativeLocation")));
	EXPECT_TRUE(Layout->IsDefaultPropertySuppressed(Component, *Property, 0));
	EXPECT_EQ(Layout->GetVisibleRowCount(), 1u);
	Layout->HideCategory("Transform");
	EXPECT_TRUE(Layout->IsCategoryHidden("Transform"));
	EXPECT_EQ(Layout->GetVisibleRowCount(), 0u);
	Durin::MarkObjectHierarchyAsGarbage(Component);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(IDetailLayoutBuilderTests, BindsCustomizationContextAndRendersCategoryOrder)
{
	auto* Actor = Durin::NewObject<Durin::AActor>();
	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost Editor(Context);
	// Exercises the public interface without depending on the concrete builder.
	class FCategoryCustomization final : public Durin::IDetailCustomization
	{
	public:
		auto CustomizeDetails(Durin::IDetailLayoutBuilder& Layout) -> void override
		{
			Object = Layout.GetObject();
			Host = &Durin::LevelEditor::GetLevelDetailHostContext(Layout).Editor;
			auto& Later = Layout.EditCategory("Later");
			Later.SetSortOrder(10);
			Later.AddCustomRow("shared");
			auto& Earlier = Layout.EditCategory("Earlier");
			Earlier.SetSortOrder(-10);
			Earlier.AddCustomRow("shared");
			Layout.EditCategory("Hidden").AddCustomRow("shared");
			Layout.HideCategory("Hidden");
		}
		Durin::DObject* Object = nullptr;
		Durin::LevelEditor::ILevelEditor* Host = nullptr;
	};
	FCategoryCustomization Customization;
	const auto Layout = Durin::LevelEditor::CreateLevelDetailLayout(Editor, "shared");
	Layout->ApplyCustomization(Actor, Customization);
	EXPECT_EQ(Customization.Object, Actor);
	EXPECT_EQ(Customization.Host, &Editor);
	EXPECT_EQ(Layout->GetVisibleRowCount(), 2u);
	const auto Categories = Layout->GetRootTreeNodes();
	ASSERT_EQ(Categories.size(), 2u);
	EXPECT_EQ(Categories[0]->GetGroup().Label, "Earlier");
	EXPECT_EQ(Categories[1]->GetGroup().Label, "Later");
	Durin::MarkObjectHierarchyAsGarbage(Actor);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FEditorVisualizationCollectorTests, UsesTheSameLinesForRenderingAndPicking)
{
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>();
	EXPECT_TRUE(World->InitWorld());
	Durin::DLevel* Level = World->GetPersistentLevel();
	Durin::ACameraActor* Actor = Level->SpawnActor<Durin::ACameraActor>("Camera");
	ASSERT_NE(Actor, nullptr);
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	Durin::FSceneView View;
	ASSERT_TRUE(Client.CalcSceneView(800, 600, View));
	const Durin::FVector3 Center = Client.GetCameraTransform().GetLocation() + Client.GetCameraTransform().GetForwardVector() * 5.0;
	Durin::LevelEditor::FEditorVisualizationCollector Collector;
	Collector.AddLine({Center - Client.GetCameraTransform().GetRightVector(), Center + Client.GetCameraTransform().GetRightVector(), {1.0f, 0.5f, 0.25f, 1.0f}, 3.0f, 7.0f, 4, Actor, Actor->GetCameraComponent()});
	View.SimpleElements = {};
	Collector.AppendToView(View);
	const auto WorldLines = GetWorldSimpleElements(
		View, Durin::ESimpleElementType::Line);
	ASSERT_EQ(WorldLines.size(), 1u);
	EXPECT_FLOAT_EQ(std::get<Durin::FSimpleElementLine>(
		WorldLines.front()->Value).Style.WidthPixels, 3.0f);
	Durin::FVector2f ScreenCenter;
	ASSERT_TRUE(Durin::SceneViewProjection::ProjectWorldToViewport(View, Center, ScreenCenter));
	const Durin::LevelEditor::FEditorVisualizationHit Hit = Collector.HitTest(View, ScreenCenter);
	Durin::LevelEditor::FEditorVisualizationCollector PreviewOnly;
	PreviewOnly.AddLine({.Start = Center - Client.GetCameraTransform().GetRightVector(),
		.End = Center + Client.GetCameraTransform().GetRightVector(),
		.Actor = Actor, .Component = Actor->GetCameraComponent(), .bHitTest = false});
	View.SimpleElements = {};
	PreviewOnly.AppendToView(View);
	EXPECT_EQ(GetWorldSimpleElements(View, Durin::ESimpleElementType::Line).size(), 1u);
	EXPECT_EQ(PreviewOnly.HitTest(View, ScreenCenter).Actor, nullptr);
	EXPECT_EQ(Hit.Actor, Actor);
	EXPECT_EQ(Hit.Component, Actor->GetCameraComponent());
	EXPECT_EQ(Collector.HitTest(View, ScreenCenter + Durin::FVector2f(0.0f, 50.0f)).Actor, nullptr);
}

TEST(FLevelEditorViewportClientTests, PartitionSelectionTracksEditsAndClearsWithSelection)
{
	using namespace Durin;
	Tests::FActorEditorFixture Fixture;
	auto* World = Fixture.GetWorld();
	auto* Actor = World->SpawnActor<AActor>("PreviewActor");
	ASSERT_TRUE(Actor && World->CreateWorldPartition());
	LevelEditor::FLevelEditorViewportClient Client;
	Client.SetEditorOwner(Fixture.GetEditor());
	Client.InitializeForLevel(World->GetPersistentLevel());
	Client.SetSelectedActors({Actor}, Actor);
	Client.UpdatePartitionPreview();
	EXPECT_TRUE(Client.GetPartitionLabel().empty());
	Client.bShowPartitionPreview = true;
	Client.UpdatePartitionPreview();
	EXPECT_EQ(Client.GetPartitionLabel(), "L0_X0_Y0");
	FSceneViewFamily Family;
	ASSERT_TRUE(Client.CalcSceneViewFamily(800, 600, nullptr, Family));
	EXPECT_EQ(Family.GetViews().back().SimpleElements.GetElements().size(), 5u);

	auto* History = Fixture.GetTransactions();
	History->Begin("Partition", "Make actor persistent");
	Actor->SetIsSpatiallyLoaded(false);
	History->End();
	Client.UpdatePartitionPreview();
	EXPECT_EQ(Client.GetPartitionLabel(), "Always loaded");
	ASSERT_TRUE(History->Undo());
	Client.UpdatePartitionPreview();
	EXPECT_EQ(Client.GetPartitionLabel(), "L0_X0_Y0");
	Client.SetSelectedActors({}, nullptr);
	EXPECT_TRUE(Client.GetPartitionLabel().empty());
}

TEST(FLevelEditorViewportClientTests, PublishesWorldGridStateToTheSceneView)
{
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	Durin::FSceneView View;
	ASSERT_TRUE(Client.CalcSceneView(800, 600, View));
	EXPECT_TRUE(View.EditorGrid.bVisible);
	EXPECT_DOUBLE_EQ(View.EditorGrid.Height, 0.0);
	EXPECT_GT(View.EditorGrid.FadeDistance, 0.0f);
	EXPECT_GT(View.EditorGrid.AxisXColor.r, View.EditorGrid.AxisXColor.g);
	EXPECT_GT(View.EditorGrid.AxisYColor.g, View.EditorGrid.AxisYColor.r);

	Client.SetGridVisible(false);
	ASSERT_TRUE(Client.CalcSceneView(800, 600, View));
	EXPECT_FALSE(View.EditorGrid.bVisible);
}

TEST(FEditorVisualizationCollectorTests, UsesTheSameIconsForRenderingAndDepthIndependentPicking)
{
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>();
	EXPECT_TRUE(World->InitWorld());
	Durin::DLevel* Level = World->GetPersistentLevel();
	Durin::ACameraActor* Actor = Level->SpawnActor<Durin::ACameraActor>("Camera");
	ASSERT_NE(Actor, nullptr);
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	Durin::FSceneView View;
	ASSERT_TRUE(Client.CalcSceneView(800, 600, View));
	const Durin::FVector3 Center = Client.GetCameraTransform().GetLocation() + Client.GetCameraTransform().GetForwardVector() * 5.0;
	Durin::LevelEditor::FEditorVisualizationCollector Collector;
	Collector.AddIcon({Durin::LevelEditor::EEditorVisualizationIcon::Camera, Center, Durin::FVector4f(1.0f), 30.0f, 3.0f, 100, Actor, Actor->GetCameraComponent(), true});
	View.SimpleElements = {};
	Collector.AppendToView(View);
	const auto WorldSprites = GetWorldSimpleElements(
		View, Durin::ESimpleElementType::Sprite);
	ASSERT_EQ(WorldSprites.size(), 1u);
	EXPECT_FLOAT_EQ(std::get<Durin::FSimpleElementSprite>(
		WorldSprites.front()->Value).SizePixels.x, 30.0f);
	Durin::FVector2f ScreenCenter;
	ASSERT_TRUE(Durin::SceneViewProjection::ProjectWorldToViewport(View, Center, ScreenCenter));
	const Durin::LevelEditor::FEditorVisualizationHit Hit = Collector.HitTest(View, ScreenCenter + Durin::FVector2f(14.0f, 0.0f));
	EXPECT_EQ(Hit.Actor, Actor);
	EXPECT_TRUE(Hit.bDepthIndependent);
	EXPECT_EQ(Collector.HitTest(View, ScreenCenter + Durin::FVector2f(24.0f, 0.0f)).Actor, nullptr);
}

TEST(FEditorVisualizationCollectorTests, UsesScreenSizedBoxesForRenderingAndPicking)
{
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>();
	EXPECT_TRUE(World->InitWorld());
	Durin::DLevel* Level = World->GetPersistentLevel();
	Durin::ACameraActor* Actor = Level->SpawnActor<Durin::ACameraActor>("Camera");
	ASSERT_NE(Actor, nullptr);
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	Durin::FSceneView View;
	ASSERT_TRUE(Client.CalcSceneView(800, 600, View));
	const Durin::FVector3 Center = Client.GetCameraTransform().GetLocation() + Client.GetCameraTransform().GetForwardVector() * 5.0;
	const Durin::LevelEditor::FEditorSubElementSelection Element{Durin::LevelEditor::EEditorSubElementKind::Point, 3};
	Durin::LevelEditor::FEditorVisualizationBox Box{Center, Durin::FVector4f(1.0f), 12.0f, 5.0f, 80,
		Actor, Actor->GetCameraComponent(), true};
	Box.Element = Element;
	Durin::LevelEditor::FEditorVisualizationCollector Collector;
	Collector.AddBox(Box);
	const size_t InitialPrimitiveCount = View.OverlayPrimitives.size();
	Collector.AppendToView(View);
	ASSERT_EQ(View.OverlayPrimitives.size(), InitialPrimitiveCount + 1);
	EXPECT_EQ(View.OverlayPrimitives.back().Shape, Durin::EViewOverlayShape::Box);
	Durin::FVector2f ScreenCenter;
	ASSERT_TRUE(Durin::SceneViewProjection::ProjectWorldToViewport(View, Center, ScreenCenter));
	const Durin::LevelEditor::FEditorVisualizationHit Hit = Collector.HitTest(View, ScreenCenter + Durin::FVector2f(10.0f, 0.0f));
	EXPECT_EQ(Hit.Actor, Actor);
	EXPECT_EQ(Hit.Component, Actor->GetCameraComponent());
	EXPECT_EQ(Hit.Element, Element);
	EXPECT_TRUE(Hit.bDepthIndependent);
	EXPECT_EQ(Collector.HitTest(View, ScreenCenter + Durin::FVector2f(12.0f, 0.0f)).Actor, nullptr);
	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FEditorVisualizationCollectorTests, AppliesOptionalHoverColorWithoutRegeneratingPrimitives)
{
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>();
	EXPECT_TRUE(World->InitWorld());
	Durin::DLevel* Level = World->GetPersistentLevel();
	Durin::ACameraActor* Actor = Level->SpawnActor<Durin::ACameraActor>("Camera");
	ASSERT_NE(Actor, nullptr);
	Durin::LevelEditor::FEditorVisualizationCollector Collector;
	const Durin::FVector4f BaseColor{1.0f, 0.0f, 0.0f, 1.0f};
	const Durin::FVector4f HoverColor{0.0f, 1.0f, 0.0f, 1.0f};
	Collector.AddIcon({Durin::LevelEditor::EEditorVisualizationIcon::Camera, {0.0, 0.0, 5.0}, BaseColor, 30.0f, 3.0f, 100,
		Actor, Actor->GetCameraComponent(), true, HoverColor});

	Durin::FSceneView BaseView;
	Collector.AppendToView(BaseView);
	Durin::FSceneView HoveredView;
	Collector.AppendToView(HoveredView, Actor);
	const auto BaseSprites = GetWorldSimpleElements(
		BaseView, Durin::ESimpleElementType::Sprite);
	const auto HoveredSprites = GetWorldSimpleElements(
		HoveredView, Durin::ESimpleElementType::Sprite);
	ASSERT_EQ(BaseSprites.size(), 1u);
	ASSERT_EQ(HoveredSprites.size(), 1u);
	EXPECT_EQ(std::get<Durin::FSimpleElementSprite>(
		BaseSprites.front()->Value).Color, BaseColor);
	EXPECT_EQ(std::get<Durin::FSimpleElementSprite>(
		HoveredSprites.front()->Value).Color, HoverColor);
	EXPECT_EQ(Collector.GetIcons().front().Color, BaseColor);

	Durin::MarkObjectHierarchyAsGarbage(Actor);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	Durin::FSceneView ExpiredView;
	Collector.AppendToView(ExpiredView);
	EXPECT_TRUE(ExpiredView.SimpleElements.GetElements().empty());
	EXPECT_EQ(Collector.HitTest(HoveredView, {0.0f, 0.0f}).Actor, nullptr);
}

TEST(FEditorVisualizationCollectorTests, PreservesExactComponentAndSubElementHitIdentity)
{
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>();
	EXPECT_TRUE(World->InitWorld());
	Durin::DLevel* Level = World->GetPersistentLevel();
	Durin::ACameraActor* Actor = Level->SpawnActor<Durin::ACameraActor>("Camera");
	ASSERT_NE(Actor, nullptr);
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	Durin::FSceneView View;
	ASSERT_TRUE(Client.CalcSceneView(800, 600, View));
	const Durin::FVector3 Center = Client.GetCameraTransform().GetLocation() + Client.GetCameraTransform().GetForwardVector() * 5.0;
	const Durin::LevelEditor::FEditorSubElementSelection Element{Durin::LevelEditor::EEditorSubElementKind::Point, 3};
	Durin::LevelEditor::FEditorVisualizationIcon Icon{Durin::LevelEditor::EEditorVisualizationIcon::Camera, Center, Durin::FVector4f(1.0f), 30.0f, 3.0f, 100,
		Actor, Actor->GetCameraComponent(), true};
	Icon.Element = Element;
	Durin::LevelEditor::FEditorVisualizationCollector Collector;
	Collector.AddIcon(Icon);
	Durin::FVector2f ScreenCenter;
	ASSERT_TRUE(Durin::SceneViewProjection::ProjectWorldToViewport(View, Center, ScreenCenter));
	const Durin::LevelEditor::FEditorVisualizationHit Hit = Collector.HitTest(View, ScreenCenter);
	EXPECT_EQ(Hit.Actor, Actor);
	EXPECT_EQ(Hit.Component, Actor->GetCameraComponent());
	EXPECT_EQ(Hit.Element, Element);
}

TEST(FLevelEditorViewportClientTests, PicksAndHighlightsTheVisualizersSubmittedViewAfterResizeAndCameraMotion)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	class FViewVisualizer final : public IComponentEditorVisualizer
	{
	public:
		mutable const FSceneView* LastView = nullptr;
		mutable int DrawCount = 0;
		FVector3 Forward;
		auto DrawVisualization(DActorComponent* Component, const FEditorVisualizationContext& Context,
			FEditorVisualizationCollector& Collector) const -> void override
		{
			++DrawCount;
			LastView = &Context.View;
			Collector.AddIcon({EEditorVisualizationIcon::Camera, Context.View.ViewLocation + Forward * 5.0,
				FVector4f(1, 0, 0, 1), 16.f, 2.f, 100, Component->GetOwner(), Component, true, FVector4f(0, 1, 0, 1)});
		}
	};
	auto Visualizer = std::make_shared<FViewVisualizer>();
	FCustomizationGuard Guard{FLevelEditorCustomizationRegistry::Get().RegisterComponentVisualizer(DCameraComponent::StaticClass(), Visualizer)};
	ASSERT_TRUE(Guard.Handle);
	auto* World = NewObject<DWorld>();
	World->InitWorld();
	auto* Level = World->GetPersistentLevel();
	auto* Actor = Level->SpawnActor<ACameraActor>("Camera");
	ASSERT_TRUE(Actor);
	FLevelEditorViewportClient Client;
	Client.InitializeForLevel(Level);
	Visualizer->Forward = Client.GetCameraTransform().GetForwardVector();
	auto Backend = std::make_unique<FCaptureHitProxyBackend>();
	auto* Capture = Backend.get();
	Client.SetPickingBackendForTesting(std::move(Backend));

	auto Viewport = FSceneViewport::CreateOffscreen(&Client);
	FSceneViewFamily First;
	ASSERT_TRUE(Client.CalcSceneViewFamily(800, 600, Viewport.get(), First));
	EXPECT_EQ(Visualizer->DrawCount, 0);
	auto Other = First;
	auto OtherViewport = FSceneViewport::CreateOffscreen(nullptr);
	FSceneViewExtensions::SetupViewExtensions(Other, OtherViewport.get());
	EXPECT_EQ(Visualizer->DrawCount, 0);
	FSceneViewExtensions::SetupViewExtensions(First, Viewport.get());
	EXPECT_EQ(Visualizer->LastView, &First.GetViews().front());
	Client.MoveCameraLocal({0, 3, 0});
	FSceneView InputView;
	ASSERT_TRUE(Client.BuildViewMatrices(960, 400, InputView));
	const FVector2f Cursor{480.f, 200.f};
	Client.UpdateHoveredVisualizationWithView(Level, InputView, Cursor);
	const auto Pick = Client.PickViewport(Level, InputView, Cursor, EViewportPickLayer::EditorVisualization);
	ASSERT_TRUE(Pick.Hit);
	EXPECT_EQ(Pick.Hit->Actor.Get(), Actor);
	EXPECT_EQ(Visualizer->DrawCount, 2); // Hover and click share the updated input projection.
	ASSERT_EQ(Capture->Captured.Overlays.size(), 1u);
	const auto& Quad = Capture->Captured.Overlays.front().Vertices;
	EXPECT_LT(Quad[0].ClipPosition.x, 0.f);
	EXPECT_GT(Quad[2].ClipPosition.x, 0.f);
	FSceneViewFamily Next;
	ASSERT_TRUE(Client.CalcSceneViewFamily(960, 400, Viewport.get(), Next));
	FSceneViewExtensions::SetupViewExtensions(Next, Viewport.get());
	const auto& Submitted = Next.GetViews().front();
	EXPECT_FALSE(Submitted.SimpleElements.IsSealed());
	EXPECT_EQ(Visualizer->LastView, &Submitted);
	EXPECT_EQ(Visualizer->DrawCount, 3);
	EXPECT_EQ(Submitted.ViewProjectionMatrix, Capture->Captured.View.ViewProjectionMatrix);
	EXPECT_EQ(Submitted.ViewRect, Capture->Captured.View.ViewRect);
	const auto Sprites = GetWorldSimpleElements(Submitted, ESimpleElementType::Sprite);
	ASSERT_EQ(Sprites.size(), 1u);
	EXPECT_EQ(std::get<FSimpleElementSprite>(Sprites.front()->Value).Color, FVector4f(0, 1, 0, 1));
}

TEST(FCameraComponentVisualizerTests, DrawsOnlyAnIconUntilSelected)
{
	auto& Publisher = Durin::FEditorStyle::Get();
	ASSERT_FALSE(Publisher.GetSource());
	struct FResetStyle
	{
		~FResetStyle() { Durin::FEditorStyle::Get().Shutdown(); }
	} Reset;
	auto Theme = Durin::FEditorTheme::ForPreferences(true, 1.5f);
	Theme.Visuals.AxisX = {.25f, .5f, .75f, .6f};
	ASSERT_TRUE(Publisher.Publish(Theme));
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>();
	EXPECT_TRUE(World->InitWorld());
	Durin::DLevel* Level = World->GetPersistentLevel();
	Durin::ACameraActor* Actor = Level->SpawnActor<Durin::ACameraActor>("Camera");
	ASSERT_NE(Actor, nullptr);
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	Actor->GetCameraComponent()->SetWorldLocation(Client.GetCameraTransform().GetLocation() + Client.GetCameraTransform().GetForwardVector() * 5.0);
	Durin::FSceneView View;
	ASSERT_TRUE(Client.CalcSceneView(800, 600, View));
	EXPECT_FLOAT_EQ(View.EditorGrid.AxisXColor.r, .25f);
	EXPECT_FLOAT_EQ(View.EditorGrid.AxisXColor.a, .6f * .82f);
	const std::shared_ptr<Durin::LevelEditor::IComponentEditorVisualizer> Visualizer = Durin::LevelEditor::CreateCameraComponentVisualizer();
	ASSERT_NE(Visualizer, nullptr);

	Durin::LevelEditor::FEditorVisualizationCollector Unselected;
	Visualizer->DrawVisualization(Actor->GetCameraComponent(), {View, Level, false, false}, Unselected);
	EXPECT_EQ(Unselected.GetIcons().size(), 1u);
	EXPECT_TRUE(Unselected.GetLines().empty());
	EXPECT_FLOAT_EQ(Unselected.GetIcons().front().SizePixels, 54.f);
	EXPECT_TRUE(Unselected.GetIcons().front().HoverColor.has_value());
	EXPECT_FLOAT_EQ(Unselected.GetIcons().front().HitPaddingPixels, 6.f);
	ASSERT_TRUE(Publisher.Publish(Durin::FEditorTheme::ForPreferences(false, 1.25f)));
	Actor->GetCameraComponent()->SetProjectionParameters(60.0f, 0.25f, 1.0f);
	Durin::LevelEditor::FEditorVisualizationCollector Selected;
	Visualizer->DrawVisualization(Actor->GetCameraComponent(), {View, Level, true, true}, Selected);
	EXPECT_EQ(Selected.GetIcons().size(), 1u);
	EXPECT_FLOAT_EQ(Selected.GetIcons().front().SizePixels, 50.f);
	EXPECT_FALSE(Selected.GetIcons().front().HoverColor.has_value());
	ASSERT_EQ(Selected.GetLines().size(), 13u);
	const Durin::FVector3 Forward = Actor->GetCameraComponent()->GetWorldRotation() * Durin::FVectorConstants::Forward;
	const Durin::FVector3 Origin = Actor->GetCameraComponent()->GetWorldLocation();
	EXPECT_NEAR(Durin::Math::Dot(Selected.GetLines()[0].Start - Origin, Forward), 0.25, 1.e-5);
	EXPECT_NEAR(Durin::Math::Dot(Selected.GetLines()[0].End - Origin, Forward), 0.25, 1.e-5);
	EXPECT_EQ(Selected.GetLines()[2].Pattern, Durin::ESimpleElementLinePattern::Solid);
	const auto& ExpectedForwardColor = Durin::FEditorStyle::Get().GetVisuals().AxisX;
	EXPECT_FLOAT_EQ(Selected.GetLines().back().Color.r, ExpectedForwardColor.x);
	EXPECT_FLOAT_EQ(Selected.GetLines().back().Color.g, ExpectedForwardColor.y);
	EXPECT_FLOAT_EQ(Selected.GetLines().back().Color.b, ExpectedForwardColor.z);
	EXPECT_FLOAT_EQ(Selected.GetLines().back().WidthPixels, 3.0f);
}

TEST(FCameraComponentVisualizerTests, UsesTheActualFarPlaneAtExtremeFieldOfView)
{
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>();
	EXPECT_TRUE(World->InitWorld());
	Durin::DLevel* Level = World->GetPersistentLevel();
	Durin::ACameraActor* Actor = Level->SpawnActor<Durin::ACameraActor>("Camera");
	ASSERT_NE(Actor, nullptr);
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	Actor->GetCameraComponent()->SetWorldLocation(Client.GetCameraTransform().GetLocation() + Client.GetCameraTransform().GetForwardVector() * 5.0);
	Actor->GetCameraComponent()->SetProjectionParameters(170.0f, 0.1f, 1000.0f);
	Durin::FSceneView View;
	ASSERT_TRUE(Client.CalcSceneView(800, 600, View));
	const std::shared_ptr<Durin::LevelEditor::IComponentEditorVisualizer> Visualizer = Durin::LevelEditor::CreateCameraComponentVisualizer();
	Durin::LevelEditor::FEditorVisualizationCollector Collector;
	Visualizer->DrawVisualization(Actor->GetCameraComponent(), {View, Level, true, true}, Collector);
	ASSERT_EQ(Collector.GetLines().size(), 13u);
	EXPECT_EQ(std::ranges::count_if(Collector.GetLines(), [](const Durin::LevelEditor::FEditorVisualizationLine& Line) {
		return Line.Pattern == Durin::ESimpleElementLinePattern::Dashed;
	}), 0);
	const Durin::FVector3 Forward = Actor->GetCameraComponent()->GetWorldRotation() * Durin::FVectorConstants::Forward;
	const Durin::FVector3 Origin = Actor->GetCameraComponent()->GetWorldLocation();
	EXPECT_NEAR(Durin::Math::Dot(Collector.GetLines()[2].Start - Origin, Forward), 1000.0, 1.e-4);
	EXPECT_NEAR(Durin::Math::Dot(Collector.GetLines()[2].End - Origin, Forward), 1000.0, 1.e-4);
	EXPECT_TRUE(std::ranges::all_of(Collector.GetLines(), [](const Durin::LevelEditor::FEditorVisualizationLine& Line) {
		return Durin::Math::IsFinite(Line.End - Line.Start)
			&& Durin::Math::Length(Line.End - Line.Start) > Durin::SmallNumber;
	}));
}

TEST(FDirectionalLightComponentVisualizerTests, DrawsSelectableIconAndSelectedDirectionCue)
{
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>();
	EXPECT_TRUE(World->InitWorld());
	Durin::DLevel* Level = World->GetPersistentLevel();
	auto* Actor = Level->SpawnActor<Durin::ADirectionalLightActor>("DirectionalLight");
	ASSERT_NE(Actor, nullptr);
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	Actor->GetLightComponent()->SetWorldLocation(Client.GetCameraTransform().GetLocation() + Client.GetCameraTransform().GetForwardVector() * 10.0);
	Durin::FSceneView View;
	ASSERT_TRUE(Client.CalcSceneView(800, 600, View));
	const std::shared_ptr<Durin::LevelEditor::IComponentEditorVisualizer> Visualizer = Durin::LevelEditor::CreateDirectionalLightComponentVisualizer();
	ASSERT_NE(Visualizer, nullptr);

	Durin::LevelEditor::FEditorVisualizationCollector Unselected;
	Visualizer->DrawVisualization(Actor->GetLightComponent(), {View, Level, false, false}, Unselected);
	ASSERT_EQ(Unselected.GetIcons().size(), 1u);
	EXPECT_EQ(Unselected.GetIcons().front().Icon, Durin::LevelEditor::EEditorVisualizationIcon::DirectionalLight);
	EXPECT_TRUE(Unselected.GetLines().empty());

	Durin::LevelEditor::FEditorVisualizationCollector Selected;
	Visualizer->DrawVisualization(Actor->GetLightComponent(), {View, Level, true, true}, Selected);
	ASSERT_EQ(Selected.GetIcons().size(), 1u);
	ASSERT_EQ(Selected.GetLines().size(), 5u);
	EXPECT_TRUE(Selected.GetPrimitives().empty());
	const Durin::FVector3 Origin = Actor->GetLightComponent()->GetWorldLocation();
	const Durin::FVector3 Forward = Actor->GetLightComponent()->GetWorldRotation() * Durin::FVectorConstants::Forward;
	const Durin::LevelEditor::FEditorVisualizationLine& Shaft = Selected.GetLines().front();
	EXPECT_NEAR(Durin::Math::Length(Shaft.Start - Origin), 0.0, 1.e-6);
	EXPECT_GT(Durin::Math::Dot(Shaft.End - Shaft.Start, Forward), 0.0);
	EXPECT_FLOAT_EQ(Shaft.WidthPixels, Durin::FEditorStyle::Get().GetVisuals().Pixels(2.0f));
	EXPECT_TRUE(std::ranges::all_of(Selected.GetLines(), [](const auto& Line) {
		return Durin::Math::IsFinite(Line.End - Line.Start)
			&& Durin::Math::Length(Line.End - Line.Start) > Durin::SmallNumber;
	}));
	EXPECT_TRUE(Selected.GetIcons().front().bDepthIndependentHit);
}

TEST(FPostProcessVolumeVisualizerTests, MixedFlagsApplyOnlyToVolumeSelections)
{
	using namespace Durin;
	using namespace Durin::LevelEditor::DetailsPanelTargeting;
	auto* World = NewObject<DWorld>();
	ASSERT_TRUE(World->InitWorld());
	auto* A = World->SpawnActor<APostProcessVolume>();
	auto* B = World->SpawnActor<APostProcessVolume>();
	ASSERT_TRUE(A && B);
	A->SetUnbound(true);
	B->bEnabled = false;
	std::vector<TObjectPtr<AActor>> Actors{A, B};
	const auto Mixed = GetVolumeSelection(Actors);
	ASSERT_TRUE(Mixed && Mixed->MixedEnabled && Mixed->MixedUnbound);
	SetVolumeFlag(Actors, "bEnabled", true);
	SetVolumeFlag(Actors, "bUnbound", false);
	EXPECT_TRUE(A->bEnabled && B->bEnabled);
	EXPECT_FALSE(A->IsUnbound() || B->IsUnbound());
	Actors.emplace_back(World->SpawnActor<AActor>());
	EXPECT_FALSE(GetVolumeSelection(Actors));
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FPostProcessVolumeVisualizerTests, FalloffFollowsRotatedBoundsAndUnboundKeepsPickTarget)
{
	using namespace Durin;
	using namespace Durin::LevelEditor;
	auto* World = NewObject<DWorld>();
	ASSERT_TRUE(World->InitWorld());
	auto* Volume = World->SpawnActor<APostProcessVolume>();
	ASSERT_TRUE(Volume);
	auto* Box = Volume->GetBox();
	ASSERT_TRUE(Box->SetBoxHalfExtent({1., 2., 3.}));
	Box->SetWorldScale3D({-2., 3., 1.});
	Box->SetWorldRotation(glm::angleAxis(glm::radians(35.), FVector3(0., 0., 1.)));
	Volume->BlendRadius = 4.;
	FLevelEditorViewportClient Client;
	Box->SetWorldLocation(Client.GetCameraTransform().GetLocation() + Client.GetCameraTransform().GetForwardVector() * 15.);
	FSceneView View;
	ASSERT_TRUE(Client.CalcSceneView(800, 600, View));
	FPostProcessVolumeVisualizer Visualizer;
	FEditorVisualizationCollector Local;
	Visualizer.DrawVisualization(Volume, {View, Volume->GetLevel(), true, true}, Local);
	ASSERT_GT(Local.GetLines().size(), 12u);
	for (const auto& Line : Local.GetLines())
	{
		double Distance;
		Volume->EncompassesPoint(Line.Start, 0., &Distance);
		EXPECT_NEAR(Distance, Line.bHitTest ? 0. : Volume->BlendRadius, 1.e-8);
	}
	auto* Radius = Volume->GetClass()->FindPropertyByName("BlendRadius");
	auto* Extent = Box->GetClass()->FindPropertyByName("BoxHalfExtent");
	ASSERT_TRUE(Radius && Extent);
	EXPECT_TRUE(Volume->CanEditChange(Radius));
	EXPECT_TRUE(Box->CanEditChange(Extent));
	const auto RadiusHandle = PropertyEditor::MakePropertyHandle(*Volume, "BlendRadius");
	const auto ExtentHandle = PropertyEditor::MakePropertyHandle(*Box, "BoxHalfExtent");
	ASSERT_TRUE(RadiusHandle && ExtentHandle);
	EXPECT_EQ(RadiusHandle->GetEditState(), EPropertyEditState::Editable);
	EXPECT_EQ(ExtentHandle->GetEditState(), EPropertyEditState::Editable);
	Volume->SetUnbound(true);
	EXPECT_EQ(RadiusHandle->GetEditState(), EPropertyEditState::ReadOnly);
	EXPECT_EQ(ExtentHandle->GetEditState(), EPropertyEditState::ReadOnly);
	EXPECT_FALSE(Volume->CanEditChange(Radius));
	EXPECT_FALSE(Box->CanEditChange(Extent));
	FEditorVisualizationCollector Global;
	Visualizer.DrawVisualization(Volume, {View, Volume->GetLevel(), true, true}, Global);
	EXPECT_TRUE(Global.GetLines().empty());
	FVector2f Center;
	ASSERT_TRUE(SceneViewProjection::ProjectWorldToViewport(View, Box->GetWorldLocation(), Center));
	EXPECT_EQ(Global.HitTest(View, Center).Actor, Volume);
	EXPECT_EQ(Volume->BlendRadius, 4.);
	MarkObjectHierarchyAsGarbage(World);
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FPlayerStartActorVisualizerTests, DrawsSelectableSpawnShapeAndFacingCue)
{
	Durin::DWorld* World = Durin::NewObject<Durin::DWorld>();
	EXPECT_TRUE(World->InitWorld());
	Durin::DLevel* Level = World->GetPersistentLevel();
	auto* PlayerStart = Level->SpawnActor<Durin::APlayerStart>("PlayerStart");
	ASSERT_NE(PlayerStart, nullptr);
	Durin::LevelEditor::FLevelEditorViewportClient Client;
	const Durin::FVector3 Origin = Client.GetCameraTransform().GetLocation()
		+ Client.GetCameraTransform().GetForwardVector() * 5.0;
	PlayerStart->GetRootComponent()->SetWorldLocation(Origin);
	Durin::FSceneView View;
	ASSERT_TRUE(Client.CalcSceneView(800, 600, View));
	const std::shared_ptr<Durin::LevelEditor::IActorEditorVisualizer> Visualizer =
		Durin::LevelEditor::CreatePlayerStartActorVisualizer();
	ASSERT_NE(Visualizer, nullptr);

	Durin::LevelEditor::FEditorVisualizationCollector Unselected;
	Visualizer->DrawVisualization(PlayerStart, {View, Level, false, false}, Unselected);
	ASSERT_EQ(Unselected.GetIcons().size(), 1u);
	EXPECT_EQ(Unselected.GetIcons().front().Icon, Durin::LevelEditor::EEditorVisualizationIcon::PlayerStart);
	EXPECT_FLOAT_EQ(Unselected.GetIcons().front().SizePixels, Durin::FEditorStyle::Get().GetVisuals().Pixels(36.0f));
	EXPECT_TRUE(Unselected.GetIcons().front().HoverColor.has_value());
	EXPECT_TRUE(Unselected.GetLines().empty());
	EXPECT_TRUE(Unselected.GetBoxes().empty());
	Durin::FVector2f ScreenCenter;
	ASSERT_TRUE(Durin::SceneViewProjection::ProjectWorldToViewport(View, Origin, ScreenCenter));
	const Durin::LevelEditor::FEditorVisualizationHit Hit = Unselected.HitTest(View, ScreenCenter);
	EXPECT_EQ(Hit.Actor, PlayerStart);
	EXPECT_EQ(Hit.Component, PlayerStart->GetRootComponent());
	EXPECT_TRUE(Hit.bDepthIndependent);

	Durin::LevelEditor::FEditorVisualizationCollector Selected;
	Visualizer->DrawVisualization(PlayerStart, {View, Level, true, true}, Selected);
	ASSERT_EQ(Selected.GetIcons().size(), 1u);
	EXPECT_FLOAT_EQ(Selected.GetIcons().front().SizePixels, Durin::FEditorStyle::Get().GetVisuals().Pixels(40.0f));
	EXPECT_FALSE(Selected.GetIcons().front().HoverColor.has_value());
	EXPECT_EQ(Selected.GetLines().size(), 105u);
	EXPECT_FLOAT_EQ(Selected.GetLines().front().WidthPixels, Durin::FEditorStyle::Get().GetVisuals().Pixels(2.0f));
	EXPECT_TRUE(Selected.GetPrimitives().empty());
	const Durin::LevelEditor::FEditorVisualizationLine& ArrowShaft = Selected.GetLines()[100];
	const Durin::FVector3 Forward = PlayerStart->GetRootComponent()->GetWorldRotation()
		* Durin::FVectorConstants::Forward;
	EXPECT_NEAR(Durin::Math::Length(ArrowShaft.Start - (Origin + Forward * 0.4)), 0.0, 1.e-6);
	EXPECT_GT(Durin::Math::Dot(ArrowShaft.End - ArrowShaft.Start, Forward), 0.0);

	Durin::MarkObjectHierarchyAsGarbage(World);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FObjectPropertyViewCustomizationTests, ReflectedCameraViewDistanceDragCreatesOneUndoStep)
{
	auto* Camera = Durin::NewObject<Durin::DCameraComponent>();
	Durin::LevelEditor::FLevelEditorContext Context;
	Durin::Tests::FLevelEditorModeTestHost Editor(Context);
	for (const auto Search : {"Projection", "View Distance"})
	{
		const auto Layout = Durin::LevelEditor::CreateLevelDetailLayout(Editor, Search);
		Layout->AddDefaultProperties(Camera);
		EXPECT_EQ(Layout->GetVisibleRowCount(), 1u) << Search;
	}
	const auto Before = Camera->GetViewDistance();
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const auto Layout = Durin::LevelEditor::CreateLevelDetailLayout(Editor, "View Distance");
	Layout->AddDefaultProperties(Camera);
	std::shared_ptr<Durin::PropertyEditor::FNumericPropertyEdit> Distance;
	for (const auto& Row : Durin::PropertyEditor::BuildVisiblePropertyRows(*Layout))
	{
		const auto* Edit = std::get_if<std::shared_ptr<Durin::PropertyEditor::FNumericPropertyEdit>>(&Row.Binding);
		if (Edit && (*Edit)->GetLeaf()->NamePrivate == Durin::FName("RenderDistance")) Distance = *Edit;
	}
	ASSERT_TRUE(Distance);
	std::string Error;
	ASSERT_TRUE(Distance->Begin(Error)) << Error;
	ASSERT_TRUE(Distance->Preview(Before.RenderDistance + 20.f, Error)) << Error;
	const float Intermediate = Camera->GetViewDistance().RenderDistance;
	EXPECT_GT(Intermediate, Before.RenderDistance);
	ASSERT_TRUE(Distance->Preview(Before.RenderDistance + 40.f, Error)) << Error;
	ASSERT_TRUE(Distance->Finish(true, Error)) << Error;
	const float After = Camera->GetViewDistance().RenderDistance;
	EXPECT_GT(After, Intermediate);
	EXPECT_EQ(Camera->GetViewFadeStart(), Before.FadeStart);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Camera->GetViewDistance(), Before);
	EXPECT_FALSE(Transactions->CanUndo());
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Camera->GetViewDistance().RenderDistance, After);
	Transactions->Reset();
	Durin::MarkObjectHierarchyAsGarbage(Camera);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}
