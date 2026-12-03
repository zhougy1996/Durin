#include "DObject/Package.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Graph/MaterialEditingOperations.h"
#include "Graph/MaterialGraphCommands.h"
#include "Graph/MaterialGraphEditInternals.h"
#include "Graph/MaterialGraphInteraction.h"
#include "MaterialGraph.h"
#include "MaterialGraphPinTestSupport.h"
#include "MaterialGraphTestSupport.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureCoordinates.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionVector4Parameter.h"

TEST(FMaterialGraphOperationsTests, PresentationWritesPreserveSemanticStateAndDuplicateWithMaterial)
{
	InitializeDObjectSystem();
	DMaterial* Material = MakeExpandedGraphMaterial("PresentationResults");
	ASSERT_NE(Material, nullptr);
	const auto ProgramRevision = Material->GetMaterialProgramRevision();
	const auto AuthoredRevision = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
	const auto Definitions = Material->GetParameterDefinitions();
	const std::vector<FMaterialParameterDefinition> BeforeDefinitions(Definitions.begin(), Definitions.end());
	int Notifications = 0;
	const auto Observer = Material->GetGraphChanges().Subscribe(*Material,
		[&](const FMaterialGraphChangeSet&) { ++Notifications; });

	FMaterialGraphPresentation Presentation = Material->GetMaterialGraphPresentation();
	ASSERT_FALSE(Presentation.Nodes.empty());
	auto& Output = Presentation.Nodes.front();
	Output.X += 64;
	const auto Position = Output;
	EXPECT_EQ(Material->SetMaterialGraphPresentation(Presentation), EMaterialGraphPresentationResult::Changed);
	EXPECT_EQ(Notifications, 1);
	EXPECT_EQ(Material->SetMaterialGraphPresentation(Presentation), EMaterialGraphPresentationResult::NoChange);
	EXPECT_EQ(Material->ApplyMaterialGraphNodePositions({&Position, 1}, AuthoredRevision),
		EMaterialGraphPresentationResult::NoChange);
	EXPECT_EQ(Notifications, 1);
	auto Unsanitized = Presentation;
	Unsanitized.Nodes.push_back({FGuid::NewGuid(), 10, 20});
	EXPECT_EQ(Material->SetMaterialGraphPresentation(Unsanitized), EMaterialGraphPresentationResult::NoChange);
	EXPECT_EQ(Material->ApplyMaterialGraphNodePositions({}, AuthoredRevision),
		EMaterialGraphPresentationResult::NoChange);
	EXPECT_EQ(Notifications, 1);

	auto Moved = Position;
	Moved.X += 32;
	EXPECT_EQ(Material->ApplyMaterialGraphNodePositions({&Moved, 1}, AuthoredRevision),
		EMaterialGraphPresentationResult::Changed);
	EXPECT_EQ(Notifications, 2);
	const auto AfterMove = Material->GetMaterialGraphPresentation();
	EXPECT_EQ(Material->ApplyMaterialGraphNodePositions({&Position, 1}, AuthoredRevision + 1),
		EMaterialGraphPresentationResult::Rejected);
	const std::array Duplicate{Position, Position};
	EXPECT_EQ(Material->ApplyMaterialGraphNodePositions(Duplicate, AuthoredRevision),
		EMaterialGraphPresentationResult::Rejected);
	auto Unknown = Position;
	Unknown.NodeId = FGuid::NewGuid();
	const std::array InvalidBatch{Position, Unknown};
	EXPECT_EQ(Material->ApplyMaterialGraphNodePositions(InvalidBatch, AuthoredRevision),
		EMaterialGraphPresentationResult::Rejected);
	EXPECT_EQ(Material->GetMaterialGraphPresentation(), AfterMove);
	EXPECT_EQ(Notifications, 2);
	EXPECT_EQ(Material->GetMaterialProgramRevision(), ProgramRevision);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, AuthoredRevision);
	EXPECT_TRUE(std::ranges::equal(Material->GetParameterDefinitions(), BeforeDefinitions));
	Material->GetGraphChanges().Unsubscribe(Observer);

	Material->SetRootPosition(420, -30);
	DMaterial* DuplicateMaterial = Cast<DMaterial>(DuplicateObject(
		Material, Durin::GetTransientPackage(), "PresentationDuplicate").value());
	ASSERT_NE(DuplicateMaterial, nullptr);
	EXPECT_EQ(DuplicateMaterial->GetMaterialGraphPresentation(), Material->GetMaterialGraphPresentation());
	EXPECT_EQ(DuplicateMaterial->GetRootPosition(), Material->GetRootPosition());
	MarkAsGarbage(DuplicateMaterial);
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, PresentationSanitizationIsIndependentAndBounded)
{
	const std::array Ids{FGuid::NewGuid(), FGuid::NewGuid()};
	FMaterialGraphPresentation Presentation;
	Presentation.SchemaVersion = 99;
	Presentation.Nodes = {
		{Ids[1], 20, 40},
		{Ids[1], 60, 80},
		{FGuid::NewGuid(), 10, 10},
		{Ids[0], MaterialGraphPresentationCoordinateLimit + 1, 0},
	};

	const auto Sanitized = SanitizeMaterialGraphPresentation(Presentation, Ids);
	EXPECT_EQ(Sanitized.SchemaVersion,
		CurrentMaterialGraphPresentationSchemaVersion);
	ASSERT_EQ(Sanitized.Nodes.size(), 1u);
	EXPECT_EQ(Sanitized.Nodes.front().NodeId, Ids[1]);
	EXPECT_EQ(Sanitized.Nodes.front().X, 20);
	EXPECT_EQ(Sanitized.Nodes.front().Y, 40);

	std::vector<FGuid> MaximumIds;
	FMaterialGraphPresentation MaximumPresentation;
	for (uint32 Index = 0; Index < MaterialProgramMaxNodeCount; ++Index)
	{
		const FGuid Id(Index + 1, 0, 0, 1);
		const auto Coordinate = static_cast<int32>(Index);
		MaximumIds.push_back(Id);
		MaximumPresentation.Nodes.push_back({Id, Coordinate * 10, Coordinate * -5});
	}
	EXPECT_EQ(SanitizeMaterialGraphPresentation(MaximumPresentation, MaximumIds).Nodes, MaximumPresentation.Nodes);
}

TEST(FMaterialGraphOperationsTests, MaterialOutputMovementIsPresentationOnlyAndTransactional)
{
	InitializeDObjectSystem();
	DMaterial* Material = MakeExpandedGraphMaterial("MaterialOutputMovement");
	ASSERT_NE(Material, nullptr);
	const uint64 Revision = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const FMaterialGraphPresentation OriginalPresentation =
		Material->GetMaterialGraphPresentation();
	const auto OriginalRoot = Material->GetRootPosition();

	TStrongObjectPtr<DMaterialGraph> EditorGraph(DMaterialGraph::Create(*Material));
	{
		FScopedTransaction Scope("Grouped graph layout");
		ASSERT_TRUE(EditorGraph->MoveNodes(std::array{FMaterialGraphNodePresentation{EditorGraph->GetRootNode()->GetView().Node.Id, 520, -80}}));
	}
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision);
	EXPECT_TRUE(DMaterialGraph::Create(*Material)->GetRootNode() != nullptr);
	EXPECT_EQ(Material->GetRootPosition().first, 520);
	EXPECT_EQ(Material->GetRootPosition().second, -80);
	FMaterialGraphPresentation UnrelatedPresentation =
		Material->GetMaterialGraphPresentation();
	ASSERT_FALSE(UnrelatedPresentation.Nodes.empty());
	auto Unrelated = std::ranges::find_if(UnrelatedPresentation.Nodes, [&](const auto& P) { return P.NodeId != EditorGraph->GetRootNode()->GetView().Node.Id; });
	ASSERT_NE(Unrelated, UnrelatedPresentation.Nodes.end());
	Unrelated->X += 37;
	const FMaterialGraphNodePresentation UnrelatedPosition = *Unrelated;
	ASSERT_TRUE(Material->SetMaterialGraphPresentation(UnrelatedPresentation) != Durin::EMaterialGraphPresentationResult::Rejected);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Material->GetRootPosition().first,
		OriginalRoot.first);
	const auto CurrentPresentation = Material->GetMaterialGraphPresentation();
	const auto PreservedNode = std::ranges::find(
		CurrentPresentation.Nodes,
		UnrelatedPosition.NodeId, &FMaterialGraphNodePresentation::NodeId);
	ASSERT_NE(PreservedNode, CurrentPresentation.Nodes.end());
	EXPECT_EQ(*PreservedNode, UnrelatedPosition);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Material->GetRootPosition().first, 520);
	Transactions->Reset();
	FMaterialGraphMoveSession Move;
	ASSERT_TRUE(Move.Begin(*EditorGraph, std::array{EditorGraph->GetRootNode()->GetView().Node.Id}, Transactions.Get()));
	ASSERT_TRUE(Move.Apply(std::array{FMaterialGraphNodePresentation{EditorGraph->GetRootNode()->GetView().Node.Id, 600, 40}}));
	Move.Cancel();
	EXPECT_EQ(Material->GetRootPosition().first, 520);
	EXPECT_FALSE(Transactions->CanUndo());
	ASSERT_TRUE(Move.Begin(*EditorGraph, std::array{EditorGraph->GetRootNode()->GetView().Node.Id}, Transactions.Get()));
	ASSERT_TRUE(Move.Apply(std::array{FMaterialGraphNodePresentation{EditorGraph->GetRootNode()->GetView().Node.Id, 600, 40}}));
	ASSERT_TRUE(Move.Commit());
	EXPECT_EQ(Material->GetRootPosition().first, 600);
	EXPECT_TRUE(Transactions->CanUndo());
	Transactions->Reset();
	const auto Pin = EMaterialProperty::MP_Roughness;
	ASSERT_TRUE(EditorGraph->GetRootNode()->PinDefaultValueChanged(Testing::ResolvePin(*EditorGraph->GetRootNode(), Pin), {.Kind = EMaterialInputDefaultKind::Literal, .Literal = {.X = .3125f}}));
	RecordProperty("RootSnapshotHistoryBytes", std::to_string(Transactions->GetUndoSize()));
	RecordProperty("ExpressionCount", std::to_string(Material->GetExpressionCollection().Expressions.size()));
	Transactions->Reset();
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, SamplingClipboardRemapsSharedExplicitCoordinates)
{
	InitializeDObjectSystem();
	auto* Material = NewObject<DMaterial>();
	auto* Target = NewObject<DMaterial>();

	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const auto Created = Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionTextureSampleParameter2D::StaticClass(), {}, 400, 0, true);
	ASSERT_TRUE(Created) << ::Durin::MaterialEditor::FormatMaterialGraphCommandResult(Created);
	const auto Id = Created.value()[0];
	const auto CreatedUV = Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionTextureCoordinates::StaticClass(), {}, 0, 0, true);
	ASSERT_TRUE(CreatedUV) << ::Durin::MaterialEditor::FormatMaterialGraphCommandResult(CreatedUV);
	const auto CoordinatesId = CreatedUV.value()[0];
	ASSERT_TRUE(Testing::WriteInputDefault(Material, Testing::ExpressionInput(CoordinatesId, 0, {}), {.Kind = EMaterialInputDefaultKind::Literal,
		.Type = EMaterialProgramValueType::Float, .Literal = {1}}));
	const auto Before = CaptureExpressions(*Material);
	ASSERT_TRUE(Testing::WriteConnection(Material, Testing::ExpressionInput(Id, 0), FMaterialProgramLink{CoordinatesId}, false));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), Before);
	ASSERT_TRUE(Transactions->Redo());
	FMaterialGraphClipboardPayload Payload;
	ASSERT_TRUE(AuthoringGraph->CopySelection(std::array{Id, CoordinatesId}, Payload));
	EXPECT_EQ(Payload.Nodes.size(), 2u);
	TStrongObjectPtr<DMaterialGraph> TargetEditorGraph(DMaterialGraph::Create(*Target));
	const auto Pasted = TargetEditorGraph->Paste(Payload, 0, 0, false);
	ASSERT_TRUE(Pasted) << ::Durin::MaterialEditor::FormatMaterialGraphCommandResult(Pasted);
	ASSERT_EQ(Target->GetParameterDefinitions().size(), 1u);
	EXPECT_NE(Target->GetParameterDefinitions().front().Id, Material->GetParameterDefinitions().front().Id);
	for (const auto& Node : Target->GetExpressionCollection().Expressions)
	{
		if (const auto* Coordinates = Cast<DMaterialExpressionTextureCoordinates>(Node.Get()))
			EXPECT_EQ(Coordinates->Channel.Constant, (std::vector<float>{1}));
		if (const auto* Sample = Cast<DMaterialExpressionTextureSampleParameter2D>(Node.Get()))
			EXPECT_TRUE(Sample->UV.Connection.IsConnected());
	}
	auto* Function = NewObject<DMaterialFunction>();
	TStrongObjectPtr<DMaterialGraph> FunctionEditorGraph(DMaterialGraph::Create(*Function));
	EXPECT_FALSE(FunctionEditorGraph->Paste(Payload, 0, 0, false));
	MarkAsGarbage(Function);
	MarkAsGarbage(Target);
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, TypedLayoutIncludesCallAndSurfaceDependenciesAndPreservesLabels)
{
	InitializeDObjectSystem();
	auto* Material = NewObject<DMaterial>();
	auto* Function = NewObject<DMaterialFunction>();
	auto* Base = NewObject<DMaterialExpressionMakeMaterialAttributes>();
	Base->Id = FGuid::NewGuid();
	auto* Constant = NewObject<DMaterialExpressionScalarConstant>();
	Constant->Id = FGuid::NewGuid(); Constant->Value = .7f;
	auto* Override = NewObject<DMaterialExpressionSetMaterialAttributes>();
	Override->Id = FGuid::NewGuid(); Override->Surface = {Base};
	Override->Attributes.push_back({EMaterialProperty::MP_Roughness, {Constant}});
	auto* Call = NewObject<DMaterialExpressionFunctionCall>();
	Call->Id = FGuid::NewGuid(); Call->Function = Function;
	const auto InputPort = Function->GetFunctionSignature().Inputs.front().Id;
	const auto OutputPort = Function->GetFunctionSignature().Outputs.front().Id;
	Call->FunctionInputs.push_back({InputPort, EMaterialProgramValueType::MaterialAttributes, {Override}});
	Call->FunctionOutputs.push_back({OutputPort, EMaterialProgramValueType::MaterialAttributes});
	const auto BaseId = Base->Id, ConstantId = Constant->Id, OverrideId = Override->Id, CallId = Call->Id;
	FMaterialRootInputs Outputs;
	Outputs.Attributes = {Call, 0, OutputPort}; Outputs.bUseMaterialAttributes = true;
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 4>{Call, Override, Base, Constant}, Outputs));
	ASSERT_TRUE(Material->SetMaterialGraphPresentation({.Nodes = {{ConstantId, 100, 100, "Retained label"}}}) != Durin::EMaterialGraphPresentationResult::Rejected);
	const auto Revision = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	TStrongObjectPtr<DMaterialGraph> EditorGraph(DMaterialGraph::Create(*Material));
	ASSERT_TRUE(EditorGraph->Layout({}));
	const auto Layout = Material->GetMaterialGraphPresentation();
	const auto Position = [&](FGuid Id) -> const FMaterialGraphNodePresentation& {
		return *std::ranges::find(Layout.Nodes, Id, &FMaterialGraphNodePresentation::NodeId);
	};
	EXPECT_LT(Position(BaseId).X, Position(OverrideId).X);
	EXPECT_LT(Position(ConstantId).X, Position(OverrideId).X);
	EXPECT_LT(Position(OverrideId).X, Position(CallId).X);
	EXPECT_LT(Position(CallId).X, Material->GetRootPosition().first);
	EXPECT_EQ(Position(ConstantId).DisplayName, "Retained label");
	const auto HistoryLength = Transactions->GetQueueLength();
	ASSERT_TRUE(EditorGraph->Layout({}));
	EXPECT_EQ(Transactions->GetQueueLength(), HistoryLength);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision);
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Material->GetMaterialGraphPresentation(), Layout);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision);
	Transactions->Reset();
	MarkAsGarbage(Material); MarkAsGarbage(Function); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, MaximumGraphLayoutIsDeterministicAndPresentationOnly)
{
	InitializeDObjectSystem();
	DMaterial* Material = NewObject<DMaterial>();
	ASSERT_NE(Material, nullptr);
	Testing::FTestMaterialExpressionGraph Graph;
	while (Graph.Expressions.size() < MaterialProgramMaxNodeCount)
		Graph.Expressions.emplace_back(Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>().Get());
	ASSERT_TRUE(Graph.Apply(*Material));
	const auto MaximumGraph = CaptureExpressions(*Material);
	const uint64 SemanticRevision =
		Material->GetMaterialCompileDebugInfo().AuthoredRevision;

	TStrongObjectPtr<DMaterialGraph> EditorGraph(DMaterialGraph::Create(*Material));
	ASSERT_TRUE(EditorGraph->Layout({}, false));
	EXPECT_EQ(Material->GetMaterialGraphPresentation().Nodes.size(),
		MaterialProgramMaxNodeCount);
	EXPECT_EQ(CaptureExpressions(*Material), MaximumGraph);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision,
		SemanticRevision);
	const FMaterialGraphPresentation FirstLayout =
		Material->GetMaterialGraphPresentation();
	const FMaterialGraphView LayoutView = Testing::CaptureGraphView(*EditorGraph);
	for (size_t A = 0; A < LayoutView.Nodes.size(); ++A)
		for (size_t B = A + 1; B < LayoutView.Nodes.size(); ++B)
		{
			const auto& PositionA = LayoutView.Nodes[A].Presentation;
			const auto& PositionB = LayoutView.Nodes[B].Presentation;
			const float HeightA = GraphNodeHeight(LayoutView.Nodes[A]);
			const float HeightB = GraphNodeHeight(LayoutView.Nodes[B]);
			EXPECT_FALSE(PositionA.X < PositionB.X + GraphNodeWidth(LayoutView.Nodes[B])
				&& PositionA.X + GraphNodeWidth(LayoutView.Nodes[A]) > PositionB.X
				&& PositionA.Y < PositionB.Y + HeightB
				&& PositionA.Y + HeightA > PositionB.Y);
		}
	EXPECT_TRUE(EditorGraph->Layout({}, false));
	EXPECT_EQ(Material->GetMaterialGraphPresentation(), FirstLayout);

	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, LayoutReducesDenseCrossingsAndAvoidsSelectedCollisions)
{
	InitializeDObjectSystem();
	DMaterial* Material = NewObject<DMaterial>();
	ASSERT_NE(Material, nullptr);
	Testing::FTestMaterialExpressionGraph Graph;
	std::array<FGuid, 8> Sources;
	std::array<FGuid, 8> Consumers;
	for (uint32 Index = 0; Index < Sources.size(); ++Index)
	{
		Sources[Index] = FGuid(100 + Index, 0, 0, 1);
		Consumers[Index] = FGuid(200 + Index, 0, 0, 1);
	}
	for (uint32 Index = 0; Index < Sources.size(); ++Index)
	{
		Graph.Expressions.emplace_back(Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>(Sources[Index]).Get());
	}
	for (uint32 Index = 0; Index < Sources.size(); ++Index)
	{
		auto Consumer = Testing::MakeGraphExpression<DMaterialExpressionSaturate>(Consumers[Index]);

		Consumer->Input = {Graph.Expressions[Sources.size() - Index - 1].Get()};
		Graph.Expressions.emplace_back(Consumer.Get());
	}
	auto Validation = Graph.Apply(*Material);
	ASSERT_TRUE(Validation);
	TStrongObjectPtr<DMaterialGraph> EditorGraph(DMaterialGraph::Create(*Material));
	ASSERT_TRUE(EditorGraph->Layout({}, false));
	const FMaterialGraphView View = Testing::CaptureGraphView(*EditorGraph);
	auto Y = [&](const FGuid& Id) {
		const FMaterialGraphNodeView* Node = FindViewNode(View, Id);
		EXPECT_NE(Node, nullptr);
		return Node ? Node->Presentation.Y : 0;
	};
	uint32 Crossings = 0;
	for (size_t A = 0; A < Sources.size(); ++A)
		for (size_t B = A + 1; B < Sources.size(); ++B)
			if (static_cast<int64>(Y(Sources[Sources.size() - A - 1])
				- Y(Sources[Sources.size() - B - 1]))
				* static_cast<int64>(Y(Consumers[A]) - Y(Consumers[B])) < 0)
				++Crossings;
	EXPECT_LE(Crossings, 2u);

	const FGuid Selected = Sources.front();
	const FGuid Fixed = Sources.back();
	const FMaterialGraphNodeView* SelectedView = FindViewNode(View, Selected);
	ASSERT_NE(SelectedView, nullptr);
	const FMaterialGraphNodePresentation Occupied{
		Fixed, SelectedView->Presentation.X, 0};
	ASSERT_TRUE(EditorGraph->MoveNodes(std::span(&Occupied, 1), false));
	ASSERT_TRUE(EditorGraph->Layout(std::span(&Selected, 1), false));
	const FMaterialGraphView Relayout = Testing::CaptureGraphView(*EditorGraph);
	const auto* RelayoutSelected = FindViewNode(Relayout, Selected);
	const auto* RelayoutFixed = FindViewNode(Relayout, Fixed);
	ASSERT_NE(RelayoutSelected, nullptr);
	ASSERT_NE(RelayoutFixed, nullptr);
	const float Height = GraphNodeHeight(*RelayoutSelected);
	const float Width = FMaterialGraphGeometry::GetMetrics().NodeWidth;
	EXPECT_FALSE(RelayoutSelected->Presentation.X < RelayoutFixed->Presentation.X + Width
		&& RelayoutSelected->Presentation.X + Width > RelayoutFixed->Presentation.X
		&& RelayoutSelected->Presentation.Y < RelayoutFixed->Presentation.Y + Height
		&& RelayoutSelected->Presentation.Y + Height > RelayoutFixed->Presentation.Y);

	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests,
	ClipboardPasteRemapsIdentityPreservesExternalLinksAndRejectsAtomically)
{
	InitializeDObjectSystem();
	DMaterial* Material = MakeExpandedGraphMaterial("ClipboardMaterial");
	ASSERT_NE(Material, nullptr);
	auto Constant = Testing::MakeGraphExpression<DMaterialExpressionVector3Constant>();
	Constant->Value = {.2f, .4f, .6f};
	auto Saturate = Testing::MakeGraphExpression<DMaterialExpressionSaturate>();

	Saturate->Input = {Constant.Get()};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_BaseColor) = {Saturate.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 2>{Constant.Get(), Saturate.Get()}, Outputs));
	TStrongObjectPtr<DMaterialGraph> MaterialEditorGraph(DMaterialGraph::Create(*Material));
	ASSERT_TRUE(MaterialEditorGraph->Layout({}, false));
	std::vector<FGuid> AllNodes;
	for (const auto& Node : Material->GetExpressionCollection().Expressions) AllNodes.push_back(Node->Id);
	FMaterialGraphClipboardPayload Payload;
	ASSERT_TRUE(MaterialEditorGraph->CopySelection(AllNodes, Payload));
	std::string CopyError;
	EXPECT_FALSE(MaterialEditorGraph->CopySelection({}, Payload, &CopyError));
	EXPECT_TRUE(CopyError.starts_with("The material graph copy selection is empty or exceeds the node bound."));
	EXPECT_TRUE(Payload.Nodes.empty());
	ASSERT_TRUE(MaterialEditorGraph->CopySelection(AllNodes, Payload, &CopyError));
	EXPECT_TRUE(CopyError.empty());
	ASSERT_EQ(Payload.Nodes.size(), AllNodes.size());
	EXPECT_TRUE(std::ranges::any_of(Payload.Nodes,
		[](const FMaterialGraphClipboardNode& Node) {
			return Node.RelativeX == 0;
		}));
	EXPECT_TRUE(std::ranges::any_of(Payload.Nodes,
		[](const FMaterialGraphClipboardNode& Node) {
			return Node.RelativeY == 0;
		}));

	const auto BeforeProgram = CaptureExpressions(*Material);
	const FMaterialGraphPresentation BeforePresentation =
		Material->GetMaterialGraphPresentation();
	const MIR::FNormalizationResult BeforeIdentity = Normalize(*Material);
	ASSERT_TRUE(BeforeIdentity);
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	auto InvalidPosition = Payload;
	InvalidPosition.Nodes.front().RelativeX = -1;
	const auto RejectedPosition = MaterialEditorGraph->Paste(InvalidPosition, 0, 0);
	ASSERT_FALSE(RejectedPosition);
	EXPECT_TRUE(RejectedPosition.error().Message.starts_with("The material graph clipboard contains an invalid relative position."));
	EXPECT_EQ(CaptureExpressions(*Material), BeforeProgram);
	EXPECT_EQ(Material->GetMaterialGraphPresentation(), BeforePresentation);
	EXPECT_FALSE(Transactions->CanUndo());
	const auto Pasted = MaterialEditorGraph->Paste(Payload, 1200, 400).transform(Testing::NodeIds);
	ASSERT_TRUE(Pasted) << FormatMaterialGraphCommandResult(Pasted);
	ASSERT_EQ(Pasted->size(), Payload.Nodes.size());
	std::unordered_set<FGuid> OriginalIds(AllNodes.begin(), AllNodes.end());
	for (const FGuid& Id : Pasted.value())
		EXPECT_FALSE(OriginalIds.contains(Id));
	const MIR::FNormalizationResult AfterIdentity = Normalize(*Material);
	ASSERT_TRUE(AfterIdentity);
	EXPECT_EQ(AfterIdentity.CanonicalBytes, BeforeIdentity.CanonicalBytes);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), BeforeProgram);
	EXPECT_EQ(Material->GetMaterialGraphPresentation(), BeforePresentation);
	ASSERT_TRUE(Transactions->Redo());

	FMaterialGraphClipboardPayload UnknownVersion = Payload;
	UnknownVersion.SchemaVersion = 99;
	const auto BeforeRejected = CaptureExpressions(*Material);
	const auto QueueLength = Transactions->GetQueueLength();
	ASSERT_GE(Transactions->Begin("Graph", "Move and reject paste"), 0);
	const auto Nested = Testing::CreateGraphConstant(*MaterialEditorGraph, .3f, 0, 0, true);
	ASSERT_TRUE(Nested);
	const auto Rejected = MaterialEditorGraph->Paste(UnknownVersion, 0, 0);
	ASSERT_EQ(Transactions->End(), 1);
	EXPECT_EQ(Transactions->GetQueueLength(), QueueLength + 1);
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_FALSE(Rejected);
	EXPECT_EQ(Rejected.error().GetStatus(), EMaterialGraphCommandStatus::Rejected);
	EXPECT_TRUE(Rejected.error().Message.starts_with("The material graph clipboard schema version is unsupported."));
	EXPECT_EQ(CaptureExpressions(*Material), BeforeRejected);

	const auto* Dependent = FindExpression<DMaterialExpressionSaturate>(*Material, Saturate->Id);
	ASSERT_NE(Dependent, nullptr);
	const FGuid DependentId = Dependent->Id;
	const auto ExternalInput = Dependent->Input;
	FMaterialGraphClipboardPayload Partial;
	ASSERT_TRUE(MaterialEditorGraph->CopySelection(std::span(&DependentId, 1), Partial));
	ASSERT_EQ(Partial.Nodes.size(), 1u);
	const auto* CopiedExpression = Cast<DMaterialExpressionSaturate>(Partial.Nodes.front().Expression.Get());
	ASSERT_NE(CopiedExpression, nullptr);
	EXPECT_EQ(CopiedExpression->Input, ExternalInput);
	const auto PartialPaste = MaterialEditorGraph->Paste(Partial, 0, 0).transform(Testing::NodeIds);
	ASSERT_TRUE(PartialPaste) << FormatMaterialGraphCommandResult(PartialPaste);
	ASSERT_EQ(PartialPaste->size(), 1u);
	const auto* PastedDependent = FindExpression<DMaterialExpressionSaturate>(*Material, PartialPaste->front());
	ASSERT_NE(PastedDependent, nullptr);
	EXPECT_EQ(PastedDependent->Input, ExternalInput);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), BeforeRejected);

	const auto StandaloneCreated = Testing::CreateGraphConstant(*DMaterialGraph::Create(*Material), 0.75f, 80, 120, true);
	ASSERT_TRUE(StandaloneCreated);
	const FGuid StandaloneId = StandaloneCreated.value();
	const auto Duplicated = MaterialEditorGraph->DuplicateNodes(std::span(&StandaloneId, 1), 40, 40).transform(Testing::NodeIds);
	ASSERT_TRUE(Duplicated) << FormatMaterialGraphCommandResult(Duplicated);
	ASSERT_EQ(Duplicated->size(), 1u);
	EXPECT_NE(Duplicated->front(), StandaloneId);
	FMaterialGraphClipboardPayload CutPayload;
	const FMaterialGraphCommandResult Cut = MaterialEditorGraph->CutSelection(std::span(&StandaloneId, 1), CutPayload);
	ASSERT_TRUE(Cut) << FormatMaterialGraphCommandResult(Cut);
	ASSERT_EQ(CutPayload.Nodes.size(), 1u);
	EXPECT_EQ(CutPayload.Nodes.front().Expression->Id, StandaloneId);
	EXPECT_EQ(FindViewNode(Testing::CaptureGraphView(*MaterialEditorGraph), StandaloneId),
		nullptr);
	ASSERT_TRUE(Transactions->Undo());
	const FMaterialGraphView RestoredCut = Testing::CaptureGraphView(*MaterialEditorGraph);
	EXPECT_NE(FindViewNode(RestoredCut, StandaloneId), nullptr);
	Transactions->Reset();
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, CrossGraphPasteUsesExpressionObjectsAndReplaysOutputSlots)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> MaterialGraph(DMaterialGraph::Create(*Material));
	TStrongObjectPtr<DMaterialGraph> FunctionGraph(DMaterialGraph::Create(*Function));
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	constexpr auto Slot = static_cast<int32>(EMaterialProperty::MP_Roughness);
	for (auto* From : {MaterialGraph.Get(), FunctionGraph.Get()})
	{
		auto* To = From == MaterialGraph.Get() ? FunctionGraph.Get() : MaterialGraph.Get();
		auto Attributes = Testing::MakeGraphExpression<DMaterialExpressionGetMaterialAttributes>();
		const auto Added = From->CreateExpression(*Attributes, 0, 0, false).transform(Testing::GraphNodeId);
		ASSERT_TRUE(Added);
		auto* Original = From->FindNode(Added.value())->GetMaterialExpression();
		auto Saturate = Testing::MakeGraphExpression<DMaterialExpressionSaturate>();
		Saturate->Input.Connect(Slot, Original);
		const auto Consumer = From->CreateExpression(*Saturate, 300, 0, false).transform(Testing::GraphNodeId);
		ASSERT_TRUE(Consumer);
		FMaterialGraphClipboardPayload Payload;
		const std::array Selection{Original->Id, Consumer.value()};
		ASSERT_TRUE(From->CopySelection(Selection, Payload));
		ASSERT_EQ(Payload.Nodes.size(), 2u);
		const size_t Upstream = Payload.Nodes[0].Expression->Id == Original->Id ? 0 : 1;
		const size_t Downstream = 1 - Upstream;
		auto* SnapshotConsumer = Cast<DMaterialExpressionSaturate>(Payload.Nodes[Downstream].Expression.Get());
		ASSERT_TRUE(SnapshotConsumer);
		auto& Link = SnapshotConsumer->Input;
		auto* Snapshot = Payload.Nodes[Upstream].Expression.Get();
		ASSERT_NE(Original, Snapshot);
		ASSERT_EQ(Link.Expression.Get(), Snapshot);
		ASSERT_EQ(Link.OutputIndex, Slot);
		const auto Before = To->GetNodes().size();
		// The source asset and its snapshot have the same node GUID but are different endpoints.
		Link.Expression = Original;
		EXPECT_FALSE(To->Paste(Payload, 600, 0));
		EXPECT_EQ(To->GetNodes().size(), Before);
		EXPECT_FALSE(Transactions->Undo());
		Link.Expression = Snapshot;
		ASSERT_TRUE(From->RemoveNodes(Selection, false));
		const auto Pasted = To->Paste(Payload, 600, 0).transform(Testing::NodeIds);
		ASSERT_TRUE(Pasted) << FormatMaterialGraphCommandResult(Pasted);
		ASSERT_EQ(Pasted->size(), 2u);
		const auto Check = [&] {
			const auto* SourceNode = To->FindNode(Pasted.value()[Upstream]);
			const auto* TargetNode = To->FindNode(Pasted.value()[Downstream]);
			ASSERT_TRUE(SourceNode && TargetNode);
			const auto* Target = Cast<DMaterialExpressionSaturate>(TargetNode->GetMaterialExpression());
			ASSERT_TRUE(Target);
			EXPECT_NE(Target->Input.Expression.Get(), Snapshot);
			EXPECT_EQ(Target->Input.Expression.Get(), SourceNode->GetMaterialExpression());
			EXPECT_EQ(Target->Input.OutputIndex, Slot);
			const auto* InputPin = TargetNode->GetInputPin(0);
			ASSERT_TRUE(InputPin);
			ASSERT_EQ(InputPin->LinkedTo.size(), 1u);
			EXPECT_EQ(InputPin->LinkedTo[0]->GetOwningNode(), SourceNode);
			EXPECT_EQ(InputPin->LinkedTo[0]->SourceIndex, Slot);
		};
		Check();
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(To->GetNodes().size(), Before);
		ASSERT_TRUE(Transactions->Redo());
		Check();
		EXPECT_EQ(Link.Expression.Get(), Snapshot);
		Transactions->Reset();
	}
}

TEST(FMaterialGraphOperationsTests, FunctionClipboardRetainsDependenciesAndRemapsCompleteLinks)
{
	InitializeDObjectSystem();
	auto* Function = NewObject<DMaterialFunction>();
	auto* Source = NewObject<DMaterial>();
	auto* Target = NewObject<DMaterial>();
	FStrongObjectPtr RetainedTarget(Target);
	Source->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	Target->SetEditCompileMode(EMaterialEditCompileMode::Manual);

	TStrongObjectPtr<DMaterialGraph> SourceDocumentAuthoringGraph(DMaterialGraph::Create(*Source));
	const auto Call = SourceDocumentAuthoringGraph->InsertFunctionCall(*Function, 0, 0, false).transform(Testing::GraphNodeId);
	ASSERT_TRUE(Call);
	const auto OutputId = Function->GetFunctionSignature().Outputs[0].Id;
	ASSERT_TRUE(Testing::WriteConnection(Source, EMaterialProperty::MP_MaterialAttributes, FMaterialProgramLink{Call.value(), 0, OutputId}, true, false));
	FMaterialGraphClipboardPayload Payload;
	ASSERT_TRUE(SourceDocumentAuthoringGraph->CopySelection(std::array{Call.value()}, Payload));
	ASSERT_EQ(Payload.Nodes.size(), 1u);
	ASSERT_NE(Cast<DMaterialExpressionFunctionCall>(Payload.Nodes.front().Expression.Get()), nullptr);
	TWeakObjectPtr<DMaterialFunction> WeakFunction(Function);
	MarkAsGarbage(Source);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(WeakFunction.IsValid());
	EXPECT_FALSE(Payload.SourceRoot.IsValid());
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const auto Before = CaptureExpressions(*Target);
	TStrongObjectPtr<DMaterialGraph> TargetEditorGraph(DMaterialGraph::Create(*Target));
	const auto Pasted = TargetEditorGraph->Paste(Payload, 100, 100, true).transform(Testing::NodeIds);
	ASSERT_TRUE(Pasted) << FormatMaterialGraphCommandResult(Pasted);
	EXPECT_NE(Pasted.value()[0], Call.value());
	EXPECT_EQ(Target->GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes)->GetOutputId(), OutputId);
	EXPECT_EQ(Target->GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes)->GetExpressionId(), Pasted.value()[0]);
	const auto* PastedCall = FindExpression<DMaterialExpressionFunctionCall>(*Target, Pasted.value()[0]);
	ASSERT_NE(PastedCall, nullptr); EXPECT_EQ(PastedCall->Function.Get(), WeakFunction.Get());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Target), Before);
	EXPECT_EQ(Target->GetExpressionCollection().Expressions.size(), 0u);
	ASSERT_TRUE(Transactions->Redo());
	const auto FunctionBefore = CaptureExpressions(*WeakFunction.Get());
	TStrongObjectPtr<DMaterialGraph> WeakFunctionEditorGraph(DMaterialGraph::Create(*WeakFunction.Get()));
	EXPECT_FALSE(WeakFunctionEditorGraph->Paste(Payload, 0, 0, false));
	EXPECT_EQ(CaptureExpressions(*WeakFunction.Get()), FunctionBefore);
	Transactions->Reset();
	Payload = {};
	RetainedTarget.Reset();
	MarkAsGarbage(Target);
	MarkAsGarbage(WeakFunction.Get());
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, FunctionClipboardCopiesPortsAndSurfaceBindingsAtomically)
{
	InitializeDObjectSystem();
	auto* Source = NewObject<DMaterialFunction>();
	auto* Target = NewObject<DMaterialFunction>();
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Source));
	FMaterialFunctionPort Value{.Name = "Amount", .Default = {.Kind = EMaterialFunctionDefaultKind::Numeric}};
	const auto Input = AuthoringGraph->AddPort(false, Value, {}, 0, 0, false).transform(Testing::GraphNodeId);
	ASSERT_TRUE(Input);
	const auto OriginalInputId = Source->GetFunctionSignature().Inputs.back().Id;
	ASSERT_TRUE(AuthoringGraph->AddPort(false, {.Name = "Follow", .Default = {.Kind = EMaterialFunctionDefaultKind::Input, .InputId = OriginalInputId}}, {}, 0, 0, false));
	const auto SurfaceId = Source->GetExpressionCollection().Expressions.front()->Id;
	auto SetExpression = Testing::MakeGraphExpression<DMaterialExpressionSetMaterialAttributes>();
	SetExpression->Surface = {Source->GetExpressionCollection().Expressions.front().Get()};
	SetExpression->Attributes = {{EMaterialProperty::MP_Metallic, {FindMaterialExpression(Source->GetExpressionCollection().Expressions, Input.value())}}};
	const auto Set = AuthoringGraph->CreateExpression(*SetExpression.Get(), 0, 0, false).transform(Testing::GraphNodeId);
	ASSERT_TRUE(Set);
	ASSERT_TRUE(AuthoringGraph->AddPort(true, {.Type = EMaterialProgramValueType::MaterialAttributes, .Name = "Modified"}, {Set.value()}, 0, 0, false));
	std::vector<FGuid> Selection;
	for (const auto& Node : Source->GetExpressionCollection().Expressions) Selection.push_back(Node->Id);
	FMaterialGraphClipboardPayload Payload;
	ASSERT_TRUE(AuthoringGraph->CopySelection(Selection, Payload));
	const auto Before = CaptureExpressions(*Target);
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	TStrongObjectPtr<DMaterialGraph> TargetEditorGraph(DMaterialGraph::Create(*Target));
	const auto Pasted = TargetEditorGraph->Paste(Payload, 400, 100, true).transform(Testing::NodeIds);
	ASSERT_TRUE(Pasted) << FormatMaterialGraphCommandResult(Pasted);
	const auto& Graph = CaptureExpressions(*Target);
	EXPECT_EQ(Graph.Signature.Inputs.size(), 4u);
	const auto Follow = std::ranges::find(Graph.Signature.Inputs, std::string("Follow"), &FMaterialFunctionPort::Name);
	ASSERT_NE(Follow, Graph.Signature.Inputs.end());
	EXPECT_NE(Follow->Default.InputId, OriginalInputId);
	EXPECT_NE(std::ranges::find(Graph.Signature.Inputs, Follow->Default.InputId, &FMaterialFunctionPort::Id), Graph.Signature.Inputs.end());
	EXPECT_EQ(Graph.Signature.Outputs.size(), 3u);
	std::unordered_set<FGuid> NewIds(Pasted.value().begin(), Pasted.value().end());
	for (const auto& Node : Graph.Expressions)
		if (NewIds.contains(Node->Id))
			VisitMaterialExpressionInputs(*Node.Get(), [&](uint32, FMaterialExpressionInput& Link) {
				if (Link.IsConnected()) EXPECT_TRUE(NewIds.contains(Link.GetExpressionId()));
			});
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Target), Before);
	ASSERT_TRUE(Transactions->Redo());
	FMaterialGraphClipboardPayload Cut;
	ASSERT_TRUE(TargetEditorGraph->CutSelection(Pasted.value(), Cut, true));
	EXPECT_EQ(CaptureExpressions(*Target), Before);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Target->GetFunctionSignature().Outputs.size(), 3u);
	Transactions->Reset();
	MarkAsGarbage(Source); MarkAsGarbage(Target); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests,
	MovePreviewRejectsSemanticChangesAndRestoresOnlyItsPositions)
{
	InitializeDObjectSystem();
	DMaterial* Material = NewObject<DMaterial>();
	ASSERT_NE(Material, nullptr);

	const auto Created = Testing::CreateGraphConstant(*DMaterialGraph::Create(*Material), 0.f, 40, 80);
	ASSERT_TRUE(Created) << FormatMaterialGraphCommandResult(Created);

	const FGuid NodeId = Created.value();

	FMaterialGraphMoveSession MoveSession;
	TStrongObjectPtr<DMaterialGraph> EditorGraph(DMaterialGraph::Create(*Material));
	ASSERT_TRUE(MoveSession.Begin(*EditorGraph, std::span(&NodeId, 1)));
	const FMaterialGraphNodePresentation Preview{NodeId, 400, 240};
	ASSERT_TRUE(MoveSession.Apply(std::span(&Preview, 1)));

	auto Validation = GraphEditInternals::WriteInputDefault(Material, EMaterialProperty::MP_Roughness, {.Kind = EMaterialInputDefaultKind::Literal, .Type = EMaterialProgramValueType::Float, .Literal = {.X = .37f}}, false);
	ASSERT_TRUE(Validation);
	const uint64 SemanticRevision =
		Material->GetMaterialCompileDebugInfo().AuthoredRevision;

	const FMaterialGraphNodePresentation StalePreview{NodeId, 640, 360};
	EXPECT_FALSE(MoveSession.Apply(std::span(&StalePreview, 1)));
	EXPECT_FALSE(MoveSession.IsActive());
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision,
		SemanticRevision);
	EXPECT_FLOAT_EQ(Material->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Constant[0],
		0.37f);
	const FMaterialGraphView RestoredView =
		Testing::CaptureGraphView(*EditorGraph);
	const FMaterialGraphNodeView* Restored = FindViewNode(RestoredView, NodeId);
	ASSERT_NE(Restored, nullptr);
	EXPECT_EQ(Restored->Presentation.X, 40);
	EXPECT_EQ(Restored->Presentation.Y, 80);

	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, ForeignClipboardOwnsLocalDeclarationsAndRejectsConflictsAtomically)
{
	InitializeDObjectSystem();
	DMaterial* Source = NewObject<DMaterial>();
	DMaterial* Target = NewObject<DMaterial>();
	FMaterialParameterDefinition Definition;
	Definition.Id = FGuid::NewGuid();
	Definition.Name = "LayerTint";
	Definition.DisplayName = "Layer Tint";
	Definition.Type = EMaterialParameterType::Vector4;
	Definition.Value = FMaterialParameterValue::MakeVector4({1, 2, 3, 4});
	auto Node = Testing::MakeGraphExpression<DMaterialExpressionVector4Parameter>();
	Node->Metadata.Id = Definition.Id; Node->Metadata.Name = Definition.Name;
	Node->Metadata.DisplayName = Definition.DisplayName;
	Node->DefaultValue = Definition.Value.GetVector4();
	auto Shared = Testing::MakeGraphExpression<DMaterialExpressionVector4Parameter>();
	Shared->Metadata = Node->Metadata;
	Shared->DefaultValue = Node->DefaultValue;
	ASSERT_TRUE(Source->SetMaterialExpressions(std::array<DMaterialExpression*, 2>{Node.Get(), Shared.Get()}, {}));
	TStrongObjectPtr<DMaterialGraph> SourceEditorGraph(DMaterialGraph::Create(*Source));
	ASSERT_TRUE(SourceEditorGraph->Layout({}, false));
	ASSERT_TRUE(Target->SetMaterialExpressions({}, {}));
	FMaterialGraphClipboardPayload Payload;
	ASSERT_TRUE(SourceEditorGraph->CopySelection(std::array{Node->Id, Shared->Id}, Payload));
	ASSERT_EQ(Payload.Nodes.size(), 2u);
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const auto BeforeRevision = Target->GetMaterialCompileDebugInfo().AuthoredRevision;
	TStrongObjectPtr<DMaterialGraph> TargetEditorGraph(DMaterialGraph::Create(*Target));
	const auto Pasted = TargetEditorGraph->Paste(Payload, 300, 200);
	ASSERT_TRUE(Pasted) << FormatMaterialGraphCommandResult(Pasted);
	ASSERT_EQ(Target->GetParameterDefinitions().size(), 1u);
	const auto LocalId = Target->GetParameterDefinitions().front().Id;
	EXPECT_NE(LocalId, Definition.Id);
	ASSERT_EQ(Target->GetExpressionCollection().Expressions.size(), 2u);
	for (const auto& Expression : Target->GetExpressionCollection().Expressions)
	{
		const auto* Parameter = Cast<DMaterialExpressionVector4Parameter>(Expression.Get());
		ASSERT_NE(Parameter, nullptr);
		EXPECT_EQ(Parameter->Metadata.Id, LocalId);
	}
	EXPECT_EQ(Target->GetMaterialCompileDebugInfo().AuthoredRevision, BeforeRevision + 1);
	const auto AfterPresentation = Target->GetMaterialGraphPresentation();
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_TRUE(Target->GetParameterDefinitions().empty());
	EXPECT_EQ(Target->GetExpressionCollection().Expressions.size(), 0u);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Target->GetParameterDefinitions().front().Id, LocalId);
	EXPECT_EQ(Target->GetMaterialGraphPresentation(), AfterPresentation);
	const FVector4 LocalDefault{4, 3, 2, 1};
	ASSERT_TRUE(Target->SetParameterValueByInfo(Target->GetParameterDefinitions().front().GetParameterInfo(),
		FMaterialParameterValue::MakeVector4(LocalDefault)));
	ASSERT_TRUE(TargetEditorGraph->Paste(Payload, 600, 200, false));
	EXPECT_EQ(Target->GetParameterDefinitions().size(), 1u);
	ASSERT_EQ(Target->GetExpressionCollection().Expressions.size(), 4u);
	for (const auto& Expression : Target->GetExpressionCollection().Expressions)
	{
		const auto* Parameter = Cast<DMaterialExpressionVector4Parameter>(Expression.Get());
		ASSERT_NE(Parameter, nullptr);
		EXPECT_EQ(Parameter->Metadata.Id, LocalId);
		EXPECT_EQ(Parameter->DefaultValue, LocalDefault);
	}

	const auto BeforeProgram = CaptureExpressions(*Target);
	const auto BeforePresentation = Target->GetMaterialGraphPresentation();
	const auto Revision = Target->GetMaterialCompileDebugInfo().AuthoredRevision;
	Cast<DMaterialExpressionParameter>(Payload.Nodes.front().Expression.Get())->Metadata.Name = {};
	EXPECT_FALSE(TargetEditorGraph->Paste(Payload, 0, 0, false));
	EXPECT_EQ(CaptureExpressions(*Target), BeforeProgram);
	EXPECT_EQ(Target->GetMaterialGraphPresentation(), BeforePresentation);
	EXPECT_EQ(Target->GetMaterialCompileDebugInfo().AuthoredRevision, Revision);
	Cast<DMaterialExpressionParameter>(Payload.Nodes.front().Expression.Get())->Metadata = {};
	EXPECT_FALSE(TargetEditorGraph->Paste(Payload, 0, 0, false));
	EXPECT_EQ(CaptureExpressions(*Target), BeforeProgram);
	MarkAsGarbage(Source);
	MarkAsGarbage(Target);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, SameRootClipboardCreatesIndependentSnapshotOwners)
{
	InitializeDObjectSystem();
	DMaterial* Material = NewObject<DMaterial>();
	FMaterialParameterDefinition Definition;
	Definition.Id = FGuid::NewGuid();
	Definition.Name = "Amount";
	Definition.DisplayName = "Amount";
	auto Node = Testing::MakeGraphExpression<DMaterialExpressionScalarParameter>();
	Node->Metadata.Id = Definition.Id; Node->Metadata.Name = Definition.Name;
	Node->Metadata.DisplayName = Definition.DisplayName;
	Node->DefaultValue = Definition.Value.GetScalar();
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Node.Get()}, {}));
	TStrongObjectPtr<DMaterialGraph> MaterialEditorGraph(DMaterialGraph::Create(*Material));
	ASSERT_TRUE(MaterialEditorGraph->Layout({}, false));
	FMaterialGraphClipboardPayload Payload;
	ASSERT_TRUE(MaterialEditorGraph->CopySelection(std::span(&Node->Id, 1), Payload));
	ASSERT_TRUE(MaterialEditing::RenameParameter(*Material, Definition.Id, "RenamedAmount", false));
	ASSERT_TRUE(MaterialEditorGraph->Paste(Payload, 400, 0, false));
	EXPECT_NE(Cast<DMaterialExpressionParameter>(Material->GetExpressionCollection().Expressions.back().Get())->Metadata.Id, Definition.Id);
	EXPECT_EQ(Cast<DMaterialExpressionParameter>(Material->GetExpressionCollection().Expressions.back().Get())->Metadata.Name, Definition.Name);
	EXPECT_EQ(Material->GetParameterDefinitions().size(), 2u);
	ASSERT_TRUE(Material->SetMaterialExpressions({}, {}));
	EXPECT_TRUE(MaterialEditorGraph->Paste(Payload, 400, 0, false));
	EXPECT_EQ(Material->GetParameterDefinitions().size(), 1u);
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, ClipboardRetainsTextureDefaultsAfterSourceCollection)
{
	InitializeDObjectSystem();
	DMaterial* Source = NewObject<DMaterial>();
	DTexture2D* Texture = NewObject<DTexture2D>();
	TWeakObjectPtr<DTexture2D> WeakTexture(Texture);
	FMaterialParameterDefinition Definition;
	Definition.Id = FGuid::NewGuid();
	Definition.Name = "LayerTexture";
	Definition.Type = EMaterialParameterType::Texture;
	Definition.Value = FMaterialParameterValue::MakeTexture(Texture);
	auto Node = Testing::MakeGraphExpression<DMaterialExpressionTextureParameter>();
	Node->Metadata.Id = Definition.Id; Node->Metadata.Name = Definition.Name;
	Node->Metadata.DisplayName = Definition.DisplayName;
	Node->DefaultValue = Definition.Value.GetTexture();
	ASSERT_TRUE(Source->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Node.Get()}, {}));
	TStrongObjectPtr<DMaterialGraph> SourceEditorGraph(DMaterialGraph::Create(*Source));
	ASSERT_TRUE(SourceEditorGraph->Layout({}, false));
	FMaterialGraphClipboardPayload Payload;
	ASSERT_TRUE(SourceEditorGraph->CopySelection(std::span(&Node->Id, 1), Payload));
	Node.Reset();
	MarkAsGarbage(Source);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_NE(WeakTexture.Get(), nullptr);
	EXPECT_EQ(Payload.SourceRoot.Get(), nullptr);
	DMaterial* Target = NewObject<DMaterial>();
	ASSERT_TRUE(Target->SetMaterialExpressions({}, {}));
	TStrongObjectPtr<DMaterialGraph> TargetEditorGraph(DMaterialGraph::Create(*Target));
	ASSERT_TRUE(TargetEditorGraph->Paste(Payload, 0, 0, false));
	EXPECT_EQ(Target->GetParameterDefinitions().front().Value.GetTexture().Texture.Get(), WeakTexture.Get());
	MarkAsGarbage(Target);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_NE(WeakTexture.Get(), nullptr);
	Payload = {};
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(WeakTexture.Get(), nullptr);
}

TEST(FMaterialGraphOperationsTests, SharedMoveDraftPreservesIndependentPresentationEdits)
{
	InitializeDObjectSystem();
	for (const bool bFunction : {false, true})
	{
		SCOPED_TRACE(bFunction);
		TStrongObjectPtr<DObject> Owner(bFunction ? static_cast<DObject*>(NewObject<DMaterialFunction>())
			: static_cast<DObject*>(NewObject<DMaterial>()));

		TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Owner.Get()));
		const auto Created = Testing::CreateGraphConstant(*AuthoringGraph, .5f, 40, 80);
		const auto Other = Testing::CreateGraphConstant(*AuthoringGraph, .7f, 200, 80);
		ASSERT_TRUE(Created); ASSERT_TRUE(Other);
		const auto Id = Created.value(), OtherId = Other.value();
		const auto SemanticRevision = [&]() -> uint64 {
			if (const auto* Material = Cast<DMaterial>(Owner.Get())) return Material->GetMaterialCompileDebugInfo().AuthoredRevision;
			return Cast<DMaterialFunction>(Owner.Get())->GetFunctionRevision();
		};
		const auto Revision = SemanticRevision();
		const auto Read = [&] { return GraphEditInternals::ReadGraphPresentation(*Owner.Get()); };
		const auto Write = [&](FMaterialGraphPresentation P) {
			ASSERT_NE(GraphEditInternals::WriteGraphPresentation(*Owner.Get(), std::move(P)), EMaterialGraphPresentationResult::Rejected);
		};
		auto Initial = Read();
		std::ranges::find(Initial.Nodes, Id, &FMaterialGraphNodePresentation::NodeId)->DisplayName = "Original";
		Write(Initial);
		Durin::Tests::FTestEditorTransactorOwner Transactions;
		FMaterialGraphMoveSession Move;
		ASSERT_TRUE(Move.Begin(*AuthoringGraph, std::array{Id}, Transactions.Get()));
		ASSERT_TRUE(Move.Apply(std::array{FMaterialGraphNodePresentation{Id, 400, 240, "Ignored"}}));
		EXPECT_EQ(Read(), Initial); // Preview cannot dirty or publish the owner.
		EXPECT_EQ((Transactions->GetQueueLength() - Transactions->GetUndoCount()), 0u);
		auto External = Read();
		std::ranges::find(External.Nodes, Id, &FMaterialGraphNodePresentation::NodeId)->DisplayName = "Renamed";
		std::ranges::find(External.Nodes, OtherId, &FMaterialGraphNodePresentation::NodeId)->X = 900;
		Write(External);
		Move.Cancel();
		EXPECT_EQ(Read(), External);
		ASSERT_TRUE(Move.Begin(*AuthoringGraph, std::array{Id}, Transactions.Get()));
		ASSERT_TRUE(Move.Apply(std::array{FMaterialGraphNodePresentation{Id, 400, 240}}));
		ASSERT_TRUE(Move.Commit());
		EXPECT_EQ((Transactions->GetQueueLength() - Transactions->GetUndoCount()), 1u);
		ASSERT_NE(Transactions->GetTransaction(0), nullptr);
		EXPECT_EQ(Transactions->GetTransaction(0)->GetRecordCount(), 1u);
		EXPECT_EQ(AuthoringGraph->FindNode(Id)->GetView().Presentation.DisplayName, "Renamed");
		auto Later = Read();
		std::ranges::find(Later.Nodes, Id, &FMaterialGraphNodePresentation::NodeId)->DisplayName = "After move";
		std::ranges::find(Later.Nodes, OtherId, &FMaterialGraphNodePresentation::NodeId)->X = 1100;
		Write(Later);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(AuthoringGraph->FindNode(Id)->GetView().Presentation.X, 40);
		// Replay restores the moved expression's baseline and leaves the other expression alone.
		EXPECT_EQ(AuthoringGraph->FindNode(Id)->GetView().Presentation.DisplayName, "Renamed");
		EXPECT_EQ(AuthoringGraph->FindNode(OtherId)->GetView().Presentation.X, 1100);
		EXPECT_EQ(SemanticRevision(), Revision);
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_EQ(Read(), Later);
		EXPECT_EQ(SemanticRevision(), Revision);
		Transactions->Reset();
		ASSERT_TRUE(Move.Begin(*AuthoringGraph, std::array{Id}, Transactions.Get()));
		ASSERT_TRUE(Move.Apply(std::array{FMaterialGraphNodePresentation{Id, 400, 240}}));
		ASSERT_TRUE(Move.Commit());
		EXPECT_EQ((Transactions->GetQueueLength() - Transactions->GetUndoCount()), 0u);
		// Direct position commands must also ignore the presentation label argument.
		const std::array Positions{
			FMaterialGraphNodePresentation{Id, 450, 240, "Ignored"}, AuthoringGraph->FindNode(OtherId)->GetView().Presentation};
		ASSERT_TRUE(AuthoringGraph->MoveNodes(Positions));
		const auto HistoryLength = Transactions->GetQueueLength();
		ASSERT_TRUE(AuthoringGraph->MoveNodes(Positions));
		EXPECT_EQ(Transactions->GetQueueLength(), HistoryLength);

		EXPECT_EQ(AuthoringGraph->FindNode(Id)->GetView().Presentation.DisplayName, "After move");
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(Read(), Later);

		Transactions->Reset();
		ASSERT_TRUE(Move.Begin(*AuthoringGraph, std::array{Id, OtherId}, Transactions.Get()));
		const std::array GroupPositions{FMaterialGraphNodePresentation{Id, 700, 240},
			FMaterialGraphNodePresentation{OtherId, 1300, 80}};
		ASSERT_TRUE(Move.Apply(GroupPositions));
		EXPECT_EQ(Read(), Later);
		ASSERT_TRUE(Move.Commit());
		ASSERT_EQ(Transactions->GetQueueLength(), 1u);
		EXPECT_EQ(Transactions->GetTransaction(0)->GetRecordCount(), 2u);
		EXPECT_EQ(AuthoringGraph->FindNode(Id)->GetView().Presentation.X, 700);
		EXPECT_EQ(AuthoringGraph->FindNode(OtherId)->GetView().Presentation.X, 1300);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(Read(), Later);
		EXPECT_EQ(SemanticRevision(), Revision);
	}
}

TEST(FMaterialGraphOperationsTests, SharedMoveRejectsInvalidDraftsAndStaleOwners)
{
	InitializeDObjectSystem();
	for (const bool bFunction : {false, true})
	{
		SCOPED_TRACE(bFunction);
		TStrongObjectPtr<DObject> Owner(bFunction ? static_cast<DObject*>(NewObject<DMaterialFunction>())
			: static_cast<DObject*>(NewObject<DMaterial>()));

		TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Owner.Get()));
		const auto Created = Testing::CreateGraphConstant(*AuthoringGraph, .5f, 40, 80);
		ASSERT_TRUE(Created);
		const auto Id = Created.value();
		Durin::Tests::FTestEditorTransactorOwner Transactions;
		FMaterialGraphMoveSession Move;
		ASSERT_TRUE(Move.Begin(*AuthoringGraph, std::array{Id}, Transactions.Get()));
		const FMaterialGraphNodePresentation Position{Id, 400, 240};
		ASSERT_TRUE(Move.Apply(std::array{Position}));
		const auto Duplicate = Move.Apply(std::array{Position, Position});
		ASSERT_FALSE(Duplicate);
		EXPECT_EQ(Duplicate.error().find("The graph move preview contains a duplicate node GUID."), 0u);
		const auto OutsideId = FGuid::NewGuid();
		const auto Outside = Move.Apply(std::array{FMaterialGraphNodePresentation{OutsideId, 0, 0}});
		ASSERT_FALSE(Outside);
		EXPECT_EQ(Outside.error().find("The graph move preview addresses a node outside the selection."), 0u);
		const auto Coordinate = Move.Apply(std::array{FMaterialGraphNodePresentation{Id, MaterialGraphPresentationCoordinateLimit + 1, 0}});
		ASSERT_FALSE(Coordinate);
		EXPECT_EQ(Coordinate.error().find("The graph move preview is outside the supported coordinate range."), 0u);
		ASSERT_EQ(Move.GetPositions().size(), 1u);
		EXPECT_EQ(Move.GetPositions().front().X, 400);
		ASSERT_TRUE(AuthoringGraph->FindNode(Id)->SetConstantValue(FMaterialParameterValue::MakeScalar(.8f), false));
		const auto Stale = Move.Commit();
		ASSERT_FALSE(Stale);
		EXPECT_EQ(Stale.error().find("The graph changed semantically during the move."), 0u);
		EXPECT_FALSE(Move.IsActive());
		EXPECT_EQ((Transactions->GetQueueLength() - Transactions->GetUndoCount()), 0u);
		EXPECT_EQ(AuthoringGraph->FindNode(Id)->GetView().Presentation.X, 40);
		// A node without an authored presentation can still be moved and undone.
		auto P = GraphEditInternals::ReadGraphPresentation(*Owner.Get());
		std::erase_if(P.Nodes, [&](const auto& N) { return N.NodeId == Id; });
		ASSERT_NE(GraphEditInternals::WriteGraphPresentation(*Owner.Get(), P), EMaterialGraphPresentationResult::Rejected);
		const auto Fallback = AuthoringGraph->FindNode(Id)->GetView().Presentation;
		EXPECT_TRUE(AuthoringGraph->MoveNodes(std::array{Fallback}));
		EXPECT_EQ(GraphEditInternals::ReadGraphPresentation(*Owner.Get()), P);
		ASSERT_TRUE(Move.Begin(*AuthoringGraph, std::array{Id}, Transactions.Get()));
		ASSERT_TRUE(Move.Apply(std::array{Position})); ASSERT_TRUE(Move.Commit());
		EXPECT_EQ(Transactions->GetQueueLength(), 1u);
		EXPECT_EQ(AuthoringGraph->FindNode(Id)->GetView().Presentation, Position);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(GraphEditInternals::ReadGraphPresentation(*Owner.Get()), P);
		EXPECT_EQ(AuthoringGraph->FindNode(Id)->GetView().Presentation, Fallback);
		EXPECT_FALSE(Transactions->CanUndo());
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_EQ(AuthoringGraph->FindNode(Id)->GetView().Presentation, Position);
		auto Labeled = GraphEditInternals::ReadGraphPresentation(*Owner.Get());
		std::ranges::find(Labeled.Nodes, Id, &FMaterialGraphNodePresentation::NodeId)->DisplayName = "New label";
		ASSERT_NE(GraphEditInternals::WriteGraphPresentation(*Owner.Get(), Labeled), EMaterialGraphPresentationResult::Rejected);
		ASSERT_TRUE(Transactions->Undo());
		const auto Restored = AuthoringGraph->FindNode(Id)->GetView().Presentation;
		EXPECT_EQ(Restored.X, Fallback.X); EXPECT_EQ(Restored.Y, Fallback.Y);
		EXPECT_EQ(Restored.DisplayName, Fallback.DisplayName);
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_EQ(GraphEditInternals::ReadGraphPresentation(*Owner.Get()), Labeled);
	}
}

TEST(FMaterialGraphOperationsTests, FunctionLayoutUsesPositionHistoryAndPreservesLabels)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Function.Get()));
	const auto First = Testing::CreateGraphConstant(*AuthoringGraph, .5f, 0, 0);
	const auto Second = Testing::CreateGraphConstant(*AuthoringGraph, .7f, 0, 0);
	ASSERT_TRUE(First); ASSERT_TRUE(Second);
	auto Original = Function->GetFunctionPresentation();
	Original.Nodes.front().DisplayName = "Keep label";
	ASSERT_TRUE(Function->SetFunctionPresentation(Original));
	const auto Revision = Function->GetFunctionRevision();
	FMaterialGraphPresentation A, B;
	ASSERT_TRUE(AuthoringGraph->CalculateLayout({}, A)); ASSERT_TRUE(AuthoringGraph->CalculateLayout({}, B));
	EXPECT_EQ(A, B);
	EXPECT_EQ(Function->GetFunctionPresentation(), Original);
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	ASSERT_TRUE(AuthoringGraph->Layout({}));
	const auto HistoryLength = Transactions->GetQueueLength();
	ASSERT_TRUE(AuthoringGraph->Layout({}));
	EXPECT_EQ(Transactions->GetQueueLength(), HistoryLength);
	EXPECT_EQ(Function->GetFunctionPresentation().Nodes, A.Nodes);
	ASSERT_TRUE(Transactions->Undo()); EXPECT_EQ(Function->GetFunctionPresentation(), Original);
	ASSERT_TRUE(Transactions->Redo()); EXPECT_EQ(Function->GetFunctionPresentation().Nodes, A.Nodes);
	EXPECT_EQ(Function->GetFunctionRevision(), Revision);
}

TEST(FMaterialGraphOperationsTests, LayoutRejectionsLeaveAuthoredPositionsUnchanged)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	const auto Created = Testing::CreateGraphConstant(*AuthoringGraph, .5f, 40, 80);
	ASSERT_TRUE(Created);
	const auto Id = Created.value();
	const auto Before = Material->GetMaterialGraphPresentation();
	FMaterialGraphPresentation Candidate;
	std::string Error;
	EXPECT_FALSE(AuthoringGraph->CalculateLayout(std::array{Id, Id}, Candidate, &Error));
	EXPECT_EQ(Error.find("The material graph layout request contains duplicate node GUIDs."), 0u);
	EXPECT_EQ(Candidate, Before);
	const auto MissingId = FGuid::NewGuid();
	EXPECT_FALSE(AuthoringGraph->CalculateLayout(std::array{MissingId}, Candidate, &Error));
	EXPECT_EQ(Error.find("A material graph layout node does not exist."), 0u);
	const std::vector<FGuid> Oversized(MaterialProgramMaxNodeCount + 2u, Id);
	EXPECT_FALSE(AuthoringGraph->CalculateLayout(Oversized, Candidate, &Error));
	EXPECT_EQ(Error.find("The material graph layout request exceeds the node bound."), 0u);
	EXPECT_FALSE(AuthoringGraph->MoveNodes(std::array{FMaterialGraphNodePresentation{Id, MaterialGraphPresentationCoordinateLimit + 1, 0}}, false, &Error));
	EXPECT_EQ(Error.find("A material graph position is outside the supported coordinate range."), 0u);
	EXPECT_EQ(Material->GetMaterialGraphPresentation(), Before);
	ASSERT_TRUE(AuthoringGraph->CalculateLayout(std::array{Id}, Candidate, &Error));
	EXPECT_TRUE(Error.empty());
	EXPECT_EQ(Material->GetMaterialGraphPresentation(), Before);
	ASSERT_TRUE(AuthoringGraph->MoveNodes(std::array{FMaterialGraphNodePresentation{Id, 100, 200}}, false));
}
