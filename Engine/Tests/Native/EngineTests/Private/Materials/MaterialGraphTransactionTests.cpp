#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/Package.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Graph/MaterialEditingOperations.h"
#include "Graph/MaterialEditorPreviewParameter.h"
#include "Graph/MaterialExpressionParameters.h"
#include "Graph/MaterialGraphCommands.h"
#include "Graph/MaterialGraphEditInternals.h"
#include "Graph/MaterialGraphInteraction.h"
#include "MaterialGraph.h"
#include "MaterialGraphPinTestSupport.h"
#include "MaterialGraphTestSupport.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "NativePropertyControlTestSupport.h"
#include "PropertyEditor/PropertyEditing.h"

TEST(FMaterialGraphOperationsTests, GroupedConfigurationAndOrdinaryOwnerEditsReplayInBothOrders)
{
	InitializeDObjectSystem();
	for (const bool bConfigurationFirst : {false, true})
	{
		SCOPED_TRACE(bConfigurationFirst);
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>(Durin::GetTransientPackage(), bConfigurationFirst ? "ConfigFirst" : "RenameFirst", EObjectFlags::Transactional));
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		const auto OriginalName = Material->GetFName();
		const auto OriginalProperties = Material->GetStaticProperties();
		const auto OriginalRoughness = Material->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Capture();
		FMaterialConfiguration Configuration{Material->GetDomain(), OriginalProperties};
		Configuration.Properties.ShadingModel = EMaterialShadingModel::Unlit;
		TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
		Tests::FTestEditorTransactorOwner History;
		const auto Pin = EMaterialProperty::MP_Roughness;
		const FName EditedName(bConfigurationFirst ? "RenamedAfterConfiguration" : "RenamedBeforeConfiguration");
		{
			FScopedTransaction Scope("Grouped material edit");
			if (bConfigurationFirst) ASSERT_TRUE(MaterialEditing::SetConfiguration(*Material, Configuration));
			ASSERT_TRUE(Material->Modify(false));
			Material->Rename(EditedName);
			ASSERT_TRUE(Graph->GetRootNode()->PinDefaultValueChanged(Testing::ResolvePin(*Graph->GetRootNode(), Pin), {.Kind = EMaterialInputDefaultKind::Literal, .Literal = {.X = .375f}}));
			if (!bConfigurationFirst) ASSERT_TRUE(MaterialEditing::SetConfiguration(*Material, Configuration));
		}
		ASSERT_EQ(History->GetQueueLength(), 1u);
		EXPECT_EQ(History->GetTransaction(0)->GetRecordCount(), 2u);
		EXPECT_TRUE(std::ranges::contains(History->GetTransaction(0)->GetTransactionObjects(), Material->GetEditorOnlyData()));
		const auto Revision = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
		ASSERT_TRUE(History->Undo());
		EXPECT_EQ(Material->GetFName(), OriginalName);
		EXPECT_EQ(Material->GetStaticProperties(), OriginalProperties);
		EXPECT_EQ(*Material->GetNumericInputForProperty(EMaterialProperty::MP_Roughness), OriginalRoughness);
		EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision + 1);
		ASSERT_TRUE(History->Redo());
		EXPECT_EQ(Material->GetFName(), EditedName);
		EXPECT_EQ(Material->GetStaticProperties(), Configuration.Properties);
		EXPECT_FLOAT_EQ(Testing::InputView(*Graph, Pin)->InlineDefault.Literal.X, .375f);
		EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision + 2);
	}
}

TEST(FMaterialGraphOperationsTests, RejectedConfigurationPreservesTransactionStartedEdit)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterial> Other(NewObject<DMaterial>(Durin::GetTransientPackage(), Durin::NAME_None, EObjectFlags::Transactional));
	const auto OriginalName = Other->GetFName();
	const auto OriginalDomain = Material->GetDomain();
	FMaterialConfiguration Configuration{EMaterialDomain::PostProcess, {.ShadingModel = EMaterialShadingModel::Unlit}};
	Tests::FTestEditorTransactorOwner History;
	const auto Listener = History->OnTransactionStateChanged().AddLambda(
		[&](const FTransactionContext&, ETransactionStateEventType Event) {
			if (Event != ETransactionStateEventType::TransactionStarted) return;
			Other->Modify(false);
			Other->Rename("EditedMaterial");
			Configuration.Properties.bIsSky = true; // Sky is incompatible with PostProcess.
		});
	const auto Result = MaterialEditing::SetConfiguration(*Material, Configuration);
	History->OnTransactionStateChanged().Remove(Listener);
	EXPECT_FALSE(Result);
	EXPECT_EQ(Material->GetDomain(), OriginalDomain);
	EXPECT_EQ(Other->GetFName(), FName("EditedMaterial"));
	ASSERT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Other->GetFName(), OriginalName);
}

TEST(FMaterialGraphOperationsTests, AnonymousConfigurationRestoresDomainAndSchedulesOneGenerationPerReplay)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	const FMaterialConfiguration Original{Material->GetDomain(), Material->GetStaticProperties()};
	const FMaterialConfiguration Configuration{EMaterialDomain::PostProcess, {.ShadingModel = EMaterialShadingModel::Unlit}};
	const auto Revision = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
	Tests::FTestEditorTransactorOwner History;
	ASSERT_TRUE(MaterialEditing::SetConfiguration(*Material, Configuration));
	ASSERT_EQ(History->GetQueueLength(), 1u);
	EXPECT_EQ(History->GetTransaction(0)->GetRecordCount(), 1u);
	EXPECT_EQ(Material->GetDomain(), Configuration.Domain);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision + 1);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Material->GetDomain(), Original.Domain);
	EXPECT_EQ(Material->GetStaticProperties(), Original.Properties);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision + 2);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Material->GetDomain(), Configuration.Domain);
	EXPECT_EQ(Material->GetStaticProperties(), Configuration.Properties);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision + 3);
}

TEST(FMaterialGraphOperationsTests, CommandsAreAtomicAndTransactionsRestoreSemanticAndPresentationState)
{
	InitializeDObjectSystem();
	DMaterial* Material = NewObject<DMaterial>();
	ASSERT_NE(Material, nullptr);
	const auto OriginalGraph = CaptureExpressions(*Material);
	const uint64 OriginalRevision =
		Material->GetMaterialCompileDebugInfo().AuthoredRevision;
	Durin::Tests::FTestEditorTransactorOwner Transactions;

	const auto Created = Testing::CreateGraphConstant(*DMaterialGraph::Create(*Material), 0.25f, 120, -80, true);
	ASSERT_TRUE(Created) << FormatMaterialGraphCommandResult(Created);

	const FGuid CreatedId = Created.value();
	EXPECT_EQ(Material->GetExpressionCollection().Expressions.size(),
		OriginalGraph.Expressions.size() + 1);
	EXPECT_GT(Material->GetMaterialCompileDebugInfo().AuthoredRevision,
		OriginalRevision);
	const uint64 SemanticRevision =
		Material->GetMaterialCompileDebugInfo().AuthoredRevision;

	const FMaterialGraphNodePresentation Moved{CreatedId, 320, 160};
	TStrongObjectPtr<DMaterialGraph> EditorGraph(DMaterialGraph::Create(*Material));
	ASSERT_TRUE(EditorGraph->MoveNodes(std::span(&Moved, 1)));
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision,
		SemanticRevision);
	const FMaterialGraphView MovedGraph = Testing::CaptureGraphView(*EditorGraph);
	const FMaterialGraphNodeView* MovedView = FindViewNode(MovedGraph, CreatedId);
	ASSERT_NE(MovedView, nullptr);
	EXPECT_EQ(MovedView->Presentation.X, 320);

	const auto BeforeRejected = CaptureExpressions(*Material);
	ASSERT_NE(FindExpression<DMaterialExpressionScalarConstant>(*Material, CreatedId), nullptr);
	const FMaterialGraphCommandResult Rejected = EditorGraph->FindNode(CreatedId)->SetConstantValue(FMaterialParameterValue::MakeScalar(std::numeric_limits<float>::quiet_NaN()));
	EXPECT_EQ(Rejected.GetStatus(), EMaterialGraphCommandStatus::Rejected);
	EXPECT_FALSE(Rejected.Diagnostics.empty());
	EXPECT_EQ(CaptureExpressions(*Material), BeforeRejected);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision,
		SemanticRevision);

	ASSERT_TRUE(Transactions->Undo());
	const FMaterialGraphView UnmovedGraph = Testing::CaptureGraphView(*EditorGraph);
	const FMaterialGraphNodeView* UnmovedView = FindViewNode(UnmovedGraph, CreatedId);
	ASSERT_NE(UnmovedView, nullptr);
	EXPECT_EQ(UnmovedView->Presentation.X, 120);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), OriginalGraph);
	ASSERT_TRUE(Transactions->Redo());
	const FMaterialGraphView RecreatedGraph = Testing::CaptureGraphView(*EditorGraph);
	EXPECT_NE(FindViewNode(RecreatedGraph, CreatedId), nullptr);
	ASSERT_TRUE(Transactions->Redo());
	const FMaterialGraphView RemovedGraph = Testing::CaptureGraphView(*EditorGraph);
	const FMaterialGraphNodeView* RedoneView = FindViewNode(RemovedGraph, CreatedId);
	ASSERT_NE(RedoneView, nullptr);
	EXPECT_EQ(RedoneView->Presentation.X, 320);

	FMaterialGraphMoveSession MoveSession;
	ASSERT_TRUE(MoveSession.Begin(*EditorGraph, std::span(&CreatedId, 1), Transactions.Get()));
	const FMaterialGraphNodePresentation FirstPreview{CreatedId, 400, 200};
	const FMaterialGraphNodePresentation SecondPreview{CreatedId, 480, 240};
	ASSERT_TRUE(MoveSession.Apply(std::span(&FirstPreview, 1)));
	ASSERT_TRUE(MoveSession.Apply(std::span(&SecondPreview, 1)));
	ASSERT_TRUE(MoveSession.Commit());
	ASSERT_TRUE(Transactions->Undo());
	const FMaterialGraphView CoalescedUndoGraph = Testing::CaptureGraphView(*EditorGraph);
	const FMaterialGraphNodeView* CoalescedUndo = FindViewNode(
		CoalescedUndoGraph, CreatedId);
	ASSERT_NE(CoalescedUndo, nullptr);
	EXPECT_EQ(CoalescedUndo->Presentation.X, 320);
	Transactions->Reset();
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, TexturePropertyHistoryRetainsOriginalAcrossCollection)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto* Original = NewObject<DTexture2D>();
	auto* Replacement = NewObject<DTexture2D>();
	TWeakObjectPtr<DTexture2D> WeakOriginal(Original);
	const FGuid Id = FGuid::NewGuid();
	ASSERT_TRUE(MaterialEditing::CreateParameter(*Material, {.Id = Id,
		.Name = FName("Texture"), .Type = EMaterialParameterType::Texture,
		.Value = FMaterialParameterValue::MakeTexture(Original)}, false));
	Tests::FTestEditorTransactorOwner History;
	FMaterialEditorPreviewParameters Parameters(Material);
	auto Preview = Parameters.Find(Id);
	ASSERT_TRUE(Preview);
	const auto Handle = PropertyEditor::MakePropertyHandle(Preview->GetEditTarget());
	ASSERT_EQ(Handle->SetValue(FMaterialParameterValue::MakeTexture(Replacement).GetTexture()), PropertyEditor::FPropertyAccess::Success);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(WeakOriginal.IsValid());
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Material->FindParameterDefinition(Id)->Value.GetTexture().Texture.Get(), WeakOriginal.Get());
	Material.Reset();
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, MoveAndDefaultHistoryDoNotGrowWithUnrelatedNodes)
{
	InitializeDObjectSystem();
	std::optional<size_t> SmallMoveBytes, SmallDefaultBytes;
	for (uint32 UnrelatedCount : {0u, 128u})
	{
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		auto Add = Testing::MakeGraphExpression<DMaterialExpressionAdd>();
		const auto Created = DMaterialGraph::Create(*Material)->CreateExpression(*Add.Get(), 10, 20, false).transform(Testing::GraphNodeId);
		ASSERT_TRUE(Created);
		const auto NodeId = Created.value();
		std::vector<DMaterialExpression*> Nodes;
		for (auto& E : Material->GetExpressionCollection().Expressions) Nodes.push_back(E.Get());
		for (uint32 I = 0; I < UnrelatedCount; ++I)
		{
			auto* E = NewObject<DMaterialExpressionScalarConstant>();
			E->Id = FGuid::NewGuid(); Nodes.push_back(E);
		}
		ASSERT_TRUE(Material->SetMaterialExpressions(Nodes));
		Durin::Tests::FTestEditorTransactorOwner Transactions;
		const FMaterialGraphNodePresentation Moved{NodeId, 40, 80};
		TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
		ASSERT_TRUE(Graph->MoveNodes(std::span(&Moved, 1)));
		const auto MoveBytes = Transactions->GetUndoSize();
		EXPECT_GT(MoveBytes, 0u);
		if (SmallMoveBytes) EXPECT_EQ(MoveBytes, *SmallMoveBytes);
		else SmallMoveBytes = MoveBytes;
		Transactions->Reset();
		const auto Input = Testing::ExpressionInput(NodeId, 0);
		ASSERT_TRUE(Graph->FindNode(NodeId)->PinDefaultValueChanged(Testing::ResolvePin(*Graph->FindNode(NodeId), Input), {.Kind = EMaterialInputDefaultKind::Literal, .Type = EMaterialProgramValueType::Float, .Literal = {.41f, 0.f, 0.f, 0.f}}));
		const auto DefaultBytes = Transactions->GetUndoSize();
		EXPECT_GT(DefaultBytes, 0u);
		if (SmallDefaultBytes) EXPECT_EQ(DefaultBytes, *SmallDefaultBytes);
		else SmallDefaultBytes = DefaultBytes;
		ASSERT_TRUE(Transactions->Undo());
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_FLOAT_EQ(Testing::InputView(*Graph, Input)->RetainedConstant.Literal.X, .41f);
	}
}

TEST(FMaterialGraphOperationsTests, TypedHistoryRestoresDeletedChildrenWithoutSharingReplayState)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialExpressionScalarParameter> Parameter(
		NewObject<DMaterialExpressionScalarParameter>());
	Parameter->Id = FGuid::NewGuid();
	Parameter->Metadata.Id = FGuid::NewGuid();
	Parameter->Metadata.Name = FName("HistoryValue");
	Parameter->DefaultValue = 0.37f;
	Parameter->bHasRange = true;
	Parameter->MinimumValue = 0.1f;
	Parameter->MaximumValue = 0.9f;
	DMaterialExpression* Expressions[] = {Parameter.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Material->CaptureRootInputs()));
	const FGuid Id = Parameter->Id;
	TWeakObjectPtr<DMaterialExpression> Deleted(Material->GetExpressionCollection().Expressions[0].Get());
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	ASSERT_TRUE(DMaterialGraph::Create(*Material)->RemoveNodes(std::span(&Id, 1)));
	EXPECT_EQ(Material->GetExpressionCollection().Expressions.size(), 0u);
	Parameter.Reset();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_FALSE(Deleted.IsValid());
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_EQ(Material->GetExpressionCollection().Expressions.size(), 1u);
	auto* Restored = Cast<DMaterialExpressionScalarParameter>(Material->GetExpressionCollection().Expressions[0].Get());
	ASSERT_NE(Restored, nullptr);
	EXPECT_EQ(Restored->GetOuter(), Material.Get());
	EXPECT_EQ(Restored->Id, Id);
	EXPECT_FLOAT_EQ(Restored->DefaultValue, 0.37f);
	EXPECT_FLOAT_EQ(Restored->MinimumValue, 0.1f);
	EXPECT_FLOAT_EQ(Restored->MaximumValue, 0.9f);
	// Redo captures the live inverse, including independent edits on the restored object.
	Restored->DefaultValue = 0.72f;
	Restored->Metadata.DisplayName = "Live edit";
	ASSERT_TRUE(Transactions->Redo());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(Transactions->Undo());
	Restored = Cast<DMaterialExpressionScalarParameter>(Material->GetExpressionCollection().Expressions[0].Get());
	ASSERT_NE(Restored, nullptr);
	EXPECT_FLOAT_EQ(Restored->DefaultValue, 0.72f);
	EXPECT_EQ(Restored->Metadata.DisplayName, "Live edit");
	Transactions->Reset();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Material->GetExpressionCollection().Expressions[0].Get(), Restored);
	Material.Reset();
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, ChangeSetCoalescesNodeLifetimeAndReset)
{
	using N = EMaterialGraphNodeChange;
	FMaterialGraphChangeSet Changes;
	const auto Id = FGuid::NewGuid();
	Changes.MarkNode(Id, N::Content);
	Changes.MarkNode(Id, N::Position);
	ASSERT_EQ(Changes.Nodes.size(), 1u);
	EXPECT_EQ(Changes.Nodes[0].Flags, N::Content | N::Position);
	Changes.MarkNode(Id, N::Removed);
	EXPECT_EQ(Changes.Nodes[0].Flags, N::Removed);
	Changes.MarkNode(Id, N::Added);
	EXPECT_NE(Changes.Nodes[0].Flags & N::Interface, N::None);
	FMaterialGraphChangeSet Transient;
	Transient.MarkNode(Id, N::Added);
	Transient.MarkNode(Id, N::Content);
	Transient.MarkNode(Id, N::Removed);
	EXPECT_TRUE(Transient.IsEmpty());
	Changes.MarkGraph(EMaterialGraphChange::Reset);
	Changes.MarkNode(Id, N::Content);
	EXPECT_TRUE(Changes.Nodes.empty());
	EXPECT_TRUE(Changes.Has(EMaterialGraphChange::Reset));
}

TEST(FMaterialGraphOperationsTests, OwnerPublishesCompleteCommandAndHistoryOnce)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material.Get()));
	std::vector<FMaterialGraphChangeSet> Events;
	const auto Handle = Material->GetGraphChanges().Subscribe(*Material.Get(), [&](const auto& Change) {
		Events.push_back(Change);
		for (const auto& Node : Change.Nodes)
			if ((Node.Flags & EMaterialGraphNodeChange::Added) != EMaterialGraphNodeChange::None)
				EXPECT_TRUE(FindMaterialExpression(Material->GetExpressionCollection().Expressions, Node.NodeId)->EditorLayout.bAuthored);
	});
	const auto Created = Testing::CreateGraphConstant(*AuthoringGraph, .25f, 123, 456, true);
	ASSERT_TRUE(Created);
	ASSERT_EQ(Events.size(), 1u);
	ASSERT_EQ(Events.back().Nodes.size(), 1u);
	EXPECT_EQ(Events.back().Nodes[0].Flags, EMaterialGraphNodeChange::Added);
	EXPECT_TRUE(Transactions->Undo());
	ASSERT_EQ(Events.size(), 2u);
	EXPECT_EQ(Events.back().Nodes[0].Flags, EMaterialGraphNodeChange::Removed);
	EXPECT_TRUE(Transactions->Redo());
	ASSERT_EQ(Events.size(), 3u);
	EXPECT_EQ(Events.back().Nodes[0].Flags, EMaterialGraphNodeChange::Added);
	Material->GetGraphChanges().Unsubscribe(Handle);
	Transactions->Reset();
}

TEST(FMaterialGraphOperationsTests, GraphObservesDirectAndReflectedEditsWithoutCompilePolling)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto Constant = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>();
	Constant->Value = .25f;
	const std::array<DMaterialExpression*, 1> Expressions{Constant.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, {}));
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	auto* Node = Graph->FindNode(Constant->Id);
	ASSERT_TRUE(Node);
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, {}));
	EXPECT_EQ(Graph->FindNode(Constant->Id), Node);
	Constant->Value = .75f;
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, {}));
	EXPECT_EQ(Graph->FindNode(Constant->Id), Node);
	EXPECT_FLOAT_EQ(Node->GetView().Node.GetConstantLiteral().X, .75f);
	auto* Owned = Cast<DMaterialExpressionScalarConstant>(Material->GetExpressionCollection().Expressions[0].Get());
	Owned->Value = .5f;
	Owned->PostEditChangeProperty({.MemberProperty = Owned->GetClass()->FindPropertyByName("Value")});
	Owned->Value = .875f;
	EXPECT_FLOAT_EQ(Node->GetView().Node.GetConstantLiteral().X, .5f);
	Owned->Value = .5f;
	Owned->PostEditChangeProperty({.MemberProperty = Owned->GetClass()->FindPropertyByName("Value")});
	EXPECT_FLOAT_EQ(Node->GetView().Node.GetConstantLiteral().X, .5f);
	FMaterialRootInputs InvalidOutputs;
	InvalidOutputs.Get(EMaterialProperty::MP_Roughness) = {NewObject<DMaterialExpressionScalarConstant>()};
	const auto Invalid = Material->SetMaterialExpressions(Expressions, InvalidOutputs);
	EXPECT_FALSE(Invalid);
	EXPECT_FLOAT_EQ(Node->GetView().Node.GetConstantLiteral().X, .5f);
	ASSERT_TRUE(Material->SetStaticProperties(Material->GetStaticProperties()));
	EXPECT_FLOAT_EQ(Node->GetView().Node.GetConstantLiteral().X, .5f);
}

TEST(FMaterialGraphOperationsTests, GraphSubscriptionsTrackReplacementDependenciesAndStayDocumentLocal)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialFunction> First(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Second(NewObject<DMaterialFunction>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	const auto Call = DMaterialGraph::Create(*Material.Get())->InsertFunctionCall(*First.Get(), 0, 0, false).transform(Testing::GraphNodeId);
	ASSERT_TRUE(Call);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	// Emulate the external-reference rewrite performed by committed package replacement.
	auto* CallNode = Cast<DMaterialExpressionFunctionCall>(Material->GetExpressionCollection().Expressions[0].Get());
	ASSERT_NE(CallNode, nullptr);
	CallNode->Function = Second.Get();
	RefreshMaterialGraphObservers();
	EXPECT_EQ(Graph->FindNode(Call.value())->GetView().PrimaryLabel, Second->GetName());
	TStrongObjectPtr<DMaterialGraph> FirstGraph(DMaterialGraph::Create(*First));
	const auto BeforeOldDependencyEdit = Graph->FindNode(Call.value())->GetOutputPin(0)->GetId();
	auto* FirstOutput = Testing::FindFunctionTerminal<DMaterialExpressionFunctionOutput>(*FirstGraph, First->GetFunctionSignature().Outputs.front().Id);
	ASSERT_TRUE(FirstOutput);
	ASSERT_TRUE(FirstOutput->OnRenameNode("Old dependency", false));
	EXPECT_EQ(Graph->FindNode(Call.value())->GetOutputPin(0)->GetId(), BeforeOldDependencyEdit);
	EXPECT_NE(Graph->FindNode(Call.value())->GetView().Outputs[0].Name, "Old dependency");
	TStrongObjectPtr<DMaterialGraph> SecondGraph(DMaterialGraph::Create(*Second));
	auto* SecondOutput = Testing::FindFunctionTerminal<DMaterialExpressionFunctionOutput>(*SecondGraph, Second->GetFunctionSignature().Outputs.front().Id);
	ASSERT_TRUE(SecondOutput);
	const auto OriginalName = Graph->FindNode(Call.value())->GetView().Outputs[0].Name;
	Durin::Tests::FTestEditorTransactorOwner History;
	ASSERT_TRUE(SecondOutput->OnRenameNode("New dependency", true));
	ASSERT_EQ(Graph->FindNode(Call.value())->GetView().Outputs[0].Name, "New dependency");
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Graph->FindNode(Call.value())->GetView().Outputs[0].Name, OriginalName);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Graph->FindNode(Call.value())->GetView().Outputs[0].Name, "New dependency");
	const auto FirstOutputId = Testing::GraphNodeId(FirstOutput);
	ASSERT_TRUE(SecondOutput->OnRenameNode("Detached dependency", false));
	EXPECT_EQ(FirstGraph->FindNode(FirstOutputId)->GetView().PrimaryLabel, "Old dependency");
	EXPECT_EQ(Graph->FindNode(Call.value())->GetView().Outputs[0].Name, "Detached dependency");
}

TEST(FMaterialGraphOperationsTests, GraphPositionUpdatesAndReentrantPublicationAreCoherent)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	const auto Created = Testing::CreateGraphConstant(*DMaterialGraph::Create(*Material.Get()), .25f);
	ASSERT_TRUE(Created);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	auto* Node = Graph->FindNode(Created.value());
	ASSERT_TRUE(Node);
	auto* Expression = Cast<DMaterialExpressionScalarConstant>(Node->GetMaterialExpression());
	ASSERT_TRUE(Expression);
	// A position publication must not reread an unrelated, unpublished expression value.
	Expression->Value = .75f;
	int Depth = 0, MaximumDepth = 0, Events = 0;
	const auto Handle = Material->GetGraphChanges().Subscribe(*Material.Get(), [&](const auto&) {
		MaximumDepth = std::max(MaximumDepth, ++Depth);
		if (++Events == 1)
		{
			auto Position = Material->GetMaterialGraphPresentation();
			Position.Nodes[0].X = 222;
			EXPECT_TRUE(Material->SetMaterialGraphPresentation(Position) != Durin::EMaterialGraphPresentationResult::Rejected);
		}
		--Depth;
	});
	auto Position = Material->GetMaterialGraphPresentation();
	Position.Nodes[0].X = 111;
	const auto CompileRevision = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
	ASSERT_TRUE(Material->SetMaterialGraphPresentation(Position) != Durin::EMaterialGraphPresentationResult::Rejected);
	EXPECT_EQ(Events, 2);
	EXPECT_EQ(MaximumDepth, 1);
	EXPECT_EQ(Node->GetView().Presentation.X, 222);
	EXPECT_FLOAT_EQ(Node->GetView().Node.GetConstantLiteral().X, .25f);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, CompileRevision);
	Expression->Value = .25f;
	Material->GetGraphChanges().Unsubscribe(Handle);
}

TEST(FMaterialGraphOperationsTests, ChangeObserversCanDetachDuringDispatchAndSuppressNetNoOps)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	auto& Source = Function->GetGraphChanges();
	int FirstCalls = 0, DetachedCalls = 0;
	FDelegateHandle Detached;
	const auto First = Source.Subscribe(*Function.Get(), [&](const auto&) {
		++FirstCalls;
		Source.Unsubscribe(Detached);
	});
	Detached = Source.Subscribe(*Function.Get(), [&](const auto&) { ++DetachedCalls; });
	const auto Original = Function->GetFunctionPresentation();
	auto Moved = Original;
	Moved.Nodes[0].X += 40;
	{
		FScopedMaterialGraphChange Batch(*Function.Get());
		ASSERT_TRUE(Function->SetFunctionPresentation(Moved));
		ASSERT_TRUE(Function->SetFunctionPresentation(Original));
	}
	EXPECT_EQ(FirstCalls, 0);
	ASSERT_TRUE(Function->SetFunctionPresentation(Moved));
	EXPECT_EQ(FirstCalls, 1);
	EXPECT_EQ(DetachedCalls, 0);
	Source.Unsubscribe(First);
	ASSERT_TRUE(Function->SetFunctionPresentation(Original));
	EXPECT_EQ(FirstCalls, 1);
}

TEST(FMaterialGraphOperationsTests, GraphChangesJoinAnOuterRecording)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);

	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	const auto Source = Testing::CreateGraphConstant(*AuthoringGraph, .5f);
	const auto Destination = Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionAdd::StaticClass());
	ASSERT_TRUE(Source); ASSERT_TRUE(Destination);
	const auto Before = CaptureExpressions(*Material);
	const auto Original = Material->GetExpressionCollection().Expressions;
	const auto Revision = Material->GetMaterialProgramRevision();
	uint32 Notifications = 0;
	const auto Observer = Material->GetGraphChanges().Subscribe(*Material, [&](const auto&) { ++Notifications; });
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const auto Pending = Transactions->Begin("test", "Other operation");
	ASSERT_GE(Pending, 0);
	EXPECT_TRUE(Testing::WriteConnection(Material.Get(), Testing::ExpressionInput(Destination->front(), 0), FMaterialProgramLink{Source.value()}, false));
	EXPECT_NE(CaptureExpressions(*Material), Before);
	EXPECT_EQ(Material->GetExpressionCollection().Expressions, Original);
	EXPECT_GT(Material->GetMaterialProgramRevision(), Revision);
	EXPECT_EQ(Notifications, 1u);
	ASSERT_NE(GUndo, nullptr);
	const auto Id = GUndo->GetContext().TransactionId;
	EXPECT_EQ(Transactions->GetQueueLength(), 1u);
	EXPECT_FALSE(Transactions->CanUndo());
	EXPECT_EQ(Transactions->End(), 1);
	ASSERT_EQ(Transactions->GetQueueLength(), 1u);
	EXPECT_EQ(Transactions->GetUndoContext().TransactionId, Id);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), Before);
	Material->GetGraphChanges().Unsubscribe(Observer);
}

TEST(FMaterialGraphOperationsTests, CancelPendingNodeCreationPreservesTheOriginalRedo)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	Durin::Tests::FTestEditorTransactorOwner History;
	const auto Original = Testing::CreateGraphConstant(*Graph, .25f, 12, 34, true);
	ASSERT_TRUE(Original);
	ASSERT_TRUE(History->Undo());
	const auto RedoId = History->GetRedoContext().TransactionId;

	Durin::FScopedTransaction Scope("Cancel node creation");
	const auto Preview = Testing::CreateGraphConstant(*Graph, .75f, 56, 78, true);
	ASSERT_TRUE(Preview);
	ASSERT_NE(Graph->FindNode(*Preview), nullptr);
	Durin::GUndo->Apply();
	Scope.Cancel();
	EXPECT_EQ(Graph->FindNode(*Preview), nullptr);
	EXPECT_EQ(FindMaterialExpression(Material->GetExpressionCollection().Expressions, *Preview), nullptr);
	ASSERT_EQ(History->GetRedoContext().TransactionId, RedoId);
	ASSERT_TRUE(History->Redo());
	EXPECT_NE(Graph->FindNode(*Original), nullptr);
	EXPECT_EQ(Graph->FindNode(*Preview), nullptr);
}

TEST(FMaterialGraphOperationsTests, CompoundCreationAndDeletionReplayAcrossGC)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	Durin::Tests::FTestEditorTransactorOwner History;
	ASSERT_GE(History->Begin("MaterialGraph", "Create and edit"), 0);
	const auto Created = Testing::CreateGraphConstant(*Graph, .25f, 12, 34, true);
	ASSERT_TRUE(Created);
	const FGuid Id = Created.value();
	ASSERT_TRUE(Graph->FindNode(Id)->SetConstantValue(FMaterialParameterValue::MakeScalar(.75f)));
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), EMaterialProperty::MP_Roughness, FMaterialProgramLink{Id}, true));
	ASSERT_EQ(History->End(), 1);
	ASSERT_EQ(History->GetQueueLength(), 1u);
	auto Find = [&]() { return Cast<DMaterialExpressionScalarConstant>(
		FindMaterialExpression(Material->GetExpressionCollection().Expressions, Id)); };
	auto* Original = Find();
	ASSERT_NE(Original, nullptr);
	const FObjectKey Key(Original);
	auto Source = [&]() { return Material->GetExpressionInputForProperty(EMaterialProperty::MP_Roughness)->Expression.Get(); };
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Find(), nullptr);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(History->Redo());
	ASSERT_EQ(Find(), Original);
	EXPECT_EQ(Key.ResolveObjectPtr(), Original);
	EXPECT_EQ(Original->GetOuter(), Material.Get());
	EXPECT_EQ(Source(), Original);
	EXPECT_FLOAT_EQ(Find()->Value, .75f);

	ASSERT_GE(History->Begin("MaterialGraph", "Edit and delete"), 0);
	ASSERT_TRUE(Graph->FindNode(Id)->SetConstantValue(FMaterialParameterValue::MakeScalar(.5f)));
	ASSERT_TRUE(Graph->RemoveNodes(std::array{Id}));
	ASSERT_EQ(History->End(), 1);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(History->Undo());
	ASSERT_EQ(Find(), Original);
	EXPECT_EQ(Key.ResolveObjectPtr(), Original);
	EXPECT_EQ(Original->GetOuter(), Material.Get());
	EXPECT_EQ(Source(), Original);
	EXPECT_FLOAT_EQ(Find()->Value, .75f);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Find(), nullptr);
	EXPECT_EQ(Source(), nullptr);
}

TEST(FMaterialGraphOperationsTests, MissingAllocationFaultIdentifiesTheDeletedExpression)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	const auto Created = Testing::CreateGraphConstant(*Graph, .25f);
	ASSERT_TRUE(Created);
	auto* Child = FindMaterialExpression(Material->GetExpressionCollection().Expressions, Created.value());
	ASSERT_NE(Child, nullptr);
	const FObjectKey Key(Child);
	// Standalone records deliberately have no GC owner. A normal undo buffer
	// keeps this allocation alive and is exercised by the compound edit case.
	FTransaction History(1, {.Description = "Delete graph child"});
	ASSERT_TRUE(History.BeginOperation());
	History.SaveObject(Material.Get());
	History.SaveObject(Child);
	ASSERT_EQ(History.GetRecordCount(), 2u);
	ASSERT_TRUE(Graph->RemoveNodes(std::array{Created.value()}, false));
	History.Finalize();
	ASSERT_TRUE(History.EndOperation());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_EQ(GDObjectArray.Resolve(Key), nullptr);
	EXPECT_DEATH(History.Apply(), "Undo record 1: Transaction inverse capture target is unavailable");
}

TEST(FMaterialGraphOperationsTests, StructuralReplayPreservesEachInstancesNameAndGuid)
{
	InitializeDObjectSystem();
	for (bool bFunction : {false, true})
		for (bool bUndo : {true, false})
		{
			SCOPED_TRACE(bFunction ? "function" : "material");
			SCOPED_TRACE(bUndo ? "undo deletion" : "redo creation");
			TStrongObjectPtr<DObject> Owner(bFunction ? static_cast<DObject*>(NewObject<DMaterialFunction>())
				: static_cast<DObject*>(NewObject<DMaterial>()));
			TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Owner));
			Durin::Tests::FTestEditorTransactorOwner History;
			auto Draft = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>();
			Draft->Value = .25f;
			const auto Created = Graph->CreateExpression(*Draft, 0, 0, !bUndo);
			ASSERT_TRUE(Created);
			auto* Original = (*Created)->GetMaterialExpression();
			const FGuid OriginalId = Original->Id;
			ASSERT_NE(OriginalId, Draft->Id);
			const FName OriginalName = Original->GetFName();
			ASSERT_FALSE(OriginalName.IsNone());
			if (bUndo)
			{
				ASSERT_TRUE(Graph->RemoveNodes(std::array{OriginalId}));
				EXPECT_TRUE(Original->IsGarbage());
				EXPECT_EQ(Original->GetOuter(), Owner.Get());
			}
			else ASSERT_TRUE(History->Undo());

			Draft->Value = .75f;
			const auto Recreated = Graph->CreateExpression(*Draft, 10, 15, false);
			ASSERT_TRUE(Recreated);
			TStrongObjectPtr<DMaterialExpressionScalarConstant> Replacement(
				Cast<DMaterialExpressionScalarConstant>((*Recreated)->GetMaterialExpression()));
			ASSERT_TRUE(Replacement);
			ASSERT_NE(Original, Replacement.Get());
			const FGuid ReplacementId = Replacement->Id;
			ASSERT_NE(OriginalId, ReplacementId);
			ASSERT_NE(Draft->Id, ReplacementId);
			const FName ReplacementName = Replacement->GetFName();
			const FObjectKey ReplacementKey(Replacement.Get());
			ASSERT_NE(OriginalName, ReplacementName);
			EXPECT_EQ(Original->GetFName(), OriginalName);
			CollectGarbage(EObjectFlags::Standalone);
			ASSERT_TRUE(bUndo ? History->Undo() : History->Redo());
			EXPECT_EQ(Original->GetFName(), OriginalName);
			EXPECT_EQ(Replacement->GetFName(), ReplacementName);
			EXPECT_EQ(Replacement->Id, ReplacementId);
			auto* Restored = Graph->FindNode(OriginalId);
			ASSERT_TRUE(Restored);
			EXPECT_EQ(Restored->GetMaterialExpression(), Original);
			EXPECT_EQ(Original->GetOuter(), Owner.Get());
			EXPECT_FLOAT_EQ(Cast<DMaterialExpressionScalarConstant>(Original)->Value, .25f);
			EXPECT_FLOAT_EQ(Replacement->Value, .75f);
			EXPECT_EQ(Replacement->GetOuter(), GetTransientPackage());

			CollectGarbage(EObjectFlags::Standalone);
			ASSERT_TRUE(bUndo ? History->Redo() : History->Undo());
			EXPECT_EQ(ReplacementKey.ResolveObjectPtr(), Replacement.Get());
			EXPECT_EQ(Original->GetFName(), OriginalName);
			EXPECT_EQ(Replacement->GetFName(), ReplacementName);
			EXPECT_EQ(Original->Id, OriginalId);
			auto* InverseMember = Graph->FindNode(ReplacementId);
			ASSERT_TRUE(InverseMember);
			EXPECT_EQ(InverseMember->GetMaterialExpression(), Replacement.Get());
			EXPECT_EQ(Replacement->GetOuter(), Owner.Get());
			EXPECT_FLOAT_EQ(Replacement->Value, .75f);
		}
}

TEST(FMaterialGraphOperationsTests, RemovedExpressionReplaysOnItsRetainedIdentity)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	const auto Created = Testing::CreateGraphConstant(*AuthoringGraph, .25f);
	ASSERT_TRUE(Created);
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	ASSERT_TRUE(AuthoringGraph->FindNode(Created.value())->SetConstantValue(FMaterialParameterValue::MakeScalar(.5f)));
	auto* Original = Cast<DMaterialExpressionScalarConstant>(AuthoringGraph->FindNode(Created.value())->GetMaterialExpression());
	ASSERT_NE(Original, nullptr);
	std::vector<DMaterialExpression*> Nodes;
	for (auto& E : Material->GetExpressionCollection().Expressions)
		if (E->Id != Created.value()) Nodes.push_back(E.Get());
	ASSERT_TRUE(Material->SetMaterialExpressions(Nodes));
	ASSERT_TRUE(Original->IsGarbage());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FLOAT_EQ(Original->Value, .25f);
	EXPECT_FALSE(AuthoringGraph->FindNode(Created.value()));
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_FLOAT_EQ(Original->Value, .5f);
	EXPECT_FALSE(AuthoringGraph->FindNode(Created.value()));
}

TEST(FMaterialGraphOperationsTests, WidthChangesDoNotRecordUnrelatedExpressions)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto Scalar = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>();
	auto Vector = Testing::MakeGraphExpression<DMaterialExpressionVector3Constant>();
	auto OtherVector = Testing::MakeGraphExpression<DMaterialExpressionVector3Constant>();
	auto Add = Testing::MakeGraphExpression<DMaterialExpressionAdd>();
	auto Multiply = Testing::MakeGraphExpression<DMaterialExpressionMultiply>();
	Add->A = {Scalar.Get()}; Multiply->A = {Add.Get()};
	{
		auto Setup = Material->GetExpressionCollection();
		for (auto* E : std::array<DMaterialExpression*, 5>{Scalar.Get(), Vector.Get(), OtherVector.Get(), Add.Get(), Multiply.Get()})
			Setup.Expressions.emplace_back(E);
		for (uint32 I = 0; I < 64; ++I)
			Setup.Expressions.emplace_back(Testing::MakeGraphExpression<DMaterialExpressionAdd>().Get());
		ASSERT_TRUE(GraphEditInternals::CommitGraphEdit(*Material, {}, "Build branches", Setup));
	}
	Tests::FTestEditorTransactorOwner Transactions;
	TStrongObjectPtr<DMaterialGraph> EditorGraph(DMaterialGraph::Create(*Material));
	ASSERT_TRUE(EditorGraph->FindNode(Scalar->Id)->SetConstantValue(FMaterialParameterValue::MakeScalar(.25f)));
	EXPECT_EQ(Transactions->GetTransaction(0)->GetRecordCount(), 1u);
	{
		const FMaterialExpressionInput Next{Vector.Get()};
		ASSERT_TRUE(GraphEditInternals::EditExpressionInputs(*Material, true, "Connect vector", {Add.Get()},
			[&] { Add->A = Next; }, {{&Add->A, Next}}));
		EXPECT_EQ(Transactions->GetTransaction(0)->GetRecordCount(), 1u);
		EXPECT_EQ(Add->GetOutputValueType(0), EMaterialProgramValueType::Float3);
		EXPECT_EQ(Multiply->GetOutputValueType(0), EMaterialProgramValueType::Float3);
	}
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Add->GetOutputValueType(0), EMaterialProgramValueType::Float);
	EXPECT_EQ(Multiply->GetOutputValueType(0), EMaterialProgramValueType::Float);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Multiply->GetOutputValueType(0), EMaterialProgramValueType::Float3);
	{
		const FMaterialExpressionInput Next{OtherVector.Get()};
		ASSERT_TRUE(GraphEditInternals::EditExpressionInputs(*Material, true, "Reconnect same width", {Add.Get()},
			[&] { Add->A = Next; }, {{&Add->A, Next}}));
		EXPECT_EQ(Transactions->GetTransaction(0)->GetRecordCount(), 1u);
		EXPECT_EQ(Multiply->GetOutputValueType(0), EMaterialProgramValueType::Float3);
	}

	ASSERT_TRUE(EditorGraph->FindNode(OtherVector->Id)->SetConstantValue(FMaterialParameterValue::MakeVector2({.2f, .3f})));
	EXPECT_EQ(Add->GetOutputValueType(0), EMaterialProgramValueType::Float2);
	EXPECT_EQ(Multiply->GetOutputValueType(0), EMaterialProgramValueType::Float2);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Multiply->GetOutputValueType(0), EMaterialProgramValueType::Float3);
	{
		// Replacing the vector connection with scalar defaults updates the consumer.
		auto Draft = Testing::MakeGraphExpression<DMaterialExpressionAdd>();
		Draft->Id = Add->Id;

		ASSERT_TRUE(EditorGraph->ReplaceExpression(*Draft));
		EXPECT_EQ(Multiply->GetOutputValueType(0), EMaterialProgramValueType::Float);
	}
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Multiply->GetOutputValueType(0), EMaterialProgramValueType::Float3);
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), Testing::ExpressionInput(Add->Id, 0), FMaterialProgramLink{Scalar->Id}, true));
	EXPECT_EQ(Add->GetOutputValueType(0), EMaterialProgramValueType::Float);
	EXPECT_EQ(Multiply->GetOutputValueType(0), EMaterialProgramValueType::Float);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Add->GetOutputValueType(0), EMaterialProgramValueType::Float3);
	EXPECT_EQ(Multiply->GetOutputValueType(0), EMaterialProgramValueType::Float3);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Add->GetOutputValueType(0), EMaterialProgramValueType::Float);
	EXPECT_EQ(Multiply->GetOutputValueType(0), EMaterialProgramValueType::Float);
}

TEST(FMaterialGraphOperationsTests, BusyHistoryAllowsAnUnrecordedGraphEdit)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material.Get()));
	const auto Created = Testing::CreateGraphCatalogNode(*AuthoringGraph, Testing::GetConstantExpressionClass(EMaterialProgramValueType::Float));
	ASSERT_TRUE(Created);
	const auto NodeId = Created->front();
	const auto Before = CaptureExpressions(*Material.Get());
	const auto Revision = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	Durin::FTransBufferTestAccess::SetHistoryBusy(*Transactions, true);
	ASSERT_TRUE(AuthoringGraph->FindNode(NodeId)->SetConstantValue(FMaterialParameterValue::MakeScalar(.75f)));
	const auto Unrecorded = CaptureExpressions(*Material);
	EXPECT_NE(Unrecorded, Before);
	EXPECT_GT(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision);
	EXPECT_EQ(Transactions->GetQueueLength(), 0u);
	Durin::FTransBufferTestAccess::SetHistoryBusy(*Transactions, false);
	ASSERT_TRUE(AuthoringGraph->FindNode(NodeId)->SetConstantValue(FMaterialParameterValue::MakeScalar(.5f)));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), Unrecorded);
}

TEST(FMaterialGraphOperationsTests, CanceledParameterGestureExitsBeforeReplacementAndBusyMoveCanRetry)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FMaterialParameterDefinition Definition;
	Definition.Name = "GestureValue";
	Definition.Type = EMaterialParameterType::Scalar;
	Definition.Value = FMaterialParameterValue::MakeScalar(.25f);
	const auto Created = MaterialEditing::CreateParameter(*Material, Definition, false).transform(Testing::ExpressionNodeId);
	ASSERT_TRUE(Created);

	const auto* CreatedParameter = FindExpression<DMaterialExpressionParameter>(*Material, Created.value());
	ASSERT_NE(CreatedParameter, nullptr);
	const auto ParameterId = CreatedParameter->Metadata.Id;
	Tests::FTestEditorTransactorOwner Transactions;
	FMaterialEditorPreviewParameters Parameters(Material);
	auto Preview = Parameters.Find(ParameterId);
	ASSERT_TRUE(Preview);
	PropertyEditor::FPropertyControl Edit;
	ASSERT_TRUE(Edit.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(Preview->GetEditTarget()), true));
	ASSERT_TRUE(Durin::Testing::ApplyControlInput(Edit, .75f));
	ASSERT_TRUE(Edit.Finish(true));
	EXPECT_FLOAT_EQ(Material->FindParameterDefinition(ParameterId)->Value.GetScalar(), .75f);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FLOAT_EQ(Material->FindParameterDefinition(ParameterId)->Value.GetScalar(), .25f);
	ASSERT_TRUE(Edit.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(Preview->GetEditTarget()), true));
	ASSERT_TRUE(Durin::Testing::ApplyControlInput(Edit, .5f));
	ASSERT_TRUE(Edit.Finish(false));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FLOAT_EQ(Material->FindParameterDefinition(ParameterId)->Value.GetScalar(), .25f);

	// Let the control unwind its canceled gesture before opening independent history.
	Parameters.RegenerateArrays();
	Preview = Parameters.Find(ParameterId);
	ASSERT_TRUE(Preview);
	ASSERT_TRUE(Edit.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(Preview->GetEditTarget()), true));
	ASSERT_TRUE(Durin::Testing::ApplyControlInput(Edit, .9f));
	Transactions->Cancel();
	EXPECT_FALSE(Edit.Finish(false));
	ASSERT_EQ(Transactions->Begin("test", "Replacement"), 0);
	EXPECT_TRUE(Transactions->IsActive());
	EXPECT_FLOAT_EQ(Material->FindParameterDefinition(ParameterId)->Value.GetScalar(), .25f);
	ASSERT_EQ(Transactions->End(), 1);

	Transactions->Reset();
	const auto NodeId = Created.value();
	const auto Before = Material->GetMaterialGraphPresentation();
	FMaterialGraphMoveSession Move;
	TStrongObjectPtr<DMaterialGraph> EditorGraph(DMaterialGraph::Create(*Material));
	ASSERT_TRUE(Move.Begin(*EditorGraph, std::array{NodeId}, Transactions.Get()));
	ASSERT_TRUE(Move.Apply(std::array{FMaterialGraphNodePresentation{NodeId, 777, 222}}));
	Durin::FTransBufferTestAccess::SetHistoryBusy(*Transactions, true);
	const auto MoveFailure = Move.Commit();
	ASSERT_FALSE(MoveFailure);
	EXPECT_EQ(MoveFailure.error(), "The active editor transaction service is unavailable or busy.");
	EXPECT_TRUE(Move.IsActive());
	EXPECT_EQ(Material->GetMaterialGraphPresentation(), Before);
	Durin::FTransBufferTestAccess::SetHistoryBusy(*Transactions, false);
	ASSERT_TRUE(Move.Commit());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Material->GetMaterialGraphPresentation(), Before);
}

TEST(FMaterialGraphOperationsTests, StandaloneGraphEditsAndNestedScopesUseAvailableHistory)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	auto First = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>();
	const auto Original = CaptureExpressions(*Material);
	ASSERT_TRUE(AuthoringGraph->CreateExpression(*First));
	EXPECT_NE(CaptureExpressions(*Material), Original);
	Tests::FTestEditorTransactorOwner History;
	auto Second = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>();
	const auto BeforeRecorded = CaptureExpressions(*Material);
	ASSERT_TRUE(AuthoringGraph->CreateExpression(*Second));
	ASSERT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), BeforeRecorded);
	ASSERT_TRUE(History->Redo());
	const auto BeforeJoined = CaptureExpressions(*Material);
	{
		Durin::FScopedTransaction Outer("Outer graph edit");
		auto Third = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>();
		ASSERT_TRUE(AuthoringGraph->CreateExpression(*Third, 0, 0, false));
	}
	ASSERT_EQ(History->GetQueueLength(), 2u);
	EXPECT_EQ(History->GetUndoContext().Description, "Outer graph edit");
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), BeforeJoined);
}

TEST(FMaterialGraphOperationsTests, CancelingRecordingOnStartPublishesWithoutUndo)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	auto Expression = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>();
	const auto Before = CaptureExpressions(*Material);
	Tests::FTestEditorTransactorOwner History;
	const auto Listener = History->OnTransactionStateChanged().AddLambda(
		[&](const FTransactionContext&, ETransactionStateEventType Event) {
			if (Event == ETransactionStateEventType::TransactionStarted) History->Cancel();
		});
	const auto Canceled = Graph->CreateExpression(*Expression);
	History->OnTransactionStateChanged().Remove(Listener);
	EXPECT_TRUE(Canceled);
	EXPECT_NE(CaptureExpressions(*Material), Before);
	EXPECT_FALSE(History->IsActive());
	EXPECT_EQ(History->GetQueueLength(), 0u);
}

TEST(FMaterialGraphOperationsTests, MoveNodesPublishesWhenOneExpressionCannotBeRecorded)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	for (int X : {0, 128})
	{
		auto Constant = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>();
		ASSERT_TRUE(Graph->CreateExpression(*Constant, X, 0, false));
	}
	const auto& Expressions = Material->GetExpressionCollection().Expressions;
	ASSERT_EQ(Expressions.size(), 2u);
	auto* First = Expressions[0].Get();
	auto* Second = Expressions[1].Get();
	const auto BeforeFirst = Graph->FindNode(First->Id)->GetView().Presentation;
	const auto BeforeSecond = Graph->FindNode(Second->Id)->GetView().Presentation;
	const std::array Moves{
		FMaterialGraphNodePresentation{First->Id, BeforeFirst.X + 32, BeforeFirst.Y},
		FMaterialGraphNodePresentation{Second->Id, BeforeSecond.X + 32, BeforeSecond.Y}};

	Tests::FTestEditorTransactorOwner History;
	// A default subobject of an instance is ineligible for transaction capture.
	First->SetFlags(EObjectFlags::DefaultSubobject);
	const bool bMoved = Graph->MoveNodes(Moves);
	First->ClearFlags(EObjectFlags::DefaultSubobject);
	ASSERT_TRUE(bMoved);
	EXPECT_EQ(Graph->FindNode(First->Id)->GetView().Presentation.X, Moves[0].X);
	EXPECT_EQ(Graph->FindNode(Second->Id)->GetView().Presentation.X, Moves[1].X);
	ASSERT_EQ(History->GetQueueLength(), 1u);
	EXPECT_EQ(History->GetTransaction(0)->GetRecordCount(), 1u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(First->EditorLayout.X, Moves[0].X);
	EXPECT_EQ(Second->EditorLayout.X, BeforeSecond.X);
}
