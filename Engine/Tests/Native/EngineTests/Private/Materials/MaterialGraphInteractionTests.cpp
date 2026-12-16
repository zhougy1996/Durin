#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionTextureCoordinates.h"
#include "PropertyEditor/PropertyEditSession.h"
#include "MaterialGraphPinTestSupport.h"
#include "MaterialGraph.h"
#include "Graph/MaterialGraphCommands.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Graph/MaterialGraphInteraction.h"
#include "Graph/MaterialGraphCatalog.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "DObject/Package.h"
#include "Graph/MaterialEditingOperations.h"
#include "ThirdParty/ImGui/imgui_internal.h"
#include "MaterialGraphTestSupport.h"
#include "Widgets/MaterialDetailsStyle.h"
#include "Settings/MaterialEditorProfileSettings.h"
#include "Misc/Paths.h"
#include "FMaterialEditor.h"
#include "Widgets/MaterialEditingSession.h"
#include "MaterialEditorModule.h"
#include "Editor/AssetEditorTestHost.h"
#include "Editor/AssetEditorTestQueries.h"
#include "Modules/ModuleTestSupport.h"
#include "Asset/PackageSerialization.h"
#include "Asset/PackageReload.h"

TEST(FMaterialGraphInteractionTests, ParameterValueControlsCommitOnReleaseEscapeAndDisappearance)
{
	InitializeDObjectSystem();
	Testing::FScopedMountRegistryFixture MountRegistry;
	Testing::RegisterMountPointForTests("/ParameterGestures/", Testing::GetTestWorkDirectory().generic_string() + "/");
	for (const auto Presentation : {EMaterialParameterPresentation::Drag, EMaterialParameterPresentation::Default})
	{
		FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(std::format("/ParameterGestures/{}", FGuid::NewGuid().ToString()), Path));
		auto* Package = CreatePackage(Path);
		ASSERT_NE(Package, nullptr);
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>(Package, "Material"));
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		FMaterialParameterDefinition Definition;
		Definition.Id = FGuid::NewGuid(); Definition.Name = "Continuous"; Definition.DisplayName = "Continuous";
		Definition.Presentation = Presentation;
		Definition.Type = Presentation == EMaterialParameterPresentation::Drag ? EMaterialParameterType::Scalar : EMaterialParameterType::Vector4;
		Definition.Value = Definition.Type == EMaterialParameterType::Scalar ? FMaterialParameterValue::MakeScalar(.2f)
			: FMaterialParameterValue::MakeVector4({.2, .3, .4, 1});
		ASSERT_TRUE(MaterialEditing::CreateParameter(*Material, Definition, false));
		Package->ClearDirty();
		const auto Original = Material->FindParameterDefinition(Definition.Id)->Value;
		const auto Generation = Material->GetMaterialCompileDebugInfo().RequestId;
		Durin::Tests::FTestEditorTransactorOwner Transactions;
		int Errors = 0;
		FMaterialGraphCanvas Canvas{*DMaterialGraph::Create(*Material), {.ReportError = [&](std::string Error) { ++Errors; ADD_FAILURE() << Error; }}};
		auto* Context = ImGui::CreateContext();
		auto& IO = ImGui::GetIO();
		IO.DisplaySize = {900, 500}; IO.DeltaTime = 1.f / 60; IO.IniFilename = nullptr;
		IO.MouseDoubleClickTime = 0.f; // Each click or drag below is a separate gesture.
		IO.Fonts->AddFontDefault(); IO.Fonts->Build();
		ImVec2 Start;

		const auto Frame = [&](ImVec2 Mouse, bool Down, bool Visible = true) {
			const auto BeforeDraw = Material->FindParameterDefinition(Definition.Id)->Value;
			IO.AddMousePosEvent(Mouse.x, Mouse.y); IO.AddMouseButtonEvent(ImGuiMouseButton_Left, Down);
			ImGui::NewFrame();
			ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize({800, 400});
			ImGui::Begin("Parameter value", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
			if (Visible && MonaImGui::PropertyEdit::BeginTable("Values", DetailsStyle::MakeTableConfig()))
			{
				Canvas.DrawParameterValue(*Material->FindParameterDefinition(Definition.Id));
				Start = {ImGui::GetItemRectMin().x + 30, (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) / 2};
				MonaImGui::PropertyEdit::EndTable();
			}
			EXPECT_EQ(Material->FindParameterDefinition(Definition.Id)->Value, BeforeDraw);
			Canvas.EndEditFrame();
			ImGui::End(); ImGui::Render();
		};
		Frame({850, 450}, false); Frame({850, 450}, false);
		const auto Drag = [&]() {
			Frame(Start, false); Frame(Start, true);
			Frame({Start.x + 30, Start.y}, true); Frame({Start.x + 60, Start.y}, true);
		};
		Frame(Start, false); Frame(Start, true); Frame(Start, false);
		EXPECT_EQ(Material->FindParameterDefinition(Definition.Id)->Value, Original);
		EXPECT_EQ(Transactions->GetQueueLength(), 0u);
		EXPECT_FALSE(Package->IsDirty());
		if (Presentation == EMaterialParameterPresentation::Drag)
		{
			Drag();
			ASSERT_EQ(Material->FindParameterDefinition(Definition.Id)->Value, Original);
			Frame(Start, true); Frame(Start, false);
			EXPECT_EQ(Material->FindParameterDefinition(Definition.Id)->Value, Original);
			EXPECT_EQ(Transactions->GetQueueLength(), 0u);
			EXPECT_FALSE(Package->IsDirty());
		}
		Drag();
		EXPECT_EQ(Material->FindParameterDefinition(Definition.Id)->Value, Original);
		EXPECT_FALSE(Package->IsDirty());
		EXPECT_TRUE(Transactions->IsActive());
		EXPECT_EQ(Transactions->GetQueueLength(), 1u);
		EXPECT_FALSE(Transactions->CanUndo());
		Frame({Start.x + 60, Start.y}, false);
		const auto Preview = Material->FindParameterDefinition(Definition.Id)->Value;
		EXPECT_NE(Preview, Original);
		EXPECT_TRUE(Package->IsDirty());
		EXPECT_EQ((Transactions->GetQueueLength() - Transactions->GetUndoCount()), 1u);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(Material->FindParameterDefinition(Definition.Id)->Value, Original);
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_EQ(Material->FindParameterDefinition(Definition.Id)->Value, Preview);
		Transactions->Reset();
		Package->ClearDirty();
		Drag();
		IO.AddKeyEvent(ImGuiKey_Escape, true); Frame({Start.x + 60, Start.y}, true);
		IO.AddKeyEvent(ImGuiKey_Escape, false); Frame({Start.x + 60, Start.y}, false);
		EXPECT_TRUE(Package->IsDirty());
		ASSERT_EQ(Transactions->GetQueueLength() - Transactions->GetUndoCount(), 1u);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(Material->FindParameterDefinition(Definition.Id)->Value, Preview);
		EXPECT_EQ((Transactions->GetQueueLength() - Transactions->GetUndoCount()), 0u);
		Drag();
		Frame({Start.x + 60, Start.y}, true, false);
		EXPECT_TRUE(Package->IsDirty());
		ASSERT_EQ(Transactions->GetQueueLength() - Transactions->GetUndoCount(), 1u);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(Material->FindParameterDefinition(Definition.Id)->Value, Preview);
		EXPECT_EQ((Transactions->GetQueueLength() - Transactions->GetUndoCount()), 0u);
		EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId, Generation);
		EXPECT_EQ(Errors, 0);
		Canvas.CancelPendingEdits();
		ImGui::DestroyContext(Context);
		MarkObjectHierarchyAsGarbage(Package);
	}
}

TEST(FMaterialGraphInteractionTests, ColorPopupGroupsDragsAndRestoresOriginalOnCancel)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FMaterialParameterDefinition Definition;
	Definition.Id = FGuid::NewGuid();
	Definition.Name = "HDRColor";
	Definition.DisplayName = "HDR Color";
	Definition.Presentation = EMaterialParameterPresentation::Color;
	Definition.Type = EMaterialParameterType::Vector4;
	Definition.Value = FMaterialParameterValue::MakeVector4({2.5, 0.3, 0.4, 1});
	ASSERT_TRUE(MaterialEditing::CreateParameter(*Material, Definition, false));
	const auto Read = [&] { return Material->FindParameterDefinition(Definition.Id)->Value; };
	const auto Original = Read();
	ASSERT_GT(Original.GetVector4().x, 1.0);
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	FMaterialGraphCanvas Canvas{*DMaterialGraph::Create(*Material),
		{.ReportError = [](std::string Error) { ADD_FAILURE() << Error; }}};
	const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> Context(ImGui::CreateContext(), ImGui::DestroyContext);
	auto& IO = ImGui::GetIO();
	IO.ConfigInputTrickleEventQueue = false;
	IO.DisplaySize = {900, 600}; IO.DeltaTime = 1.f / 60; IO.IniFilename = nullptr;
	IO.Fonts->AddFontDefault(); IO.Fonts->Build();
	ImGui::SetColorEditOptions(ImGuiColorEditFlags_PickerHueBar);
	ImGuiID PickerId = 0;
	const auto Frame = [&](bool bOpen = false, bool bVisible = true) {
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize({650, 350});
		ImGui::Begin("Graph color parameter", nullptr, ImGuiWindowFlags_NoTitleBar);
		if (bVisible && MonaImGui::PropertyEdit::BeginTable("Values", DetailsStyle::MakeTableConfig()))
		{
			if (bOpen)
			{
				ImGui::PushID(Definition.Id.ToString().c_str());
				PickerId = ImGui::GetID("##Picker");
				ImGui::OpenPopup("##Picker");
				ImGui::PopID();
			}
			Canvas.DrawParameterValue(*Material->FindParameterDefinition(Definition.Id));
			MonaImGui::PropertyEdit::EndTable();
		}
		Canvas.EndEditFrame();
		ImGui::End(); ImGui::Render();
	};
	const auto Click = [&](ImVec2 Position) {
		IO.AddMousePosEvent(Position.x, Position.y); Frame();
		IO.AddMouseButtonEvent(ImGuiMouseButton_Left, true); Frame();
		IO.AddMouseButtonEvent(ImGuiMouseButton_Left, false); Frame();
	};
	const auto Edit = [&](float Offset) {
		const auto* Popup = ImGui::FindWindowByName(std::format("##Popup_{:08x}", PickerId).c_str());
		ASSERT_NE(Popup, nullptr);
		const auto Position = Popup->DC.CursorStartPos;
		Click({Position.x + Offset, Position.y + Offset});
	};
	IO.AddMousePosEvent(300, 60);
	Frame(); Frame(true); Frame();
	EXPECT_EQ(Read(), Original);
	Edit(10); Edit(20);
	EXPECT_TRUE(Transactions->IsActive());
	EXPECT_EQ(Read(), Original);
	EXPECT_EQ(Transactions->GetQueueLength(), 1u);
	auto* Popup = ImGui::FindWindowByName(std::format("##Popup_{:08x}", PickerId).c_str());
	ASSERT_NE(Popup, nullptr);
	ImGui::ActivateItemByID(Popup->GetID("Cancel")); Frame();
	EXPECT_FALSE(Transactions->IsActive());
	EXPECT_EQ(Read(), Original);
	EXPECT_FALSE(Transactions->CanUndo());
	Frame(true); Frame();
	Edit(10); Edit(20);
	Click({850, 550});
	const auto Final = Read();
	EXPECT_NE(Final, Original);
	ASSERT_EQ(Transactions->GetQueueLength(), 1u);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Read(), Original);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Read(), Final);
}

namespace
{
	struct FScopedGraphClipboard
	{
		~FScopedGraphClipboard() { Durin::MaterialEditor::FMaterialGraphCanvas::ClearSharedClipboard(); }
	};
}

namespace Durin::MaterialEditor
{
	struct FMaterialGraphCanvasTestAccess
	{
		static auto Install(FMaterialEditor& Editor, DMaterial& Material) -> FMaterialGraphCanvas&
		{
			auto Canvas = std::make_unique<FMaterialGraphCanvas>(*DMaterialGraph::Create(Material), FMaterialGraphEditorServices{});
			auto& Result = *Canvas;
			Editor.GetMaterialSession()->Canvas = std::move(Canvas);
			return Result;
		}
		static auto Parameters(const FMaterialGraphCanvas& Canvas) -> const FMaterialEditorPreviewParameters&
		{ return Canvas.PreviewParameters; }
		static auto SetPortControlEdit(FMaterialGraphCanvas& Canvas, const FGuid& NodeId,
			const FMaterialFunctionPort& Base, FMaterialFunctionPort Value, int ActiveFrame = -1) -> void
		{ Canvas.FunctionPortControlEdit = FMaterialGraphCanvas::FFunctionPortControlEdit{NodeId, Base, std::move(Value), ActiveFrame}; }
		static auto HasCanvas(const FMaterialEditor& Editor) -> bool
		{ return Editor.GetMaterialSession() && Editor.GetMaterialSession()->Canvas; }
		static auto ObserveParameter(FMaterialGraphCanvas& Canvas, const FGuid& Id,
			ImGuiID Widget, MonaImGui::PropertyEdit::EPropertyInteractionEnd End, float Value) -> void
		{
			const auto Preview = Canvas.PreviewParameters.Find(Id);
			ASSERT_TRUE(Preview);
			Canvas.ParameterFrame.Observe(Widget, {PropertyEditor::MakePropertyHandle(Preview->GetEditTarget())}, End, Value);
		}
		static auto ObserveParameter(FMaterialGraphCanvas& Canvas, ImGuiID Id,
			const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle,
			MonaImGui::PropertyEdit::EPropertyInteractionEnd End, std::optional<float> Value) -> void
		{
			Canvas.ParameterFrame.Observe(Id, {Handle}, End, Value);
		}
		static auto ApplyParameterFrame(FMaterialGraphCanvas& Canvas, std::string& Error) -> bool
		{
			return Canvas.ApplyParameterFrame(Error);
		}
		static auto BeginParameter(FMaterialGraphCanvas& Canvas, const FGuid& Id) -> void
		{
			ObserveParameter(Canvas, Id, 1, MonaImGui::PropertyEdit::EPropertyInteractionEnd::None, .75f);
			Canvas.EndEditFrame();
			ASSERT_TRUE(Canvas.ParameterSession.IsActive());
		}
		static auto ParameterActive(const FMaterialGraphCanvas& Canvas) -> bool { return Canvas.ParameterSession.IsActive(); }
		static auto ResetPointer(FMaterialGraphCanvas& Canvas) -> void { Canvas.ResetInteraction(); }
		static auto DrawRootInputValue(FMaterialGraphCanvas& Canvas, const FMaterialGraphPinView& Pin, uint64 Revision) -> void
		{
			Canvas.DrawRootInputValue(Pin, Revision, Pin.InlineDefault, 240.0f);
		}
		static auto Duplicate(FMaterialGraphCanvas& Canvas, std::span<const FGuid> Nodes) -> void
		{
			Canvas.DuplicateNodes(Nodes);
		}
		static auto Select(FMaterialGraphCanvas& Canvas,
			std::initializer_list<FMaterialGraphNodeAddress> Nodes) -> void
		{ Canvas.SelectionManager.Replace(Nodes); }
		static auto Frame(FMaterialGraphCanvas& Canvas,
			bool bAll) -> void
		{
			Canvas.FrameNodes({1000.0f, 600.0f}, bAll
				? FMaterialGraphCanvas::EFrameScope::All
				: FMaterialGraphCanvas::EFrameScope::Selection);
		}
		static auto ProgramSelection(const FMaterialGraphCanvas& Canvas) -> std::vector<FGuid>
		{ return Canvas.GetSelectedProgramNodes(); }
		static auto TogglePins(FMaterialGraphCanvas& Canvas, const FGuid& NodeId) -> void
		{ Canvas.ToggleNodePins(NodeId); }
		static auto Visuals(FMaterialGraphCanvas& Canvas) -> const FMaterialGraphCanvas::FVisualGraph&
		{
			return Canvas.UpdateGraphGeometry();
		}
		static auto ProjectVisuals(FMaterialGraphCanvas& Canvas, const ImVec2& CanvasMinimum) -> void
		{
			Canvas.ProjectGraphGeometry(Canvas.UpdateGraphGeometry(), CanvasMinimum);
		}
		static auto ScreenToGraph(const FMaterialGraphCanvas& Canvas,
			const ImVec2& ScreenPosition, const ImVec2& CanvasMinimum) -> ImVec2
		{
			return Canvas.ScreenToGraph(ScreenPosition, CanvasMinimum);
		}
		static auto CanTogglePins(FMaterialGraphCanvas& Canvas, const FGuid& NodeId) -> bool
		{
			const auto& Geometry = Visuals(Canvas);
			return Geometry.Nodes[Geometry.Indices.at(NodeId)].bCanExpand;
		}
		static auto Prepare(FMaterialGraphCanvas& Canvas, DObject&) -> FMaterialGraphView
		{
			FMaterialGraphView Snapshot;
			for (const auto& Visual : Visuals(Canvas).Nodes)
			{
				auto& Node = Snapshot.Nodes.emplace_back(*Visual.View);
				Node.Presentation.X = static_cast<int32>(Visual.GraphPosition.x);
				Node.Presentation.Y = static_cast<int32>(Visual.GraphPosition.y);
				Node.Inputs.clear();
				Node.Outputs.clear();
				for (auto I : Visual.InputOrdinals) Node.Inputs.push_back(Visual.View->Inputs[I]);
				for (auto I : Visual.OutputOrdinals) Node.Outputs.push_back(Visual.View->Outputs[I]);
			}
			return Snapshot;
		}
		static auto Details(const FMaterialGraphCanvas& Canvas) -> const FMaterialGraphNodeView*
		{
			const auto* Node = Canvas.GetSingleSelectedNode();
			return Node ? &Node->GetView() : nullptr;
		}
		static auto HoldPin(const FMaterialGraphPin& Pin) { return FMaterialGraphCanvas::FPinHandle(Pin); }
		static auto PrepareVisuals(FMaterialGraphCanvas& Canvas) -> void
		{
			Visuals(Canvas);
		}
		static auto TopologyStale(const FMaterialGraphCanvas& Canvas) -> bool
		{ return Canvas.bVisualGraphTopologyStale; }
		static auto Idle(const FMaterialGraphCanvas& Canvas) -> bool
		{ return std::holds_alternative<FMaterialGraphCanvas::FIdleInteraction>(Canvas.Interaction); }
		static auto Linking(const FMaterialGraphCanvas& Canvas) -> bool
		{ return std::holds_alternative<FMaterialGraphCanvas::FLinkingInteraction>(Canvas.Interaction); }
	static auto MoveActive(const FMaterialGraphCanvas& Canvas) -> bool
	{ return std::holds_alternative<FMaterialGraphCanvas::FMovingInteraction>(Canvas.Interaction); }
		static auto SearchMenu(FMaterialGraphCanvas& Canvas, const char* Query) -> void
		{
			ImGui::ClearActiveID(); // Release InputText's internal buffer before setting the test query.
			if (!std::holds_alternative<FMaterialGraphCanvas::FNodeCreationMenuInteraction>(Canvas.Interaction))
				Canvas.Interaction = FMaterialGraphCanvas::FNodeCreationMenuInteraction{};
			auto& Menu = std::get<FMaterialGraphCanvas::FNodeCreationMenuInteraction>(Canvas.Interaction);
			std::snprintf(Menu.Search.data(), Menu.Search.size(), "%s", Query);
		}
		static auto Remember(FMaterialGraphCanvas& Canvas, DClass* Opcode) -> void
		{
			const auto Entry = std::ranges::find_if(Canvas.Catalog, [&](const auto& Value) {
				return Value.ExpressionClass == Opcode;
			});
			ASSERT_NE(Entry, Canvas.Catalog.end());
			Canvas.RememberCreation(MakeCreationAction(*Entry));
		}
		static auto CheckRecentRows(const FMaterialGraphCanvas& Canvas) -> void
		{
			ASSERT_EQ(Canvas.CachedCreationMenuRecentCount, 2u);
			const auto& Rows = Canvas.CachedCreationMenuResults;
			const auto Base = SearchCatalogIndices(Canvas.Catalog, "");
			ASSERT_GE(Rows.size(), Base.size() + 2);
			EXPECT_EQ(std::get<FMaterialGraphCatalogEntry>(Canvas.CachedCreationActions[Rows[0]].Payload).ExpressionClass, DMaterialExpressionAdd::StaticClass());
			EXPECT_EQ(std::get<FMaterialGraphCatalogEntry>(Canvas.CachedCreationActions[Rows[1]].Payload).ExpressionClass, DMaterialExpressionMultiply::StaticClass());
			for (size_t I = 0; I < Base.size(); ++I)
				EXPECT_EQ(Canvas.CachedCreationActions[Rows[I + 2]].Id, MakeCreationAction(Canvas.Catalog[Base[I]]).Id);
			EXPECT_EQ(std::ranges::count(Rows, Rows[0]), 2);
			EXPECT_EQ(std::ranges::count(Rows, Rows[1]), 2);
		}
		static auto SearchOrder(const FMaterialGraphCanvas& Canvas) -> bool
		{
			if (Canvas.CachedCreationMenuQuery != "texture" || Canvas.CachedCreationMenuRecentCount != 0) return false;
			std::vector<std::string> Actual, Expected;
			for (auto I : Canvas.CachedCreationMenuResults) Actual.push_back(Canvas.CachedCreationActions[I].Id);
			for (auto I : SearchCatalogIndices(Canvas.Catalog, "texture"))
				Expected.push_back(MakeCreationAction(Canvas.Catalog[I]).Id);
			return Actual == Expected;
		}
		static auto RecentAction(const FMaterialGraphCanvas& Canvas) -> std::string
		{ return Canvas.RecentCreationMenuEntries.empty() ? std::string{} : Canvas.RecentCreationMenuEntries.front(); }
		static auto FirstMenuAction(const FMaterialGraphCanvas& Canvas) -> std::string
		{ return Canvas.CachedCreationMenuResults.empty() ? std::string{} : Canvas.CachedCreationActions[Canvas.CachedCreationMenuResults.front()].Id; }
		static auto BeginLink(FMaterialGraphCanvas& Canvas, FGuid Source) -> void
		{
			const auto* Pin = Canvas.EditorGraph->FindOutputGraphPin({Source});
			ASSERT_TRUE(Pin);
			Canvas.Interaction = FMaterialGraphCanvas::FLinkingInteraction{FMaterialGraphCanvas::FPinHandle(*Pin)};
		}
		static auto Menu(const FMaterialGraphCanvas& Canvas) -> bool
		{ return std::holds_alternative<FMaterialGraphCanvas::FNodeCreationMenuInteraction>(Canvas.Interaction); }
		static auto OpenCreationAt(FMaterialGraphCanvas& Canvas, ImVec2 Position) -> void
		{ Canvas.Interaction = FMaterialGraphCanvas::FNodeCreationMenuInteraction{.GraphPosition = Position}; }
	};
}

TEST(FMaterialGraphInteractionTests, RegeneratingPreviewParametersRetiresOnlyThatCollectionsHandles)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	const auto Id = FGuid::NewGuid();
	ASSERT_TRUE(MaterialEditing::CreateParameter(*Material, {.Id = Id, .Name = "Weight",
		.Type = EMaterialParameterType::Scalar, .Value = FMaterialParameterValue::MakeScalar(.25f)}, false));
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	FMaterialGraphCanvas Canvas(*Graph);
	const auto& First = FMaterialGraphCanvasTestAccess::Parameters(Canvas);
	auto* Local = First.Find(Id);
	ASSERT_NE(Local, nullptr);
	const auto Writer = PropertyEditor::MakePropertyHandle(Local->GetEditTarget());
	TStrongObjectPtr<DMaterialEditorPreviewParameter> Retained;
	{
		FMaterialGraphCanvas SecondCanvas(*Graph);
		const auto& Second = FMaterialGraphCanvasTestAccess::Parameters(SecondCanvas);
		Retained = Second.Find(Id);
		ASSERT_TRUE(Retained);
		const auto Old = PropertyEditor::MakePropertyHandle(Retained->GetEditTarget());
		ASSERT_EQ(Writer->SetValue(.5f, PropertyEditor::EPropertyValueSetFlags::NotTransactable), PropertyEditor::FPropertyAccess::Success);
		EXPECT_TRUE(Writer->IsEditable());
		EXPECT_FALSE(Old->IsEditable());
		Retained = Second.Find(Id);
		ASSERT_TRUE(Retained);
		EXPECT_FLOAT_EQ(Retained->GetValue().GetScalar(), .5f);
		EXPECT_FALSE(Old->IsEditable());
	}
	EXPECT_FALSE(PropertyEditor::MakePropertyHandle(Retained->GetEditTarget())->IsEditable());
	Graph->LinkGraphNodesFromMaterial();
	EXPECT_FALSE(Writer->IsEditable());
	ASSERT_NE(First.Find(Id), nullptr);
	EXPECT_FLOAT_EQ(First.Find(Id)->GetValue().GetScalar(), .5f);

	// A render-binding notification alone leaves the editor controls in place.
	const auto BeforeReload = PropertyEditor::MakePropertyHandle(First.Find(Id)->GetEditTarget());
	Material->RefreshReloadedAssetBindings();
	EXPECT_TRUE(BeforeReload->IsEditable());
	ASSERT_TRUE(Graph->MoveSelection(std::array{FMaterialGraphNodePosition{Graph->GetRootNode()->GetView().Node.Id, 124, -48}}, false));
	EXPECT_TRUE(BeforeReload->IsEditable());
	ASSERT_TRUE(MaterialEditing::RenameParameter(*Material, Id, FName("RenamedWeight"), false));
	EXPECT_FALSE(BeforeReload->IsEditable());
	ASSERT_NE(First.Find(Id), nullptr);
	EXPECT_FLOAT_EQ(First.Find(Id)->GetValue().GetScalar(), .5f);
}

TEST(FMaterialGraphInteractionTests, PreviewBindingRejectsWrongTypesAndStaleSources)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FMaterialGraphCanvas Canvas(*DMaterialGraph::Create(*Material));
	const auto& Parameters = FMaterialGraphCanvasTestAccess::Parameters(Canvas);
	PropertyEditor::FPropertyEditSession Edit;
	EXPECT_TRUE(Edit.Commit());
	const auto Missing = Parameters.Find(FGuid::NewGuid());
	ASSERT_FALSE(Missing);
	FMaterialParameterDefinition Definition;
	Definition.Name = "TypedSession";
	Definition.Type = EMaterialParameterType::Scalar;
	Definition.Value = FMaterialParameterValue::MakeScalar(.25f);
	const auto* CreatedParameter = MaterialEditing::CreateParameter(*Material, Definition, false);
	ASSERT_NE(CreatedParameter, nullptr);
	const auto Id = CreatedParameter->Metadata.Id;
	auto Preview = Parameters.Find(Id);
	ASSERT_TRUE(Preview);
	ASSERT_TRUE(Edit.Begin(Durin::PropertyEditor::MakePropertyHandle(Preview->GetEditTarget()), false));
	EXPECT_FALSE(Edit.Begin(Durin::PropertyEditor::MakePropertyHandle(Preview->GetEditTarget()), false));
	EXPECT_FALSE(Edit.Update(FVector4(1, 2, 3, 4)));
	EXPECT_FLOAT_EQ(Material->FindParameterDefinition(Id)->Value.GetScalar(), .25f);
	ASSERT_TRUE(Edit.Update(.75f));
	ASSERT_TRUE(Edit.Commit());
	Preview = Parameters.Find(Id);
	ASSERT_TRUE(Preview);
	ASSERT_TRUE(Edit.Begin(Durin::PropertyEditor::MakePropertyHandle(Preview->GetEditTarget()), false));
	ASSERT_TRUE(Edit.Update(.5f));
	ASSERT_TRUE(MaterialEditing::DeleteParameter(*Material, Id, false));
	Definition.Id = Id;
	Definition.Value = FMaterialParameterValue::MakeScalar(.75f);
	ASSERT_TRUE(MaterialEditing::CreateParameter(*Material, Definition, false));
	std::string Error;
	EXPECT_FALSE(Edit.Commit(&Error));
	EXPECT_EQ(Error, "The property is no longer editable.");
	EXPECT_FLOAT_EQ(Preview->Scalar, .5f);
	EXPECT_FALSE(Edit.IsActive());
	EXPECT_FLOAT_EQ(Material->FindParameterDefinition(Id)->Value.GetScalar(), .75f);

	Preview = Parameters.Find(Id);
	ASSERT_TRUE(Preview);
	ASSERT_TRUE(Edit.Begin(Durin::PropertyEditor::MakePropertyHandle(Preview->GetEditTarget()), false));
	ASSERT_TRUE(Edit.Update(.5f));
	ASSERT_TRUE(Material->SetParameterValueByInfo(Definition.GetParameterInfo(), FMaterialParameterValue::MakeScalar(.8f)));
	EXPECT_FALSE(Edit.Commit());
	EXPECT_FALSE(Edit.IsActive());
	EXPECT_FLOAT_EQ(Material->FindParameterDefinition(Id)->Value.GetScalar(), .8f);

	Tests::FTestEditorTransactorOwner Transactions;
	using EEnd = MonaImGui::PropertyEdit::EPropertyInteractionEnd;
	Preview = Parameters.Find(Id);
	ASSERT_TRUE(Preview);
	const auto OldHandle = PropertyEditor::MakePropertyHandle(Preview->GetEditTarget());
	EXPECT_TRUE(OldHandle->IsEditable());
	FMaterialGraphCanvasTestAccess::ObserveParameter(Canvas, 7, OldHandle, EEnd::None, .5f);
	ASSERT_TRUE(FMaterialGraphCanvasTestAccess::ApplyParameterFrame(Canvas, Error));
	ASSERT_TRUE(Material->SetParameterValueByInfo(Definition.GetParameterInfo(), FMaterialParameterValue::MakeScalar(.7f)));
	EXPECT_FALSE(OldHandle->IsEditable());
	FMaterialGraphCanvasTestAccess::ObserveParameter(Canvas, 7, OldHandle, EEnd::Commit, std::nullopt);
	Preview = Parameters.Find(Id);
	ASSERT_TRUE(Preview);
	FMaterialGraphCanvasTestAccess::ObserveParameter(Canvas, 8, PropertyEditor::MakePropertyHandle(Preview->GetEditTarget()), EEnd::Commit, .6f);
	Error.clear();
	EXPECT_TRUE(FMaterialGraphCanvasTestAccess::ApplyParameterFrame(Canvas, Error));
	EXPECT_EQ(Error, "The property is no longer editable.");
	EXPECT_FALSE(FMaterialGraphCanvasTestAccess::ParameterActive(Canvas));
	EXPECT_FLOAT_EQ(Material->FindParameterDefinition(Id)->Value.GetScalar(), .6f);
}

TEST(FMaterialGraphInteractionTests, ReplacementCanvasRestoresRootAndSurvivingExpressionsByAddress)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	const auto Expression = Testing::CreateGraphConstant(*Graph, .25f);
	ASSERT_TRUE(Expression);
	FMaterialGraphCanvas Original(*Graph);
	FMaterialGraphCanvasTestAccess::Prepare(Original, *Material);
	FMaterialGraphCanvasTestAccess::Select(Original, {EMaterialGraphEndpoint::MaterialRoot, *Expression});
	const auto Copy = DuplicateObject(Material.Get(), Durin::GetTransientPackage(), NAME_None);
	ASSERT_TRUE(Copy);
	TStrongObjectPtr<DMaterialGraph> Replacement(DMaterialGraph::Create(**Copy));
	FMaterialGraphCanvas Canvas(*Replacement);
	Canvas.RestoreSelectionFrom(Original);
	EXPECT_TRUE(Canvas.IsMaterialRootSelected());
	EXPECT_TRUE(Canvas.IsNodeSelected(Replacement->GetRootNode()->GetView().Node.Id));
	EXPECT_TRUE(Canvas.IsNodeSelected(*Expression));
	EXPECT_EQ(Canvas.GetSingleSelectedNode(), nullptr);
	ASSERT_TRUE(Replacement->RemoveNodes(std::array{*Expression}, false));
	EXPECT_FALSE(Canvas.IsNodeSelected(*Expression));
	EXPECT_EQ(Canvas.GetSingleSelectedNode(), Replacement->GetRootNode());
	Canvas.RestoreSelectionFrom(Original);
	EXPECT_EQ(Canvas.GetSingleSelectedNode(), Replacement->GetRootNode());
}

TEST(FMaterialGraphInteractionTests, RemovedDragEndpointClearsGestureAndKeepsSurvivingSelection)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	const auto Source = Testing::CreateGraphConstant(*AuthoringGraph, .25f);
	ASSERT_TRUE(Source);
	FMaterialGraphCanvas Canvas(*AuthoringGraph);
	FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Material);
	const auto Root = AuthoringGraph->GetRootNode()->GetView().Node.Id;
	FMaterialGraphCanvasTestAccess::Select(Canvas, {Root, Source.value()});
	FMaterialGraphCanvasTestAccess::BeginLink(Canvas, Source.value());
	ASSERT_TRUE(AuthoringGraph->RemoveNodes(std::array{Source.value()}, false));
	FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Material);
	EXPECT_TRUE(FMaterialGraphCanvasTestAccess::Idle(Canvas));
	EXPECT_EQ(FMaterialGraphCanvasTestAccess::ProgramSelection(Canvas), std::vector<FGuid>{Root});
	EXPECT_FALSE(AuthoringGraph->FindNode(Source.value()));
}

TEST(FMaterialGraphInteractionTests, ParameterHandoffHasTheSameHistoryInBothDrawOrders)
{
	using EEnd = MonaImGui::PropertyEdit::EPropertyInteractionEnd;
	InitializeDObjectSystem();
	for (bool bDrawIncomingFirst : {false, true})
	{
		SCOPED_TRACE(bDrawIncomingFirst);
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		FMaterialParameterDefinition Outgoing;
		Outgoing.Id = FGuid::NewGuid();
		Outgoing.Name = "Outgoing";
		Outgoing.Type = EMaterialParameterType::Scalar;
		Outgoing.Value = FMaterialParameterValue::MakeScalar(.25f);
		auto Incoming = Outgoing;
		Incoming.Id = FGuid::NewGuid();
		Incoming.Name = "Incoming";
		Incoming.Value = FMaterialParameterValue::MakeScalar(.5f);
		ASSERT_TRUE(MaterialEditing::CreateParameter(*Material, Outgoing, false));
		ASSERT_TRUE(MaterialEditing::CreateParameter(*Material, Incoming, false));
		const auto Read = [&](const FGuid& Id) { return Material->FindParameterDefinition(Id)->Value.GetScalar(); };
		Tests::FTestEditorTransactorOwner Transactions;
		FMaterialGraphCanvas Canvas{*DMaterialGraph::Create(*Material),
			{.ReportError = [](std::string Error) { ADD_FAILURE() << Error; }}};
		const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> Context(ImGui::CreateContext(), ImGui::DestroyContext);
		auto& IO = ImGui::GetIO();
		IO.DisplaySize = {600, 400}; IO.DeltaTime = 1.f / 60; IO.IniFilename = nullptr;
		IO.Fonts->AddFontDefault(); IO.Fonts->Build();

		ImGui::NewFrame();
		FMaterialGraphCanvasTestAccess::BeginParameter(Canvas, Outgoing.Id);
		ImGui::EndFrame();
		EXPECT_FLOAT_EQ(Read(Outgoing.Id), .25f);
		EXPECT_FALSE(Transactions->CanUndo());

		const auto DrawOutgoing = [&] {
			FMaterialGraphCanvasTestAccess::ObserveParameter(Canvas, Outgoing.Id, 1, EEnd::Commit, 1.f);
		};
		const auto DrawIncoming = [&] {
			FMaterialGraphCanvasTestAccess::ObserveParameter(Canvas, Incoming.Id, 2, EEnd::Commit, 2.f);
		};
		ImGui::NewFrame();
		if (bDrawIncomingFirst) { DrawIncoming(); DrawOutgoing(); }
		else { DrawOutgoing(); DrawIncoming(); }
		EXPECT_FLOAT_EQ(Read(Outgoing.Id), .25f);
		EXPECT_FLOAT_EQ(Read(Incoming.Id), .5f);
		Canvas.EndEditFrame();
		ImGui::EndFrame();

		EXPECT_FLOAT_EQ(Read(Outgoing.Id), 1.f);
		EXPECT_FLOAT_EQ(Read(Incoming.Id), 2.f);
		EXPECT_FALSE(FMaterialGraphCanvasTestAccess::ParameterActive(Canvas));
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_FLOAT_EQ(Read(Outgoing.Id), 1.f);
		EXPECT_FLOAT_EQ(Read(Incoming.Id), .5f);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_FLOAT_EQ(Read(Outgoing.Id), .25f);
		EXPECT_FLOAT_EQ(Read(Incoming.Id), .5f);
		EXPECT_FALSE(Transactions->CanUndo());
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_FLOAT_EQ(Read(Outgoing.Id), 1.f);
		EXPECT_FLOAT_EQ(Read(Incoming.Id), .5f);
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_FLOAT_EQ(Read(Incoming.Id), 2.f);
		EXPECT_FALSE(Transactions->CanRedo());

		FMaterialGraphCanvasTestAccess::ObserveParameter(Canvas, Incoming.Id, 2, EEnd::None, 3.f);
		FMaterialGraphCanvasTestAccess::ResetPointer(Canvas);
		ASSERT_TRUE(Canvas.CommitPendingEdits());
		EXPECT_FLOAT_EQ(Read(Incoming.Id), 3.f);
		EXPECT_FALSE(Transactions->IsActive());
		FMaterialGraphCanvasTestAccess::ObserveParameter(Canvas, Incoming.Id, 2, EEnd::None, 4.f);
		ASSERT_TRUE(Canvas.CancelPendingEdits());
		EXPECT_FLOAT_EQ(Read(Incoming.Id), 3.f);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_FLOAT_EQ(Read(Incoming.Id), 2.f);
	}
}

TEST(FMaterialGraphInteractionTests, DeactivateCommitsParameterDragAndAllowsReloadAndClose)
{
	using namespace Durin;
	InitializeDObjectSystem();
	const auto Root = Testing::CreateTestFixtureDirectory("GraphCancelLifecycle");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/GraphCancelLifecycle/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid());
	ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/GraphCancelLifecycle/Material", Path));
	DMaterial* Source = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	FPackagePath SecondPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/GraphCancelLifecycle/Second", SecondPath));
	DMaterial* Second = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(SecondPath, Second));
	ASSERT_TRUE(SavePackage(Second->GetPackage()));
	struct FModuleScope
	{
		FMaterialEditorModule Module;
		FModuleTestHarness Harness{"MaterialEditor"};
		FModuleScope() { Harness.Start(Module); }
		~FModuleScope() { Harness.Shutdown(); }
	} ModuleScope;
	Testing::FScopedAssetEditorTestHost Host;
	ASSERT_TRUE(Host.Open(Source->GetObjectPath(), DMaterial::StaticClass()->GetQualifiedName().ToString()));
	const auto Editors = Testing::GetReflectedEditors(Host.GetAssetEditorSubsystem());
	ASSERT_EQ(Editors.size(), 1u);
	const auto Toolkit = Editors.front()->GetToolkit();
	auto& Editor = static_cast<FMaterialEditor&>(*Toolkit);
	TStrongObjectPtr<DMaterial> Preview(NewObject<DMaterial>());
	Preview->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FMaterialParameterDefinition Definition;
	Definition.Id = FGuid::NewGuid(); Definition.Name = "RetryClose";
	Definition.Type = EMaterialParameterType::Scalar;
	Definition.Value = FMaterialParameterValue::MakeScalar(.25f);
	ASSERT_TRUE(MaterialEditing::CreateParameter(*Preview, Definition, false));
	auto& Canvas = FMaterialGraphCanvasTestAccess::Install(Editor, *Preview);
	const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> Context(ImGui::CreateContext(), ImGui::DestroyContext);
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {600, 400}; IO.DeltaTime = 1.f / 60; IO.IniFilename = nullptr;
	IO.Fonts->AddFontDefault(); IO.Fonts->Build();
	ImGui::NewFrame();
	auto* Transactions = Host.GetAssetEditorSubsystem()->GetEditor()->GetTransactor();
	ASSERT_NE(Transactions, nullptr);
	FMaterialGraphCanvasTestAccess::BeginParameter(Canvas, Definition.Id);
	EXPECT_FLOAT_EQ(Preview->FindParameterDefinition(Definition.Id)->Value.GetScalar(), .25f);
	EXPECT_TRUE(Toolkit->RequestDeactivate());
	EXPECT_FALSE(FMaterialGraphCanvasTestAccess::ParameterActive(Canvas));
	FObjectReplacementMap ReplacementMap;
	const std::array Replacements{
		FObjectReplacementMap::FEntry{.Previous = Source->GetPackage(), .Replacement = Second->GetPackage()},
		FObjectReplacementMap::FEntry{.Previous = Source, .Replacement = Second}};
	ASSERT_TRUE(ReplacementMap.BuildFromObjects(Replacements));
	auto Reload = Toolkit->CreateReloadParticipant();
	EXPECT_TRUE(Reload->Prepare(ReplacementMap));
	Reload->Abort();
	EXPECT_FLOAT_EQ(Preview->FindParameterDefinition(Definition.Id)->Value.GetScalar(), .75f);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FLOAT_EQ(Preview->FindParameterDefinition(Definition.Id)->Value.GetScalar(), .25f);
	EXPECT_FALSE(Transactions->CanUndo());
	EXPECT_TRUE(Toolkit->RequestCloseAsset(*Source));
	EXPECT_FALSE(FMaterialGraphCanvasTestAccess::HasCanvas(Editor));
	ImGui::EndFrame();
}

TEST(FMaterialGraphInteractionTests, DuplicateMixedOutputSelectionPreservesCopiedNodePositions)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(MakeExpandedGraphMaterial("MixedDuplicate"));
	ASSERT_NE(Material.Get(), nullptr);
	Tests::FTestEditorTransactorOwner Transactions;

	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	const auto First = Testing::CreateGraphConstant(*AuthoringGraph, 0.25f, 500, 300);
	const auto Second = Testing::CreateGraphConstant(*AuthoringGraph, 0.75f, 700, 200);
	ASSERT_TRUE(First);
	ASSERT_TRUE(Second);
	const FGuid OutputId = AuthoringGraph->GetRootNode()->GetView().Node.Id;
	const FMaterialGraphNodePosition OutputPosition{OutputId, 0, 0};
	ASSERT_TRUE(AuthoringGraph->MoveSelection(std::span(&OutputPosition, 1), false));
	const auto Before = Material->GetMaterialGraphPresentation();
	const std::array Selection{OutputId, First.value(), Second.value()};
	FMaterialGraphCanvas Canvas{*AuthoringGraph,
		{.ReportError = [](std::string Error) { ADD_FAILURE() << Error; }}};
	FMaterialGraphCanvasTestAccess::Duplicate(Canvas, Selection);
	const auto Generated = FMaterialGraphCanvasTestAccess::ProgramSelection(Canvas);
	ASSERT_EQ(Generated.size(), 2u);
	const auto View = Testing::CaptureGraphView(*AuthoringGraph);
	std::vector<std::pair<int32, int32>> Positions;
	for (const auto& Id : Generated)
	{
		const auto* Node = FindViewNode(View, Id);
		ASSERT_NE(Node, nullptr);
		Positions.emplace_back(Node->Presentation.X, Node->Presentation.Y);
	}
	std::ranges::sort(Positions);
	const std::vector<std::pair<int32, int32>> Expected{{540, 340}, {740, 240}};
	EXPECT_EQ(Positions, Expected);
	EXPECT_EQ(AuthoringGraph->GetRootNode()->GetView().Node.Id, OutputId);
	const auto After = Material->GetMaterialGraphPresentation();
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Material->GetMaterialGraphPresentation(), Before);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Material->GetMaterialGraphPresentation(), After);
	Transactions->Reset();
}

TEST(FMaterialGraphInteractionTests, FunctionNodesCanBeCreatedFromSearchBeforeWiring)
{
	InitializeDObjectSystem();
	const auto Root = Testing::CreateTestFixtureDirectory("FunctionMenu");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/FunctionMenu/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid());
	ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/FunctionMenu/RequiredFunction", Path));
	DMaterialFunction* Callee = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Callee));
	FMaterialFunctionPort Required;
	Required.Id = FGuid::NewGuid(); Required.Type = EMaterialProgramValueType::Float; Required.Name = "Required Amount";
	Required.bRequired = true;
	ASSERT_TRUE(DMaterialGraph::Create(*Callee)->AddPort(false, Required, {}, 0, 0, false));
	ASSERT_TRUE(SavePackage(Callee->GetPackage()));
	auto* Function = NewObject<DMaterialFunction>();
	const auto Original = Function->GetFunctionSignature();
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	std::vector<std::string> Errors;
	FMaterialGraphCanvas Canvas{*DMaterialGraph::Create(*Function), {.ReportError = [&](std::string Error) { Errors.push_back(std::move(Error)); }}};
	auto* Context = ImGui::CreateContext();
	auto& IO = ImGui::GetIO();
	IO.IniFilename = nullptr; IO.DisplaySize = {1200, 900}; IO.DeltaTime = 1.0f / 60.0f;
	IO.Fonts->AddFontDefault(); IO.Fonts->Build();

	const auto Frame = [&] {
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize({1200, 900});
		ImGui::Begin("Function creation", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
		Canvas.Draw(*Transactions.Get(), 820);
		ImGui::End(); ImGui::Render();
	};
	Frame(); Frame();
	FMaterialGraphCanvasTestAccess::OpenCreationAt(Canvas, {321, 234});
	Frame(); Frame();
	IO.AddInputCharactersUTF8("Function Output"); Frame();
	IO.AddKeyEvent(ImGuiKey_Enter, true); Frame();
	IO.AddKeyEvent(ImGuiKey_Enter, false); Frame();
	EXPECT_TRUE(Errors.empty());
	EXPECT_EQ(Function->GetFunctionSignature().Outputs.size(), Original.Outputs.size() + 1);
	EXPECT_FALSE(FMaterialGraphCanvasTestAccess::Menu(Canvas));
	const auto& Expressions = Function->GetExpressionCollection().Expressions;
	const auto Found = std::ranges::find_if(Expressions, [](const auto& E) {
		const auto* Output = Cast<DMaterialExpressionFunctionOutput>(E.Get());
		return Output && Output->Port.Name == "Output 1";
	});
	ASSERT_NE(Found, Expressions.end());
	const auto* Output = Cast<DMaterialExpressionFunctionOutput>(Found->Get());
	EXPECT_FALSE(Output->Source.IsConnected());
	const auto& Positions = Function->GetFunctionPresentation().Nodes;
	const auto Position = std::ranges::find(Positions, Output->Id, &FMaterialGraphNodePresentation::NodeId);
	ASSERT_NE(Position, Positions.end());
	EXPECT_EQ(Position->X, 321);
	EXPECT_EQ(Position->Y, 234);
	EXPECT_TRUE(Transactions->Undo());
	EXPECT_EQ(Function->GetFunctionSignature(), Original);
	EXPECT_TRUE(Transactions->Redo());
	FMaterialGraphCanvasTestAccess::OpenCreationAt(Canvas, {432, 345});
	Frame(); Frame();
	IO.AddInputCharactersUTF8("RequiredFunction"); Frame();
	IO.AddKeyEvent(ImGuiKey_Enter, true); Frame();
	IO.AddKeyEvent(ImGuiKey_Enter, false); Frame();
	EXPECT_TRUE(Errors.empty());
	EXPECT_FALSE(FMaterialGraphCanvasTestAccess::Menu(Canvas));
	const auto Calls = std::ranges::count_if(Function->GetExpressionCollection().Expressions, [&](const auto& E) {
		const auto* Call = Cast<DMaterialExpressionFunctionCall>(E.Get());
		return Call && Call->Function == Callee && std::ranges::none_of(Call->FunctionInputs, [](const auto& Binding) { return Binding.Input.IsConnected() || !Binding.InputDefault.empty(); });
	});
	EXPECT_EQ(Calls, 1);
	const auto CallExpression = std::ranges::find_if(Function->GetExpressionCollection().Expressions, [](const auto& E) {
		return Cast<DMaterialExpressionFunctionCall>(E.Get()) != nullptr;
	});
	ASSERT_NE(CallExpression, Function->GetExpressionCollection().Expressions.end());
	const auto& Call = *Cast<DMaterialExpressionFunctionCall>(CallExpression->Get());
	const auto Ports = Call.GetInputPorts();
	const auto Port = std::ranges::find(Ports, Required.Id, &FMaterialFunctionPort::Id);
	ASSERT_NE(Port, Ports.end());
	const auto PortIndex = static_cast<int32>(Port - Ports.begin());
	const auto Binding = std::ranges::find(Call.FunctionInputs, Required.Id, &FMaterialExpressionFunctionInputBinding::InputId);
	ASSERT_NE(Binding, Call.FunctionInputs.end());
	EXPECT_EQ(Call.GetInputName(PortIndex), "Required Amount");
	EXPECT_EQ(Call.GetInputValueType(PortIndex), Required.Type);
	EXPECT_EQ(Call.GetInput(PortIndex), &Binding->Input);
	EXPECT_EQ(Call.GetInput(static_cast<int32>(Ports.size())), nullptr);
	ASSERT_FALSE(Call.GetOutputPorts().empty());
	ASSERT_TRUE(Call.GetOutput(0));
	EXPECT_EQ(Call.GetOutput(0)->Name, Callee->GetFunctionSignature().Outputs.front().Name);
	EXPECT_EQ(Call.GetOutputValueType(0), Callee->GetFunctionSignature().Outputs.front().Type);
	EXPECT_EQ(FMaterialGraphCanvasTestAccess::RecentAction(Canvas), MakeFunctionCreationAction(Callee->GetObjectPath()).Id);
	EXPECT_TRUE(Transactions->Undo());
	EXPECT_TRUE(Transactions->Redo());
	FMaterialGraphCanvasTestAccess::OpenCreationAt(Canvas, {0, 0});
	Frame(); Frame();
	EXPECT_EQ(FMaterialGraphCanvasTestAccess::FirstMenuAction(Canvas), MakeFunctionCreationAction(Callee->GetObjectPath()).Id);
	Canvas.CancelPendingEdits(); ImGui::DestroyContext(Context);
	Transactions->Reset(); MarkAsGarbage(Function); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphInteractionTests, CanvasDisplaysPluginExpressionWithNamedOutputRows)
{
	FMaterialGraphNodeView Waves;
	Waves.PrimaryLabel = "Evaluate Gerstner Waves";
	Waves.Outputs = {
		{.Name = "World Displacement", .Type = EMaterialProgramValueType::Float3},
		{.SourceIndex = 1, .OutputIndex = 1, .Name = "Tangent Normal", .Type = EMaterialProgramValueType::Float3},
	};

	EXPECT_EQ(MakeGraphNodeDisplay(Waves).Title, Waves.PrimaryLabel);
	EXPECT_FALSE(IsHeaderOnlyGraphNode(Waves));
	EXPECT_EQ(GraphOutputLabel(Waves, 0), "World Displacement");
	EXPECT_EQ(GraphOutputLabel(Waves, 1), "Tangent Normal");
	EXPECT_LT(GraphNodePinOffset(Waves) + GraphNodePinRowHeight(Waves), GraphNodeHeight(Waves));
}

TEST(FMaterialGraphInteractionTests, CanvasGeometryUsesStableMetricsAndZoomHysteresis)
{
	const FMaterialGraphCanvasMetrics& Metrics = FMaterialGraphGeometry::GetMetrics();
	EXPECT_FLOAT_EQ(Metrics.NodeWidth, 224.0f);
	EXPECT_FLOAT_EQ(Metrics.MinimumHitDiameter, 16.0f);
	EXPECT_LE(Metrics.BodyPadding + Metrics.SurfaceLabelWidth
		+ Metrics.SurfaceValueGap + Metrics.SurfaceValueWidth + Metrics.BodyPadding,
		Metrics.SurfaceWidth);
	EXPECT_FLOAT_EQ(FMaterialGraphGeometry::GetNodeHeight(0), 94.0f);
	EXPECT_FLOAT_EQ(FMaterialGraphGeometry::GetNodeHeight(3), 142.0f);
	FMaterialGraphNodeView Constant;
	Constant.Node.ExpressionClass = DMaterialExpressionScalarConstant::StaticClass();
	Constant.Node.ResultType = EMaterialProgramValueType::Float;
	Constant.Node.Data = FMaterialParameterValue::MakeScalar(0.f);
	EXPECT_FLOAT_EQ(GraphNodeWidth(Constant), 112.0f);
	EXPECT_FLOAT_EQ(GraphNodeHeight(Constant), Metrics.HeaderHeight);
	EXPECT_FLOAT_EQ(GraphNodePinOffset(Constant), GraphNodeHeight(Constant) * 0.5f);
	Constant.Node.ResultType = EMaterialProgramValueType::Float4;
	EXPECT_FLOAT_EQ(GraphNodeWidth(Constant), 208.0f);
	FMaterialGraphNodeView Add;
	Add.Node.ExpressionClass = DMaterialExpressionAdd::StaticClass();
	Add.Inputs.resize(2);
	EXPECT_FLOAT_EQ(GraphNodeWidth(Add), 160.0f);
	EXPECT_LT(GraphNodeHeight(Add), FMaterialGraphGeometry::GetNodeHeight(2));
	EXPECT_LT(GraphNodePinOffset(Add) + Metrics.PinRowHeight, GraphNodeHeight(Add));


	EXPECT_EQ(FMaterialGraphGeometry::SelectDetailLevel(
		0.40f, EMaterialGraphDetailLevel::Editing),
		EMaterialGraphDetailLevel::Overview);
	EXPECT_EQ(FMaterialGraphGeometry::SelectDetailLevel(
		0.45f, EMaterialGraphDetailLevel::Overview),
		EMaterialGraphDetailLevel::Overview);
	EXPECT_EQ(FMaterialGraphGeometry::SelectDetailLevel(
		0.50f, EMaterialGraphDetailLevel::Overview),
		EMaterialGraphDetailLevel::Editing);
	EXPECT_EQ(FMaterialGraphGeometry::SelectDetailLevel(
		0.70f, EMaterialGraphDetailLevel::Editing),
		EMaterialGraphDetailLevel::Editing);
}

TEST(FMaterialGraphInteractionTests, RootInputDragPreviewsAndCommitsOneUndo)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Automatic);
	const auto Property = EMaterialProperty::MP_Roughness;
	const auto Address = Property;
	auto* Graph = DMaterialGraph::Create(*Material);
	ASSERT_TRUE(Graph->GetRootNode()->PinDefaultValueChanged(Testing::ResolvePin(*Graph->GetRootNode(), Address), {.Kind = EMaterialInputDefaultKind::Literal, .Literal = {.X = .31f}}, false));
	ASSERT_TRUE(Graph->GetRootNode()->SetPinUseConstant(Testing::ResolvePin(*Graph->GetRootNode(), Address), false, false));
	const auto Original = Material->GetNumericInputForProperty(Property)->Capture();
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	FMaterialGraphCanvas Canvas{*Graph, {.ReportError = [](std::string Error) { ADD_FAILURE() << Error; }}};
	auto* Context = ImGui::CreateContext();
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {800, 480}; IO.DeltaTime = 1.f / 60; IO.IniFilename = nullptr;
	IO.MouseDoubleClickTime = 0.f;
	IO.Fonts->AddFontDefault(); IO.Fonts->Build();
	ImVec2 Start;
	const auto Frame = [&](ImVec2 Mouse, bool bDown, bool bVisible = true) {
		IO.AddMousePosEvent(Mouse.x, Mouse.y); IO.AddMouseButtonEvent(ImGuiMouseButton_Left, bDown);
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize({600, 300});
		ImGui::Begin("Root input", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
		if (bVisible)
		{
			const auto& Pins = Graph->GetRootNode()->GetView().Inputs;
			const auto Pin = std::ranges::find(Pins, Property, &FMaterialGraphPinView::MaterialProperty);
			if (Pin != Pins.end())
			{
				FMaterialGraphCanvasTestAccess::DrawRootInputValue(Canvas, *Pin, Material->GetMaterialContentRevision());
				Start = {ImGui::GetItemRectMin().x + 20.0f, ImGui::GetItemRectMin().y + ImGui::GetFrameHeight() / 2.0f};
			}
			else ADD_FAILURE() << "Missing Roughness pin";
		}
		Canvas.EndEditFrame();
		ImGui::End(); ImGui::Render();
	};
	Frame({700, 400}, false); Frame({700, 400}, false);
	const auto Drag = [&] {
		Frame(Start, false); Frame(Start, true);
		Frame({Start.x + 20.0f, Start.y}, true);
		Frame({Start.x + 30.0f, Start.y}, true);
	};
	const auto InitialRequest = Material->GetMaterialCompileDebugInfo().RequestId;
	Drag();
	ASSERT_TRUE(Canvas.GetRootInputDraft());
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId, InitialRequest);
	const float Preview = Canvas.GetRootInputDraft()->second.Literal.X;
	EXPECT_NE(Preview, 0.5f);
	EXPECT_EQ(*Material->GetNumericInputForProperty(Property), Original);
	EXPECT_EQ(Transactions->GetQueueLength(), 0u);
	Frame({Start.x + 30.0f, Start.y}, false);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId, InitialRequest + 1);
	EXPECT_FALSE(Material->GetMaterialCompileStatus().HasScheduledEdits());
	EXPECT_FALSE(Canvas.GetRootInputDraft());
	EXPECT_EQ(Transactions->GetQueueLength(), 1u);
	EXPECT_FLOAT_EQ(Material->GetNumericInputForProperty(Property)->Constant[0], Preview);
	EXPECT_TRUE(Material->GetNumericInputForProperty(Property)->UseConstant);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(*Material->GetNumericInputForProperty(Property), Original);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_FLOAT_EQ(Material->GetNumericInputForProperty(Property)->Constant[0], Preview);

	const auto BeforeCancel = Material->GetMaterialCompileDebugInfo().RequestId;
	Drag();
	ASSERT_TRUE(Canvas.GetRootInputDraft());
	Frame(Start, false, false);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId, BeforeCancel);
	EXPECT_FALSE(Canvas.GetRootInputDraft());
	EXPECT_EQ(Transactions->GetQueueLength(), 1u);
	EXPECT_FLOAT_EQ(Material->GetNumericInputForProperty(Property)->Constant[0], Preview);

	Drag();
	ASSERT_TRUE(Canvas.GetRootInputDraft());
	const float Pending = Canvas.GetRootInputDraft()->second.Literal.X;
	ASSERT_NE(Pending, Preview);
	ASSERT_TRUE(Canvas.CommitPendingEdits());
	EXPECT_FALSE(Canvas.GetRootInputDraft());
	EXPECT_FLOAT_EQ(Material->GetNumericInputForProperty(Property)->Constant[0], Pending);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FLOAT_EQ(Material->GetNumericInputForProperty(Property)->Constant[0], Preview);
	ImGui::DestroyContext(Context);
}

TEST(FMaterialGraphInteractionTests, FunctionDefaultControlsPreserveInheritedComponentsAndUndo)
{
	InitializeDObjectSystem();
	struct FCase { const char* Name; EMaterialProgramValueType Type; FMaterialProgramLiteral Default; };
	const std::array Cases{
		FCase{"Scale", EMaterialProgramValueType::Float2, {1, 1}},
		FCase{"Strength", EMaterialProgramValueType::Float, {1}},
		FCase{"Normal", EMaterialProgramValueType::Float3, {0, 0, 1}},
		FCase{"Roughness", EMaterialProgramValueType::Float, {.5f}},
		FCase{"BaseColor", EMaterialProgramValueType::Float3, {.5f, .5f, .5f}}};
	for (const auto& Case : Cases)
	{
		SCOPED_TRACE(Case.Name);
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>(Durin::GetTransientPackage(), Case.Name));
		const FGuid PortId = FGuid::NewGuid();
		ASSERT_TRUE(DMaterialGraph::Create(*Function)->AddPort(false, {.Id = PortId, .Type = Case.Type, .Name = Case.Name,
			.Default = {.Kind = EMaterialFunctionDefaultKind::Numeric, .Numeric = Case.Default}}, {}, 0, 0, false));
		TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
		const auto Added = Testing::CreatedNodeId(AuthoringGraph->InsertFunctionCall(*Function, 0, 0, false));
		ASSERT_TRUE(Added);
		const auto CallId = Added.value();
		Durin::Tests::FTestEditorTransactorOwner Transactions;
		FMaterialGraphCanvas Canvas{*DMaterialGraph::Create(*Material), {.ReportError = [](std::string Error) { ADD_FAILURE() << Error; }}};
		FMaterialGraphCanvasTestAccess::Select(Canvas, {CallId});
		auto* Context = ImGui::CreateContext();
		auto& IO = ImGui::GetIO();
		IO.DisplaySize = {800, 600}; IO.DeltaTime = 1.f / 60; IO.IniFilename = nullptr;
		IO.Fonts->AddFontDefault(); IO.Fonts->Build();
		ImVec2 Field;
		const auto Frame = [&](bool Down = false) {
			IO.AddMousePosEvent(Field.x, Field.y); IO.AddMouseButtonEvent(ImGuiMouseButton_Left, Down);
			ImGui::NewFrame();
			ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize({600, 500});
			ImGui::Begin("Function defaults", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
			ImGui::PushID(CallId.ToString().c_str());
			const auto TableId = ImGui::GetID("NodeProperties");
			ImGui::PopID();
			Canvas.DrawSelectionDetails();
			Canvas.EndEditFrame();
			const auto* Table = Context->Tables.GetByKey(TableId);
			if (Table) Field = {Table->Columns[1].WorkMinX + 15,
				Table->OuterRect.Min.y + DetailsStyle::MakeTableConfig().CellPadding.y + ImGui::GetFrameHeight() / 2};
			else ADD_FAILURE() << "Missing Details table";
			ImGui::End(); ImGui::Render();
		};
		Frame(); Frame();
		EXPECT_EQ((Transactions->GetQueueLength() - Transactions->GetUndoCount()), 0u);
		const auto* Call = FindExpression<DMaterialExpressionFunctionCall>(*Material, CallId);
		ASSERT_NE(Call, nullptr);
		EXPECT_TRUE(std::ranges::all_of(Call->FunctionInputs, [](const auto& Input) { return Input.InputDefault.empty(); }));
		Frame(true); Frame();
		IO.AddKeyEvent(ImGuiMod_Ctrl, true); IO.AddKeyEvent(ImGuiKey_A, true); Frame();
		IO.AddKeyEvent(ImGuiKey_A, false); IO.AddKeyEvent(ImGuiMod_Ctrl, false); Frame();
		IO.AddInputCharactersUTF8("2"); Frame();
		IO.AddKeyEvent(ImGuiKey_Enter, true); Frame();
		IO.AddKeyEvent(ImGuiKey_Enter, false); Frame();
		const auto Binding = std::ranges::find(Call->FunctionInputs, PortId, &FMaterialExpressionFunctionInputBinding::InputId);
		ASSERT_NE(Binding, Call->FunctionInputs.end());
		const std::array Expected{2.f, Case.Default.Y, Case.Default.Z, Case.Default.W};
		EXPECT_EQ(Binding->InputDefault, (std::vector<float>(Expected.begin(), Expected.begin() + static_cast<int>(Case.Type) + 1)));
		EXPECT_EQ((Transactions->GetQueueLength() - Transactions->GetUndoCount()), 1u);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_TRUE(std::ranges::all_of(Call->FunctionInputs, [](const auto& Input) { return Input.InputDefault.empty(); }));
		Frame();
		EXPECT_EQ((Transactions->GetQueueLength() - Transactions->GetUndoCount()), 0u);
		Canvas.CancelPendingEdits();
		ImGui::DestroyContext(Context);
	}
}

TEST(FMaterialGraphInteractionTests, HiddenAdvancedPinsRetainStableIdentitiesAndRevealBindings)
{
	InitializeDObjectSystem();
	auto* Material = NewObject<DMaterial>();
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto* Function = NewObject<DMaterialFunction>();

	TStrongObjectPtr<DMaterialGraph> FunctionAuthoringGraph(DMaterialGraph::Create(*Function));
	TStrongObjectPtr<DMaterialGraph> DocumentCommandGraph(DMaterialGraph::Create(*Material));
	const FGuid Advanced = FGuid::NewGuid(), Visible = FGuid::NewGuid();
	ASSERT_TRUE(FunctionAuthoringGraph->AddPort(false, {.Id = Advanced, .Name = "Advanced", .bAdvanced = true,
		.Default = {.Kind = EMaterialFunctionDefaultKind::Numeric}}, {}, 0, 0, false));
	ASSERT_TRUE(FunctionAuthoringGraph->AddPort(false, {.Id = Visible, .Name = "Visible", .DisplayOrder = 1,
		.Default = {.Kind = EMaterialFunctionDefaultKind::Numeric}}, {}, 0, 0, false));
	const auto Call = Testing::CreatedNodeId(DocumentCommandGraph->InsertFunctionCall(*Function, 0, 0, false));
	ASSERT_TRUE(Call);
	EXPECT_TRUE(std::ranges::find(Function->GetFunctionSignature().Inputs, Advanced, &FMaterialFunctionPort::Id)->bAdvanced);
	FMaterialGraphCanvas Canvas{*DMaterialGraph::Create(*Material)};
	const auto& Hidden = FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Material);
	const auto* CallView = FindViewNode(Hidden, Call.value());
	ASSERT_NE(CallView, nullptr);
	ASSERT_EQ(CallView->Inputs.size(), 2u); // The default Surface input remains visible.
	EXPECT_EQ(CallView->Inputs.back().PortId, Visible);
	EXPECT_EQ(CallView->Inputs.back().InputIndex, 2u);
	FMaterialGraphCanvasTestAccess::Select(Canvas, {Call.value()});
	const auto* Details = FMaterialGraphCanvasTestAccess::Details(Canvas);
	ASSERT_NE(Details, nullptr);
	ASSERT_EQ(Details->Inputs.size(), 3u);
	FMaterialGraphCanvasTestAccess::PrepareVisuals(Canvas);
	for (int Frame = 0; Frame < 3; ++Frame)
	{
		EXPECT_EQ(FMaterialGraphCanvasTestAccess::Details(Canvas), Details);
		EXPECT_FALSE(FMaterialGraphCanvasTestAccess::TopologyStale(Canvas));
	}
	ASSERT_TRUE(Testing::WriteInputDefault(Material, Testing::ExpressionInput(Call.value(), 0, Advanced), {.Kind = EMaterialInputDefaultKind::Literal, .Literal = {.X = .7f}}, false));
	const auto Updated = std::ranges::find(Details->Inputs, Advanced, &FMaterialGraphPinView::PortId);
	ASSERT_NE(Updated, Details->Inputs.end());
	EXPECT_FLOAT_EQ(Updated->InlineDefault.Literal.X, .7f);
	const auto& Revealed = FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Material);
	CallView = FindViewNode(Revealed, Call.value());
	ASSERT_EQ(CallView->Inputs.size(), 3u);
	EXPECT_NE(std::ranges::find(CallView->Inputs, Advanced, &FMaterialGraphPinView::PortId), CallView->Inputs.end());
	EXPECT_EQ(CallView->Inputs.back().PortId, Visible);
	MarkAsGarbage(Material);
	MarkAsGarbage(Function);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphInteractionTests, NodePinChevronExpandsOnlyClickedNodeWithoutEditing)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialGraph> FunctionAuthoringGraph(DMaterialGraph::Create(*Function));
	TStrongObjectPtr<DMaterialGraph> DocumentCommandGraph(DMaterialGraph::Create(*Material));
	const FGuid Advanced = FGuid::NewGuid();
	ASSERT_TRUE(FunctionAuthoringGraph->AddPort(false, {.Id = Advanced, .Name = "Extra", .bAdvanced = true,
		.Default = {.Kind = EMaterialFunctionDefaultKind::Numeric}}, {}, 0, 0, false));
	const auto First = Testing::CreatedNodeId(DocumentCommandGraph->InsertFunctionCall(*Function, 0, 250, false));
	const auto Second = Testing::CreatedNodeId(DocumentCommandGraph->InsertFunctionCall(*Function, 400, 250, false));
	ASSERT_TRUE(First); ASSERT_TRUE(Second);
	const auto FirstId = First.value(), SecondId = Second.value();
	FMaterialGraphCanvas Canvas{*DocumentCommandGraph};
	const auto& Initial = FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Material);
	const auto CollapsedCount = FindViewNode(Initial, FirstId)->Inputs.size();
	EXPECT_TRUE(FMaterialGraphCanvasTestAccess::CanTogglePins(Canvas, FirstId));
	EXPECT_FALSE(FMaterialGraphCanvasTestAccess::CanTogglePins(Canvas, DocumentCommandGraph->GetRootNode()->GetView().Node.Id));
	const auto Presentation = Material->GetMaterialGraphPresentation();
	const auto Generation = Material->GetMaterialCompileDebugInfo().RequestId;
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	auto* Context = ImGui::CreateContext();
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {1200, 1000}; IO.DeltaTime = 1.f / 60; IO.IniFilename = nullptr;
	IO.Fonts->AddFontDefault(); IO.Fonts->Build();
	Canvas.SetViewport(1, {40, 40});
	ImVec2 Arrow;
	const auto Frame = [&](ImVec2 Mouse, bool Down) {
		IO.AddMousePosEvent(Mouse.x, Mouse.y); IO.AddMouseButtonEvent(ImGuiMouseButton_Left, Down);
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize({1200, 1000});
		ImGui::Begin("Pin Chevron", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
		Canvas.Draw(*Transactions.Get(), 900);
		const auto* Child = ImGui::GetCurrentWindow()->DC.ChildWindows.back();
		const ImVec2 Origin{Child->Pos.x + Child->WindowPadding.x + 40,
			Child->Pos.y + Child->WindowPadding.y + 40 + ImGui::GetFrameHeightWithSpacing()};
		const auto Snapshot = FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Material);
		const auto* Node = FindViewNode(Snapshot, FirstId);
		Arrow = {Origin.x + GraphNodeWidth(*Node) * .5f, Origin.y + 250 + GraphNodeHeight(*Node) + 10};
		ImGui::End(); ImGui::Render();
	};
	Frame({1100, 950}, false); Frame({1100, 950}, false);
	Frame(Arrow, false); Frame(Arrow, true); Frame(Arrow, false);
	const auto& Expanded = FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Material);
	EXPECT_EQ(FindViewNode(Expanded, FirstId)->Inputs.size(), CollapsedCount + 1);
	EXPECT_EQ(FindViewNode(Expanded, SecondId)->Inputs.size(), CollapsedCount);
	EXPECT_TRUE(FMaterialGraphCanvasTestAccess::Idle(Canvas));
	Frame(Arrow, false); Frame(Arrow, true); Frame(Arrow, false);
	EXPECT_EQ(FindViewNode(FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Material), FirstId)->Inputs.size(), CollapsedCount);
	EXPECT_EQ(Material->GetMaterialGraphPresentation(), Presentation);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId, Generation);
	EXPECT_EQ((Transactions->GetQueueLength() - Transactions->GetUndoCount()), 0u);
	EXPECT_FALSE(Canvas.HasSelection());
	Canvas.CancelPendingEdits();
	ImGui::DestroyContext(Context);
}

TEST(FMaterialGraphInteractionTests, TextureOutputsHideUnusedAdvancedPinsWithoutChangingLinks)
{
	InitializeDObjectSystem();
	auto* Material = NewObject<DMaterial>();
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	const auto Added = MaterialEditing::AddTextureToSurfaceOutput(*Material, {}, false);
	ASSERT_TRUE(Added.DidChange()) << FormatMaterialGraphCommandResult(Added);
	const auto SampleId = Material->GetExpressionInputForProperty(EMaterialProperty::MP_BaseColor)->GetExpressionId();
	FMaterialGraphCanvas Canvas{*DMaterialGraph::Create(*Material)};
	auto Snapshot = FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Material);
	const auto* Sample = FindViewNode(Snapshot, SampleId);
	ASSERT_NE(Sample, nullptr);
	ASSERT_EQ(Sample->Outputs.size(), 6u);
	constexpr std::array Names{"RGB", "R", "G", "B", "A", "RGBA"};
	constexpr std::array<uint8, 6> Indices{1, 2, 3, 4, 5, 0};
	for (size_t Index = 0; Index < Names.size(); ++Index)
	{
		EXPECT_EQ(Sample->Outputs[Index].Name, Names[Index]);
		EXPECT_EQ(Sample->Outputs[Index].OutputIndex, Indices[Index]);
	}
	FMaterialGraphCanvasTestAccess::TogglePins(Canvas, SampleId);
	Snapshot = FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Material);
	Sample = FindViewNode(Snapshot, SampleId);
	ASSERT_EQ(Sample->Outputs.size(), 7u);
	EXPECT_EQ(Sample->Outputs[6].OutputIndex, 7u);
	EXPECT_FALSE(std::ranges::any_of(Sample->Outputs, [](const auto& Pin) { return Pin.Name == "Normal"; }));
	FMaterialGraphCanvasTestAccess::TogglePins(Canvas, SampleId);

	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	const auto SecondSample = Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionTextureSample2D::StaticClass(), {SampleId, 7});
	ASSERT_TRUE(SecondSample);
	const auto RG = Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionComponentMask::StaticClass(), {SampleId, 0});
	ASSERT_TRUE(RG);
	ASSERT_TRUE(AuthoringGraph->FindNode(RG->front())->SetComponentMask({true, true, false, false}, false));
	EXPECT_EQ(FindViewNode(Testing::CaptureGraphView(*AuthoringGraph), RG->front())->PrimaryLabel, "Component Mask RG");
	Snapshot = FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Material);
	Sample = FindViewNode(Snapshot, SampleId);
	ASSERT_EQ(Sample->Outputs.size(), 7u);
	EXPECT_EQ(Sample->Outputs[6].OutputIndex, 7u);
	const std::array Consumers{SecondSample->front(), RG->front()};
	ASSERT_TRUE(DMaterialGraph::Create(*Material)->RemoveNodes(Consumers, false));
	Snapshot = FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Material);
	Sample = FindViewNode(Snapshot, SampleId);
	EXPECT_EQ(Sample->Outputs.size(), 6u);
	EXPECT_EQ(Material->GetNumericInputForProperty(EMaterialProperty::MP_BaseColor)->Connection.OutputIndex, 1u);
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphInteractionTests, CanvasFramesExplicitScopeWithMaterialOutputIdentity)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	const auto Created = Testing::CreateGraphConstant(*Graph, 0.5f);
	ASSERT_TRUE(Created);
	const std::array Positions{FMaterialGraphNodePosition{*Created, -1000, -100},
		FMaterialGraphNodePosition{EMaterialGraphEndpoint::MaterialRoot, 800, 100}};
	ASSERT_TRUE(Graph->MoveSelection(Positions, false));
	FMaterialGraphCanvas Canvas{*Graph};
	const auto& Node = Graph->FindNode(*Created)->GetView();
	const auto& Output = Graph->GetRootNode()->GetView();
	const ImVec2 CanvasMinimum{120.0f, 64.0f};
	const auto& Visuals = FMaterialGraphCanvasTestAccess::Visuals(Canvas);
	const auto& VisualOutput = Visuals.Nodes[Visuals.Indices.at(Output.Node.Id)];
	FMaterialGraphCanvasTestAccess::ProjectVisuals(Canvas, CanvasMinimum);
	const auto BeforeFrame = VisualOutput.Minimum;
	const auto ExpectCenter = [&](float X, float Y) {
		const ImVec2 ScreenCenter{CanvasMinimum.x + 500.0f, CanvasMinimum.y + 300.0f};
		const auto Center = FMaterialGraphCanvasTestAccess::ScreenToGraph(Canvas, ScreenCenter, CanvasMinimum);
		EXPECT_NEAR(Center.x, X, .001f);
		EXPECT_NEAR(Center.y, Y, .001f);
	};
	FMaterialGraphCanvasTestAccess::Select(Canvas, {EMaterialGraphEndpoint::MaterialRoot});
	FMaterialGraphCanvasTestAccess::Frame(Canvas, false);
	ExpectCenter(800.f + GraphNodeWidth(Output) * .5f, 100.f + GraphNodeHeight(Output) * .5f);
	EXPECT_FLOAT_EQ(VisualOutput.Minimum.x, BeforeFrame.x);
	EXPECT_FLOAT_EQ(VisualOutput.Minimum.y, BeforeFrame.y);
	FMaterialGraphCanvasTestAccess::ProjectVisuals(Canvas, CanvasMinimum);
	EXPECT_NEAR((VisualOutput.Minimum.x + VisualOutput.Maximum.x) * .5f, CanvasMinimum.x + 500.0f, .001f);
	EXPECT_NEAR((VisualOutput.Minimum.y + VisualOutput.Maximum.y) * .5f, CanvasMinimum.y + 300.0f, .001f);
	EXPECT_EQ(FMaterialGraphCanvasTestAccess::ProgramSelection(Canvas), std::vector<FGuid>{Output.Node.Id});
	FMaterialGraphCanvasTestAccess::Frame(Canvas, true);
	EXPECT_EQ(Canvas.GetSingleSelectedNode(), Graph->GetRootNode());
	const auto AllViewport = Canvas.GetViewport();
	FMaterialGraphCanvasTestAccess::Select(Canvas, {Node.Node.Id, EMaterialGraphEndpoint::MaterialRoot});
	FMaterialGraphCanvasTestAccess::Frame(Canvas, false);
	EXPECT_FLOAT_EQ(Canvas.GetViewport().first, AllViewport.first);
	EXPECT_FLOAT_EQ(Canvas.GetViewport().second.x, AllViewport.second.x);
	EXPECT_FLOAT_EQ(Canvas.GetViewport().second.y, AllViewport.second.y);
	FMaterialGraphCanvasTestAccess::Select(Canvas, {Node.Node.Id});
	FMaterialGraphCanvasTestAccess::Frame(Canvas, false);
	ExpectCenter(-1000.0f + GraphNodeWidth(Node) * 0.5f,
		-100.0f + GraphNodeHeight(Node) * 0.5f);
	FMaterialGraphCanvasTestAccess::Select(Canvas, {});
	const auto Before = Canvas.GetViewport();
	FMaterialGraphCanvasTestAccess::Frame(Canvas, false);
	EXPECT_FLOAT_EQ(Canvas.GetViewport().first, Before.first);
	EXPECT_FLOAT_EQ(Canvas.GetViewport().second.x, Before.second.x);
	EXPECT_FLOAT_EQ(Canvas.GetViewport().second.y, Before.second.y);
}

TEST(FMaterialGraphInteractionTests, DiagnosticNavigationIsLocatedAndDocumentLocal)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> FirstMaterial(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterial> SecondMaterial(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialGraph> FirstGraph(DMaterialGraph::Create(*FirstMaterial));
	TStrongObjectPtr<DMaterialGraph> SecondGraph(DMaterialGraph::Create(*SecondMaterial));
	const auto FirstNode = Testing::CreateGraphConstant(*FirstGraph);
	const auto SecondNode = Testing::CreateGraphConstant(*SecondGraph);
	const auto RemovedNode = Testing::CreateGraphConstant(*FirstGraph);
	ASSERT_TRUE(FirstNode && SecondNode && RemovedNode);
	FMaterialGraphCanvas FirstCanvas{*FirstGraph};
	FMaterialGraphCanvas SecondCanvas{*SecondGraph};
	EXPECT_TRUE(FirstCanvas.SelectAndFrameDiagnostic({
		.LocationKind = EMaterialProgramDiagnosticLocationKind::Input,
		.NodeId = *FirstNode,
		.LocationIndex = 1,
	}));
	EXPECT_TRUE(FirstCanvas.IsNodeSelected(*FirstNode));
	EXPECT_FALSE(SecondCanvas.HasSelection());
	EXPECT_TRUE(SecondCanvas.SelectAndFrame(*SecondNode));
	EXPECT_FALSE(SecondCanvas.SelectAndFrameDiagnostic({
		.LocationKind = EMaterialProgramDiagnosticLocationKind::Node,
		.NodeId = *FirstNode,
	}));
	EXPECT_TRUE(SecondCanvas.IsNodeSelected(*SecondNode));
	EXPECT_FALSE(FirstCanvas.SelectAndFrame(*SecondNode));
	EXPECT_TRUE(FirstCanvas.IsNodeSelected(*FirstNode));

	EXPECT_TRUE(FirstCanvas.SelectAndFrameDiagnostic({
		.LocationKind = EMaterialProgramDiagnosticLocationKind::SurfaceOutput,
		.LocationIndex = static_cast<uint32>(EMaterialProperty::MP_Roughness),
	}));
	EXPECT_TRUE(FirstCanvas.IsMaterialRootSelected());
	EXPECT_EQ(FirstCanvas.GetSelectedSurfaceOutput(), EMaterialProperty::MP_Roughness);
	EXPECT_FALSE(FirstCanvas.SelectAndFrameDiagnostic({
		.LocationKind = EMaterialProgramDiagnosticLocationKind::SurfaceOutput,
		.NodeId = *SecondNode,
		.LocationIndex = static_cast<uint32>(EMaterialProperty::MP_Metallic),
	}));
	EXPECT_FALSE(FirstCanvas.SelectAndFrameDiagnostic({
		.LocationKind = EMaterialProgramDiagnosticLocationKind::Program,
	}));
	EXPECT_FALSE(FirstCanvas.SelectAndFrameDiagnostic({
		.LocationKind = EMaterialProgramDiagnosticLocationKind::SurfaceOutput,
		.LocationIndex = 255,
	}));
	EXPECT_FALSE(FirstCanvas.SelectAndFrameDiagnostic({
		.LocationKind = EMaterialProgramDiagnosticLocationKind::SurfaceOutput,
		.LocationIndex = 99,
	}));
	EXPECT_TRUE(FirstCanvas.IsMaterialRootSelected());
	EXPECT_EQ(FirstCanvas.GetSelectedSurfaceOutput(), EMaterialProperty::MP_Roughness);
	EXPECT_TRUE(FirstCanvas.SelectAndFrame(*RemovedNode));
	EXPECT_FALSE(FirstCanvas.GetSelectedSurfaceOutput().has_value());
	ASSERT_TRUE(FirstGraph->RemoveNodes(std::array{*RemovedNode}, false));
	EXPECT_FALSE(FirstCanvas.HasSelection());
	EXPECT_FALSE(FirstCanvas.SelectAndFrame(*RemovedNode));
	FMaterialGraphCanvasTestAccess::Select(FirstCanvas, {*FirstNode});
	const auto Before = FirstCanvas.GetViewport();
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> Context(ImGui::CreateContext(), ImGui::DestroyContext);
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {900, 600}; IO.DeltaTime = 1.0f / 60.0f; IO.IniFilename = nullptr;
	IO.Fonts->AddFontDefault(); IO.Fonts->Build();
	ImGui::NewFrame();
	ImGui::Begin("Diagnostic Navigation");
	FirstCanvas.Draw(*Transactions.Get(), 450.0f);
	ImGui::End();
	ImGui::Render();
	EXPECT_EQ(FirstCanvas.GetSingleSelectedNode(), FirstGraph->FindNode(*FirstNode));
	EXPECT_FLOAT_EQ(FirstCanvas.GetViewport().first, Before.first);
	EXPECT_FLOAT_EQ(FirstCanvas.GetViewport().second.x, Before.second.x);
	EXPECT_FLOAT_EQ(FirstCanvas.GetViewport().second.y, Before.second.y);
}

TEST(FMaterialGraphInteractionTests, CanvasPositionRefreshPreservesTopologyStorage)
{
	InitializeDObjectSystem();
	auto* Material = NewObject<DMaterial>();
	FMaterialParameterDefinition Definition;
	Definition.Id = FGuid::NewGuid();
	Definition.Name = "CanvasParameter";
	Definition.Type = EMaterialParameterType::Scalar;
	Definition.Value = FMaterialParameterValue::MakeScalar(0.5f);
	const FGuid ParameterId = FGuid::NewGuid();
	auto Parameter = Testing::MakeGraphExpression<DMaterialExpressionScalarParameter>(ParameterId);
	Parameter->Metadata.Id = Definition.Id; Parameter->Metadata.Name = Definition.Name;
	Parameter->DefaultValue = .5f;
	auto Saturate = Testing::MakeGraphExpression<DMaterialExpressionSaturate>();
	Saturate->Input = {Parameter.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 2>{Parameter.Get(), Saturate.Get()}, {}));
	TStrongObjectPtr<DMaterialGraph> EditorGraph(DMaterialGraph::Create(*Material));
	ASSERT_TRUE(EditorGraph->Layout({}, false));
	FMaterialGraphCanvas Canvas{*EditorGraph};
	const auto& Visuals = FMaterialGraphCanvasTestAccess::Visuals(Canvas);
	ASSERT_FALSE(Visuals.Nodes.empty());
	const auto* Nodes = Visuals.Nodes.data();
	const auto* ParameterView = Visuals.Nodes[Visuals.Indices.at(ParameterId)].View;
	EXPECT_EQ(ParameterView, &EditorGraph->FindNode(ParameterId)->GetView());
	const auto* Pins = ParameterView->Outputs.data();
	for (int Sample = 0; Sample < 20; ++Sample)
	{
		auto Presentation = Material->GetMaterialGraphPresentation();
		Presentation.Nodes.front().X += 7;
		Material->SetRootPosition(Material->GetRootPosition().first, Material->GetRootPosition().second + 3);
		ASSERT_TRUE(Material->SetMaterialGraphPresentation(Presentation) != Durin::EMaterialGraphPresentationResult::Rejected);
		EXPECT_FALSE(FMaterialGraphCanvasTestAccess::TopologyStale(Canvas));
		FMaterialGraphCanvasTestAccess::PrepareVisuals(Canvas);
		EXPECT_EQ(Visuals.Nodes.data(), Nodes);
		EXPECT_EQ(Visuals.Nodes[Visuals.Indices.at(Presentation.Nodes.front().NodeId)].GraphPosition.x, Presentation.Nodes.front().X);
		EXPECT_EQ(Visuals.Nodes[Visuals.Indices.at(EditorGraph->GetRootNode()->GetView().Node.Id)].GraphPosition.y, Material->GetRootPosition().second);
		EXPECT_EQ(ParameterView->Outputs.data(), Pins);
	}
	ASSERT_TRUE(MaterialEditing::RenameParameter(*Material, Definition.Id, FName("RenamedCanvasParameter"), false));
	FMaterialGraphCanvasTestAccess::Select(Canvas, {ParameterId});
	const auto* Details = FMaterialGraphCanvasTestAccess::Details(Canvas);
	ASSERT_NE(Details, nullptr);
	EXPECT_EQ(Details->PrimaryLabel, Material->FindParameterDefinition(Definition.Id)->DisplayName);
	FMaterialGraphCanvasTestAccess::PrepareVisuals(Canvas);
	EXPECT_EQ(Visuals.Nodes[Visuals.Indices.at(ParameterId)].View, Details);
	const auto AuthoredRevision = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
	ASSERT_TRUE(Material->SetParameterValueByInfo({.Name = "RenamedCanvasParameter"}, FMaterialParameterValue::MakeScalar(.75f)));
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, AuthoredRevision);
	EXPECT_TRUE(FMaterialGraphCanvasTestAccess::TopologyStale(Canvas));
	FMaterialGraphCanvasTestAccess::PrepareVisuals(Canvas);
	FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Material);
	EXPECT_FALSE(FMaterialGraphCanvasTestAccess::TopologyStale(Canvas));
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphInteractionTests, FunctionCanvasConnectsAndMovesNodesWithUndo)
{
	FScopedGraphClipboard Clipboard;
	InitializeDObjectSystem();
	auto* Function = NewObject<DMaterialFunction>();

	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Function));
	const auto Constant = Testing::CreateGraphConstant(*AuthoringGraph, 0.5f, 0, 300);
	ASSERT_TRUE(Constant);
	const auto Other = Testing::CreateGraphConstant(*AuthoringGraph, 0.9f, 0, 550);
	ASSERT_TRUE(Other);
	const auto Port = Testing::CreatedNodeId(AuthoringGraph->AddPort(true, {.Name = "Amount"}, {Constant.value()}, 350, 300, false));
	ASSERT_TRUE(Port);
	ImGuiContext* Context = ImGui::CreateContext();
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {1200, 1000}; IO.DeltaTime = 1.0f / 60.0f; IO.IniFilename = nullptr;
	IO.Fonts->AddFontDefault(); IO.Fonts->Build();
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	int Errors = 0;
	FMaterialGraphCanvas Canvas{*DMaterialGraph::Create(*Function), {.ReportError = [&](std::string) { ++Errors; }}};
	Canvas.SetViewport(1, {40, 40});
	ImVec2 Origin;

	const auto Frame = [&](ImVec2 Mouse, bool Down) {
		IO.AddMousePosEvent(Mouse.x, Mouse.y); IO.AddMouseButtonEvent(ImGuiMouseButton_Left, Down);
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize({1200, 1000});
		ImGui::Begin("Function Canvas", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
		Canvas.Draw(*Transactions.Get(), 900);
		const auto* Child = ImGui::GetCurrentWindow()->DC.ChildWindows.back();
		Origin = {Child->Pos.x + Child->WindowPadding.x + 40, Child->Pos.y + Child->WindowPadding.y + 40 + ImGui::GetFrameHeightWithSpacing()};
		ImGui::End(); ImGui::Render();
	};
	Frame({1100, 950}, false); Frame({1100, 950}, false);
	const auto& Metrics = FMaterialGraphGeometry::GetMetrics();
	const float PinY = Metrics.HeaderHeight + Metrics.SecondaryHeight + Metrics.BodyPadding;
	const auto SourceView = *FindViewNode(Testing::CaptureGraphView(*AuthoringGraph), Other.value());
	const ImVec2 Source{Origin.x + GraphNodeWidth(SourceView), Origin.y + 550 + GraphNodePinOffset(SourceView)};
	const ImVec2 Destination{Origin.x + 350, Origin.y + 300 + PinY};
	IO.AddKeyEvent(ImGuiMod_Shift, true);
	Frame(Source, false); Frame(Source, true); Frame(Destination, true); Frame(Destination, false);
	EXPECT_EQ(Errors, 0);
	const auto* Output = FindExpression<DMaterialExpressionFunctionOutput>(*Function, Port.value());
	ASSERT_NE(Output, nullptr);
	EXPECT_EQ(Output->Source.GetExpressionId(), Other.value());
	ASSERT_TRUE(Transactions->Undo());
	const auto Before = Function->GetFunctionPresentation();
	const ImVec2 Header{Origin.x + 20, Origin.y + 300 + 12};
	const ImVec2 Moved{Header.x + 60, Header.y + 40};
	const auto PreviewX = [&] {
		const auto& View = FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Function);
		return FindViewNode(View, Constant.value())->Presentation.X;
	};
	const auto BeginMove = [&] {
		Frame(Header, false); Frame(Header, true); Frame(Moved, true);
		EXPECT_TRUE(FMaterialGraphCanvasTestAccess::MoveActive(Canvas));
		EXPECT_EQ(PreviewX(), 60);
		EXPECT_EQ(Function->GetFunctionPresentation(), Before);
		EXPECT_FALSE(Transactions->CanUndo());
	};

	BeginMove();
	IO.AddKeyEvent(ImGuiKey_Escape, true); Frame(Moved, true);
	IO.AddKeyEvent(ImGuiKey_Escape, false); Frame(Moved, false);
	EXPECT_FALSE(FMaterialGraphCanvasTestAccess::MoveActive(Canvas));
	EXPECT_EQ(PreviewX(), 0);
	EXPECT_EQ(Function->GetFunctionPresentation(), Before);
	EXPECT_FALSE(Transactions->CanUndo());

	BeginMove();
	ASSERT_TRUE(AuthoringGraph->FindNode(Constant.value())->SetConstantValue(FMaterialParameterValue::MakeScalar(.7f), false));
	Frame(Moved, true); Frame(Moved, false);
	EXPECT_FALSE(FMaterialGraphCanvasTestAccess::MoveActive(Canvas));
	EXPECT_EQ(PreviewX(), 0);
	EXPECT_EQ(Function->GetFunctionPresentation(), Before);
	EXPECT_FALSE(Transactions->CanUndo());

	const auto Revision = Function->GetFunctionRevision();
	BeginMove();
	const ImVec2 Final{Moved.x + 20, Moved.y + 10};
	Frame(Final, true);
	EXPECT_EQ(PreviewX(), 80);
	Durin::FTransBufferTestAccess::SetHistoryBusy(*Transactions, true);
	Frame(Final, false); Frame(Moved, false);
	EXPECT_TRUE(FMaterialGraphCanvasTestAccess::MoveActive(Canvas));
	EXPECT_EQ(PreviewX(), 80);
	EXPECT_EQ(Function->GetFunctionPresentation(), Before);
	Durin::FTransBufferTestAccess::SetHistoryBusy(*Transactions, false);
	Frame(Moved, false);
	EXPECT_FALSE(FMaterialGraphCanvasTestAccess::MoveActive(Canvas));
	EXPECT_EQ(PreviewX(), 80);
	EXPECT_NE(Function->GetFunctionPresentation(), Before);
	EXPECT_EQ(Function->GetFunctionRevision(), Revision);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FALSE(Transactions->CanUndo());
	EXPECT_EQ(Function->GetFunctionPresentation(), Before);
	EXPECT_EQ(Function->GetFunctionRevision(), Revision);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_NE(Function->GetFunctionPresentation(), Before);
	EXPECT_EQ(Function->GetFunctionRevision(), Revision);
	IO.AddKeyEvent(ImGuiMod_Shift, false);
	const ImVec2 Empty{900, 750};
	IO.AddKeyEvent(ImGuiKey_3, true);
	Frame(Empty, false); Frame(Empty, true);
	ASSERT_NE(Canvas.GetSingleSelectedNode(), nullptr);
	const auto CreatedId = FMaterialGraphCanvasTestAccess::ProgramSelection(Canvas).front();
	const auto CreatedView = Testing::CaptureGraphView(*AuthoringGraph);
	const auto* Created = FindViewNode(CreatedView, CreatedId);
	ASSERT_NE(Created, nullptr);
	EXPECT_EQ(Created->Node.ResultType, EMaterialProgramValueType::Float3);
	EXPECT_EQ(Created->Presentation.X, static_cast<int32>(std::round(Empty.x - Origin.x)));
	EXPECT_EQ(Created->Presentation.Y, static_cast<int32>(std::round(Empty.y - Origin.y)));
	IO.AddKeyEvent(ImGuiKey_3, false); Frame(Empty, false);
	IO.AddKeyEvent(IO.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl, true); IO.AddKeyEvent(ImGuiKey_C, true);
	Frame(Empty, false); IO.AddKeyEvent(ImGuiKey_C, false); Frame(Empty, false);
	const ImVec2 PastePoint{650, 700};
	Frame(PastePoint, false); Frame(PastePoint, false);
	for (int Index = 0; Index < 2; ++Index)
	{
		IO.AddKeyEvent(ImGuiKey_V, true); Frame(PastePoint, false);
		const auto Id = FMaterialGraphCanvasTestAccess::ProgramSelection(Canvas).front();
		EXPECT_NE(Id, CreatedId);
		const auto PastedView = Testing::CaptureGraphView(*AuthoringGraph);
		const auto* Pasted = FindViewNode(PastedView, Id);
		ASSERT_NE(Pasted, nullptr);
		EXPECT_EQ(Pasted->Presentation.X, static_cast<int32>(std::round(PastePoint.x - Origin.x)) + 24 * Index);
		EXPECT_EQ(Pasted->Presentation.Y, static_cast<int32>(std::round(PastePoint.y - Origin.y)) + 24 * Index);
		IO.AddKeyEvent(ImGuiKey_V, false); Frame(PastePoint, false);
	}
	EXPECT_EQ(Errors, 0);
	ASSERT_TRUE(Transactions->Undo()); ASSERT_TRUE(Transactions->Redo());
	Canvas.SetViewport(0.3f, {40, 40}); Frame(Empty, false);
	EXPECT_GT(ImGui::GetDrawData()->TotalVtxCount, 0);
	ImGui::DestroyContext(Context);
	Transactions->Reset(); MarkAsGarbage(Function); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphInteractionTests, CanvasConnectsASecondFunctionOutputAndRefreshesItsInterface)
{
	InitializeDObjectSystem();
	auto* Function = NewObject<DMaterialFunction>(GetTransientPackage(), "CanvasMultiOutputFunction");
	auto* Material = NewObject<DMaterial>();
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);

	TStrongObjectPtr<DMaterialGraph> FunctionAuthoringGraph(DMaterialGraph::Create(*Function));
	TStrongObjectPtr<DMaterialGraph> DocumentCommandGraph(DMaterialGraph::Create(*Material));
	FMaterialFunctionPort Input{.Id = FGuid::NewGuid(), .Name = "Amount",
		.Default = {.Kind = EMaterialFunctionDefaultKind::Numeric, .Numeric = {.X = 0.4f}}};
	const auto AddedInput = Testing::CreatedNodeId(FunctionAuthoringGraph->AddPort(false, Input, {}, 0, 0, false));
	ASSERT_TRUE(AddedInput);
	FMaterialFunctionPort Output{.Id = FGuid::NewGuid(), .Name = "Amount Output", .DisplayOrder = 1};
	ASSERT_TRUE(FunctionAuthoringGraph->AddPort(true, Output, {AddedInput.value()}, 0, 0, false));
	const auto Call = Testing::CreatedNodeId(DocumentCommandGraph->InsertFunctionCall(*Function, 0, 0, false));
	ASSERT_TRUE(Call);
	const auto Constant = Testing::CreateGraphConstant(*DocumentCommandGraph, 0.f, 0, 300);
	ASSERT_TRUE(Constant);
	auto SurfaceExpression = Testing::MakeGraphExpression<DMaterialExpressionSetMaterialAttributes>();
	SurfaceExpression->Surface = {FindMaterialExpression(Material->GetExpressionCollection().Expressions, Call.value()), 0, Function->GetFunctionSignature().Outputs[0].Id};
	SurfaceExpression->Attributes = {{EMaterialProperty::MP_Metallic, {FindMaterialExpression(Material->GetExpressionCollection().Expressions, Constant.value())}}};
	const auto Surface = Testing::CreatedNodeId(DocumentCommandGraph->CreateExpression(*SurfaceExpression.Get(), 0, 450, false));
	ASSERT_TRUE(Surface);
	const uint32 MetallicInput = static_cast<uint32>(EMaterialProperty::MP_Metallic) + 1;
	const FMaterialProgramLink AmountSource{Call.value(), 0, Output.Id};
	EXPECT_FALSE(Testing::WriteConnection(Material, Testing::ExpressionInput(Surface.value(), MetallicInput), AmountSource, false, false));
	ASSERT_TRUE(Testing::WriteConnection(Material, Testing::ExpressionInput(Surface.value(), MetallicInput), AmountSource, true, false).DidChange());
	const auto SurfaceInspection = Testing::CaptureGraphView(*DocumentCommandGraph);
	const auto* SurfaceView = FindViewNode(SurfaceInspection, Surface.value());
	ASSERT_NE(SurfaceView, nullptr);
	ASSERT_EQ(SurfaceView->Inputs.size(), 2u);
	EXPECT_EQ(SurfaceView->Inputs[0].AcceptedTypes, std::vector{EMaterialProgramValueType::MaterialAttributes});
	EXPECT_EQ(SurfaceView->Inputs[1].Link, AmountSource);
	const auto Destination = Testing::CreateGraphCatalogNode(*DocumentCommandGraph, DMaterialExpressionSaturate::StaticClass(), {Constant.value()}, 350);
	ASSERT_TRUE(Destination);
	auto Presentation = Material->GetMaterialGraphPresentation();
	Material->SetRootPosition(700, 0);
	ASSERT_TRUE(Material->SetMaterialGraphPresentation(Presentation) != Durin::EMaterialGraphPresentationResult::Rejected);
	ImGuiContext* Context = ImGui::CreateContext();
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {1200, 720}; IO.DeltaTime = 1.0f / 60.0f; IO.IniFilename = nullptr;
	IO.Fonts->AddFontDefault(); IO.Fonts->Build();
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	int Errors = 0;
	auto* Graph = DMaterialGraph::Create(*Material);
	FMaterialGraphCanvas Canvas{*Graph, {.ReportError = [&](std::string) { ++Errors; }}};
	Canvas.SetViewport(1.0f, {40, 40});
	ImVec2 Origin;

	const auto Frame = [&](ImVec2 Mouse, bool Down) {
		IO.AddMousePosEvent(Mouse.x, Mouse.y); IO.AddMouseButtonEvent(ImGuiMouseButton_Left, Down);
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize({1200, 720});
		ImGui::Begin("Function Links", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
		Canvas.Draw(*Transactions.Get(), 660);
		const auto* Window = ImGui::GetCurrentWindow()->DC.ChildWindows.back();
		Origin = {Window->Pos.x + Window->WindowPadding.x + 40,
			Window->Pos.y + Window->WindowPadding.y + ImGui::GetFrameHeightWithSpacing() + 40};
		ImGui::End(); ImGui::Render();
	};
	Frame({1100, 600}, false); Frame({1100, 600}, false);
	const auto& Metrics = FMaterialGraphGeometry::GetMetrics();
	const float PinY = Metrics.HeaderHeight + Metrics.SecondaryHeight + Metrics.BodyPadding;
	const ImVec2 SecondOutput{Origin.x + Metrics.NodeWidth, Origin.y + PinY + Metrics.PinRowHeight};
	const ImVec2 Target{Origin.x + 350, Origin.y + GraphNodePinOffset(*FindViewNode(Testing::CaptureGraphView(*DocumentCommandGraph), Destination.value()[0]))};
	IO.AddKeyEvent(ImGuiMod_Shift, true);
	Frame(SecondOutput, false); Frame(SecondOutput, true);
	EXPECT_TRUE(FMaterialGraphCanvasTestAccess::Linking(Canvas));
	Frame(Target, true); Frame(Target, false);
	EXPECT_EQ(Errors, 0);
	const auto Link = DocumentCommandGraph->FindNode(Destination.value()[0])->GetView().Inputs[0].Link;
	EXPECT_EQ(Link.SourceNodeId, Call.value());
	EXPECT_EQ(Link.SourceOutputId, Output.Id);
	auto* OutputNode = Testing::FindFunctionTerminal<DMaterialExpressionFunctionOutput>(*FunctionAuthoringGraph, Output.Id);
	ASSERT_TRUE(OutputNode);
	ASSERT_TRUE(OutputNode->OnRenameNode("Renamed Amount", false));
	const auto& View = FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Material);
	const auto* CallView = FindViewNode(View, Call.value());
	ASSERT_NE(CallView, nullptr);
	ASSERT_EQ(CallView->Outputs.size(), 2u);
	EXPECT_EQ(CallView->Outputs[1].Name, "Renamed Amount");
	const auto Pin = std::ranges::find(CallView->Inputs, Input.Id, &FMaterialGraphPinView::PortId);
	ASSERT_NE(Pin, CallView->Inputs.end());
	EXPECT_FLOAT_EQ(Pin->Default.Numeric.X, 0.4f);
	FMaterialGraphCanvasTestAccess::Select(Canvas, {Destination->front()});
	ImGui::NewFrame();
	ImGui::SetNextWindowPos({0, 0});
	ImGui::SetNextWindowSize({600, 500});
	ImGui::Begin("Connected input details");
	ImGui::LogToBuffer();
	Canvas.DrawSelectionDetails();
	const std::string DetailsText = Context->LogBuffer.c_str();
	ImGui::LogFinish();
	ImGui::End();
	ImGui::Render();
	EXPECT_NE(DetailsText.find("CanvasMultiOutputFunction.Renamed Amount"), std::string::npos);
	const auto HistoryLength = Transactions->GetQueueLength();
	Graph->GetSchema().BreakPinLinks(Testing::ResolvePin(*Graph, AmountSource));
	EXPECT_EQ(Transactions->GetQueueLength(), HistoryLength + 1);
	const auto AssertLinks = [&](FMaterialProgramLink Expected) {
		const auto& Pins = FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Material);
		EXPECT_EQ(FindViewNode(Pins, Destination.value()[0])->Inputs[0].Link, Expected);
		EXPECT_EQ(FindViewNode(Pins, Surface.value())->Inputs[1].Link, Expected);
	};
	AssertLinks({});
	ASSERT_TRUE(Transactions->Undo());
	AssertLinks(AmountSource);
	ASSERT_TRUE(Transactions->Redo());
	AssertLinks({});
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(FunctionAuthoringGraph->RemovePort(true, Output.Id, false));
	AssertLinks({});
	EXPECT_EQ(Graph->FindOutputPin(AmountSource), nullptr);
	ImGui::DestroyContext(Context);
	MarkAsGarbage(Material); MarkAsGarbage(Function); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphInteractionTests, ParameterCanvasDragMovesNodeWithoutEditingItsValue)
{
	InitializeDObjectSystem();
	for (const auto Type : {EMaterialProgramValueType::Float, EMaterialProgramValueType::Float4})
	{
		auto* Material = NewObject<DMaterial>();
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);

		TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
		const auto Created = Testing::CreateGraphCatalogNode(*AuthoringGraph, Testing::GetNumericParameterExpressionClass(Type));
		ASSERT_TRUE(Created);
		const auto Other = Testing::CreateGraphCatalogNode(*AuthoringGraph, Testing::GetNumericParameterExpressionClass(EMaterialProgramValueType::Float), {}, 350);
		ASSERT_TRUE(Other);
		const auto Id = Created->front();
		const auto ParameterId = AuthoringGraph->FindNode(Id)->GetView().Node.GetParameterId();
		FResolvedMaterialParameter Initial;
		ASSERT_TRUE(Material->ResolveParameterValueByInfo(Material->FindParameterDefinition(ParameterId)->GetParameterInfo(), Initial));
		const auto Presentation = Material->GetMaterialGraphPresentation();
		ImGuiContext* Context = ImGui::CreateContext();
		auto& IO = ImGui::GetIO();
		IO.DisplaySize = {1200, 720}; IO.DeltaTime = 1.0f / 60.0f; IO.IniFilename = nullptr;
		IO.Fonts->AddFontDefault(); IO.Fonts->Build();
		Durin::Tests::FTestEditorTransactorOwner Transactions;
		int Errors = 0;
		FMaterialGraphCanvas Canvas{*DMaterialGraph::Create(*Material), {.ReportError = [&](std::string) { ++Errors; }}};
		Canvas.SetViewport(1.0f, {40, 40});
		ImVec2 Origin;

		const auto Frame = [&](ImVec2 Mouse, bool Down) {
			IO.AddMousePosEvent(Mouse.x, Mouse.y); IO.AddMouseButtonEvent(ImGuiMouseButton_Left, Down);
			ImGui::NewFrame();
			ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize({1200, 720});
			ImGui::Begin("Parameter Drag", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
			Canvas.Draw(*Transactions.Get(), 660);
			const auto* Window = ImGui::GetCurrentWindow()->DC.ChildWindows.back();
			Origin = {Window->Pos.x + Window->WindowPadding.x + 40,
				Window->Pos.y + Window->WindowPadding.y + ImGui::GetFrameHeightWithSpacing() + 40};
			ImGui::End(); ImGui::Render();
		};
		Frame({1100, 600}, false); Frame({1100, 600}, false);
		EXPECT_TRUE(FMaterialGraphCanvasTestAccess::ProgramSelection(Canvas).empty());
		const auto& Metrics = FMaterialGraphGeometry::GetMetrics();
		const ImVec2 Start{Origin.x + 25, Origin.y + Metrics.HeaderHeight + 8};
		Frame(Start, false); Frame(Start, true);
		Frame({Start.x + 20, Start.y}, true);
		Frame({Start.x + 40, Start.y}, true);
		FResolvedMaterialParameter During;
		ASSERT_TRUE(Material->ResolveParameterValueByInfo(Material->FindParameterDefinition(ParameterId)->GetParameterInfo(), During));
		EXPECT_EQ(During.Value, Initial.Value);
		EXPECT_FALSE(Transactions->Undo());
		Frame({Start.x + 60, Start.y}, true);
		FResolvedMaterialParameter Final;
		ASSERT_TRUE(Material->ResolveParameterValueByInfo(Material->FindParameterDefinition(ParameterId)->GetParameterInfo(), Final));
		EXPECT_EQ(Final.Value, Initial.Value);
		Frame({Start.x + 60, Start.y}, false);
		EXPECT_EQ(Errors, 0);
		EXPECT_NE(Material->GetMaterialGraphPresentation(), Presentation);
		EXPECT_TRUE(Transactions->Undo());
		EXPECT_EQ(Material->GetMaterialGraphPresentation(), Presentation);
		FResolvedMaterialParameter Restored;
		ASSERT_TRUE(Material->ResolveParameterValueByInfo(Material->FindParameterDefinition(ParameterId)->GetParameterInfo(), Restored));
		EXPECT_EQ(Restored.Value, Initial.Value);
		EXPECT_FALSE(Transactions->Undo());
		EXPECT_TRUE(Transactions->Redo());
		ASSERT_TRUE(Material->ResolveParameterValueByInfo(Material->FindParameterDefinition(ParameterId)->GetParameterInfo(), Restored));
		EXPECT_EQ(Restored.Value, Final.Value);
		ImGui::DestroyContext(Context);
		MarkAsGarbage(Material); CollectGarbage(Durin::EObjectFlags::Standalone);
	}
}

TEST(FMaterialGraphInteractionTests, CanvasLinkReleaseEndsGestureAcrossFrames)
{
	InitializeDObjectSystem();
	auto* Material = NewObject<DMaterial>();
	const FGuid Source = FGuid::NewGuid();
	const FGuid Destination = FGuid::NewGuid();
	const FGuid PreviousSource = FGuid::NewGuid();
	auto Previous = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>(PreviousSource);
	auto Current = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>(Source);
	auto Consumer = Testing::MakeGraphExpression<DMaterialExpressionSaturate>(Destination);
	Consumer->Input = {Previous.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 3>{Previous.Get(), Current.Get(), Consumer.Get()}, {}));
	auto Presentation = Material->GetMaterialGraphPresentation();
	Presentation.Nodes = {{Source, 0, 0}, {Destination, 350, 0}, {PreviousSource, 0, 300}};
	Material->SetRootPosition(700, 0);
	ASSERT_TRUE(Material->SetMaterialGraphPresentation(Presentation) != Durin::EMaterialGraphPresentationResult::Rejected);
	ImGuiContext* Context = ImGui::CreateContext();
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {1200, 720};
	IO.DeltaTime = 1.0f / 60.0f;
	IO.IniFilename = nullptr;
	IO.Fonts->AddFontDefault();
	IO.Fonts->Build();
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	int Errors = 0;
	TStrongObjectPtr<DMaterialGraph> CanvasGraph(DMaterialGraph::Create(*Material));
	FMaterialGraphCanvas Canvas{*CanvasGraph, {.ReportError = [&](std::string) { ++Errors; }}};
	Canvas.SetViewport(1.0f, {40, 40});
	ImVec2 Origin;

	const auto Frame = [&](ImVec2 Mouse, bool Down) {
		IO.AddMousePosEvent(Mouse.x, Mouse.y);
		IO.AddMouseButtonEvent(ImGuiMouseButton_Left, Down);
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({0, 0});
		ImGui::SetNextWindowSize({1200, 720});
		ImGui::Begin("Link Release", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
		Canvas.Draw(*Transactions.Get(), 660);
		const ImGuiWindow* GraphWindow = ImGui::GetCurrentWindow()->DC.ChildWindows.back();
		Origin = {GraphWindow->Pos.x + GraphWindow->WindowPadding.x + 40,
			GraphWindow->Pos.y + GraphWindow->WindowPadding.y
				+ ImGui::GetFrameHeightWithSpacing() + 40};
		ImGui::End();
		ImGui::Render();
	};
	Frame({1100, 600}, false);
	Frame({1100, 600}, false);
	const auto& Metrics = FMaterialGraphGeometry::GetMetrics();
	TStrongObjectPtr<DMaterialGraph> InspectionGraph(DMaterialGraph::Create(*Material));
	const auto View = Testing::CaptureGraphView(*InspectionGraph);
	const float PinY = GraphNodePinOffset(*FindViewNode(View, Destination));
	const auto* SourceView = FindViewNode(View, Source);
	const ImVec2 Output{Origin.x + GraphNodeWidth(*SourceView), Origin.y + GraphNodePinOffset(*SourceView)};
	const auto Drop = [&](ImVec2 Target, bool Replace) {
		IO.AddKeyEvent(ImGuiMod_Shift, Replace);
		Frame(Output, false);
		Frame(Output, true);
		ASSERT_TRUE(FMaterialGraphCanvasTestAccess::Linking(Canvas));
		if (Replace)
		{
			auto* SourceNode = CanvasGraph->FindNode(Source);
			const auto PinId = SourceNode->GetOutputPin(0)->GetId();
			SourceNode->ReconstructNode();
			ASSERT_EQ(SourceNode->GetOutputPin(0)->GetId(), PinId);
		}
		Frame(Target, true);
		EXPECT_TRUE(FMaterialGraphCanvasTestAccess::Linking(Canvas));
		Frame(Target, false);
		EXPECT_TRUE(FMaterialGraphCanvasTestAccess::Idle(Canvas));
		Frame({1100, 600}, false);
		EXPECT_TRUE(FMaterialGraphCanvasTestAccess::Idle(Canvas));
	};
	Drop({Origin.x + 350, Origin.y + PinY}, false);
	EXPECT_EQ(Consumer->Input.GetExpressionId(), PreviousSource);
	EXPECT_FALSE(Transactions->CanUndo());
	EXPECT_EQ(Errors, 0);
	Drop({Origin.x + 350, Origin.y + PinY}, true);
	EXPECT_EQ(Errors, 0);
	EXPECT_EQ(FindViewNode(Testing::CaptureGraphView(*InspectionGraph), Destination)
		->Inputs.front().Link.SourceNodeId, Source);
	const auto RootPinPosition = [&](EMaterialProperty Property) {
		const auto* Pin = InspectionGraph->FindRootPin(Property);
		const auto* Root = FindViewNode(View, InspectionGraph->GetRootNode()->GetView().Node.Id);
		return ImVec2{Origin.x + 700, Origin.y + GraphNodePinOffset(*Root) + Metrics.PinRowHeight * Pin->DisplayIndex};
	};
	ASSERT_TRUE(InspectionGraph->FindRootPin(EMaterialProperty::MP_Roughness));
	ASSERT_TRUE(InspectionGraph->FindRootPin(EMaterialProperty::MP_BaseColor));
	Drop(RootPinPosition(EMaterialProperty::MP_Roughness), false);
	EXPECT_EQ(Material->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Connection.GetExpressionId(), Source);
	Drop(RootPinPosition(EMaterialProperty::MP_BaseColor), false);
	EXPECT_EQ(Errors, 0);
	EXPECT_EQ(Material->GetNumericInputForProperty(EMaterialProperty::MP_BaseColor)->Connection.GetExpressionId(), Source);
	Drop({Origin.x + 380, Origin.y + 10}, false);
	Frame(Output, false);
	Frame(Output, true);
	Frame({500, 500}, true);
	Frame({500, 500}, false);
	EXPECT_TRUE(FMaterialGraphCanvasTestAccess::Menu(Canvas));
	Canvas.CancelPendingEdits();
	Transactions->Reset();
	ImGui::DestroyContext(Context);
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphInteractionTests, ConstantInputCommitsWhenFocusLeavesOrEscapeEndsTheDrag)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	const auto Constant = Testing::CreateGraphCatalogNode(*Graph, Testing::GetConstantExpressionClass(EMaterialProgramValueType::Float3), {}, 0, 0, false);
	ASSERT_TRUE(Constant);
	const auto Id = Constant->front();
	const auto GetValue = [&] { return FindExpression<DMaterialExpressionVector3Constant>(*Material, Id)->Value; };
	const auto Original = GetValue();
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	FMaterialGraphCanvas Canvas{*Graph, {.ReportError = [](std::string Error) { ADD_FAILURE() << Error; }}};
	FMaterialGraphCanvasTestAccess::Select(Canvas, {Id});
	auto* Context = ImGui::CreateContext();
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {800, 480}; IO.DeltaTime = 1.f / 60; IO.IniFilename = nullptr;
	IO.MouseDoubleClickTime = 0.0f;
	IO.ConfigInputTrickleEventQueue = false;
	IO.Fonts->AddFontDefault(); IO.Fonts->Build();
	const ImVec2 Outside{450, 140};
	ImVec2 Field{};
	const auto Frame = [&](bool bDown = false, bool bDrawField = true, bool bOverField = false) {
		const auto Mouse = bOverField ? Field : Outside;
		IO.AddMousePosEvent(Mouse.x, Mouse.y);
		IO.AddMouseButtonEvent(ImGuiMouseButton_Left, bDown);
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize({600, 300});
		ImGui::Begin("Constant Details", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
		if (bDrawField)
		{
			ImGui::PushID(Id.ToString().c_str());
			const auto TableId = ImGui::GetID("DetailsProperties");
			ImGui::PopID();
			Canvas.DrawSelectionDetails();
			const auto* Table = Context->Tables.GetByKey(TableId);
			if (Table) Field = {Table->Columns[1].WorkMinX + 15, Table->OuterRect.Min.y + 1 + ImGui::GetFrameHeight() * 0.5f};
			else ADD_FAILURE() << "Missing reflected Details table";
		}
		Canvas.EndEditFrame();
		ImGui::End(); ImGui::Render();
	};
	Frame();
	Frame();
	const auto TypeValue = [&](const char* Text) {
		IO.AddKeyEvent(ImGuiMod_Ctrl, true);
		Frame(true, true, true);
		Frame(false, true, true);
		IO.AddKeyEvent(ImGuiMod_Ctrl, false);
		EXPECT_TRUE(ImGui::TempInputIsActive(ImGui::GetActiveID()));
		IO.AddInputCharactersUTF8(Text);
		Frame(false, true, true);
	};
	const auto PressKey = [&](ImGuiKey Key) {
		IO.AddKeyEvent(Key, true); Frame();
		IO.AddKeyEvent(Key, false); Frame();
	};
	TypeValue("7");
	EXPECT_EQ(GetValue(), FVector3(7, Original.y, Original.z));
	EXPECT_TRUE(Transactions->IsActive());
	EXPECT_EQ(Transactions->GetQueueLength(), 1u);
	EXPECT_FALSE(Transactions->CanUndo());
	Frame(true);
	EXPECT_EQ(GetValue(), FVector3(7, Original.y, Original.z));
	EXPECT_EQ(Transactions->GetQueueLength(), 1u);
	Frame();
	TypeValue("8");
	PressKey(ImGuiKey_Escape);
	EXPECT_DOUBLE_EQ(GetValue().x, 8.0);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_DOUBLE_EQ(GetValue().x, 7.0);
	TypeValue("9");
	PressKey(ImGuiKey_Enter);
	EXPECT_DOUBLE_EQ(GetValue().x, 9.0);
	EXPECT_EQ(Transactions->GetQueueLength(), 2u);
	TypeValue("10");
	Frame(true, false);
	EXPECT_DOUBLE_EQ(GetValue().x, 10.0);
	EXPECT_EQ(Transactions->GetQueueLength(), 3u);
	EXPECT_TRUE(Transactions->Undo());
	EXPECT_DOUBLE_EQ(GetValue().x, 9.0);
	ImGui::DestroyContext(Context);
}

TEST(FMaterialGraphInteractionTests, ParameterTextCommitsOnFocusLossOrEnterAndCancelsOnEscape)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FMaterialParameterDefinition First{.Id = FGuid::NewGuid(), .Name = "FirstTextParameter",
		.Type = EMaterialParameterType::Scalar, .Value = FMaterialParameterValue::MakeScalar(1.0f)};
	auto Second = First;
	Second.Id = FGuid::NewGuid();
	Second.Name = "SecondTextParameter";
	const auto Created = MaterialEditing::CreateParameter(*Material, First, false);
	ASSERT_TRUE(Created);
	ASSERT_TRUE(MaterialEditing::CreateParameter(*Material, Second, false));
	const auto NodeId = Created->Id;
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	FMaterialGraphCanvas Canvas{*DMaterialGraph::Create(*Material), {.ReportError = [](std::string Error) { ADD_FAILURE() << Error; }}};
	const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> Context(ImGui::CreateContext(), ImGui::DestroyContext);
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {800, 480}; IO.DeltaTime = 1.f / 60; IO.IniFilename = nullptr;
	IO.Fonts->AddFontDefault(); IO.Fonts->Build();
	using EField = FMaterialGraphCanvas::EParameterTextField;
	EField Field = EField::Name;
	std::string Original = First.Name.ToString();
	const auto Frame = [&](bool bClick = false, bool bDrawField = true, bool bFocus = false) {
		IO.AddMousePosEvent(550.0f, 180.0f);
		IO.AddMouseButtonEvent(ImGuiMouseButton_Left, bClick);
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize({600, 300});
		ImGui::Begin("Parameter text", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
		if (bDrawField && MonaImGui::PropertyEdit::BeginTable("Metadata", DetailsStyle::MakeTableConfig()))
		{
			if (bFocus) ImGui::SetKeyboardFocusHere();
			ImGui::PushID(static_cast<int>(Field));
			Canvas.DrawParameterText("Parameter", Field, Field == EField::Binding ? NodeId : First.Id, Original);
			ImGui::PopID();
			MonaImGui::PropertyEdit::EndTable();
		}
		Canvas.EndEditFrame();
		ImGui::End(); ImGui::Render();
	};
	const auto TypeText = [&](EField NewField, std::string Value, const char* Text) {
		Field = NewField;
		Original = std::move(Value);
		Frame(); Frame(false, true, true); Frame();
		EXPECT_NE(ImGui::GetActiveID(), 0u);
		IO.AddInputCharactersUTF8(Text); Frame();
	};
	const auto PressKey = [&](ImGuiKey Key) {
		IO.AddKeyEvent(Key, true); Frame();
		IO.AddKeyEvent(Key, false); Frame();
	};
	TypeText(EField::Name, First.Name.ToString(), "RenamedTextParameter");
	EXPECT_EQ(Material->FindParameterDefinition(First.Id)->Name, First.Name);
	Frame(true); Frame();
	EXPECT_EQ(Material->FindParameterDefinition(First.Id)->Name, FName("RenamedTextParameter"));
	TypeText(EField::DisplayName, "RenamedTextParameter", "Display name");
	PressKey(ImGuiKey_Enter);
	EXPECT_EQ(Material->FindParameterDefinition(First.Id)->DisplayName, "Display name");
	TypeText(EField::DisplayName, "Display name", "Canceled display name");
	PressKey(ImGuiKey_Escape);
	EXPECT_EQ(Material->FindParameterDefinition(First.Id)->DisplayName, "Display name");
	TypeText(EField::Group, First.GroupName.ToString(), "New group");
	Frame(true); Frame();
	EXPECT_EQ(Material->FindParameterDefinition(First.Id)->GroupName, FName("New group"));
	TypeText(EField::Binding, "RenamedTextParameter", "SecondTextParameter");
	Frame(true, false);
	EXPECT_EQ(FindExpression<DMaterialExpressionParameter>(*Material, NodeId)->Metadata.Id, Second.Id);
	EXPECT_EQ(Transactions->GetQueueLength(), 4u);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(FindExpression<DMaterialExpressionParameter>(*Material, NodeId)->Metadata.Id, First.Id);
}

TEST(FMaterialGraphInteractionTests, NumericNodeDisplayTracksValuesAndUndo)
{
	InitializeDObjectSystem();
	auto* Material = NewObject<DMaterial>();
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);

	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const auto Constant = Testing::CreateGraphCatalogNode(*AuthoringGraph, Testing::GetConstantExpressionClass(EMaterialProgramValueType::Float), {}, 0, 0, true);
	ASSERT_TRUE(Constant);
	const auto Id = Constant->front();
	ASSERT_TRUE(AuthoringGraph->FindNode(Id)->SetConstantValue( FMaterialParameterValue::MakeScalar(0.5f), true));
	FMaterialGraphCanvas Canvas{*AuthoringGraph};
	auto Display = MakeGraphNodeDisplay(*FindViewNode(FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Material), Id), Material);
	EXPECT_EQ(Display.Title, "0.5");
	EXPECT_EQ(Display.Subtitle, "Constant (Float)");
	ASSERT_TRUE(AuthoringGraph->FindNode(Id)->SetConstantValue( FMaterialParameterValue::MakeVector({1, 0.5f, -2}), true));
	Display = MakeGraphNodeDisplay(*FindViewNode(FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Material), Id), Material);
	EXPECT_EQ(Display.Title, "(1, 0.5, -2)");
	EXPECT_EQ(Display.Subtitle, "Constant (Float3)");
	ASSERT_TRUE(Display.Value);
	EXPECT_FLOAT_EQ(Display.Value->Z, -2); // Display swatches must not alter numeric values.
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(MakeGraphNodeDisplay(*FindViewNode(FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Material), Id), Material).Title, "0.5");
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(MakeGraphNodeDisplay(*FindViewNode(FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Material), Id), Material).Title, "(1, 0.5, -2)");
	const auto Parameter = Testing::CreateGraphCatalogNode(*AuthoringGraph, Testing::GetNumericParameterExpressionClass(EMaterialProgramValueType::Float4), {}, 300, 0, true);
	ASSERT_TRUE(Parameter);
	const auto View = Testing::CaptureGraphView(*AuthoringGraph);
	const auto* Node = FindViewNode(View, Parameter->front());
	ASSERT_NE(Node, nullptr);
	ASSERT_TRUE(Testing::WritePreviewParameter(*Material, Node->Node.GetParameterId(), FVector4(.25, .5, 2, 1)));
	Display = MakeGraphNodeDisplay(*Node, Material); // Resolve current values even with a cached view.
	EXPECT_EQ(Display.Title, Node->PrimaryLabel);
	EXPECT_EQ(Display.Subtitle, "(0.25, 0.5, 2, 1)");
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_NE(MakeGraphNodeDisplay(*Node, Material).Subtitle, Display.Subtitle);
	EXPECT_EQ(FormatGraphNumericValue(EMaterialProgramValueType::Float2, {-0.0f, 0.123456f}), "(0, 0.1235)");
	EXPECT_EQ(FormatGraphNumericValue(EMaterialProgramValueType::Float, {0.000001f}), "1e-06");
	Transactions->Reset();
	MarkAsGarbage(Material); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphInteractionTests, CanvasCreationShortcutsRespectGesturesAndUndo)
{
	InitializeDObjectSystem();
	auto* Material = NewObject<DMaterial>();
	ImGuiContext* Context = ImGui::CreateContext();
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {1200, 720};
	IO.DeltaTime = 1.0f / 60.0f;
	IO.IniFilename = nullptr;
	IO.Fonts->AddFontDefault();
	IO.Fonts->Build();
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	int Errors = 0;
	FMaterialGraphCanvas Canvas{*DMaterialGraph::Create(*Material), {.ReportError = [&](std::string) { ++Errors; }}};
	Canvas.SetViewport(0.75f, {40, 40});
	ImVec2 Origin;

	const auto Frame = [&](ImVec2 Mouse, bool Down, bool TextInput = false) {
		IO.AddMousePosEvent(Mouse.x, Mouse.y);
		IO.AddMouseButtonEvent(ImGuiMouseButton_Left, Down);
		ImGui::NewFrame();
		IO.WantTextInput = TextInput;
		ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize({1200, 720});
		ImGui::Begin("Creation Shortcuts", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
		Canvas.Draw(*Transactions.Get(), 660);
		const auto* Window = ImGui::GetCurrentWindow()->DC.ChildWindows.back();
		Origin = {Window->Pos.x + Window->WindowPadding.x + 40,
			Window->Pos.y + Window->WindowPadding.y + ImGui::GetFrameHeightWithSpacing() + 40};
		ImGui::End(); ImGui::Render();
	};
	const ImVec2 Point{600, 500};
	Frame(Point, false); Frame(Point, false);
	struct FCase { ImGuiKey Key; DClass* ExpressionClass; EMaterialProgramValueType Type; };
	const FCase Cases[] = {
		{ImGuiKey_1, Testing::GetConstantExpressionClass(EMaterialProgramValueType::Float), EMaterialProgramValueType::Float},
		{ImGuiKey_2, Testing::GetConstantExpressionClass(EMaterialProgramValueType::Float2), EMaterialProgramValueType::Float2},
		{ImGuiKey_3, Testing::GetConstantExpressionClass(EMaterialProgramValueType::Float3), EMaterialProgramValueType::Float3},
		{ImGuiKey_4, Testing::GetConstantExpressionClass(EMaterialProgramValueType::Float4), EMaterialProgramValueType::Float4},
		{ImGuiKey_A, DMaterialExpressionAdd::StaticClass(), EMaterialProgramValueType::Float},
		{ImGuiKey_M, DMaterialExpressionMultiply::StaticClass(), EMaterialProgramValueType::Float},
		{ImGuiKey_L, DMaterialExpressionLerp::StaticClass(), EMaterialProgramValueType::Float},
		{ImGuiKey_U, DMaterialExpressionTextureCoordinates::StaticClass(), EMaterialProgramValueType::Float2},
		{ImGuiKey_S, Testing::GetNumericParameterExpressionClass(EMaterialProgramValueType::Float), EMaterialProgramValueType::Float},
		{ImGuiKey_V, DMaterialExpressionVector4Parameter::StaticClass(), EMaterialProgramValueType::Float3},
		{ImGuiKey_T, DMaterialExpressionTextureSampleParameter2D::StaticClass(), EMaterialProgramValueType::Float4},
	};
	for (const auto& Case : Cases)
	{
		SCOPED_TRACE(static_cast<int>(Case.Key));
		IO.AddKeyEvent(Case.Key, true);
		Frame(Point, false); Frame(Point, true);
		TStrongObjectPtr<DMaterialGraph> InspectionGraph(DMaterialGraph::Create(*Material));
		const auto View = Testing::CaptureGraphView(*InspectionGraph);
		ASSERT_EQ(View.Nodes.size(), 2u);
		const auto& CreatedNode = *std::ranges::find_if(View.Nodes, [](const auto& N) { return !N.Node.bMaterialOutput; });
		EXPECT_EQ(CreatedNode.Node.ExpressionClass, Case.ExpressionClass);
		EXPECT_EQ(CreatedNode.Node.ResultType, Case.Type);
		EXPECT_EQ(CreatedNode.Presentation.X, static_cast<int32>(std::round((Point.x - Origin.x) / 0.75f)));
		EXPECT_EQ(CreatedNode.Presentation.Y, static_cast<int32>(std::round((Point.y - Origin.y) / 0.75f)));
		EXPECT_TRUE(Canvas.IsNodeSelected(CreatedNode.Node.Id));
		EXPECT_TRUE(FMaterialGraphCanvasTestAccess::Idle(Canvas));
		Frame(Point, true); // Holding the mouse must not repeat creation.
		EXPECT_EQ(Material->GetExpressionCollection().Expressions.size(), 1u);
		IO.AddKeyEvent(Case.Key, false);
		Frame(Point, false);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(Material->GetExpressionCollection().Expressions.size(), 0u);
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_EQ(Material->GetExpressionCollection().Expressions.size(), 1u);
		ASSERT_TRUE(Transactions->Undo());
		Frame(Point, false);
	}
	IO.AddKeyEvent(ImGuiKey_M, true);
	for (const auto Modifier : {ImGuiMod_Ctrl, ImGuiMod_Shift, ImGuiMod_Alt, ImGuiMod_Super})
	{
		IO.AddKeyEvent(Modifier, true);
		Frame(Point, false); Frame(Point, true); Frame(Point, false);
		EXPECT_EQ(Material->GetExpressionCollection().Expressions.size(), 0u);
		IO.AddKeyEvent(Modifier, false);
		Frame(Point, false);
	}
	Frame(Point, true, true); Frame(Point, false, true);
	EXPECT_EQ(Material->GetExpressionCollection().Expressions.size(), 0u);
	EXPECT_EQ(Errors, 0);
	Canvas.CancelPendingEdits();
	Transactions->Reset();
	ImGui::DestroyContext(Context);
	MarkAsGarbage(Material); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphInteractionTests, CanvasMenusDoNotInterruptMoveAndKeepSearchRanking)
{
	InitializeDObjectSystem();
	auto* Material = NewObject<DMaterial>();
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	ASSERT_TRUE(Testing::CreateGraphConstant(*AuthoringGraph, 0.5f, 0, 200));
	const auto Before = Material->GetMaterialGraphPresentation();
	ImGuiContext* Context = ImGui::CreateContext();
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {1200, 900}; IO.DeltaTime = 1.0f / 60.0f; IO.IniFilename = nullptr;
	IO.Fonts->AddFontDefault(); IO.Fonts->Build();
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	int Errors = 0;
	FMaterialGraphCanvas Canvas{*DMaterialGraph::Create(*Material), {.ReportError = [&](std::string) { ++Errors; }}};
	ImVec2 Origin;

	const auto Frame = [&](ImVec2 Mouse, bool Down) {
		IO.AddMousePosEvent(Mouse.x, Mouse.y); IO.AddMouseButtonEvent(ImGuiMouseButton_Left, Down);
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize({1200, 900});
		ImGui::Begin("Move Menu", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
		Canvas.Draw(*Transactions.Get(), 820);
		const auto* Child = ImGui::GetCurrentWindow()->DC.ChildWindows.back();
		Origin = {Child->Pos.x + Child->WindowPadding.x + 40,
			Child->Pos.y + Child->WindowPadding.y + ImGui::GetFrameHeightWithSpacing() + 40};
		ImGui::End(); ImGui::Render();
	};
	Frame({1100, 850}, false); Frame({1100, 850}, false);
	const ImVec2 Header{Origin.x + 20, Origin.y + 212};
	Frame(Header, false); Frame(Header, true);
	const ImVec2 Moved{Header.x + 60, Header.y + 40};
	Frame(Moved, true);
	ASSERT_TRUE(FMaterialGraphCanvasTestAccess::MoveActive(Canvas));
	IO.AddKeyEvent(ImGuiKey_Space, true); Frame(Moved, true);
	EXPECT_FALSE(FMaterialGraphCanvasTestAccess::Menu(Canvas));
	IO.AddKeyEvent(ImGuiKey_Space, false);
	IO.AddMouseButtonEvent(ImGuiMouseButton_Right, true); Frame(Moved, true);
	EXPECT_FALSE(FMaterialGraphCanvasTestAccess::Menu(Canvas));
	IO.AddMouseButtonEvent(ImGuiMouseButton_Right, false); Frame(Moved, false);
	EXPECT_FALSE(FMaterialGraphCanvasTestAccess::MoveActive(Canvas));
	EXPECT_NE(Material->GetMaterialGraphPresentation(), Before);
	ASSERT_TRUE(Transactions->Undo()); EXPECT_EQ(Material->GetMaterialGraphPresentation(), Before);
	ASSERT_TRUE(Transactions->Redo());
	// A second gesture remains available after the menu attempts.
	Frame(Moved, false); Frame(Moved, true);
	EXPECT_TRUE(FMaterialGraphCanvasTestAccess::MoveActive(Canvas));
	Canvas.CancelPendingEdits(); Frame(Moved, false);
	FMaterialGraphCanvasTestAccess::SearchMenu(Canvas, ""); Frame({900, 600}, false);
	FMaterialGraphCanvasTestAccess::Remember(Canvas, DMaterialExpressionAdd::StaticClass());
	FMaterialGraphCanvasTestAccess::Remember(Canvas, DMaterialExpressionMultiply::StaticClass());
	FMaterialGraphCanvasTestAccess::Remember(Canvas, DMaterialExpressionAdd::StaticClass());
	Frame({900, 600}, false);
	FMaterialGraphCanvasTestAccess::CheckRecentRows(Canvas);
	FMaterialGraphCanvasTestAccess::SearchMenu(Canvas, "texture"); Frame({900, 600}, false);
	EXPECT_TRUE(FMaterialGraphCanvasTestAccess::SearchOrder(Canvas));
	EXPECT_EQ(Errors, 0);
	Canvas.CancelPendingEdits(); ImGui::DestroyContext(Context);
	Transactions->Reset(); MarkAsGarbage(Material); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphInteractionTests, FunctionCanvasCacheTracksPositionsAndDependencies)
{
	InitializeDObjectSystem();
	auto* Function = NewObject<DMaterialFunction>();
	auto* Dependency = NewObject<DMaterialFunction>();
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Function));
	TStrongObjectPtr<DMaterialGraph> DependencyDocumentAuthoringGraph(DMaterialGraph::Create(*Dependency));
	const auto Call = Testing::CreatedNodeId(AuthoringGraph->InsertFunctionCall(*Dependency, 100, 200, false));
	ASSERT_TRUE(Call);
	FMaterialGraphCanvas Canvas{*DMaterialGraph::Create(*Function)};
	FMaterialGraphCanvasTestAccess::Select(Canvas, {Call.value()});
	const auto* Details = FMaterialGraphCanvasTestAccess::Details(Canvas);
	ASSERT_NE(Details, nullptr);
	EXPECT_EQ(Details->Outputs.size(), Dependency->GetFunctionSignature().Outputs.size());
	FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Function);
	FMaterialGraphCanvasTestAccess::PrepareVisuals(Canvas);
	EXPECT_FALSE(FMaterialGraphCanvasTestAccess::TopologyStale(Canvas));
	auto Positions = Function->GetFunctionPresentation();
	Positions.Nodes.front().X += 70;
	ASSERT_TRUE(Function->SetFunctionPresentation(Positions));
	const auto& Moved = FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Function);
	EXPECT_EQ(FindViewNode(Moved, Positions.Nodes.front().NodeId)->Presentation.X, Positions.Nodes.front().X);
	FMaterialGraphCanvasTestAccess::PrepareVisuals(Canvas);
	const auto Value = Testing::CreateGraphConstant(*DependencyDocumentAuthoringGraph, 0.5f);
	ASSERT_TRUE(Value);
	ASSERT_TRUE(DependencyDocumentAuthoringGraph->AddPort(true, {.Name = "Extra"}, {Value.value()}, 0, 0, false));
	EXPECT_EQ(Details->Outputs.size(), Dependency->GetFunctionSignature().Outputs.size());
	EXPECT_TRUE(FMaterialGraphCanvasTestAccess::TopologyStale(Canvas));
	const auto& Updated = FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Function);
	EXPECT_EQ(FindViewNode(Updated, Call.value())->Outputs.size(), Details->Outputs.size());
	auto* Leaf = NewObject<DMaterialFunction>();
	ASSERT_TRUE(DependencyDocumentAuthoringGraph->InsertFunctionCall(*Leaf, 0, 0, false));
	FMaterialGraphCanvasTestAccess::Prepare(Canvas, *Function);
	FMaterialGraphCanvasTestAccess::PrepareVisuals(Canvas);
	ASSERT_TRUE(Testing::CreateGraphConstant(*DMaterialGraph::Create(*Leaf), .8f));
	// A transitive implementation edit does not change this document's visible pins.
	EXPECT_FALSE(FMaterialGraphCanvasTestAccess::TopologyStale(Canvas));
	MarkAsGarbage(Leaf);
	MarkAsGarbage(Function); MarkAsGarbage(Dependency); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphInteractionTests, CanvasProducesValidDrawDataAcrossZoomAndGraphSizes)
{
	InitializeDObjectSystem();
	DMaterial* Material = NewObject<DMaterial>();
	ASSERT_NE(Material, nullptr);
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ImGuiContext* Context = ImGui::CreateContext();
	ASSERT_NE(Context, nullptr);
	ImGuiIO& IO = ImGui::GetIO();
	IO.DisplaySize = {1200.0f, 720.0f};
	IO.DeltaTime = 1.0f / 60.0f;
	IO.IniFilename = nullptr;
	IO.Fonts->AddFontDefault();
	IO.Fonts->Build();
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	FMaterialGraphCanvas Canvas{*DMaterialGraph::Create(*Material), {.ReportError = [](std::string Message) { FAIL() << Message; }}};

	const auto DrawAtZoom = [&](float Zoom) {
		Canvas.SetViewport(Zoom, {40.0f, 40.0f});
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({0.0f, 0.0f});
		ImGui::SetNextWindowSize({1200.0f, 720.0f});
		ImGui::Begin("Material Graph Render Test", nullptr,
			ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
		Canvas.Draw(*Transactions.Get(), 660.0f);
		ImGui::End();
		ImGui::Render();
		const ImDrawData* DrawData = ImGui::GetDrawData();
		ASSERT_NE(DrawData, nullptr);
		EXPECT_TRUE(DrawData->Valid);
		EXPECT_GT(DrawData->TotalVtxCount, 0);
		EXPECT_GT(DrawData->TotalIdxCount, 0);
	};
	DrawAtZoom(1.0f);
	DrawAtZoom(0.30f);

	ASSERT_TRUE(MaterialEditing::AddTextureToSurfaceOutput(*Material,
		{.Output = EMaterialProperty::MP_BaseColor, .X = 0, .Y = 0}, false));
	ASSERT_TRUE(MaterialEditing::AddTextureToSurfaceOutput(*Material,
		{.Output = EMaterialProperty::MP_Normal, .X = 320, .Y = 360}, false));
	Material->SetRootPosition(760, 100);
	DrawAtZoom(0.85f);

	Testing::FTestMaterialExpressionGraph Graph;
	std::array<FGuid, 8> DenseSources;
	for (uint32 Index = 0; Index < DenseSources.size(); ++Index)
		DenseSources[Index] = FGuid(300 + Index, 0, 0, 1);
	for (uint32 Index = 0; Index < DenseSources.size(); ++Index)
	{
		Graph.Expressions.emplace_back(Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>(DenseSources[Index]).Get());
	}
	for (uint32 Index = 0; Index < DenseSources.size(); ++Index)
	{
		auto Consumer = Testing::MakeGraphExpression<DMaterialExpressionSaturate>(FGuid(400 + Index, 0, 0, 1));
		Consumer->Input = {Graph.Expressions[DenseSources.size() - Index - 1].Get()};
		Graph.Expressions.emplace_back(Consumer.Get());
	}
	auto Texture = Testing::MakeGraphExpression<DMaterialExpressionTextureSampleParameter2D>();
	Texture->Metadata = {FGuid::NewGuid(), "PreviewTexture"};
	Graph.Expressions.emplace_back(Texture.Get());
	Graph.Presentation.Nodes = {{DenseSources[0], 0, 0, "Ambient Occlusion Texture With A Deliberately Long Authored Name"}};
	ASSERT_TRUE(Graph.Apply(*Material));
	TStrongObjectPtr<DMaterialGraph> EditorGraph(DMaterialGraph::Create(*Material));
	ASSERT_TRUE(EditorGraph->Layout({}, false));
	DrawAtZoom(0.55f);
	DrawAtZoom(1.0f);

	uint32 MaximumIndex = 1000;
	while (Graph.Expressions.size() < MaterialProgramMaxNodeCount - 1)
		Graph.Expressions.emplace_back(Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>(FGuid(MaximumIndex++, 0, 0, 1)).Get());
	ASSERT_TRUE(Graph.Apply(*Material));
	ASSERT_TRUE(EditorGraph->Layout({}, false));
	DrawAtZoom(0.30f);

	Transactions->Reset();
	ImGui::DestroyContext(Context);
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphInteractionTests, DocumentDockLayoutsRemainIsolatedAndSurviveHiddenFrames)
{
	ImGuiContext* Context = ImGui::CreateContext();
	ImGuiIO& IO = ImGui::GetIO();
	IO.IniFilename = nullptr;
	IO.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
	IO.DisplaySize = {1600.0f, 1000.0f};
	IO.DeltaTime = 1.0f / 60.0f;
	IO.Fonts->Build();
	constexpr std::string_view Wide = "/Test/Wide";
	constexpr std::string_view Narrow = "/Test/Narrow";
	const auto WideType = Workspace::MakeDockType(Wide);
	const auto NarrowType = Workspace::MakeDockType(Narrow);
	const ImGuiID WideId = TabLayout::MakeDockSpaceId(WideType, Workspace::LayoutVersion);
	const ImGuiID NarrowId = TabLayout::MakeDockSpaceId(NarrowType, Workspace::LayoutVersion);
	EXPECT_NE(WideId, NarrowId);
	EXPECT_NE(TabLayout::MakeDockClassId(WideType), TabLayout::MakeDockClassId(NarrowType));
	ImGuiID GraphId = 0;
	ImGuiID PreviewId = 0;
	ImGuiID DetailsId = 0;
	for (int Frame = 0; Frame < 5; ++Frame)
	{
		ImGui::NewFrame();
		for (const auto* Document : {&Wide, &Narrow})
		{
			const auto DockType = Workspace::MakeDockType(*Document);
			const bool bWide = Document == &Wide;
			const ImVec2 Size = bWide ? ImVec2(1400.0f, 800.0f) : ImVec2(600.0f, 500.0f);
			ImGui::SetNextWindowSize(Size);
			ImGui::Begin(bWide ? "WideHost" : "NarrowHost");
			if (Frame == 0) Workspace::BuildDefaultLayout(DockType, Size);
			TabLayout::SubmitDockSpace(DockType, Workspace::LayoutVersion, Size,
				Frame == 2 ? ImGuiDockNodeFlags_KeepAliveOnly : ImGuiDockNodeFlags_None);
			if (Frame != 2)
			{
				for (const char* Key : {"Graph", "Preview", "Details", "Parameters", "Diagnostics"})
				{
					if (Frame == 0 && std::string_view(Key) == "Diagnostics") continue;
					TabLayout::BeginDockablePanel(DockType, Key, Key);
					const ImGuiWindow* Window = ImGui::GetCurrentWindow();
					EXPECT_NE(Window->DockId, 0u);
					if (!bWide) EXPECT_EQ(Window->DockId, NarrowId);
					else if (std::string_view(Key) == "Graph")
					{
						if (Frame == 0) GraphId = Window->DockId;
						EXPECT_EQ(Window->DockId, GraphId);
					}
					else if (std::string_view(Key) == "Preview")
					{
						if (Frame == 0) PreviewId = Window->DockId;
						EXPECT_EQ(Window->DockId, PreviewId);
						EXPECT_NE(Window->DockId, GraphId);
					}
					else if (std::string_view(Key) == "Parameters")
						EXPECT_EQ(Window->DockId, DetailsId);
					else if (std::string_view(Key) == "Diagnostics")
						EXPECT_NE(Window->DockId, GraphId);
					else if (std::string_view(Key) == "Details") DetailsId = Window->DockId;

					ImGui::End();
				}
			}
			ImGui::End();
		}
		ImGui::Render();
	}
	ImGui::DestroyContext(Context);
}

TEST(FMaterialGraphInteractionTests, PreviewFramingFitsBothAxesAcrossViewportShapes)
{
	for (const double Aspect : {0.2, 0.5, 1.0, 2.0, 5.0})
		for (const double Radius : {0.5, 1.0, 3.0})
		{
			const double Distance = CalculateMaterialPreviewDistance(Radius, Aspect);
			ASSERT_GT(Distance, Radius);
			const double ProjectedRadius = Radius / std::sqrt(Distance * Distance - Radius * Radius);
			const double VerticalTangent = std::tan(Math::DegreesToRadians(MaterialPreviewFieldOfView) * 0.5);
			EXPECT_LE(ProjectedRadius / VerticalTangent, 0.800001);
			EXPECT_LE(ProjectedRadius / (VerticalTangent * Aspect), 0.800001);
		}
}

// Replay the same real ImGui gestures through both document renderers.


class FMaterialGraphCanvasInteractionTests : public ::testing::TestWithParam<bool> {};

TEST_P(FMaterialGraphCanvasInteractionTests, SelectionReconnectionCreationAndKeyboardAgree)
{
	FScopedGraphClipboard Clipboard;
	InitializeDObjectSystem();
	const bool bFunction = GetParam();
	DObject* Owner = bFunction ? static_cast<DObject*>(NewObject<DMaterialFunction>())
		: static_cast<DObject*>(NewObject<DMaterial>());

	TStrongObjectPtr<DMaterialGraph> DocumentCommandGraph(DMaterialGraph::Create(*Owner));
	{
		std::vector<FMaterialGraphNodePosition> Positions;
		for (const auto& Node : GraphEditInternals::ReadGraphPresentation(*Owner).Nodes)
			Positions.push_back({Node.NodeId, 1800, 1200});
		ASSERT_TRUE(DocumentCommandGraph->MoveSelection(Positions, false));
	}
	auto Source = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>();
	auto Previous = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>();
	auto Consumer = Testing::MakeGraphExpression<DMaterialExpressionSaturate>();
	const auto CreatedSource = DocumentCommandGraph->CreateExpression(*Source.Get(), 0, 0, false);
	ASSERT_TRUE(CreatedSource);
	const auto SourceId = Testing::GraphNodeId(CreatedSource);
	const auto CreatedPrevious = DocumentCommandGraph->CreateExpression(*Previous.Get(), 0, 280, false);
	ASSERT_TRUE(CreatedPrevious);
	const auto PreviousId = Testing::GraphNodeId(CreatedPrevious);
	Consumer->Input = {FindMaterialExpression(FMaterialExpressionEditing::GetExpressions(*Owner), PreviousId)};
	const auto CreatedConsumer = DocumentCommandGraph->CreateExpression(*Consumer.Get(), 350, 0, false);
	ASSERT_TRUE(CreatedConsumer);
	const auto ConsumerId = Testing::GraphNodeId(CreatedConsumer);
	ImGuiContext* Context = ImGui::CreateContext();
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {1200, 760}; IO.DeltaTime = 1.0f / 60.0f; IO.IniFilename = nullptr;
	IO.Fonts->AddFontDefault(); IO.Fonts->Build();
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	int Errors = 0;
	FMaterialGraphCanvas Canvas{*DMaterialGraph::Create(*Owner), {.ReportError = [&](std::string) { ++Errors; }}};
	Canvas.SetViewport(1.0f, {40, 40});
	ImVec2 Origin;

	const auto Frame = [&](ImVec2 Mouse, bool Down) {
		IO.AddMousePosEvent(Mouse.x, Mouse.y);
		IO.AddMouseButtonEvent(ImGuiMouseButton_Left, Down);
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize({1200, 760});
		ImGui::Begin("Shared gestures", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
		Canvas.Draw(*Transactions.Get(), 660);
		const auto* Child = ImGui::GetCurrentWindow()->DC.ChildWindows.back();
		Origin = {Child->Pos.x + Child->WindowPadding.x + 40,
			Child->Pos.y + Child->WindowPadding.y + 40 + ImGui::GetFrameHeightWithSpacing()};
		ImGui::End(); ImGui::Render();
	};
	const auto Click = [&](ImVec2 At) { Frame(At, false); Frame(At, true); Frame(At, false); };
	const auto Key = [&](ImGuiKey Code) {
		IO.AddKeyEvent(Code, true); Frame({1050, 580}, false);
		IO.AddKeyEvent(Code, false); Frame({1050, 580}, false);
	};
	Frame({1100, 600}, false); Frame({1100, 600}, false);
	const ImVec2 Header{Origin.x + 80, Origin.y + 12};
	Click(Header);
	EXPECT_TRUE(Canvas.IsNodeSelected(SourceId));
	IO.AddKeyEvent(IO.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl, true); Frame(Header, false); Click(Header);
	EXPECT_FALSE(Canvas.IsNodeSelected(SourceId));
	EXPECT_TRUE(FMaterialGraphCanvasTestAccess::Idle(Canvas));
	Click(Header);
	EXPECT_TRUE(Canvas.IsNodeSelected(SourceId));
	IO.AddKeyEvent(IO.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl, false); Frame(Header, false);

	// Empty-space marquee replaces selection; Shift adds another region.
	Frame({Origin.x + 330, Origin.y - 10}, true);
	Frame({Origin.x + 590, Origin.y + 150}, true);
	Frame({Origin.x + 590, Origin.y + 150}, false);
	EXPECT_TRUE(Canvas.IsNodeSelected(ConsumerId));
	EXPECT_FALSE(Canvas.IsNodeSelected(SourceId));
	IO.AddKeyEvent(ImGuiMod_Shift, true); Frame({Origin.x - 10, Origin.y - 10}, false);
	Frame({Origin.x - 10, Origin.y - 10}, true);
	Frame({Origin.x + 245, Origin.y + 150}, true);
	Frame({Origin.x + 245, Origin.y + 150}, false);
	EXPECT_TRUE(Canvas.IsNodeSelected(SourceId));
	EXPECT_TRUE(Canvas.IsNodeSelected(ConsumerId));
	IO.AddKeyEvent(ImGuiMod_Shift, false); Frame({1050, 580}, false);

	// A group drag is one undo step, and Escape discards the entire draft.
	Frame(Header, true); Frame({Header.x + 40, Header.y + 20}, true);
	Durin::FTransBufferTestAccess::SetHistoryBusy(*Transactions, true);
	Frame({Header.x + 40, Header.y + 20}, false);
	EXPECT_FALSE(Transactions->CanUndo());
	EXPECT_EQ(DocumentCommandGraph->FindNode(SourceId)->GetView().Presentation.X, 0);
	Durin::FTransBufferTestAccess::SetHistoryBusy(*Transactions, false);
	Frame(Header, false);
	EXPECT_EQ(FindViewNode(Testing::CaptureGraphView(*DocumentCommandGraph), SourceId)->Presentation.X, 40);
	EXPECT_EQ(FindViewNode(Testing::CaptureGraphView(*DocumentCommandGraph), ConsumerId)->Presentation.X, 390);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(FindViewNode(Testing::CaptureGraphView(*DocumentCommandGraph), SourceId)->Presentation.X, 0);
	EXPECT_EQ(FindViewNode(Testing::CaptureGraphView(*DocumentCommandGraph), ConsumerId)->Presentation.X, 350);
	Frame(Header, false); Frame(Header, true); Frame({Header.x + 60, Header.y + 30}, true);
	IO.AddKeyEvent(ImGuiKey_Escape, true); Frame({Header.x + 60, Header.y + 30}, true);
	IO.AddKeyEvent(ImGuiKey_Escape, false); Frame(Header, false);
	EXPECT_EQ(FindViewNode(Testing::CaptureGraphView(*DocumentCommandGraph), SourceId)->Presentation.X, 0);
	EXPECT_EQ(FindViewNode(Testing::CaptureGraphView(*DocumentCommandGraph), ConsumerId)->Presentation.X, 350);

	const auto& Metrics = FMaterialGraphGeometry::GetMetrics();
	const float PinY = Metrics.HeaderHeight + Metrics.SecondaryHeight + Metrics.BodyPadding;
	const auto View = Testing::CaptureGraphView(*DocumentCommandGraph);
	const ImVec2 Input{Origin.x + 350, Origin.y + GraphNodePinOffset(*FindViewNode(View, ConsumerId))};
	const auto* SourceView = FindViewNode(View, SourceId);
	const ImVec2 Output{Origin.x + GraphNodeWidth(*SourceView), Origin.y + GraphNodePinOffset(*SourceView)};
	const auto SourceLink = [&] { return FindViewNode(Testing::CaptureGraphView(*DocumentCommandGraph), ConsumerId)->Inputs.front().Link.SourceNodeId; };
	Frame(Input, true); Frame(Output, true);
	EXPECT_EQ(SourceLink(), PreviousId); // Preserve the authored link throughout the drag.
	Frame(Output, false);
	EXPECT_EQ(SourceLink(), SourceId);
	ASSERT_TRUE(Transactions->Undo()); EXPECT_EQ(SourceLink(), PreviousId);
	ASSERT_TRUE(Transactions->Redo()); EXPECT_EQ(SourceLink(), SourceId);
	Frame(Input, false); Frame(Input, true); Frame({1000, 560}, true); Frame({1000, 560}, false);
	EXPECT_EQ(SourceLink(), SourceId);
	EXPECT_TRUE(FMaterialGraphCanvasTestAccess::Idle(Canvas));
	Frame(Input, true); IO.AddKeyEvent(ImGuiKey_Escape, true); Frame(Output, true);
	IO.AddKeyEvent(ImGuiKey_Escape, false); Frame(Output, false);
	EXPECT_EQ(SourceLink(), SourceId);
	EXPECT_TRUE(FMaterialGraphCanvasTestAccess::Idle(Canvas));

	// Stable function-call input IDs also reconnect through either owner.
	auto* Dependency = NewObject<DMaterialFunction>();
	TStrongObjectPtr<DMaterialGraph> DependencyDocumentAuthoringGraph(DMaterialGraph::Create(*Dependency));
	ASSERT_TRUE(DependencyDocumentAuthoringGraph->AddPort(false, {.Name = "Amount", .Default = {.Kind = EMaterialFunctionDefaultKind::Numeric}}, {}, 0, 0, false));
	const auto PortId = Dependency->GetFunctionSignature().Inputs.back().Id;
	const auto Call = Testing::CreatedNodeId(DocumentCommandGraph->InsertFunctionCall(*Dependency, 700, 0, false));
	ASSERT_TRUE(Call);
	const auto CallId = Call.value();
	ASSERT_TRUE(Testing::WriteConnection(Owner, Testing::ExpressionInput(CallId, 0, PortId), FMaterialProgramLink{PreviousId}, false, false).DidChange());
	const auto CallView = Testing::CaptureGraphView(*DocumentCommandGraph);
	const auto* CallNode = FindViewNode(CallView, CallId);
	const auto Port = std::ranges::find(CallNode->Inputs, PortId, &FMaterialGraphPinView::PortId);
	ASSERT_NE(Port, CallNode->Inputs.end());
	const ImVec2 CallInput{Origin.x + 700,
		Origin.y + PinY + static_cast<float>(Port - CallNode->Inputs.begin()) * Metrics.PinRowHeight};
	Frame(CallInput, false); Frame(CallInput, true); Frame(Output, true); Frame(Output, false);
	const auto ConnectedView = Testing::CaptureGraphView(*DocumentCommandGraph);
	const auto* ConnectedCall = FindViewNode(ConnectedView, CallId);
	EXPECT_EQ(std::ranges::find(ConnectedCall->Inputs, PortId, &FMaterialGraphPinView::PortId)->Link.SourceNodeId, SourceId);
	ASSERT_TRUE(Transactions->Undo());
	const auto UndoneView = Testing::CaptureGraphView(*DocumentCommandGraph);
	const auto* UndoneCall = FindViewNode(UndoneView, CallId);
	EXPECT_EQ(std::ranges::find(UndoneCall->Inputs, PortId, &FMaterialGraphPinView::PortId)->Link.SourceNodeId, PreviousId);

	// Shared keyboard commands retain selection and one-step undo.
	FMaterialGraphCanvasTestAccess::Select(Canvas, {SourceId});
	const auto BeforeDuplicate = Testing::CaptureGraphView(*DocumentCommandGraph).Nodes.size();
	IO.AddKeyEvent(IO.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl, true); Frame({1050, 580}, false);
	Key(ImGuiKey_D);
	EXPECT_EQ(Testing::CaptureGraphView(*DocumentCommandGraph).Nodes.size(), BeforeDuplicate + 1);
	ASSERT_NE(Canvas.GetSingleSelectedNode(), nullptr);
	const auto DuplicateId = FMaterialGraphCanvasTestAccess::ProgramSelection(Canvas).front();
	EXPECT_NE(DuplicateId, SourceId);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FALSE(DocumentCommandGraph->FindNode(DuplicateId));
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(DocumentCommandGraph->FindNode(DuplicateId));
	FMaterialGraphCanvasTestAccess::Select(Canvas, {DuplicateId});
	Key(ImGuiKey_X);
	EXPECT_EQ(Testing::CaptureGraphView(*DocumentCommandGraph).Nodes.size(), BeforeDuplicate);
	EXPECT_FALSE(Canvas.HasSelection());
	if (!bFunction)
	{
		FMaterialGraphCanvasTestAccess::Select(Canvas, {EMaterialGraphEndpoint::MaterialRoot, ConsumerId});
		const auto HistoryBefore = Transactions->GetQueueLength();
		Key(ImGuiKey_X);
		EXPECT_TRUE(Canvas.IsMaterialRootSelected());
		EXPECT_TRUE(Canvas.IsNodeSelected(ConsumerId));
		EXPECT_EQ(FMaterialGraphCanvasTestAccess::ProgramSelection(Canvas).size(), 2u);
		EXPECT_TRUE(DocumentCommandGraph->FindNode(ConsumerId));
		EXPECT_EQ(Transactions->GetQueueLength(), HistoryBefore);
	}
	Key(ImGuiKey_V);
	ASSERT_NE(Canvas.GetSingleSelectedNode(), nullptr);
	const auto PastedId = FMaterialGraphCanvasTestAccess::ProgramSelection(Canvas).front();
	EXPECT_NE(PastedId, DuplicateId);
	ASSERT_TRUE(DocumentCommandGraph->FindNode(PastedId));
	EXPECT_TRUE(Cast<DMaterialExpressionScalarConstant>(DocumentCommandGraph->FindNode(PastedId)->GetMaterialExpression()));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FALSE(DocumentCommandGraph->FindNode(PastedId));
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_TRUE(DocumentCommandGraph->FindNode(PastedId));
	EXPECT_EQ(Testing::CaptureGraphView(*DocumentCommandGraph).Nodes.size(), BeforeDuplicate + 1);
	Key(ImGuiKey_A);
	EXPECT_EQ(FMaterialGraphCanvasTestAccess::ProgramSelection(Canvas).size(),
		Testing::CaptureGraphView(*DocumentCommandGraph).Nodes.size());
	IO.AddKeyEvent(IO.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl, false); Frame({1050, 580}, false);

	// Blank double click opens creation instead of starting a second marquee.
	Click({850, 510}); Click({850, 510});
	EXPECT_TRUE(FMaterialGraphCanvasTestAccess::Menu(Canvas));
	EXPECT_EQ(Errors, 0);
	Canvas.CancelPendingEdits();
	Transactions->Reset();
	ImGui::DestroyContext(Context);
	MarkAsGarbage(Owner); MarkAsGarbage(Dependency); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST_P(FMaterialGraphCanvasInteractionTests, SurfaceDetailsCommitImmediatelyAndUndo)
{
	InitializeDObjectSystem();
	DObject* Owner = GetParam() ? static_cast<DObject*>(NewObject<DMaterialFunction>())
		: static_cast<DObject*>(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Owner));
	auto Surface = Testing::MakeGraphExpression<DMaterialExpressionGetMaterialAttributes>();
	const auto BaseColorID = FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_BaseColor);
	const auto NormalID = FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_Normal);
	Surface->AttributeIDs = {BaseColorID, NormalID};
	const auto CreatedSurface = AuthoringGraph->CreateExpression(*Surface.Get(), 0, 0, false);
	ASSERT_TRUE(CreatedSurface);
	const auto SurfaceId = Testing::GraphNodeId(CreatedSurface);
	const auto Add = Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionAdd::StaticClass(), {SurfaceId, 0, BaseColorID});
	ASSERT_TRUE(Add);
	const auto AddId = Add->front();
	ASSERT_TRUE(AuthoringGraph->GetSchema().TryCreateConnection(
		AuthoringGraph->FindNode(SurfaceId)->GetOutputPin(1), AuthoringGraph->FindNode(AddId)->GetInputPin(1),
		false, false));
	const auto CheckConnections = [&](bool BaseColorEnabled) {
		const auto* Source = AuthoringGraph->FindNode(SurfaceId);
		const auto* Target = AuthoringGraph->FindNode(AddId);
		ASSERT_NE(Source, nullptr);
		ASSERT_NE(Target, nullptr);
		auto* Sum = Cast<DMaterialExpressionAdd>(Target->GetMaterialExpression());
		ASSERT_NE(Sum, nullptr);
		ASSERT_EQ(Source->GetView().Outputs.size(), BaseColorEnabled ? 2u : 1u);
		const auto CheckPin = [&](int32 InputIndex, const FMaterialExpressionInput& Link, EMaterialProperty Property, bool Connected) {
			const auto* Input = Target->GetInputPin(InputIndex);
			ASSERT_NE(Input, nullptr);
			const auto Slot = static_cast<int32>(Property);
			const auto Pins = Source->GetPins();
			const auto Output = std::ranges::find_if(Pins, [&](const auto& Pin) {
				return Pin.Direction == EMaterialGraphPinDirection::Output && Pin.SourceIndex == Slot;
			});
			ASSERT_EQ(Output != Pins.end(), Connected);
			ASSERT_EQ(Input->LinkedTo.size(), Connected ? 1u : 0u);
			if (Connected)
			{
				EXPECT_EQ(Link, FMaterialExpressionInput(Source->GetMaterialExpression(), Slot));
				EXPECT_EQ(Input->LinkedTo.front(), &*Output);
				EXPECT_TRUE(std::ranges::contains(Output->LinkedTo, Input));
			}
			else EXPECT_FALSE(Link.IsConnected());
		};
		CheckPin(0, Sum->A, EMaterialProperty::MP_BaseColor, BaseColorEnabled);
		CheckPin(1, Sum->B, EMaterialProperty::MP_Normal, true);
	};
	CheckConnections(true);
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	FMaterialGraphCanvas Canvas{*DMaterialGraph::Create(*Owner), {.ReportError = [](std::string Error) { ADD_FAILURE() << Error; }}};
	FMaterialGraphCanvasTestAccess::Select(Canvas, {SurfaceId});
	auto* Context = ImGui::CreateContext();
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {800, 600}; IO.DeltaTime = 1.f / 60; IO.IniFilename = nullptr;
	IO.Fonts->AddFontDefault(); IO.Fonts->Build();
	ImVec2 Checkbox;
	const auto Frame = [&](ImVec2 Mouse, bool Down) {
		IO.AddMousePosEvent(Mouse.x, Mouse.y); IO.AddMouseButtonEvent(ImGuiMouseButton_Left, Down);
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize({600, 500});
		ImGui::Begin("Shared Details", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
		ImGui::PushID(SurfaceId.ToString().c_str());
		const auto TableId = ImGui::GetID("NodeProperties");
		ImGui::PopID();
		Canvas.DrawSelectionDetails();
		const auto* Table = Context->Tables.GetByKey(TableId);
		if (!Table) ADD_FAILURE() << "Missing Details table";
		if (Table) Checkbox = {Table->Columns[1].WorkMinX + ImGui::GetFrameHeight() / 2,
			Table->OuterRect.Min.y + DetailsStyle::MakeTableConfig().CellPadding.y + ImGui::GetFrameHeight() / 2};
		ImGui::End(); ImGui::Render();
	};
	Frame({750, 550}, false); Frame({750, 550}, false);
	Frame(Checkbox, false); Frame(Checkbox, true); Frame(Checkbox, false);
	const auto& Expressions = GetParam() ? Cast<DMaterialFunction>(Owner)->GetExpressionCollection().Expressions
		: Cast<DMaterial>(Owner)->GetExpressionCollection().Expressions;
	const auto Node = std::ranges::find(Expressions, SurfaceId, [](const auto& E) { return E->Id; });
	ASSERT_NE(Node, Expressions.end());
	const auto* Edited = Cast<DMaterialExpressionGetMaterialAttributes>(Node->Get());
	ASSERT_NE(Edited, nullptr);
	EXPECT_EQ(Edited->AttributeIDs, (std::vector<FGuid>{NormalID}));
	CheckConnections(false);
	EXPECT_EQ((Transactions->GetQueueLength() - Transactions->GetUndoCount()), 1u);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Edited->AttributeIDs, (std::vector<FGuid>{BaseColorID, NormalID}));
	CheckConnections(true);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Edited->AttributeIDs, (std::vector<FGuid>{NormalID}));
	CheckConnections(false);
	ImGui::DestroyContext(Context);
	Transactions->Reset();
	MarkAsGarbage(Owner); CollectGarbage(Durin::EObjectFlags::Standalone);
}

INSTANTIATE_TEST_SUITE_P(MaterialAndFunction, FMaterialGraphCanvasInteractionTests,
	::testing::Bool(), [](const auto& Info) { return Info.param ? "Function" : "Material"; });

TEST(FMaterialGraphInteractionTests, FunctionPortDetailsCommitValidEditsAndSupportUndoRedo)
{
	InitializeDObjectSystem();
	const TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	const TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Function));
	const FMaterialFunctionPort Original{.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::Float, .Name = "Gain",
		.Default = {.Kind = EMaterialFunctionDefaultKind::Numeric}};
	const auto Added = Graph->AddPort(false, Original, {}, 0, 0, false);
	ASSERT_TRUE(Added);
	const auto NodeId = Added->GetView().Node.Id;
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	std::string Error;
	FMaterialGraphCanvas Canvas{*Graph, {.ReportError = [&](std::string Message) { Error = std::move(Message); }}};
	FMaterialGraphCanvasTestAccess::Select(Canvas, {NodeId});

	const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> Context(ImGui::CreateContext(), ImGui::DestroyContext);
	auto& IO = ImGui::GetIO();
	IO.DisplaySize = {800, 600};
	IO.DeltaTime = 1.0f / 60.0f;
	IO.IniFilename = nullptr;
	IO.Fonts->AddFontDefault();
	IO.Fonts->Build();
	const auto Draw = [&] {
		ImGui::NewFrame();
		ImGui::SetNextWindowSize({600, 400});
		ImGui::Begin("Function port details");
		Canvas.DrawSelectionDetails();
		Canvas.EndEditFrame();
		ImGui::End();
		ImGui::Render();
	};
	const auto ReadPort = [&]() -> FMaterialFunctionPort {
		return Cast<DMaterialExpressionFunctionInput>(Graph->FindNode(NodeId)->GetMaterialExpression())->Port;
	};
	Draw();
	EXPECT_EQ(ReadPort(), Original);

	auto Invalid = Original;
	Invalid.Name.clear();
	FMaterialGraphCanvasTestAccess::SetPortControlEdit(Canvas, NodeId, Original, Invalid);
	EXPECT_FALSE(Canvas.CommitPendingEdits());
	EXPECT_FALSE(Error.empty());
	EXPECT_EQ(ReadPort(), Original);
	EXPECT_EQ(Transactions->GetQueueLength(), 0u);

	Error.clear();
	auto Edited = Original;
	Edited.Name = "Amplitude";
	Edited.Default.Numeric.X = 0.6f;
	FMaterialGraphCanvasTestAccess::SetPortControlEdit(Canvas, NodeId, Original, Edited);
	Draw();
	EXPECT_TRUE(Error.empty()) << Error;
	EXPECT_EQ(ReadPort(), Edited);
	const auto& Inputs = Function->GetFunctionSignature().Inputs;
	const auto SignaturePort = std::ranges::find(Inputs, Edited.Id, &FMaterialFunctionPort::Id);
	ASSERT_NE(SignaturePort, Inputs.end());
	EXPECT_EQ(*SignaturePort, Edited);
	EXPECT_EQ(Transactions->GetQueueLength(), 1u);
	ASSERT_TRUE(Transactions->Undo());
	Draw();
	EXPECT_EQ(ReadPort(), Original);
	ASSERT_TRUE(Transactions->Redo());
	Draw();
	EXPECT_EQ(ReadPort(), Edited);
}

TEST(FMaterialGraphInteractionTests, FunctionCreationActionsShareCompatibilityAndPortIdentity)
{
	InitializeDObjectSystem();
	const auto Root = Testing::CreateTestFixtureDirectory("CreationActions");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/CreationActions/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid());
	ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/CreationActions/Function", Path));
	DMaterialFunction* Callee = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Callee));

	TStrongObjectPtr<DMaterialGraph> FunctionAuthoringGraph(DMaterialGraph::Create(*Callee));
	FMaterialFunctionPort Port;
	Port.Id = FGuid::NewGuid(); Port.Type = EMaterialProgramValueType::Float3; Port.Name = "Vector"; Port.bRequired = true; Port.DisplayOrder = 1;
	ASSERT_TRUE(FunctionAuthoringGraph->AddPort(false, Port, {}, 0, 0, false));
	ASSERT_TRUE(SavePackage(Callee->GetPackage()));
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);

	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	const auto Scalar = Testing::CreateGraphConstant(*AuthoringGraph, .3f);
	ASSERT_TRUE(Scalar);
	const auto Action = MakeFunctionCreationAction(Callee->GetObjectPath());
	EXPECT_TRUE(AuthoringGraph->GetSchema().CanCreate(*Material, Action, EMaterialProgramValueType::Float));
	EXPECT_TRUE(AuthoringGraph->GetSchema().CanCreate(*Material, Action, EMaterialProgramValueType::Float3));
	EXPECT_FALSE(AuthoringGraph->GetSchema().CanCreate(*Material, Action, EMaterialProgramValueType::Texture2D));
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const auto Before = CaptureExpressions(*Material);
	const auto Created = Testing::CreatedNodeId(Action.PerformAction(*AuthoringGraph, 32, 64, Testing::ResolvePin(*AuthoringGraph, FMaterialProgramLink{Scalar.value()}), true));
	ASSERT_TRUE(Created);
	const auto Id = Created.value();
	const auto View = Testing::CaptureGraphView(*AuthoringGraph);
	const auto* Node = FindViewNode(View, Id);
	ASSERT_NE(Node, nullptr);
	const auto Pin = std::ranges::find(Node->Inputs, Port.Id, &FMaterialGraphPinView::PortId);
	ASSERT_NE(Pin, Node->Inputs.end());
	EXPECT_TRUE(FMaterialGraphSchema::Accepts(Pin->AcceptedTypes, EMaterialProgramValueType::Float));
	EXPECT_EQ(Pin->Link.SourceNodeId, Scalar.value());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), Before);
	EXPECT_FALSE(Transactions->CanUndo());
	ASSERT_TRUE(Transactions->Redo());
	const auto* HeldInput = AuthoringGraph->FindNode(Id)->FindInputPin(Port.Id);
	ASSERT_NE(HeldInput, nullptr);
	const auto PreviousDisplayIndex = HeldInput->DisplayIndex;
	const auto InputHandle = FMaterialGraphCanvasTestAccess::HoldPin(*HeldInput);
	Port.Name = "Renamed"; Port.DisplayOrder = -50;
	auto* InputTerminal = Testing::FindFunctionTerminal<DMaterialExpressionFunctionInput>(*FunctionAuthoringGraph, Port.Id);
	ASSERT_TRUE(InputTerminal);
	ASSERT_TRUE(InputTerminal->SetFunctionPort(Port, false));
	const auto* ResolvedInput = InputHandle.Resolve(*AuthoringGraph);
	ASSERT_NE(ResolvedInput, nullptr);
	EXPECT_EQ(ResolvedInput, AuthoringGraph->FindNode(Id)->FindInputPin(Port.Id));
	EXPECT_NE(ResolvedInput->DisplayIndex, PreviousDisplayIndex);
	const auto& ResolvedView = ResolvedInput->GetOwningNode()->GetView().Inputs[ResolvedInput->DisplayIndex];
	EXPECT_EQ(ResolvedView.PortId, Port.Id);
	EXPECT_EQ(ResolvedView.Name, "Renamed");
	EXPECT_EQ(ResolvedView.Link.SourceNodeId, Scalar.value());
	const auto Address = Testing::ExpressionInput(Id, 999, Port.Id);
	FMaterialInputDefault Default;
	Default.Kind = EMaterialInputDefaultKind::Literal; Default.Type = EMaterialProgramValueType::Float3;
	Default.Literal = {.1f, .2f, .3f, 0.f};
	ASSERT_TRUE(Testing::WriteInputDefault(Material.Get(), Testing::ExpressionInput(Id, 0, Port.Id), Default, false));
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), Address, FMaterialProgramLink{}, true, true).DidChange());
	const auto Disconnected = Testing::CaptureGraphView(*AuthoringGraph);
	const auto* Call = FindViewNode(Disconnected, Id);
	ASSERT_NE(Call, nullptr);
	const auto Retained = std::ranges::find(Call->Inputs, Port.Id, &FMaterialGraphPinView::PortId);
	ASSERT_NE(Retained, Call->Inputs.end());
	EXPECT_FALSE(Retained->Link.SourceNodeId.IsValid());
	EXPECT_EQ(Retained->InlineDefault, Default);
	ASSERT_TRUE(Transactions->Undo());
	const auto* RestoredInput = Testing::InputView(*AuthoringGraph, Address);
	ASSERT_NE(RestoredInput, nullptr);
	EXPECT_EQ(RestoredInput->Link.SourceNodeId, Scalar.value());
	EXPECT_FALSE(Testing::WriteConnection(Material.Get(), Testing::ExpressionInput(Id, 0, FGuid::NewGuid()), FMaterialProgramLink{Scalar.value()}, false, false));
	EXPECT_FALSE(AuthoringGraph->GetSchema().CanCreate(*Material, MakePortCreationAction(false, EMaterialProgramValueType::Float)));
	const auto OutputAction = MakePortCreationAction(true, EMaterialProgramValueType::Float3);
	EXPECT_TRUE(FunctionAuthoringGraph->GetSchema().CanCreate(*Callee, OutputAction, EMaterialProgramValueType::Float));
	const auto Input = Testing::CreatedNodeId(MakePortCreationAction(false, EMaterialProgramValueType::Float).PerformAction(*FunctionAuthoringGraph, 0, 0, {}, false));
	ASSERT_TRUE(Input);
	Transactions->Reset();
	const auto Signature = Callee->GetFunctionSignature();
	const auto Output = OutputAction.PerformAction(*FunctionAuthoringGraph, 10, 20, Testing::ResolvePin(*FunctionAuthoringGraph, FMaterialProgramLink{Input.value()}));
	ASSERT_TRUE(Output);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Callee->GetFunctionSignature(), Signature);
	EXPECT_FALSE(Transactions->CanUndo());
	for (const auto Type : {EMaterialProgramValueType::Texture2D, EMaterialProgramValueType::MaterialAttributes})
	{
		const auto TypedInput = MakePortCreationAction(false, Type).PerformAction(*FunctionAuthoringGraph, 0, 0, {}, false);
		ASSERT_TRUE(TypedInput);
	}
}

TEST(FMaterialLayoutSettingsTests, SharedProfileMergesResourceWritesAndKeepsNewerPreferences)
{
	using Durin::MaterialEditor::FMaterialEditorProfileSettings;
	InitializeDObjectSystem();
	Testing::FScopedMountRegistryFixture Mounts;
	Testing::RegisterMountPointForTests("/LayoutSettings/", Testing::GetTestWorkDirectory().generic_string() + "/");
	const auto File = "MaterialEditor/Profiles/Test." + FGuid::NewGuid().ToString() + ".yaml";
	const auto Physical = FPaths::LaunchConfigsDir() + File;
	struct FCleanup { std::string Path; ~FCleanup() { std::filesystem::remove(Path); } } Cleanup{Physical};
	FMaterialEditorProfileSettings First, Second;
	ASSERT_TRUE(First.SelectStorage(File)); ASSERT_TRUE(Second.SelectStorage(File));
	First.bAutoCompile = false;
	First.SetViewport("/LayoutSettings/A.A", {.Zoom = 1.5f}); ASSERT_TRUE(First.Save());
	Second.bDetailsVisible = false;
	Second.SetViewport("/LayoutSettings/B.B", {.Zoom = .5f}); ASSERT_TRUE(Second.Save());
	FMaterialEditorProfileSettings Loaded(File); ASSERT_TRUE(Loaded.Load());
	EXPECT_FALSE(Loaded.bAutoCompile); EXPECT_FALSE(Loaded.bDetailsVisible);
	ASSERT_NE(nullptr, Loaded.FindViewport("/LayoutSettings/A.A")); ASSERT_NE(nullptr, Loaded.FindViewport("/LayoutSettings/B.B"));
	EXPECT_FLOAT_EQ(1.5f, Loaded.FindViewport("/LayoutSettings/A.A")->Zoom); EXPECT_FLOAT_EQ(.5f, Loaded.FindViewport("/LayoutSettings/B.B")->Zoom);
	FPackagePath Source, Destination;
	ASSERT_TRUE(FPackagePath::TryCreate("/LayoutSettings/A", Source));
	ASSERT_TRUE(FPackagePath::TryCreate("/LayoutSettings/Moved", Destination));
	FAssetData Renamed;
	ASSERT_TRUE(FTopLevelAssetPath::TryCreate(Destination, "A", Renamed.AssetPath));
	FSoftObjectPath Old; ASSERT_TRUE(FSoftObjectPath::TryCreate("/LayoutSettings/A.A", Old));
	FMaterialEditorProfileSettings::RemapStoredViewports(Renamed, Old);
	ASSERT_TRUE(First.Save()); // A stale window must not resurrect a moved resource or old preference.
	ASSERT_TRUE(Loaded.Load()); EXPECT_EQ(nullptr, Loaded.FindViewport("/LayoutSettings/A.A"));
	EXPECT_NE(nullptr, Loaded.FindViewport("/LayoutSettings/Moved.A")); EXPECT_NE(nullptr, Loaded.FindViewport("/LayoutSettings/B.B"));
}
