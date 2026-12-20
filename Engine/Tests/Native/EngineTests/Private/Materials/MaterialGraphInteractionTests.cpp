#include "NativeDObjectTestSupport.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionTextureCoordinates.h"
#include "PropertyEditor/PropertyEditSession.h"
#include "MaterialGraphPinTestSupport.h"
#include "MaterialGraph.h"
#include "Graph/MaterialGraphCommands.h"
#include "Graph/MaterialEditorPreviewParameter.h"
#include "Graph/MaterialGraphCanvas.h"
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
#include "DObject/Package.h"
#include "Graph/MaterialEditingOperations.h"
#include "ThirdParty/ImGui/imgui_internal.h"
#include "MaterialGraphTestSupport.h"
#include "Widgets/MaterialDetailsStyle.h"
#include "Settings/MaterialEditorProfileSettings.h"
#include "Misc/Paths.h"
#include "Asset/PackageSerialization.h"

TEST(FMaterialGraphInteractionTests, ParameterValueControlsCommitOnReleaseEscapeAndDisappearance)
{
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
		EXPECT_EQ(Errors, 0);
		Canvas.CancelPendingEdits();
		ImGui::DestroyContext(Context);
		MarkObjectHierarchyAsGarbage(Package);
	}
}

TEST(FMaterialGraphInteractionTests, ColorPopupGroupsDragsAndRestoresOriginalOnCancel)
{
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

TEST(FMaterialGraphInteractionTests, RegeneratingPreviewParametersRetiresOnlyThatCollectionsHandles)
{
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	const auto Id = FGuid::NewGuid();
	ASSERT_TRUE(MaterialEditing::CreateParameter(*Material, {.Id = Id, .Name = "Weight",
		.Type = EMaterialParameterType::Scalar, .Value = FMaterialParameterValue::MakeScalar(.25f)}, false));
	FMaterialEditorPreviewParameters First(Material.Get());
	auto* Local = First.Find(Id);
	ASSERT_NE(Local, nullptr);
	const auto Writer = PropertyEditor::MakePropertyHandle(Local->GetEditTarget());
	TStrongObjectPtr<DMaterialEditorPreviewParameter> Retained;
	{
		FMaterialEditorPreviewParameters Second(Material.Get());
		Retained = Second.Find(Id);
		ASSERT_TRUE(Retained);
		const auto Old = PropertyEditor::MakePropertyHandle(Retained->GetEditTarget());
		ASSERT_EQ(Writer->SetValue(.5f, PropertyEditor::EPropertyValueSetFlags::NotTransactable), PropertyEditor::FPropertyAccess::Success);
		Second.RegenerateArrays();
		EXPECT_TRUE(Writer->IsEditable());
		EXPECT_FALSE(Old->IsEditable());
		Retained = Second.Find(Id);
		ASSERT_TRUE(Retained);
		EXPECT_FLOAT_EQ(Retained->GetValue().GetScalar(), .5f);
	}
	EXPECT_FALSE(PropertyEditor::MakePropertyHandle(Retained->GetEditTarget())->IsEditable());
	First.RegenerateArrays();
	EXPECT_FALSE(Writer->IsEditable());
	ASSERT_NE(First.Find(Id), nullptr);
	EXPECT_FLOAT_EQ(First.Find(Id)->GetValue().GetScalar(), .5f);
}

TEST(FMaterialGraphInteractionTests, PreviewBindingRejectsWrongTypesAndStaleSources)
{
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	PropertyEditor::FPropertyEditSession Edit;
	FMaterialParameterDefinition Definition;
	Definition.Name = "TypedSession";
	Definition.Type = EMaterialParameterType::Scalar;
	Definition.Value = FMaterialParameterValue::MakeScalar(.25f);
	const auto* CreatedParameter = MaterialEditing::CreateParameter(*Material, Definition, false);
	ASSERT_NE(CreatedParameter, nullptr);
	const auto Id = CreatedParameter->Metadata.Id;
	FMaterialEditorPreviewParameters Parameters(Material.Get());
	auto* Preview = Parameters.Find(Id);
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
	Parameters.RegenerateArrays();
	EXPECT_FALSE(Edit.Commit());
	EXPECT_FALSE(Edit.IsActive());
	EXPECT_FLOAT_EQ(Material->FindParameterDefinition(Id)->Value.GetScalar(), .75f);

	Preview = Parameters.Find(Id);
	ASSERT_TRUE(Preview);
	ASSERT_TRUE(Edit.Begin(Durin::PropertyEditor::MakePropertyHandle(Preview->GetEditTarget()), false));
	ASSERT_TRUE(Edit.Update(.5f));
	ASSERT_TRUE(Material->SetParameterValueByInfo(Definition.GetParameterInfo(), FMaterialParameterValue::MakeScalar(.8f)));
	Parameters.RegenerateArrays();
	EXPECT_FALSE(Edit.Commit());
	EXPECT_FALSE(Edit.IsActive());
	EXPECT_FLOAT_EQ(Material->FindParameterDefinition(Id)->Value.GetScalar(), .8f);
}

TEST(FMaterialGraphInteractionTests, ReplacementCanvasRestoresRootAndSurvivingExpressionsByAddress)
{
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	const auto Expression = Testing::CreateGraphConstant(*Graph, .25f);
	ASSERT_TRUE(Expression);
	FMaterialGraphCanvas Original(*Graph);
	ASSERT_TRUE(Original.SelectAndFrame(*Expression));
	const auto Copy = DuplicateObject(Material.Get(), Durin::GetTransientPackage(), NAME_None);
	ASSERT_TRUE(Copy);
	TStrongObjectPtr<DMaterialGraph> Replacement(DMaterialGraph::Create(**Copy));
	FMaterialGraphCanvas Canvas(*Replacement);
	Canvas.RestoreSelectionFrom(Original);
	EXPECT_TRUE(Canvas.IsNodeSelected(*Expression));
	EXPECT_EQ(Canvas.GetSingleSelectedNode(), Replacement->FindNode(*Expression));
	ASSERT_TRUE(Replacement->RemoveNodes(std::array{*Expression}, false));
	EXPECT_FALSE(Canvas.IsNodeSelected(*Expression));
	EXPECT_FALSE(Canvas.HasSelection());
	ASSERT_TRUE(Original.SelectAndFrame(Graph->GetRootNode()->GetView().Node.Id));
	Canvas.RestoreSelectionFrom(Original);
	EXPECT_EQ(Canvas.GetSingleSelectedNode(), Replacement->GetRootNode());
}

TEST(FMaterialGraphInteractionTests, DuplicateMixedOutputSelectionPreservesCopiedNodePositions)
{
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
	const auto Generated = AuthoringGraph->DuplicateNodes(Selection);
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

TEST(FMaterialGraphInteractionTests, FunctionDefaultControlsPreserveInheritedComponentsAndUndo)
{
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
		ASSERT_TRUE(Canvas.SelectAndFrame(CallId));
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

TEST(FMaterialGraphInteractionTests, DiagnosticNavigationIsLocatedAndDocumentLocal)
{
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
}

TEST(FMaterialGraphInteractionTests, FunctionCanvasConnectsAndMovesNodesWithUndo)
{
	FScopedGraphClipboard Clipboard;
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
	const auto BeginMove = [&] {
		Frame(Header, false); Frame(Header, true); Frame(Moved, true);
		EXPECT_EQ(Function->GetFunctionPresentation(), Before);
		EXPECT_FALSE(Transactions->CanUndo());
	};

	BeginMove();
	IO.AddKeyEvent(ImGuiKey_Escape, true); Frame(Moved, true);
	IO.AddKeyEvent(ImGuiKey_Escape, false); Frame(Moved, false);
	EXPECT_EQ(Function->GetFunctionPresentation(), Before);
	EXPECT_FALSE(Transactions->CanUndo());

	BeginMove();
	ASSERT_TRUE(AuthoringGraph->FindNode(Constant.value())->SetConstantValue(FMaterialParameterValue::MakeScalar(.7f), false));
	Frame(Moved, true); Frame(Moved, false);
	EXPECT_EQ(Function->GetFunctionPresentation(), Before);
	EXPECT_FALSE(Transactions->CanUndo());

	const auto Revision = Function->GetFunctionRevision();
	BeginMove();
	const ImVec2 Final{Moved.x + 20, Moved.y + 10};
	Frame(Final, true);
	Frame(Final, false);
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
	const auto CreatedId = Canvas.GetSingleSelectedNode()->GetView().Node.Id;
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
		ASSERT_NE(Canvas.GetSingleSelectedNode(), nullptr);
		const auto Id = Canvas.GetSingleSelectedNode()->GetView().Node.Id;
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
	ImGui::DestroyContext(Context);
	Transactions->Reset(); MarkAsGarbage(Function); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphInteractionTests, CanvasConnectsASecondFunctionOutputAndRefreshesItsInterface)
{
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
	Frame(Target, true); Frame(Target, false);
	EXPECT_EQ(Errors, 0);
	const auto Link = DocumentCommandGraph->FindNode(Destination.value()[0])->GetView().Inputs[0].Link;
	EXPECT_EQ(Link.SourceNodeId, Call.value());
	EXPECT_EQ(Link.SourceOutputId, Output.Id);
	auto* OutputNode = Testing::FindFunctionTerminal<DMaterialExpressionFunctionOutput>(*FunctionAuthoringGraph, Output.Id);
	ASSERT_TRUE(OutputNode);
	ASSERT_TRUE(OutputNode->OnRenameNode("Renamed Amount", false));
	const auto* CallNode = Graph->FindNode(Call.value());
	ASSERT_NE(CallNode, nullptr);
	const auto& CallView = CallNode->GetView();
	ASSERT_EQ(CallView.Outputs.size(), 2u);
	EXPECT_EQ(CallView.Outputs[1].Name, "Renamed Amount");
	const auto Pin = std::ranges::find(CallView.Inputs, Input.Id, &FMaterialGraphPinView::PortId);
	ASSERT_NE(Pin, CallView.Inputs.end());
	EXPECT_FLOAT_EQ(Pin->Default.Numeric.X, 0.4f);
	Graph->GetSchema().BreakPinLinks(Testing::ResolvePin(*Graph, AmountSource));
	const auto AssertLinks = [&](FMaterialProgramLink Expected) {
		const auto* Consumer = Graph->FindNode(Destination->front());
		const auto* SurfaceNode = Graph->FindNode(Surface.value());
		ASSERT_NE(Consumer, nullptr);
		ASSERT_NE(SurfaceNode, nullptr);
		EXPECT_EQ(Consumer->GetView().Inputs.at(0).Link, Expected);
		EXPECT_EQ(SurfaceNode->GetView().Inputs.at(1).Link, Expected);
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
	const float PinY = GraphNodePinOffset(CanvasGraph->FindNode(Destination)->GetView());
	const auto& SourceView = CanvasGraph->FindNode(Source)->GetView();
	const ImVec2 Output{Origin.x + GraphNodeWidth(SourceView), Origin.y + GraphNodePinOffset(SourceView)};
	const auto ExpectSource = [&](FGuid Expected) {
		const auto* CurrentConsumer = FindExpression<DMaterialExpressionSaturate>(*Material, Destination);
		ASSERT_NE(CurrentConsumer, nullptr);
		EXPECT_EQ(CurrentConsumer->Input.GetExpressionId(), Expected);
	};
	const auto Drop = [&](ImVec2 Target, bool Replace) {
		IO.AddKeyEvent(ImGuiMod_Shift, Replace);
		Frame(Output, false);
		Frame(Output, true);
		if (Replace)
		{
			auto* SourceNode = CanvasGraph->FindNode(Source);
			const auto PinId = SourceNode->GetOutputPin(0)->GetId();
			SourceNode->ReconstructNode();
			ASSERT_EQ(SourceNode->GetOutputPin(0)->GetId(), PinId);
		}
		Frame(Target, true);
		Frame(Target, false);
		Frame({1100, 600}, false);
	};
	Drop({Origin.x + 350, Origin.y + PinY}, false);
	ExpectSource(PreviousSource);
	EXPECT_FALSE(Transactions->CanUndo());
	EXPECT_EQ(Errors, 0);
	Drop({Origin.x + 350, Origin.y + PinY}, true);
	EXPECT_EQ(Errors, 0);
	ExpectSource(Source);
	const auto RootPinPosition = [&](EMaterialProperty Property) {
		const auto* Pin = CanvasGraph->FindRootPin(Property);
		const auto* Root = &CanvasGraph->GetRootNode()->GetView();
		return ImVec2{Origin.x + 700, Origin.y + GraphNodePinOffset(*Root) + Metrics.PinRowHeight * Pin->DisplayIndex};
	};
	ASSERT_TRUE(CanvasGraph->FindRootPin(EMaterialProperty::MP_Roughness));
	ASSERT_TRUE(CanvasGraph->FindRootPin(EMaterialProperty::MP_BaseColor));
	Drop(RootPinPosition(EMaterialProperty::MP_Roughness), false);
	EXPECT_EQ(Material->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Connection.GetExpressionId(), Source);
	Drop(RootPinPosition(EMaterialProperty::MP_BaseColor), false);
	EXPECT_EQ(Errors, 0);
	EXPECT_EQ(Material->GetNumericInputForProperty(EMaterialProperty::MP_BaseColor)->Connection.GetExpressionId(), Source);

	// Removing the dragged source must not replace the consumer's existing link.
	const auto& PreviousView = CanvasGraph->FindNode(PreviousSource)->GetView();
	const ImVec2 PreviousOutput{Origin.x + GraphNodeWidth(PreviousView),
		Origin.y + 300 + GraphNodePinOffset(PreviousView)};
	IO.AddKeyEvent(ImGuiMod_Shift, true);
	Frame(PreviousOutput, false);
	Frame(PreviousOutput, true);
	ASSERT_TRUE(CanvasGraph->RemoveNodes(std::array{PreviousSource}, false));
	Frame({Origin.x + 350, Origin.y + PinY}, true);
	Frame({Origin.x + 350, Origin.y + PinY}, false);
	ExpectSource(Source);
	EXPECT_EQ(Errors, 0);
	Canvas.CancelPendingEdits();
	Transactions->Reset();
	ImGui::DestroyContext(Context);
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphInteractionTests, ConstantInputCommitsWhenFocusLeavesOrEscapeEndsTheDrag)
{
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
	ASSERT_TRUE(Canvas.SelectAndFrame(Id));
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

TEST(FMaterialGraphInteractionTests, CanvasCreationShortcutsRespectGesturesAndUndo)
{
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

TEST_P(FMaterialGraphCanvasInteractionTests, SelectionReconnectionAndClipboardEditsSupportUndo)
{
	FScopedGraphClipboard Clipboard;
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
	Frame(Input, true); IO.AddKeyEvent(ImGuiKey_Escape, true); Frame(Output, true);
	IO.AddKeyEvent(ImGuiKey_Escape, false); Frame(Output, false);
	EXPECT_EQ(SourceLink(), SourceId);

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
	ASSERT_TRUE(Canvas.SelectAndFrame(SourceId));
	const auto BeforeDuplicate = Testing::CaptureGraphView(*DocumentCommandGraph).Nodes.size();
	IO.AddKeyEvent(IO.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl, true); Frame({1050, 580}, false);
	Key(ImGuiKey_D);
	EXPECT_EQ(Testing::CaptureGraphView(*DocumentCommandGraph).Nodes.size(), BeforeDuplicate + 1);
	ASSERT_NE(Canvas.GetSingleSelectedNode(), nullptr);
	const auto DuplicateId = Canvas.GetSingleSelectedNode()->GetView().Node.Id;
	EXPECT_NE(DuplicateId, SourceId);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FALSE(DocumentCommandGraph->FindNode(DuplicateId));
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(DocumentCommandGraph->FindNode(DuplicateId));
	ASSERT_TRUE(Canvas.SelectAndFrame(DuplicateId));
	Key(ImGuiKey_X);
	EXPECT_EQ(Testing::CaptureGraphView(*DocumentCommandGraph).Nodes.size(), BeforeDuplicate);
	EXPECT_FALSE(Canvas.HasSelection());
	Key(ImGuiKey_V);
	ASSERT_NE(Canvas.GetSingleSelectedNode(), nullptr);
	const auto PastedId = Canvas.GetSingleSelectedNode()->GetView().Node.Id;
	EXPECT_NE(PastedId, DuplicateId);
	ASSERT_TRUE(DocumentCommandGraph->FindNode(PastedId));
	EXPECT_TRUE(Cast<DMaterialExpressionScalarConstant>(DocumentCommandGraph->FindNode(PastedId)->GetMaterialExpression()));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FALSE(DocumentCommandGraph->FindNode(PastedId));
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_TRUE(DocumentCommandGraph->FindNode(PastedId));
	EXPECT_EQ(Testing::CaptureGraphView(*DocumentCommandGraph).Nodes.size(), BeforeDuplicate + 1);
	IO.AddKeyEvent(IO.ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl, false); Frame({1050, 580}, false);
	EXPECT_EQ(Errors, 0);
	Canvas.CancelPendingEdits();
	Transactions->Reset();
	ImGui::DestroyContext(Context);
	MarkAsGarbage(Owner); MarkAsGarbage(Dependency); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST_P(FMaterialGraphCanvasInteractionTests, SurfaceDetailsCommitImmediatelyAndUndo)
{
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
	ASSERT_TRUE(Canvas.SelectAndFrame(SurfaceId));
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

TEST(FMaterialGraphInteractionTests, FunctionCreationActionsShareCompatibilityAndPortIdentity)
{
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
	Port.Name = "Renamed"; Port.DisplayOrder = -50;
	auto* InputTerminal = Testing::FindFunctionTerminal<DMaterialExpressionFunctionInput>(*FunctionAuthoringGraph, Port.Id);
	ASSERT_TRUE(InputTerminal);
	ASSERT_TRUE(InputTerminal->SetFunctionPort(Port, false));
	const auto* ResolvedInput = AuthoringGraph->FindNode(Id)->FindInputPin(Port.Id);
	ASSERT_NE(ResolvedInput, nullptr);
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
