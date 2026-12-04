#include "Editor/EditorTransactionTestSupport.h"
#include "Graph/MaterialEditingOperations.h"
#include "Graph/MaterialGraphCatalog.h"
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
#include "Materials/MaterialExpressionNumeric.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionTextureCoordinates.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionTransform.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionVertexInterpolator.h"

TEST(FMaterialAssetCreationTests, PrepareNewMaterialPublishesAnEmptyRenderableGraph)
{
	InitializeDObjectSystem();
	for (const bool Seeded : {false, true})
	{
		SCOPED_TRACE(Seeded ? "seeded material" : "fresh material");
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		if (Seeded)
		{
			ASSERT_TRUE(Testing::MakePBRMaterialExpressionsForTest().Apply(*Material));
			ASSERT_FALSE(Material->GetExpressionCollection().Expressions.empty());
		}
		std::string Error;
		ASSERT_TRUE(PrepareNewMaterialForEditing(*Material, Error)) << Error;
		EXPECT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
		EXPECT_TRUE(Material->GetGameThreadShaderMap());
		EXPECT_TRUE(Material->GetExpressionCollection().Expressions.empty());
		EXPECT_TRUE(Material->GetParameterDefinitions().empty());
		EXPECT_FALSE(Material->GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes)->IsConnected());
		EXPECT_TRUE(Material->GetMaterialGraphPresentation().Nodes.empty());
		TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
		ASSERT_NE(Graph->GetRootNode(), nullptr);
		EXPECT_EQ(Testing::CaptureGraphView(*Graph).Nodes.size(), 1u);
		const auto& Root = Graph->GetRootNode()->GetView().Presentation;
		EXPECT_EQ(std::pair(Root.X, Root.Y), Material->GetRootPosition());
		EXPECT_EQ(ReadMaterialNumericDefault(*Material->GetNumericInputForProperty(EMaterialProperty::MP_BaseColor),
			EMaterialProperty::MP_BaseColor), (std::vector<float>{0.f, 0.f, 0.f}));
	}
}

TEST(FMaterialGraphOperationsTests, MaskAndAppendRefreshWidthsAndRecoverFromDiagnosticsOnUndo)
{
	InitializeDObjectSystem();
	auto* Material = NewObject<DMaterial>();
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));

	using Type = EMaterialProgramValueType;
	const auto Vector = Testing::CreateGraphCatalogNode(*AuthoringGraph, Testing::GetNumericParameterExpressionClass(Type::Float4));
	ASSERT_TRUE(Vector);
	const auto Mask = Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionComponentMask::StaticClass(), {Vector->front()});
	ASSERT_TRUE(Mask);
	const auto MaskId = Mask->front();
	ASSERT_TRUE(AuthoringGraph->FindNode(MaskId)->SetComponentMask({true, true, false, false}, false));
	const auto Append = Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionAppendVector::StaticClass(), {MaskId});
	ASSERT_TRUE(Append) << ::Durin::MaterialEditor::FormatMaterialGraphCommandResult(Append);
	const auto Id = Append->front();
	const auto Add = Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionAdd::StaticClass(), {Id});
	ASSERT_TRUE(Add);
	const auto CheckWidths = [&](Type Expected) {
		EXPECT_EQ(AuthoringGraph->FindNode(Id)->GetView().Node.ResultType, Expected);
		EXPECT_EQ(AuthoringGraph->FindNode(Add->front())->GetView().Node.ResultType, Expected);
	};
	CheckWidths(Type::Float2);
	const auto Tail = Testing::CreateGraphConstant(*AuthoringGraph, 0.f);
	ASSERT_TRUE(Tail);
	Tests::FTestEditorTransactorOwner Transactions;
	ASSERT_TRUE(Testing::TryCreateConnection(*AuthoringGraph, Testing::ExpressionInput(Id, 1), FMaterialProgramLink{Tail.value()}).DidChange());
	ASSERT_EQ(Transactions->GetQueueLength(), 1u);
	CheckWidths(Type::Float3);
	const auto Before = CaptureExpressions(*Material);
	ASSERT_TRUE(AuthoringGraph->FindNode(MaskId)->SetComponentMask({true, true, true, false}));
	CheckWidths(Type::Float4);
	const auto After = CaptureExpressions(*Material);
	ASSERT_TRUE(AuthoringGraph->FindNode(MaskId)->SetComponentMask({true, true, true, true}));
	EXPECT_EQ(AuthoringGraph->FindNode(MaskId)->GetView().Node.ResultType, Type::Float4);
	EXPECT_TRUE(HasGraphDiagnostics(*Material));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), After);
	EXPECT_FALSE(HasGraphDiagnostics(*Material));
	CheckWidths(Type::Float4);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), Before);
	CheckWidths(Type::Float3);
	ASSERT_TRUE(Transactions->Undo());
	CheckWidths(Type::Float2);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(CaptureExpressions(*Material), Before);
	CheckWidths(Type::Float3);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(CaptureExpressions(*Material), After);
	CheckWidths(Type::Float4);
	ASSERT_TRUE(AuthoringGraph->FindNode(MaskId)->SetComponentMask({}));
	EXPECT_TRUE(HasGraphDiagnostics(*Material));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), After);
	EXPECT_FALSE(HasGraphDiagnostics(*Material));
	CheckWidths(Type::Float4);
}

TEST(FMaterialGraphOperationsTests, CreationAndReplacementReplayConnectedExpressionsOnBothOwners)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialFunction> Callee(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialGraph> CalleeGraph(DMaterialGraph::Create(*Callee));
	FMaterialFunctionPort Port{.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::Float, .Name = "Weight"};
	ASSERT_TRUE(CalleeGraph->AddPort(true, Port, {}, 0, 0, false));
	for (bool FunctionOwner : {false, true})
	{
		SCOPED_TRACE(FunctionOwner ? "function" : "material");
		TStrongObjectPtr<DObject> Owner(FunctionOwner ? static_cast<DObject*>(NewObject<DMaterialFunction>())
			: static_cast<DObject*>(NewObject<DMaterial>()));
		TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Owner));
		Durin::Tests::FTestEditorTransactorOwner Transactions;
		const auto Call = Graph->InsertFunctionCall(*Callee, 0, 0).transform(Testing::GraphNodeId);
		ASSERT_TRUE(Call) << FormatMaterialGraphCommandResult(Call);
		auto* CallNode = Graph->FindNode(Call.value());
		ASSERT_TRUE(CallNode);
		auto* FunctionCall = Cast<DMaterialExpressionFunctionCall>(CallNode->GetMaterialExpression());
		ASSERT_TRUE(FunctionCall);
		ASSERT_EQ(FunctionCall->FunctionOutputs.size(), 2u);
		ASSERT_EQ(FunctionCall->FunctionOutputs[1].OutputId, Port.Id);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_FALSE(Graph->FindNode(Call.value()));
		ASSERT_TRUE(Transactions->Redo());
		const auto MakeConsumer = [&](FMaterialProgramLink Source) {
			return Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionSaturate::StaticClass(), Source, 240, 80, true);
		};
		const auto Middle = MakeConsumer({FunctionCall->Id, 0, Port.Id});
		ASSERT_TRUE(Middle) << FormatMaterialGraphCommandResult(Middle);
		const auto MiddleId = Middle->front();
		auto* Original = Cast<DMaterialExpressionSaturate>(Graph->FindNode(MiddleId)->GetMaterialExpression());
		ASSERT_TRUE(Original);
		const FMaterialExpressionInput SecondOutput{FunctionCall, 1};
		EXPECT_EQ(Original->Input, SecondOutput);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_FALSE(Graph->FindNode(MiddleId));
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_EQ(Original->Input, SecondOutput);
		const auto Sink = MakeConsumer({MiddleId});
		ASSERT_TRUE(Sink);
		auto* Downstream = Cast<DMaterialExpressionSaturate>(Graph->FindNode(Sink->front())->GetMaterialExpression());
		ASSERT_TRUE(Downstream);
		auto Add = Testing::MakeGraphExpression<DMaterialExpressionAdd>(MiddleId);
		Add->A = SecondOutput;
		ASSERT_TRUE(Graph->ReplaceExpression(*Add));
		auto* Replacement = Cast<DMaterialExpressionAdd>(Graph->FindNode(MiddleId)->GetMaterialExpression());
		ASSERT_TRUE(Replacement);
		EXPECT_EQ(Downstream->Input.Expression.Get(), Replacement);
		EXPECT_EQ(Replacement->A, SecondOutput);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(Downstream->Input.Expression.Get(), Original);
		EXPECT_EQ(Original->Input, SecondOutput);
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_EQ(Downstream->Input.Expression.Get(), Replacement);
		EXPECT_EQ(Replacement->A, SecondOutput);

		const auto Members = [&]() -> const auto& {
			if (auto* Material = Cast<DMaterial>(Owner.Get())) return Material->GetExpressionCollection().Expressions;
			return Cast<DMaterialFunction>(Owner.Get())->GetExpressionCollection().Expressions;
		};
		const auto BeforeDelete = Members();
		ASSERT_TRUE(Graph->RemoveNodes(std::array{MiddleId, Sink->front()}));
		const auto AfterDelete = Members();
		EXPECT_EQ(AfterDelete.size() + 2, BeforeDelete.size());
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(Members(), BeforeDelete);
		ASSERT_TRUE(Graph->FindNode(MiddleId));
		ASSERT_TRUE(Graph->FindNode(Sink->front()));
		EXPECT_EQ(Graph->FindNode(MiddleId)->GetMaterialExpression(), Replacement);
		EXPECT_EQ(Graph->FindNode(Sink->front())->GetMaterialExpression(), Downstream);
		EXPECT_EQ(Replacement->GetOuter(), Owner.Get());
		EXPECT_EQ(Downstream->GetOuter(), Owner.Get());
		EXPECT_EQ(Replacement->A, SecondOutput);
		EXPECT_EQ(Downstream->Input.Expression.Get(), Replacement);
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_EQ(Members(), AfterDelete);
		EXPECT_FALSE(Graph->FindNode(MiddleId));
		EXPECT_FALSE(Graph->FindNode(Sink->front()));
	}
}

TEST(FMaterialGraphOperationsTests, FunctionNodeEditsRestoreDownstreamWidthsInOneHistoryStep)
{
	InitializeDObjectSystem();

	using Type = EMaterialProgramValueType;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Function));
	const auto Constant = Testing::CreateGraphConstant(*AuthoringGraph, .25f);
	ASSERT_TRUE(Constant);
	const auto Add = Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionAdd::StaticClass(), {Constant.value()});
	ASSERT_TRUE(Add);
	const auto Mask = Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionComponentMask::StaticClass(), {Add->front()});
	ASSERT_TRUE(Mask);
	const auto Append = Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionAppendVector::StaticClass(), {Mask->front()});
	ASSERT_TRUE(Append);
	const auto Tail = Testing::CreateGraphConstant(*AuthoringGraph, 0.f);
	ASSERT_TRUE(Tail);
	ASSERT_TRUE(Testing::TryCreateConnection(*AuthoringGraph, Testing::ExpressionInput(Append->front(), 1), FMaterialProgramLink{Tail.value()}, false, false).DidChange());
	TStrongObjectPtr<DMaterialGraphNode> ConstantNode(AuthoringGraph->FindNode(Constant.value()));
	TStrongObjectPtr<DMaterialGraphNode> MaskNode(AuthoringGraph->FindNode(Mask->front()));
	ASSERT_TRUE(ConstantNode && MaskNode);
	const auto FirstOutput = FMaterialProgramLink{Add->front()};
	const auto LastOutput = FMaterialProgramLink{Append->front()};
	const auto Widths = [&](Type First, Type Last) {
		const auto* A = AuthoringGraph->FindOutputPin(FirstOutput);
		const auto* B = AuthoringGraph->FindOutputPin(LastOutput);
		ASSERT_TRUE(A && B);
		EXPECT_EQ(A->Type, First);
		EXPECT_EQ(B->Type, Last);
	};
	Tests::FTestEditorTransactorOwner History;
	const auto Vector = FMaterialParameterValue::MakeVector({.25f, .5f, .75f});
	ASSERT_TRUE(ConstantNode->SetConstantValue(Vector));
	Widths(Type::Float3, Type::Float2);
	EXPECT_EQ(ConstantNode->SetConstantValue(Vector).GetStatus(), EMaterialGraphCommandStatus::NoChange);
	const std::array Channels{true, false, true, false};
	{
		FScopedTransaction Outer("Grouped component mask");
		ASSERT_TRUE(MaskNode->SetComponentMask(Channels));
		EXPECT_EQ(MaskNode->SetComponentMask(Channels).GetStatus(), EMaterialGraphCommandStatus::NoChange);
	}
	ASSERT_EQ(History->GetQueueLength(), 2u);
	EXPECT_EQ(History->GetTransaction(1)->GetRecordCount(), 1u);
	Widths(Type::Float3, Type::Float3);
	ASSERT_TRUE(History->Undo());
	Widths(Type::Float3, Type::Float2);
	ASSERT_TRUE(History->Undo());
	Widths(Type::Float, Type::Float2);
	ASSERT_TRUE(History->Redo());
	Widths(Type::Float3, Type::Float2);
	ASSERT_TRUE(History->Redo());
	Widths(Type::Float3, Type::Float3);
	EXPECT_EQ(Cast<DMaterialExpressionComponentMask>(MaskNode->GetMaterialExpression())->GetChannels(), Channels);

	AuthoringGraph->RebuildGraph();
	EXPECT_FALSE(ConstantNode->SetConstantValue(FMaterialParameterValue::MakeScalar(.5f)));
	EXPECT_FALSE(MaskNode->SetComponentMask({true, false, false, false}));
	EXPECT_EQ(History->GetQueueLength(), 2u);
	Widths(Type::Float3, Type::Float3);
}

TEST(FMaterialGraphOperationsTests, SwitchPreviewAndReflectTrackActiveLinksAcrossHistory)
{
	InitializeDObjectSystem();
	using Type = EMaterialProgramValueType;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	Tests::FTestEditorTransactorOwner History;
	const auto Quality = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionQualitySwitch::StaticClass());
	const auto Reflect = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionReflect::StaticClass());
	const auto Triple = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionVector3Constant::StaticClass());
	ASSERT_TRUE(Quality && Reflect && Triple);
	const auto Default = Testing::ExpressionInput(Quality->front(), 0);
	ASSERT_TRUE(Testing::WriteInputDefault(Material.Get(), Default, {.Kind = EMaterialInputDefaultKind::Literal,
		.Type = Type::Float2, .Literal = {1, 1}}));
	ASSERT_TRUE(Testing::TryCreateConnection(*Graph, Testing::ExpressionInput(Reflect->front(), 0), FMaterialProgramLink{Quality->front()}).DidChange());
	const auto Check = [&](Type Expected) {
		EXPECT_EQ(Graph->FindNode(Quality->front())->GetView().Outputs.front().Type, Expected);
		EXPECT_EQ(Graph->FindNode(Reflect->front())->GetView().Outputs.front().Type, Expected);
	};
	const auto CheckCompiledWidth = [&](Type Expected) {
		std::vector<DMaterialExpression*> Nodes;
		for (const auto& Entry : Material->GetExpressionCollection().Expressions) Nodes.push_back(Entry.Get());
		const auto* Node = Graph->FindNode(Reflect->front());
		const auto Built = MIR::BuildGraph(Nodes, std::array{FMaterialExpressionInput{Node->GetMaterialExpression()}});
		ASSERT_TRUE(Built);
		EXPECT_EQ(Built.IR.Nodes.at(Built.Roots.front()).ResultType, Expected);
	};
	Check(Type::Float2);
	ASSERT_TRUE(Testing::TryCreateConnection(*Graph, Testing::ExpressionInput(Quality->front(), 1), FMaterialProgramLink{Triple->front()}).DidChange());
	Check(Type::Float2);
	CheckCompiledWidth(Type::Float2);
	ASSERT_TRUE(Testing::TryCreateConnection(*Graph, Testing::ExpressionInput(Quality->front(), 2), FMaterialProgramLink{Triple->front()}).DidChange());
	Check(Type::Float3);
	ASSERT_TRUE(History->Undo());
	Check(Type::Float2);
	ASSERT_TRUE(History->Redo());
	Check(Type::Float3);
	CheckCompiledWidth(Type::Float3);
}

TEST(FMaterialGraphOperationsTests, UnaryWidthsFollowVectorConstantNodesAndUndo)
{
	InitializeDObjectSystem();
	using Type = EMaterialProgramValueType;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	Tests::FTestEditorTransactorOwner History;
	const auto Negate = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionNegate::StaticClass());
	const auto Interpolator = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionVertexInterpolator::StaticClass());
	ASSERT_TRUE(Negate && Interpolator);
	ASSERT_TRUE(Testing::TryCreateConnection(*Graph, Testing::ExpressionInput(Interpolator->front(), 0), FMaterialProgramLink{Negate->front()}).DidChange());
	const auto Check = [&](Type Expected) {
		EXPECT_EQ(Graph->FindNode(Negate->front())->GetView().Outputs.front().Type, Expected);
		EXPECT_EQ(Graph->FindNode(Interpolator->front())->GetView().Outputs.front().Type, Expected);
	};
	const auto Input = Testing::ExpressionInput(Negate->front(), 0);
	Check(Type::Float);
	ASSERT_TRUE(Testing::WriteInputDefault(Material.Get(), Input, {.Kind = EMaterialInputDefaultKind::Literal,
		.Type = Type::Float3, .Literal = {1, 1, 1}}));
	Check(Type::Float3);
	auto* Node = Graph->FindNode(Negate->front());
	EXPECT_FALSE(Node->InlineInputNode(Testing::ResolvePin(*Node, Input)));
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), Input, {}, true).DidChange());
	Check(Type::Float);
	ASSERT_TRUE(History->Undo());
	Check(Type::Float3);
	std::vector<DMaterialExpression*> Nodes;
	for (const auto& Expression : Material->GetExpressionCollection().Expressions) Nodes.push_back(Expression.Get());
	auto* Output = Graph->FindNode(Interpolator->front())->GetMaterialExpression();
	const auto Built = MIR::BuildGraph(Nodes, std::array{FMaterialExpressionInput{Output}});
	ASSERT_TRUE(Built);
	const auto& Boundary = Built.IR.Nodes[Built.Roots.front()];
	EXPECT_TRUE(MIR::Matches(Boundary.GetInstruction(), MIR::FVertexInterpolator{}));
	EXPECT_EQ(Boundary.ResultType, Type::Float3);
	EXPECT_EQ(Built.IR.Nodes[Boundary.Inputs.front()].ResultType, Type::Float3);
	ASSERT_TRUE(History->Redo());
	Check(Type::Float);
}

TEST(FMaterialGraphOperationsTests, TernaryWidthsTrackAlphaClampModeAndHistory)
{
	InitializeDObjectSystem();
	using Type = EMaterialProgramValueType;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	Tests::FTestEditorTransactorOwner History;
	const auto Scalar = Testing::CreateGraphConstant(*Graph, .5f);
	const auto Triple = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionVector3Constant::StaticClass());
	const auto Lerp = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionLerp::StaticClass());
	ASSERT_TRUE(Scalar && Triple && Lerp);
	const auto Clamp = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionClamp::StaticClass(), {Scalar.value()});
	ASSERT_TRUE(Clamp);
	const auto Smooth = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionSmoothStep::StaticClass());
	ASSERT_TRUE(Smooth);
	ASSERT_TRUE(Testing::TryCreateConnection(*Graph, Testing::ExpressionInput(Clamp->front(), 1), FMaterialProgramLink{Lerp->front()}).DidChange());
	ASSERT_TRUE(Testing::TryCreateConnection(*Graph, Testing::ExpressionInput(Smooth->front(), 2), FMaterialProgramLink{Clamp->front()}).DidChange());
	const auto Check = [&](Type LerpWidth, Type DownstreamWidth) {
		EXPECT_EQ(Graph->FindNode(Lerp->front())->GetView().Outputs.front().Type, LerpWidth);
		EXPECT_EQ(Graph->FindNode(Clamp->front())->GetView().Outputs.front().Type, DownstreamWidth);
		EXPECT_EQ(Graph->FindNode(Smooth->front())->GetView().Outputs.front().Type, DownstreamWidth);
	};
	Check(Type::Float, Type::Float);
	const auto Alpha = Testing::ExpressionInput(Lerp->front(), 2);
	ASSERT_TRUE(Testing::TryCreateConnection(*Graph, Alpha, FMaterialProgramLink{Triple->front()}).DidChange());
	Check(Type::Float3, Type::Float3);
	auto Draft = Testing::MakeGraphExpression<DMaterialExpressionClamp>();
	Draft->Id = Clamp->front();
	Draft->Input = {Graph->FindNode(Scalar.value())->GetMaterialExpression()};
	Draft->Min = {Graph->FindNode(Lerp->front())->GetMaterialExpression()};
	Draft->ClampMode = EMaterialClampMode::ClampMax;
	ASSERT_TRUE(Graph->ReplaceExpression(*Draft));
	Check(Type::Float3, Type::Float);
	ASSERT_TRUE(History->Undo());
	Check(Type::Float3, Type::Float3);
	ASSERT_TRUE(History->Redo());
	Check(Type::Float3, Type::Float);
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), Alpha, {}, true).DidChange());
	Check(Type::Float, Type::Float);
}

TEST(FMaterialGraphOperationsTests, RewiringPowerPropagatesThroughUnaryAndBinaryConsumers)
{
	InitializeDObjectSystem();
	using Type = EMaterialProgramValueType;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	Tests::FTestEditorTransactorOwner History;
	const auto Pair = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionVector2Constant::StaticClass());
	const auto Triple = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionVector3Constant::StaticClass());
	ASSERT_TRUE(Pair && Triple);
	const auto Power = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionPow::StaticClass(), {Pair->front()});
	ASSERT_TRUE(Power);
	const auto Sine = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionSine::StaticClass(), {Power->front()});
	ASSERT_TRUE(Sine);
	const auto Max = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionMaximum::StaticClass(), {Sine->front()});
	ASSERT_TRUE(Max);
	const auto CheckWidths = [&](Type Width) {
		for (const auto Id : {Power->front(), Sine->front(), Max->front()})
			EXPECT_EQ(Graph->FindNode(Id)->GetView().Outputs.front().Type, Width) << Id.ToString();
	};
	CheckWidths(Type::Float2);
	const auto Exponent = Testing::ExpressionInput(Power->front(), 1);
	ASSERT_TRUE(Testing::TryCreateConnection(*Graph, Exponent, FMaterialProgramLink{Triple->front()}, false).DidChange());
	CheckWidths(Type::Float3);
	ASSERT_TRUE(History->Undo());
	CheckWidths(Type::Float2);
	ASSERT_TRUE(History->Redo());
	CheckWidths(Type::Float3);
	std::vector<DMaterialExpression*> Nodes;
	for (const auto& Expression : Material->GetExpressionCollection().Expressions)
		Nodes.push_back(Expression.Get());
	const auto Built = MIR::BuildGraph(Nodes,
		std::array{FMaterialExpressionInput{Graph->FindNode(Max->front())->GetMaterialExpression()}});
	ASSERT_TRUE(Built);
	EXPECT_EQ(Built.IR.Nodes[Built.Roots.front()].ResultType, Type::Float3);
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), Exponent, {}, true).DidChange());
	CheckWidths(Type::Float2);
}

TEST(FMaterialGraphOperationsTests, MathWidthsPropagateBroadcastAndUndoAtomically)
{
	InitializeDObjectSystem();
	using Type = EMaterialProgramValueType;
	for (const auto Width : {Type::Float2, Type::Float3, Type::Float4})
	{
		auto* Material = NewObject<DMaterial>();
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);

		TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
		Durin::Tests::FTestEditorTransactorOwner Transactions;
		const auto Catalog = EnumerateCatalog();
		const auto Create = [&](DClass* Opcode) {
			const auto Entry = std::ranges::find_if(Catalog, [&](const auto& E) { return E.ExpressionClass == Opcode; });
			return Testing::CreateGraphCatalogNode(*AuthoringGraph, *Entry, 0, 0, {}, false);
		};
		const auto Vector = Create(Testing::GetConstantExpressionClass(Width));
		const auto Scalar = Create(Testing::GetConstantExpressionClass(Type::Float));
		const auto Other = Create(Testing::GetConstantExpressionClass(Width == Type::Float2 ? Type::Float3 : Type::Float2));
		const auto Multiply = Create(DMaterialExpressionMultiply::StaticClass());
		const auto Add = Create(DMaterialExpressionAdd::StaticClass());
		ASSERT_TRUE(Vector); ASSERT_TRUE(Scalar); ASSERT_TRUE(Other); ASSERT_TRUE(Multiply); ASSERT_TRUE(Add);
		const auto M = Multiply->front(), A = Add->front();
		ASSERT_TRUE(Testing::WriteConnection(Material, Testing::ExpressionInput(A, 0), FMaterialProgramLink{M}, false, false).DidChange());
		ASSERT_TRUE(Testing::WriteConnection(Material, Testing::ExpressionInput(M, 1), FMaterialProgramLink{Scalar->front()}, false, false).DidChange());
		const auto Before = CaptureExpressions(*Material);
		const auto Connect = [&](FGuid From, bool Replace, bool Mode = true) {
			return AuthoringGraph->GetSchema().TryCreateConnection(AuthoringGraph->FindNode(From)->GetOutputPin(0), AuthoringGraph->FindNode(M)->GetInputPin(0), Replace, Mode);
		};
		const auto CheckWidths = [&](Type Expected) {
			EXPECT_EQ(AuthoringGraph->FindNode(M)->GetView().Node.ResultType, Expected);
			EXPECT_EQ(AuthoringGraph->FindNode(A)->GetView().Node.ResultType, Expected);
		};
		ASSERT_TRUE(Connect(Vector->front(), false));
		CheckWidths(Width);
		std::vector<DMaterialExpression*> Expressions;
		for (const auto& E : Material->GetExpressionCollection().Expressions) Expressions.push_back(E.Get());
		const std::array Roots{FMaterialExpressionInput{FindMaterialExpression(Material->GetExpressionCollection().Expressions, A)}};
		const auto Built = MIR::BuildGraph(Expressions, Roots);
		ASSERT_TRUE(Built);
		EXPECT_EQ(Built.IR.Nodes[Built.Roots.front()].ResultType, Width);
		EXPECT_TRUE(std::ranges::any_of(Built.IR.Nodes, [&](const auto& N) {
			return N.ResultType == Width && MIR::InRange(N.GetInstruction(), MIR::EComposite::Splat2, MIR::EComposite::Splat4);
		}));
		const auto After = CaptureExpressions(*Material);
		ASSERT_TRUE(Testing::WriteConnection(Material, Testing::ExpressionInput(M, 1), FMaterialProgramLink{Other->front()}, true).DidChange());
		EXPECT_FALSE(HasGraphDiagnostics(*Material));
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(CaptureExpressions(*Material), After);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(CaptureExpressions(*Material), Before);
		CheckWidths(Type::Float);
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_EQ(CaptureExpressions(*Material), After);
		CheckWidths(Width);
		ASSERT_TRUE(Connect(Scalar->front(), true, false));
		CheckWidths(Type::Float);
		const auto MakeVector = Create(DMaterialExpressionMakeVector2::StaticClass());
		ASSERT_TRUE(MakeVector);
		ASSERT_TRUE(Testing::WriteConnection(Material, Testing::ExpressionInput(MakeVector->front(), 0), FMaterialProgramLink{A}, false, false).DidChange());
		const auto Fixed = CaptureExpressions(*Material);
		ASSERT_TRUE(Connect(Vector->front(), true));
		EXPECT_FALSE(HasGraphDiagnostics(*Material));
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(CaptureExpressions(*Material), Fixed);
	}
}

TEST(FMaterialGraphOperationsTests, FixedInputsBroadcastScalarsAndUndoWithoutAuthoredConversionNodes)
{
	InitializeDObjectSystem();
	using Type = EMaterialProgramValueType;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);

	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const auto Catalog = EnumerateCatalog();
	const auto Create = [&](DClass* Opcode) {
		const auto Entry = std::ranges::find_if(Catalog, [&](const auto& E) { return E.ExpressionClass == Opcode; });
		return Testing::CreateGraphCatalogNode(*AuthoringGraph, *Entry, 0, 0, {}, false);
	};
	const auto Scalar = Create(Testing::GetConstantExpressionClass(Type::Float));
	const auto Vector = Create(Testing::GetConstantExpressionClass(Type::Float2));
	const auto Surface = Create(DMaterialExpressionMakeMaterialAttributes::StaticClass());
	ASSERT_TRUE(Scalar); ASSERT_TRUE(Vector); ASSERT_TRUE(Surface);
	const auto S = Scalar->front(), V = Vector->front(), M = Surface->front();
	const auto Before = CaptureExpressions(*Material);
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), Testing::ExpressionInput(M, 0), FMaterialProgramLink{S}, false).DidChange());
	const auto After = CaptureExpressions(*Material);
	EXPECT_EQ(Material->GetExpressionCollection().Expressions.size(), 3u);
	const auto View = Testing::CaptureGraphView(*AuthoringGraph);
	const auto& Types = FindViewNode(View, M)->Inputs[0].AcceptedTypes;
	EXPECT_NE(std::ranges::find(Types, Type::Float), Types.end());
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), Testing::ExpressionInput(M, 0), FMaterialProgramLink{V}, true).DidChange());
	EXPECT_TRUE(HasGraphDiagnostics(*Material));
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), Testing::ExpressionInput(M, 2), FMaterialProgramLink{V}, false).DidChange());
	EXPECT_FALSE(HasGraphDiagnostics(*Material));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), After);
	ASSERT_TRUE(Transactions->Undo()); EXPECT_EQ(CaptureExpressions(*Material), Before);
	ASSERT_TRUE(Transactions->Redo()); EXPECT_EQ(CaptureExpressions(*Material), After);
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), EMaterialProperty::MP_BaseColor, FMaterialProgramLink{S}, true).DidChange());
	EXPECT_EQ(Material->GetNumericInputForProperty(EMaterialProperty::MP_BaseColor)->Connection.GetExpressionId(), S);
	std::vector<DMaterialExpression*> Expressions;
	for (const auto& E : Material->GetExpressionCollection().Expressions) Expressions.push_back(E.Get());
	const auto Built = MIR::FGraphBuilder(Expressions).FinishSurface(Material->CaptureRootInputs());
	ASSERT_TRUE(Built);
	EXPECT_TRUE(MIR::Matches(Built.IR.Nodes[Built.IR.GetAttribute(EMaterialProperty::MP_BaseColor).ExpressionIndex].GetInstruction(), MIR::FInstruction{MIR::EComposite::Splat3}));
	ASSERT_TRUE(Transactions->Undo()); EXPECT_FALSE(Material->GetNumericInputForProperty(EMaterialProperty::MP_BaseColor)->Connection.IsConnected());
	ASSERT_TRUE(Transactions->Redo()); EXPECT_EQ(Material->GetNumericInputForProperty(EMaterialProperty::MP_BaseColor)->Connection.GetExpressionId(), S);

	const auto Wide = Create(Testing::GetConstantExpressionClass(Type::Float4));
	ASSERT_TRUE(Wide);
	const auto Emissive = EMaterialProperty::MP_EmissiveColor;
	EXPECT_FALSE(AuthoringGraph->GetSchema().CanCreateConnection(Testing::ResolvePin(*AuthoringGraph, FMaterialProgramLink{V}),
		AuthoringGraph->FindRootPin(Emissive)).Allows(true));
	ASSERT_TRUE(Testing::TryCreateConnection(*AuthoringGraph, FMaterialProgramLink{Wide->front()}, Emissive, false, false).DidChange());
	EXPECT_EQ(Material->GetExpressionInputForProperty(Emissive)->GetExpressionId(), Wide->front());
}

TEST(FMaterialGraphOperationsTests, FunctionLerpAcceptsVectorAlphaAndTracksItsWidth)
{
	InitializeDObjectSystem();
	using Type = EMaterialProgramValueType;
	auto* Function = NewObject<DMaterialFunction>();

	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Function));
	const auto Vector = Testing::CreateGraphCatalogNode(*AuthoringGraph, Testing::GetConstantExpressionClass(Type::Float3));
	const auto Scalar = Testing::CreateGraphCatalogNode(*AuthoringGraph, Testing::GetConstantExpressionClass(Type::Float));
	ASSERT_TRUE(Vector); ASSERT_TRUE(Scalar);
	const auto V = Vector->front(), S = Scalar->front();
	const auto Normalize = Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionNormalize::StaticClass(), {V});
	ASSERT_TRUE(Normalize) << ::Durin::MaterialEditor::FormatMaterialGraphCommandResult(Normalize);
	const auto N = Normalize->front();
	const auto Lerp = Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionLerp::StaticClass(), {N});
	ASSERT_TRUE(Lerp) << ::Durin::MaterialEditor::FormatMaterialGraphCommandResult(Lerp);
	const auto L = Lerp->front();
	const auto View = Testing::CaptureGraphView(*AuthoringGraph);
	EXPECT_EQ(FindViewNode(View, N)->Node.ResultType, Type::Float3);
	EXPECT_EQ(FindViewNode(View, L)->Node.ResultType, Type::Float3);
	ASSERT_TRUE(Testing::WriteConnection(Function, Testing::ExpressionInput(N, 0), FMaterialProgramLink{S}, true, false).DidChange());
	ASSERT_TRUE(Testing::WriteConnection(Function, Testing::ExpressionInput(L, 2), FMaterialProgramLink{V}, false, false).DidChange());
	EXPECT_FALSE(HasGraphDiagnostics(*Function));
	EXPECT_EQ(AuthoringGraph->FindNode(L)->GetView().Node.ResultType, Type::Float3);
	ASSERT_TRUE(Testing::WriteConnection(Function, Testing::ExpressionInput(L, 2), FMaterialProgramLink{S}, true, false).DidChange());
	EXPECT_EQ(AuthoringGraph->FindNode(L)->GetView().Node.ResultType, Type::Float);
	ASSERT_TRUE(Testing::WriteConnection(Function, Testing::ExpressionInput(N, 0), FMaterialProgramLink{}, true, false).DidChange());
	ASSERT_TRUE(Testing::WriteConnection(Function, Testing::ExpressionInput(N, 0), FMaterialProgramLink{V}, false, false).DidChange());
}

TEST(FMaterialGraphOperationsTests, CompactInputCommandsPreserveSharingFallbacksAndUndo)
{
	InitializeDObjectSystem();
	auto* Material = NewObject<DMaterial>();
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);

	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const auto Created = Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionMultiply::StaticClass(), {}, 400, 200, true);
	ASSERT_TRUE(Created) << ::Durin::MaterialEditor::FormatMaterialGraphCommandResult(Created);
	const auto Id = Created.value()[0];
	const auto Before = CaptureExpressions(*Material);
	const auto Extracted = AuthoringGraph->FindNode(Id)->ExtractInputDefault(Testing::ResolvePin(*AuthoringGraph->FindNode(Id), Testing::ExpressionInput(Id, 1))).transform(Testing::GraphNodeId);
	ASSERT_TRUE(Extracted) << ::Durin::MaterialEditor::FormatMaterialGraphCommandResult(Extracted);
	const auto ExtractedId = Extracted.value();
	ASSERT_TRUE(Testing::WriteConnection(Material, Testing::ExpressionInput(Id, 0), FMaterialProgramLink{ExtractedId}, false).DidChange());
	ASSERT_TRUE(AuthoringGraph->FindNode(Id)->InlineInputNode(Testing::ResolvePin(*AuthoringGraph->FindNode(Id), Testing::ExpressionInput(Id, 1))));
	EXPECT_TRUE(std::ranges::any_of(Material->GetExpressionCollection().Expressions, [&](const auto& Node) { return Node->Id == ExtractedId; }));
	ASSERT_TRUE(AuthoringGraph->FindNode(Id)->InlineInputNode(Testing::ResolvePin(*AuthoringGraph->FindNode(Id), Testing::ExpressionInput(Id, 0))));
	EXPECT_FALSE(std::ranges::any_of(Material->GetExpressionCollection().Expressions, [&](const auto& Node) { return Node->Id == ExtractedId; }));
	for (int Index = 0; Index < 4; ++Index) ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), Before);
	for (int Index = 0; Index < 4; ++Index) ASSERT_TRUE(Transactions->Redo());
	const auto* Node = FindExpression<DMaterialExpressionMultiply>(*Material, Id);
	ASSERT_NE(Node, nullptr);
	EXPECT_EQ(Node->ConstA, 1.f);
	EXPECT_EQ(Node->ConstB, 1.f);
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, RemovalAndInliningReplayDownstreamWidthsOnBothGraphOwners)
{
	using Type = EMaterialProgramValueType;
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	for (DObject* Owner : std::array<DObject*, 2>{Material.Get(), Function.Get()})
	{
		SCOPED_TRACE(Owner == Material.Get() ? "material" : "material function");
		Durin::Tests::FTestEditorTransactorOwner Transactions;
		TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Owner));
		auto Vector = Testing::MakeGraphExpression<DMaterialExpressionVector2Constant>();
		Vector->Value = FVector2(2, 3);
		const auto Source = AuthoringGraph->CreateExpression(*Vector, 0, 0, false).transform(Testing::GraphNodeId);
		const auto Scalar = Testing::CreateGraphConstant(*AuthoringGraph, 4);
		ASSERT_TRUE(Source);
		ASSERT_TRUE(Scalar);
		const auto Add = Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionAdd::StaticClass(), {Source.value()});
		ASSERT_TRUE(Add);
		const auto AddId = Add->front();
		const auto Multiply = Testing::CreateGraphCatalogNode(*AuthoringGraph, DMaterialExpressionMultiply::StaticClass(), {AddId});
		ASSERT_TRUE(Multiply);
		const auto B = Testing::ExpressionInput(AddId, 1);
		ASSERT_TRUE(Testing::TryCreateConnection(*AuthoringGraph, B, FMaterialProgramLink{Scalar.value()},
			false, false).DidChange());
		auto* Target = Cast<DMaterialExpressionAdd>(AuthoringGraph->FindNode(AddId)->GetMaterialExpression());
		auto* Downstream = Cast<DMaterialExpressionMultiply>(AuthoringGraph->FindNode(Multiply->front())->GetMaterialExpression());
		ASSERT_TRUE(Target && Downstream);

		EXPECT_EQ(Target->ConstB, 1.f);
		ASSERT_TRUE(Testing::WriteConnection(Owner, B, FMaterialProgramLink{}, true).DidChange());
		EXPECT_FALSE(Target->B.IsConnected());

		EXPECT_EQ(Target->ConstB, 1.f);
		ASSERT_TRUE(Transactions->Undo());
		ASSERT_TRUE(Target->B.IsConnected());
		auto Revision = [&] { return Owner == Material.Get() ? Material->GetMaterialCompileDebugInfo().AuthoredRevision : Function->GetFunctionRevision(); };
		auto PreviousRevision = Revision();
		const auto Check = [&](Type Width) {
			EXPECT_EQ(Target->GetOutputValueType(0), Width);
			EXPECT_EQ(Downstream->GetOutputValueType(0), Width);
			EXPECT_EQ(Downstream->A.Expression.Get(), Target);
			EXPECT_GT(Revision(), PreviousRevision);
			PreviousRevision = Revision();
		};
		auto* OriginalSource = Target->A.Expression.Get();
		ASSERT_NE(OriginalSource, nullptr);
		ASSERT_TRUE(AuthoringGraph->RemoveNodes(std::array{Source.value()}));
		EXPECT_FALSE(Target->A.IsConnected());
		Check(Type::Float);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(Target->A.Expression.Get(), OriginalSource);
		Check(Type::Float2);
		ASSERT_TRUE(Transactions->Redo());
		Check(Type::Float);
		auto* OriginalScalar = Target->B.Expression.Get();
		ASSERT_NE(OriginalScalar, nullptr);
		ASSERT_TRUE(AuthoringGraph->FindNode(AddId)->InlineInputNode(Testing::ResolvePin(*AuthoringGraph->FindNode(AddId), B)));
		EXPECT_FALSE(AuthoringGraph->FindNode(Scalar.value()));
		EXPECT_EQ(Target->ConstB, 4);
		Check(Type::Float);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(Target->B.Expression.Get(), OriginalScalar);
		Check(Type::Float);
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_FALSE(Target->B.IsConnected());
		Check(Type::Float);
		const auto Extracted = AuthoringGraph->FindNode(AddId)->ExtractInputDefault(Testing::ResolvePin(*AuthoringGraph->FindNode(AddId), B)).transform(Testing::GraphNodeId);
		ASSERT_TRUE(Extracted);

		const auto ConstantId = Extracted.value();
		auto* Constant = Target->B.Expression.Get();
		ASSERT_TRUE(AuthoringGraph->FindNode(ConstantId));
		EXPECT_EQ(AuthoringGraph->FindNode(ConstantId)->GetMaterialExpression(), Constant);
		const auto Position = AuthoringGraph->FindNode(ConstantId)->GetView().Presentation;
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_FALSE(AuthoringGraph->FindNode(ConstantId));
		EXPECT_FALSE(Target->B.IsConnected());
		EXPECT_EQ(Target->ConstB, 4);
		ASSERT_TRUE(Transactions->Redo());
		ASSERT_TRUE(AuthoringGraph->FindNode(ConstantId));
		EXPECT_EQ(AuthoringGraph->FindNode(ConstantId)->GetView().Presentation, Position);
		EXPECT_EQ(Target->B.Expression.Get(), Constant);
	}
}

TEST(FMaterialGraphOperationsTests, ScalarArithmeticDefaultsPreserveVectorsAndUndoTheConnectionTogether)
{
	InitializeDObjectSystem();
	const auto Check = []<class T>(float ExpectedA, float ExpectedB) {
		auto* Material = NewObject<DMaterial>();
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		auto* Expression = NewObject<T>();
		Expression->Id = FGuid::NewGuid();
		const auto Id = Expression->Id;
		ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Expression}, {}));
		TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
		Durin::Tests::FTestEditorTransactorOwner Transactions;
		const auto Key = Testing::ExpressionInput(Id, 1);
		const FMaterialInputDefault Vector{.Kind = EMaterialInputDefaultKind::Literal,
			.Type = EMaterialProgramValueType::Float2, .Literal = {2, 3}};
		ASSERT_TRUE(Testing::WriteInputDefault(Material, Key, Vector));
		auto FindOperandOwner = [&] { return Cast<T>(FindMaterialExpression(Material->GetExpressionCollection().Expressions, Id)); };
		auto* Source = Cast<DMaterialExpressionVector2Constant>(FindOperandOwner()->B.Expression.Get());
		ASSERT_NE(Source, nullptr);
		EXPECT_EQ(Source->Value, FVector2(2, 3));
		EXPECT_EQ(FindOperandOwner()->GetOutputValueType(0), EMaterialProgramValueType::Float2);
		EXPECT_FALSE(Graph->FindNode(Id)->InlineInputNode(Testing::ResolvePin(*Graph->FindNode(Id), Key)));
		EXPECT_FALSE(Testing::WriteInputDefault(Material, Key, Vector));
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(Material->GetExpressionCollection().Expressions.size(), 1u);
		EXPECT_FALSE(FindOperandOwner()->B.IsConnected());
		EXPECT_EQ(FindOperandOwner()->ConstB, ExpectedB);
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_EQ(Material->GetExpressionCollection().Expressions.size(), 2u);
		EXPECT_TRUE(FindOperandOwner()->B.IsConnected());
		ASSERT_TRUE(Testing::WriteInputDefault(Material, Testing::ExpressionInput(Id, 0),
			{.Kind = EMaterialInputDefaultKind::Literal, .Type = EMaterialProgramValueType::Float2, .Literal = {4, 4}}));
		EXPECT_EQ(FindOperandOwner()->ConstA, 4);
		EXPECT_EQ(FindOperandOwner()->GetOutputValueType(0), EMaterialProgramValueType::Float2);
		const auto First = Testing::ExpressionInput(Id, 0);
		ASSERT_TRUE(Testing::WriteInputDefault(Material, First, {}));
		EXPECT_EQ(FindOperandOwner()->ConstA, ExpectedA);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(FindOperandOwner()->ConstA, 4.f);
	};
	Check.operator()<DMaterialExpressionAdd>(0.f, 1.f);
	Check.operator()<DMaterialExpressionSubtract>(1.f, 1.f);
	Check.operator()<DMaterialExpressionMultiply>(0.f, 1.f);
	Check.operator()<DMaterialExpressionDivide>(1.f, 2.f);
	Check.operator()<DMaterialExpressionMinimum>(0.f, 1.f);
	Check.operator()<DMaterialExpressionMaximum>(0.f, 1.f);
}

TEST(FMaterialGraphOperationsTests, UniformVectorInliningPreservesAddWidth)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	auto Vector = Testing::MakeGraphExpression<DMaterialExpressionVector2Constant>();
	Vector->Value = FVector2(3, 3);
	const auto Source = Graph->CreateExpression(*Vector, 0, 0, false).transform(Testing::GraphNodeId);
	const auto Scalar = Testing::CreateGraphConstant(*Graph, 2);
	ASSERT_TRUE(Source && Scalar);
	const auto Nodes = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionAdd::StaticClass(), {Source.value()});
	ASSERT_TRUE(Nodes);
	const auto Id = Nodes->front();
	const auto B = Testing::ExpressionInput(Id, 1);
	ASSERT_TRUE(Testing::TryCreateConnection(*Graph, B, FMaterialProgramLink{Scalar.value()}, false, false).DidChange());
	const auto InlineA = [&] {
		auto* Node = Graph->FindNode(Id);
		return Node->InlineInputNode(Testing::ResolvePin(*Node, Testing::ExpressionInput(Id, 0)), false);
	};
	EXPECT_FALSE(InlineA());
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), B, FMaterialProgramLink{}, true, false).DidChange());
	EXPECT_FALSE(InlineA());
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), B, FMaterialProgramLink{Source.value()}, false, false).DidChange());
	ASSERT_TRUE(InlineA());
	const auto* Add = Cast<DMaterialExpressionAdd>(Graph->FindNode(Id)->GetMaterialExpression());
	ASSERT_NE(Add, nullptr);
	EXPECT_EQ(Add->GetOutputValueType(0), EMaterialProgramValueType::Float2);
	EXPECT_EQ(Add->ConstA, 3);
	EXPECT_FALSE(Add->A.IsConnected());
}

TEST(FMaterialGraphOperationsTests, TypedInputDefaultsCoverWidthsCoordinatesAndFunctionBindings)
{
	InitializeDObjectSystem();
	auto* Material = NewObject<DMaterial>();
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);

	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	for (uint32 Width = 1; Width <= 4; ++Width)
	{
		auto* Negate = NewObject<DMaterialExpressionNegate>();
		Negate->Id = FGuid::NewGuid();

		Negate->Input.SetConstant(std::vector<float>(Width, 1.f));
		const auto Id = Negate->Id;
		ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Negate}, {}));
		ASSERT_TRUE(Material->SetMaterialGraphPresentation({.Nodes = {{Id, 400, 100}}}) != Durin::EMaterialGraphPresentationResult::Rejected);
		const auto Pin = Testing::ExpressionInput(Id, 0);
		auto* Node = AuthoringGraph->FindNode(Id);
		ASSERT_EQ(Node->GetView().Outputs.front().Type, static_cast<EMaterialProgramValueType>(Width - 1));
		ASSERT_TRUE(Node->ExtractInputDefault(Testing::ResolvePin(*Node, Pin), false));
		ASSERT_EQ(Material->GetExpressionCollection().Expressions.size(), 2u);
		EXPECT_EQ(Material->GetExpressionCollection().Expressions.back()->GetClass(),
			(std::array{DMaterialExpressionScalarConstant::StaticClass(), DMaterialExpressionVector2Constant::StaticClass(),
				DMaterialExpressionVector3Constant::StaticClass(), DMaterialExpressionVector4Constant::StaticClass()})[Width - 1]);
		Node = AuthoringGraph->FindNode(Id);
		EXPECT_EQ(static_cast<bool>(Node->InlineInputNode(Testing::ResolvePin(*Node, Pin), false)), Width == 1);
		EXPECT_EQ(Negate->Input.Constant, std::vector<float>(Width, 1.f));
	}
	auto* Coordinates = NewObject<DMaterialExpressionTextureCoordinates>();
	Coordinates->Id = FGuid::NewGuid();
	const auto CoordinatesId = Coordinates->Id;
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Coordinates}, {}));
	ASSERT_TRUE(Material->SetMaterialGraphPresentation({.Nodes = {{CoordinatesId, 400, 100}}}) != Durin::EMaterialGraphPresentationResult::Rejected);
	ASSERT_TRUE(Testing::WriteInputDefault(Material, Testing::ExpressionInput(CoordinatesId, 0, {}), {.Kind = EMaterialInputDefaultKind::Literal,
		.Type = EMaterialProgramValueType::Float3, .Literal = {2, 3, 4}}, false));
	EXPECT_TRUE(HasGraphDiagnostics(*Material));
	ASSERT_TRUE(Testing::WriteInputDefault(Material, Testing::ExpressionInput(CoordinatesId, 0, {}), {.Kind = EMaterialInputDefaultKind::Literal,
		.Type = EMaterialProgramValueType::Float, .Literal = {2}}));
	ASSERT_TRUE(AuthoringGraph->FindNode(CoordinatesId)->ExtractInputDefault(Testing::ResolvePin(*AuthoringGraph->FindNode(CoordinatesId), Testing::ExpressionInput(CoordinatesId, 0))));
	ASSERT_TRUE(AuthoringGraph->FindNode(CoordinatesId)->InlineInputNode(Testing::ResolvePin(*AuthoringGraph->FindNode(CoordinatesId), Testing::ExpressionInput(CoordinatesId, 0))));
	EXPECT_EQ(Cast<DMaterialExpressionTextureCoordinates>(Material->GetExpressionCollection().Expressions.front().Get())->Channel.Constant, (std::vector<float>{2}));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Material->GetExpressionCollection().Expressions.size(), 2u);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Material->GetExpressionCollection().Expressions.size(), 1u);

	auto* Function = NewObject<DMaterialFunction>();
	FMaterialFunctionSignature Signature;
	const auto InputId = FGuid::NewGuid(), OutputId = FGuid::NewGuid();
	Signature.Inputs.push_back({.Id = InputId, .Type = EMaterialProgramValueType::Float3, .Name = "Value",
		.Default = {.Kind = EMaterialFunctionDefaultKind::Numeric}});
	Signature.Outputs.push_back({.Id = OutputId, .Type = EMaterialProgramValueType::Float3, .Name = "Result"});
	auto* Input = NewObject<DMaterialExpressionFunctionInput>();
	Input->Id = FGuid::NewGuid(); Input->Port.Id = InputId;
	auto* Output = NewObject<DMaterialExpressionFunctionOutput>();
	Output->Id = FGuid::NewGuid(); Output->Port.Id = OutputId; Output->Source = {Input};
	ASSERT_TRUE(Function->SetFunctionExpressions(Durin::Testing::WithFunctionPorts(Signature, std::array<DMaterialExpression*, 2>{Input, Output})));
	ASSERT_TRUE(Material->SetMaterialExpressions({}, {}));
	const auto Created = AuthoringGraph->InsertFunctionCall(*Function, 400, 100, false).transform(Testing::GraphNodeId);
	ASSERT_TRUE(Created) << ::Durin::MaterialEditor::FormatMaterialGraphCommandResult(Created);
	const auto CallId = Created.value();
	ASSERT_TRUE(Testing::WriteInputDefault(Material, Testing::ExpressionInput(CallId, 0, InputId), {.Kind = EMaterialInputDefaultKind::Literal,
		.Type = EMaterialProgramValueType::Float3, .Literal = {4, 5, 6}}, false));
	Transactions->Reset();
	const auto FindCallInput = [&] { return Testing::ResolvePin(*AuthoringGraph, Testing::ExpressionInput(CallId, 0, InputId)); };
	const auto BeforeExtract = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
	const auto Extracted = AuthoringGraph->FindNode(CallId)->ExtractInputDefault(FindCallInput()).transform(Testing::GraphNodeId);
	ASSERT_TRUE(Extracted);
	EXPECT_EQ(Transactions->GetQueueLength(), 1u);
	EXPECT_GT(Material->GetMaterialCompileDebugInfo().AuthoredRevision, BeforeExtract);
	EXPECT_EQ(Material->GetExpressionCollection().Expressions.size(), 2u);
	const auto BeforeInline = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
	ASSERT_TRUE(AuthoringGraph->FindNode(CallId)->InlineInputNode(FindCallInput()));
	EXPECT_EQ(Transactions->GetQueueLength(), 2u);
	EXPECT_GT(Material->GetMaterialCompileDebugInfo().AuthoredRevision, BeforeInline);
	EXPECT_EQ(Material->GetExpressionCollection().Expressions.size(), 1u);
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(AuthoringGraph->FindNode(*Extracted));
	EXPECT_EQ(FindCallInput()->LinkedTo.size(), 1u);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_FALSE(AuthoringGraph->FindNode(*Extracted));
	EXPECT_TRUE(FindCallInput()->LinkedTo.empty());
	const auto* Call = Cast<DMaterialExpressionFunctionCall>(Material->GetExpressionCollection().Expressions.front().Get());
	ASSERT_NE(Call, nullptr);
	ASSERT_EQ(Call->FunctionInputs.size(), 1u);
	EXPECT_EQ(Call->FunctionInputs.front().InputDefault, (std::vector<float>{4, 5, 6}));
	EXPECT_FALSE(Call->FunctionInputs.front().Input.IsConnected());
	MarkAsGarbage(Material);
	MarkAsGarbage(Function);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, ReplacementDraftCannotMutateOwnerOrHistoryAfterCommit)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material.Get()));
	const auto Created = Testing::CreateGraphConstant(*AuthoringGraph, 0.25f);
	ASSERT_TRUE(Created);
	auto Draft = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>(Created.value());
	auto* Constant = Draft.Get();
	ASSERT_NE(Constant, nullptr);
	EXPECT_NE(Constant, Material->GetExpressionCollection().Expressions.front().Get());
	Constant->Value = 0.5f;
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	ASSERT_TRUE(AuthoringGraph->ReplaceExpression(*Constant));
	Constant->Value = 0.9f;
	const auto Read = [&]() { return Cast<DMaterialExpressionScalarConstant>(Material->GetExpressionCollection().Expressions.front().Get())->Value; };
	EXPECT_FLOAT_EQ(Read(), 0.5f);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FLOAT_EQ(Read(), 0.25f);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_FLOAT_EQ(Read(), 0.5f);
	const auto Revision = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
	Constant->Value = std::numeric_limits<float>::quiet_NaN();
	EXPECT_FALSE(AuthoringGraph->FindNode(Constant->Id)->SetConstantValue(FMaterialParameterValue::MakeScalar(Constant->Value)));
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FLOAT_EQ(Read(), 0.25f);
}

TEST(FMaterialGraphOperationsTests, TypedReplacementRejectsRecursiveFunctionTargetsAtomically)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterialFunction> Caller(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Callee(NewObject<DMaterialFunction>());
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Caller.Get()));
	const auto Inserted = AuthoringGraph->InsertFunctionCall(*Callee.Get(), 0, 0).transform(Testing::GraphNodeId);
	ASSERT_TRUE(Inserted) << ::Durin::MaterialEditor::FormatMaterialGraphCommandResult(Inserted);
	const auto Revision = Caller->GetFunctionRevision();
	TStrongObjectPtr<DMaterialExpressionFunctionCall> Replacement(NewObject<DMaterialExpressionFunctionCall>());
	Replacement->Id = Inserted.value();
	Replacement->Function = Caller.Get();
	for (const auto& Port : Caller->GetFunctionSignature().Outputs) Replacement->FunctionOutputs.push_back({Port.Id, Port.Type});
	const auto Rejected = AuthoringGraph->ReplaceExpression(*Replacement.Get());
	ASSERT_FALSE(Rejected);
	EXPECT_NE(FormatMaterialGraphCommandResult(Rejected).find("recursive"), std::string::npos);
	EXPECT_EQ(Caller->GetFunctionRevision(), Revision);
	EXPECT_EQ(Cast<DMaterialExpressionFunctionCall>(Caller->GetExpressionCollection().Expressions.back().Get())->Function.Get(), Callee.Get());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Caller->GetExpressionCollection().Expressions.size(), 2u);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Caller->GetExpressionCollection().Expressions.size(), 3u);
}

TEST(FMaterialGraphOperationsTests, TypedReplacementKeepsIndependentHistoryAndMaskWidth)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialExpressionVector4Constant> Constant(NewObject<DMaterialExpressionVector4Constant>());
	Constant->Id = FGuid::NewGuid();
	Constant->Value = {0.1, 0.2, 0.3, 0.4};
	TStrongObjectPtr<DMaterialExpressionComponentMask> Mask(NewObject<DMaterialExpressionComponentMask>());
	Mask->Id = FGuid::NewGuid();
	Mask->Input = {Constant.Get()};
	Mask->SetChannels({true, true, false, false});
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 2>{Constant.Get(), Mask.Get()}, {}));
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	const auto Id = Constant->Id;
	Constant->Value = {0.5, 0.6, 0.7, 0.8};
	ASSERT_TRUE(AuthoringGraph->ReplaceExpression(*Constant.Get()));
	Constant->Value = {9, 9, 9, 9};
	const auto ReadValue = [&]() { return Cast<DMaterialExpressionVector4Constant>(Material->GetExpressionCollection().Expressions[0].Get())->Value; };
	EXPECT_EQ(ReadValue(), FVector4(0.5, 0.6, 0.7, 0.8));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(ReadValue(), FVector4(0.1, 0.2, 0.3, 0.4));
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(ReadValue(), FVector4(0.5, 0.6, 0.7, 0.8));
	EXPECT_EQ(Material->GetExpressionCollection().Expressions[0]->GetOuter(), Material.Get());
	const auto ReadComponents = [&]() { return Cast<DMaterialExpressionComponentMask>(Material->GetExpressionCollection().Expressions[1].Get())->GetChannels(); };
	ASSERT_TRUE(AuthoringGraph->FindNode(Mask->Id)->SetComponentMask({false, false, false, true}));
	EXPECT_EQ(ReadComponents(), (std::array{false, false, false, true}));
	const auto Revision = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
	EXPECT_FALSE(AuthoringGraph->FindNode(Id)->SetConstantValue(FMaterialParameterValue::MakeTexture(nullptr)));
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(ReadComponents(), (std::array{true, true, false, false}));
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(ReadComponents(), (std::array{false, false, false, true}));
}

TEST(FMaterialGraphOperationsTests, RootCommandsRespectExtendedPropertiesAndSpatialSemantics)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	using P = EMaterialProperty;
	EXPECT_FALSE(MaterialEditing::AddTextureToSurfaceOutput(*Material, {.Output = P::MP_WorldPositionOffset}, false));
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	EXPECT_FALSE(Graph->PromoteInputToParameter(Graph->FindRootPin(P::MP_Normal), false));
	EXPECT_TRUE(Material->GetExpressionCollection().Expressions.empty());
	for (const auto Property : {P::MP_WorldPositionOffset, P::MP_Specular, P::MP_ClearCoat, P::MP_ClearCoatRoughness})
	{
		SCOPED_TRACE(uint32(Property));
		ASSERT_TRUE(Graph->PromoteInputToParameter(Graph->FindRootPin(Property), false));
		EXPECT_TRUE(Material->GetExpressionInputForProperty(Property)->IsConnected());
		EXPECT_FALSE(MaterialEditing::CanPromoteSurfaceOutput(*Material, Property));
	}
	EXPECT_TRUE(PrepareAuthoredMaterialProgram(*Material));
}

TEST(FMaterialGraphOperationsTests,
	MaterialOutputPromotionTextureAndDisconnectAreAtomic)
{
	InitializeDObjectSystem();
	DMaterial* Material = NewObject<DMaterial>();
	ASSERT_NE(Material, nullptr);
	ASSERT_TRUE(Material->SetMaterialExpressions({}, {}));
	ASSERT_EQ(Material->GetExpressionCollection().Expressions.size(), 0u);
	Durin::Tests::FTestEditorTransactorOwner Transactions;

	FMaterialProgramLiteral EditedBaseColor{0.2f, 0.3f, 0.4f, 0.0f};
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	const auto Root = EMaterialProperty::MP_BaseColor;
	ASSERT_TRUE(Graph->GetRootNode()->PinDefaultValueChanged(Testing::ResolvePin(*Graph->GetRootNode(), Root), {.Kind = EMaterialInputDefaultKind::Literal, .Type = EMaterialProgramValueType::Float3, .Literal = EditedBaseColor}));
	const auto Promoted = Graph->PromoteInputToParameter(Graph->FindRootPin(Root)).transform(Testing::NodeIds);
	ASSERT_TRUE(Promoted) << FormatMaterialGraphCommandResult(Promoted);

	EXPECT_EQ(Material->GetExpressionCollection().Expressions.size(), 1u);
	EXPECT_TRUE(Material->GetNumericInputForProperty(EMaterialProperty::MP_BaseColor)->Connection.IsConnected());
	const auto* PromotedParameter = FindExpression<DMaterialExpressionParameter>(*Material, Promoted->front());
	ASSERT_NE(PromotedParameter, nullptr);
	const auto ParameterId = PromotedParameter->Metadata.Id;
	FVector4 BaseColor;
	ASSERT_TRUE(ReadVector4Parameter(*Material,
		Material->FindParameterDefinition(ParameterId)->Name, BaseColor));
	EXPECT_NEAR(BaseColor.x, 0.2, 1.e-6);
	EXPECT_NEAR(BaseColor.y, 0.3, 1.e-6);
	EXPECT_NEAR(BaseColor.z, 0.4, 1.e-6);
	const auto PromotedGraph = PrepareAuthoredMaterialProgram(*Material);
	ASSERT_TRUE(PromotedGraph);
	const auto& PromotedDependencies = PromotedGraph.ActiveParameters;
	ASSERT_EQ(PromotedDependencies.size(), 1u);
	EXPECT_EQ(PromotedDependencies.front().Id,
		Material->FindParameterDefinition(ParameterId)->Name.ToString());
	const uint64 CompileGeneration =
		Material->GetMaterialCompileDebugInfo().RequestId;
	ASSERT_TRUE(Testing::WritePreviewParameter(*Material, ParameterId, FVector4(0.7, 0.6, 0.5, 0)));
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId,
		CompileGeneration);
	ASSERT_TRUE(ReadVector4Parameter(*Material,
		Material->FindParameterDefinition(ParameterId)->Name, BaseColor));
	EXPECT_EQ(BaseColor, FVector4(0.7, 0.6, 0.5, 0));
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(ReadVector4Parameter(*Material,
		Material->FindParameterDefinition(ParameterId)->Name, BaseColor));
	EXPECT_NEAR(BaseColor.x, 0.2, 1.e-6);
	EXPECT_NEAR(BaseColor.y, 0.3, 1.e-6);
	EXPECT_NEAR(BaseColor.z, 0.4, 1.e-6);
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(Transactions->Undo());

	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Material->GetExpressionCollection().Expressions.size(), 0u);
	EXPECT_TRUE(Material->GetParameterDefinitions().empty());
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(Testing::WriteConnection(&*Material, EMaterialProperty::MP_BaseColor, FMaterialProgramLink{}, true).DidChange());
	EXPECT_FALSE(Material->GetNumericInputForProperty(EMaterialProperty::MP_BaseColor)->Connection.IsConnected());
	EXPECT_EQ(ReadMaterialNumericDefault(*Material->GetNumericInputForProperty(EMaterialProperty::MP_BaseColor), EMaterialProperty::MP_BaseColor),
		(std::vector<float>{EditedBaseColor.X, EditedBaseColor.Y, EditedBaseColor.Z}));
	const auto DisconnectedGraph = PrepareAuthoredMaterialProgram(*Material);
	ASSERT_TRUE(DisconnectedGraph);
	EXPECT_TRUE(DisconnectedGraph.ActiveParameters.empty());

	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
	const auto Revision = [&] { return Material->GetMaterialCompileDebugInfo().AuthoredRevision; };
	const auto BeforeTexture = Revision();
	const auto Textured = MaterialEditing::AddTextureToSurfaceOutput(*Material, {
			.Output = EMaterialProperty::MP_Normal,
			.X = 400,
			.Y = 200}).transform(Testing::ExpressionNodeId);
	ASSERT_TRUE(Textured) << FormatMaterialGraphCommandResult(Textured);

	EXPECT_EQ(Revision(), BeforeTexture + 1);
	EXPECT_EQ(Material->GetNumericInputForProperty(EMaterialProperty::MP_Normal)->Connection.OutputIndex, 1u);
	const auto* NormalSample = FindExpression<DMaterialExpressionTextureSampleParameter2D>(*Material, *Textured);
	ASSERT_NE(NormalSample, nullptr);
	EXPECT_EQ(NormalSample->TextureUsage, ETextureUsage::Normal);
	EXPECT_EQ(NormalSample->DefaultValue.TextureFallback, EMaterialTextureFallback::FlatRGNormal);
	EXPECT_FALSE(NormalSample->UV.Connection.IsConnected());
	const FMaterialProgramPreparationResult Normalized = PrepareAuthoredMaterialProgram(*Material);
	ASSERT_TRUE(Normalized);
	EXPECT_EQ(std::ranges::count_if(Normalized.IR.Nodes, [](const auto& Node) {
		return MIR::Matches(Node.Instruction, MIR::ETexture::TextureSample2D);
	}), 1);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FALSE(Material->GetNumericInputForProperty(EMaterialProperty::MP_Normal)->Connection.IsConnected());
	EXPECT_EQ(Revision(), BeforeTexture + 2);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Revision(), BeforeTexture + 3);
	const auto& Restored = Material->GetNumericInputForProperty(EMaterialProperty::MP_Normal)->Connection;
	ASSERT_TRUE(Restored.IsConnected());
	EXPECT_EQ(Restored.Expression->Id, Textured.value());
	EXPECT_EQ(Restored.OutputIndex, 1);
	const std::pair<EMaterialProperty, uint8> TextureChannels[] = {
		{EMaterialProperty::MP_BaseColor, 1}, {EMaterialProperty::MP_Metallic, 4},
		{EMaterialProperty::MP_Roughness, 3}, {EMaterialProperty::MP_AmbientOcclusion, 2},
		{EMaterialProperty::MP_EmissiveColor, 1}, {EMaterialProperty::MP_Opacity, 5},
		{EMaterialProperty::MP_OpacityMask, 2}, {EMaterialProperty::MP_Specular, 2},
		{EMaterialProperty::MP_ClearCoat, 2}, {EMaterialProperty::MP_ClearCoatRoughness, 2},
	};
	for (const auto& [Property, Channel] : TextureChannels)
	{
		SCOPED_TRACE(static_cast<uint32>(Property));
		const auto Added = MaterialEditing::AddTextureToSurfaceOutput(*Material, {.Output = Property}, false)
			.transform(Testing::ExpressionNodeId);
		ASSERT_TRUE(Added) << FormatMaterialGraphCommandResult(Added);
		const auto* Sample = FindExpression<DMaterialExpressionTextureSampleParameter2D>(*Material, *Added);
		ASSERT_NE(Sample, nullptr);
		EXPECT_FALSE(Sample->UV.Connection.IsConnected());
		const auto* Connection = Material->GetExpressionInputForProperty(Property);
		ASSERT_NE(Connection, nullptr);
		EXPECT_EQ(Connection->GetExpressionId(), *Added);
		EXPECT_EQ(Connection->OutputIndex, Channel);
	}
	Transactions->Reset();
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, DeletingSurfaceOverrideSourceRestoresBaseAndSupportsUndo)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialExpressionMakeMaterialAttributes> Base(NewObject<DMaterialExpressionMakeMaterialAttributes>());
	Base->Id = FGuid::NewGuid();
	TStrongObjectPtr<DMaterialExpressionScalarConstant> Value(NewObject<DMaterialExpressionScalarConstant>());
	Value->Id = FGuid::NewGuid(); Value->Value = .7f;
	TStrongObjectPtr<DMaterialExpressionSetMaterialAttributes> Surface(NewObject<DMaterialExpressionSetMaterialAttributes>());
	Surface->Id = FGuid::NewGuid(); Surface->Surface = {Base.Get()};
	Surface->Attributes = {{EMaterialProperty::MP_Roughness, {Value.Get()}}};
	const std::array<DMaterialExpression*, 3> Expressions{Base.Get(), Value.Get(), Surface.Get()};
	FMaterialRootInputs Outputs; Outputs.Attributes = {Surface.Get()}; Outputs.bUseMaterialAttributes = true;
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	Tests::FTestEditorTransactorOwner Transactions;
	const auto DeletedId = Value->Id;
	ASSERT_TRUE(DMaterialGraph::Create(*Material)->RemoveNodes(std::span(&DeletedId, 1)));
	const auto* Remaining = Cast<DMaterialExpressionSetMaterialAttributes>(Material->GetExpressionCollection().Expressions.back().Get());
	ASSERT_NE(Remaining, nullptr);
	ASSERT_EQ(Remaining->Attributes.size(), 1u);
	EXPECT_FALSE(Remaining->Attributes.front().Input.IsConnected());
	EXPECT_EQ(Remaining->Surface.GetExpressionId(), Base->Id);
	ASSERT_TRUE(Transactions->Undo());
	Remaining = Cast<DMaterialExpressionSetMaterialAttributes>(Material->GetExpressionCollection().Expressions.back().Get());
	ASSERT_EQ(Remaining->Attributes.size(), 1u);
	EXPECT_EQ(Remaining->Attributes.front().Input.GetExpressionId(), DeletedId);
	Transactions->Reset(); Material.Reset();
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, VertexOffsetPinRetainsConnectionsAndDefaultsAcrossAttributesMode)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);

	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	Tests::FTestEditorTransactorOwner Transactions;
	const auto OutputId = AuthoringGraph->GetRootNode()->GetView().Node.Id;
	const auto PinId = EMaterialProperty::MP_WorldPositionOffset;
	ASSERT_TRUE(GraphEditInternals::WriteInputDefault(Material.Get(), PinId, {.Kind = EMaterialInputDefaultKind::Literal, .Type = EMaterialProgramValueType::Float3,
			.Literal = {1.f, 2.f, 3.f}}));
	EXPECT_EQ(ReadMaterialNumericDefault(*Material->GetNumericInputForProperty(EMaterialProperty::MP_WorldPositionOffset), EMaterialProperty::MP_WorldPositionOffset),
		(std::vector<float>{1.f, 2.f, 3.f}));
	const auto Normal = Testing::CreateGraphCatalogNode(*AuthoringGraph,
		DMaterialExpressionVertexNormal::StaticClass());
	ASSERT_TRUE(Normal);
	auto View = Testing::CaptureGraphView(*AuthoringGraph);
	const auto* Terminal = FindViewNode(View, OutputId);
	ASSERT_NE(Terminal, nullptr);
	const auto Pin = std::ranges::find(Terminal->Inputs, PinId, &FMaterialGraphPinView::MaterialProperty);
	ASSERT_NE(Pin, Terminal->Inputs.end());
	EXPECT_EQ(Pin->Constraint.Stages, EMaterialEvaluationStage::Vertex);
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), PinId, FMaterialProgramLink{Normal->front()}, false).DidChange());
	ASSERT_TRUE(MaterialEditing::SetUseMaterialAttributes(*Material, true, false));
	View = Testing::CaptureGraphView(*AuthoringGraph);
	Terminal = FindViewNode(View, OutputId);
	ASSERT_NE(Terminal, nullptr);
	const auto InactivePin = std::ranges::find(Terminal->Inputs, PinId, &FMaterialGraphPinView::MaterialProperty);
	ASSERT_NE(InactivePin, Terminal->Inputs.end());
	EXPECT_FALSE(InactivePin->bActive);
	EXPECT_EQ(InactivePin->Link.SourceNodeId, Normal->front());
	EXPECT_EQ(Material->GetNumericInputForProperty(EMaterialProperty::MP_WorldPositionOffset)->Connection.GetExpressionId(), Normal->front());
	std::vector<DMaterialExpression*> Expressions;
	for (const auto& Expression : Material->GetExpressionCollection().Expressions) Expressions.push_back(Expression.Get());
	const auto Built = MIR::FGraphBuilder(Expressions).FinishSurface(Material->CaptureRootInputs());
	ASSERT_TRUE(Built);
	EXPECT_FALSE(Built.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).bExpression);
	EXPECT_EQ(Built.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).Literal, FMaterialProgramLiteral{});
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), EMaterialProperty::MP_WorldPositionOffset, FMaterialProgramLink{}, true).DidChange());
	EXPECT_EQ(ReadMaterialNumericDefault(*Material->GetNumericInputForProperty(EMaterialProperty::MP_WorldPositionOffset), EMaterialProperty::MP_WorldPositionOffset),
		(std::vector<float>{1.f, 2.f, 3.f}));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Material->GetNumericInputForProperty(EMaterialProperty::MP_WorldPositionOffset)->Connection.GetExpressionId(), Normal->front());
}

TEST(FMaterialGraphOperationsTests, MaterialOutputUsesStablePinsAndOrdinaryNodeChanges)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);

	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material.Get()));
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const auto OutputId = AuthoringGraph->GetRootNode()->GetView().Node.Id;
	const auto Created = Testing::CreateGraphConstant(*AuthoringGraph, .4f, 0, 0);
	ASSERT_TRUE(Created);
	const auto View = Testing::CaptureGraphView(*AuthoringGraph);
	const auto* Terminal = FindViewNode(View, OutputId);
	ASSERT_NE(Terminal, nullptr);
	EXPECT_TRUE(Terminal->Node.bMaterialOutput);
	EXPECT_TRUE(Terminal->Outputs.empty());
	ASSERT_EQ(Terminal->Inputs.size(), FMaterialAttributeDefinitionMap::GetDefinitions().size() + 1);
	EXPECT_EQ(Terminal->Inputs.front().MaterialProperty, EMaterialProperty::MP_BaseColor);
	EXPECT_GT(GraphNodeHeight(*Terminal), GraphNodePinOffset(*Terminal) + 7 * FMaterialGraphGeometry::GetMetrics().PinRowHeight);
	EXPECT_TRUE(GetMaterialDomainInputProperties(static_cast<EMaterialDomain>(255)).empty());
	std::vector<FMaterialGraphChangeSet> Events;
	const auto Handle = Material->GetGraphChanges().Subscribe(*Material.Get(), [&](const auto& Change) { Events.push_back(Change); });
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), EMaterialProperty::MP_Roughness, FMaterialProgramLink{Created.value()}, false).DidChange());
	EXPECT_EQ(Material->GetExpressionInputForProperty(EMaterialProperty::MP_Roughness)->GetExpressionId(), Created.value());
	EXPECT_FALSE(Material->GetExpressionInputForProperty(EMaterialProperty::MP_BaseColor)->IsConnected());
	ASSERT_EQ(Events.size(), 1u);
	EXPECT_TRUE(Events.back().Has(EMaterialGraphChange::RootInputs));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FALSE(Material->GetExpressionInputForProperty(EMaterialProperty::MP_Roughness)->IsConnected());
	ASSERT_TRUE(Transactions->Redo());
	const auto Revision = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
	const FMaterialGraphNodePosition Position{OutputId, 600, 120};
	ASSERT_TRUE(AuthoringGraph->MoveSelection(std::span(&Position, 1)));
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision);
	EXPECT_TRUE(Events.back().Has(EMaterialGraphChange::RootPosition));
	const FMaterialInputDefault Default{.Kind = EMaterialInputDefaultKind::Literal,
		.Type = EMaterialProgramValueType::Float, .Literal = {.X = .7f}};
	ASSERT_TRUE(GraphEditInternals::WriteInputDefault(Material.Get(), EMaterialProperty::MP_Metallic, Default));
	EXPECT_FLOAT_EQ(ReadMaterialNumericDefault(*Material->GetNumericInputForProperty(EMaterialProperty::MP_Metallic), EMaterialProperty::MP_Metallic)[0], .7f);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FLOAT_EQ(ReadMaterialNumericDefault(*Material->GetNumericInputForProperty(EMaterialProperty::MP_Metallic), EMaterialProperty::MP_Metallic)[0], 0.f);
	ASSERT_TRUE(Transactions->Redo());
	const auto Extracted = AuthoringGraph->FindNode(OutputId)->ExtractInputDefault(Testing::ResolvePin(*AuthoringGraph->FindNode(OutputId), EMaterialProperty::MP_Metallic));
	ASSERT_TRUE(Extracted) << FormatMaterialGraphCommandResult(Extracted);
	ASSERT_TRUE(AuthoringGraph->FindNode(OutputId)->InlineInputNode(Testing::ResolvePin(*AuthoringGraph->FindNode(OutputId), EMaterialProperty::MP_Metallic)));
	EXPECT_FLOAT_EQ(ReadMaterialNumericDefault(*Material->GetNumericInputForProperty(EMaterialProperty::MP_Metallic), EMaterialProperty::MP_Metallic)[0], .7f);
	EXPECT_FALSE(GraphEditInternals::WriteInputDefault(Material.Get(), static_cast<EMaterialProperty>(255), Default, false));
	const auto BeforeRejected = Events.size();
	EXPECT_FALSE(AuthoringGraph->RemoveNodes(std::span(&OutputId, 1)));

	EXPECT_FALSE(AuthoringGraph->CopySelection(std::span(&OutputId, 1)));
	{
		const auto Missing = FGuid::NewGuid();
		EXPECT_EQ(AuthoringGraph->RemoveNodes(std::span(&Missing, 1)).Status, EMaterialGraphCommandStatus::NoChange);
	}
	EXPECT_EQ(Events.size(), BeforeRejected);
	EXPECT_EQ(AuthoringGraph->GetRootNode()->GetView().Node.Id, OutputId);
	Material->GetGraphChanges().Unsubscribe(Handle);
	Transactions->Reset();
}

TEST(FMaterialGraphOperationsTests, InvalidTypesRemainEditableAndUndoRestoresDiagnostics)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);

	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	const auto Vector = Testing::CreateGraphCatalogNode(*AuthoringGraph, Testing::GetConstantExpressionClass(EMaterialProgramValueType::Float2));
	const auto Scalar = Testing::CreateGraphConstant(*AuthoringGraph, .5f);
	ASSERT_TRUE(Vector); ASSERT_TRUE(Scalar);
	const auto Original = Material->GetExpressionCollection().Expressions;
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), EMaterialProperty::MP_BaseColor, FMaterialProgramLink{Vector->front()}, true).DidChange());
	EXPECT_TRUE(HasGraphDiagnostics(*Material));
	ASSERT_TRUE(AuthoringGraph->FindNode(Scalar.value())->SetConstantValue(FMaterialParameterValue::MakeScalar(.75f)));
	EXPECT_TRUE(HasGraphDiagnostics(*Material));
	EXPECT_EQ(Material->GetExpressionCollection().Expressions, Original);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_TRUE(HasGraphDiagnostics(*Material));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FALSE(HasGraphDiagnostics(*Material));
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_TRUE(HasGraphDiagnostics(*Material));
	EXPECT_EQ(Material->GetExpressionCollection().Expressions, Original);
}

TEST(FMaterialGraphOperationsTests, AttributeInputsSharePinAdmissionAndUndoStructuralChanges)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	auto Set = Testing::MakeGraphExpression<DMaterialExpressionSetMaterialAttributes>();
	const auto CreatedSet = AuthoringGraph->CreateExpression(*Set, 0, 0, false);
	ASSERT_TRUE(CreatedSet);
	const auto SetId = Testing::GraphNodeId(*CreatedSet);
	auto Get = Testing::MakeGraphExpression<DMaterialExpressionGetMaterialAttributes>();
	const auto Property = EMaterialProperty::MP_EmissiveColor;
	const auto PortId = FMaterialAttributeDefinitionMap::GetID(Property);
	const auto Slot = static_cast<uint8>(Property);
	const auto* Definition = FMaterialAttributeDefinitionMap::Find(Property);
	ASSERT_NE(Definition, nullptr);
	Get->Surface = {FindMaterialExpression(Material->GetExpressionCollection().Expressions, SetId)};
	Get->AttributeIDs = {PortId};
	const auto CreatedGet = AuthoringGraph->CreateExpression(*Get, 0, 0, false);
	ASSERT_TRUE(CreatedGet);
	const auto GetId = Testing::GraphNodeId(*CreatedGet);
	const auto* GetNode = AuthoringGraph->FindNode(GetId);
	ASSERT_NE(GetNode, nullptr);
	const auto* GetExpression = GetNode->GetMaterialExpression();
	ASSERT_NE(GetExpression, nullptr);
	const auto* SetNode = AuthoringGraph->FindNode(SetId);
	ASSERT_NE(SetNode, nullptr);
	for (const auto* Node : {GetNode, SetNode})
	{
		const auto& View = Node->GetView();
		ASSERT_TRUE(View.Node.ExpressionClass);
		const auto Rows = SearchCatalog(View.PrimaryLabel);
		const auto Row = std::ranges::find(Rows, View.Node.ExpressionClass, &FMaterialGraphCatalogEntry::ExpressionClass);
		ASSERT_NE(Row, Rows.end());
		EXPECT_EQ(Cast<DMaterialExpression>(Row->ExpressionClass->GetDefaultObject())->GetInputInfo(0).GetCatalogName(), "Attributes");
		ASSERT_EQ(View.Inputs.size(), 1u);
		EXPECT_EQ(View.Inputs[0].Name, "Material Attributes");
		EXPECT_EQ(Node->GetMaterialExpression()->GetInputInfo(0).CatalogAlias, "Attributes");
	}
	const auto Selected = GetExpression->GetOutput(0);
	ASSERT_TRUE(Selected);
	EXPECT_EQ(Selected->Name, Definition->Name);
	EXPECT_EQ(Selected->Type, Definition->Semantics.Type);
	EXPECT_EQ(Selected->PortId, PortId);
	EXPECT_EQ(Selected->StoredIndex, Slot);
	EXPECT_FALSE(GetExpression->GetOutput(1));
	const auto* RootInput = Material->GetExpressionInputForProperty(Property);
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), Property, {GetId, 0, PortId}, false, false).DidChange());
	EXPECT_EQ(RootInput->OutputIndex, Slot);
	EXPECT_EQ(RootInput->GetOutputId(), PortId);
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), Property, {}, true, false).DidChange());
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), Property, {GetId, Slot}, false, false).DidChange());
	EXPECT_EQ(RootInput->OutputIndex, Slot);
	EXPECT_EQ(RootInput->GetOutputId(), PortId);
	const auto Scalar = Testing::CreateGraphConstant(*AuthoringGraph, .25f);
	ASSERT_TRUE(Scalar);
	const auto OtherScalar = Testing::CreateGraphConstant(*AuthoringGraph, .75f);
	ASSERT_TRUE(OtherScalar);
	const auto OtherSource = FMaterialProgramLink{OtherScalar.value()};
	auto Vector2 = Testing::MakeGraphExpression<DMaterialExpressionVector2Constant>();
	const auto CreatedVector2 = AuthoringGraph->CreateExpression(*Vector2, 0, 0, false);
	ASSERT_TRUE(CreatedVector2);
	const auto Vector2Id = Testing::GraphNodeId(*CreatedVector2);
	const auto WrongWidth = FMaterialProgramLink{Vector2Id};
	const auto& Schema = AuthoringGraph->GetSchema();
	auto* Node = AuthoringGraph->FindNode(SetId);
	ASSERT_TRUE(Node);
	const auto Pin = Testing::ExpressionInput(SetId, static_cast<uint32>(Property) + 1);
	const auto Source = FMaterialProgramLink{Scalar.value()};
	const auto Cycle = FMaterialProgramLink{GetId, 0, PortId};
	Tests::FTestEditorTransactorOwner History;
	ASSERT_FALSE(Testing::InputView(*AuthoringGraph, Pin));
	for (auto ExactVector : {EMaterialProperty::MP_Normal, EMaterialProperty::MP_WorldPositionOffset})
		EXPECT_FALSE(Node->CanSetAttributeInput(ExactVector, Testing::ResolvePin(*AuthoringGraph, Source)).Allows(true));
	ASSERT_TRUE(Testing::ResolvePin(*AuthoringGraph, Cycle));
	ASSERT_TRUE(Testing::ResolvePin(*AuthoringGraph, WrongWidth));
	EXPECT_FALSE(Node->SetAttributeInput(Property, *Testing::ResolvePin(*AuthoringGraph, WrongWidth)));
	EXPECT_FALSE(Node->CanSetAttributeInput(Property, Testing::ResolvePin(*AuthoringGraph, Cycle)).Allows(true));
	EXPECT_FALSE(Node->SetAttributeInput(Property, *Testing::ResolvePin(*AuthoringGraph, Cycle)));
	EXPECT_FALSE(Testing::ResolvePin(*AuthoringGraph, Pin));
	EXPECT_EQ(History->GetQueueLength(), 0u);
	ASSERT_TRUE(Testing::ResolvePin(*AuthoringGraph, Source));
	ASSERT_TRUE(Node->CanSetAttributeInput(Property, Testing::ResolvePin(*AuthoringGraph, Source)).Allows(true));
	ASSERT_TRUE(Node->SetAttributeInput(Property, *Testing::ResolvePin(*AuthoringGraph, Source)).DidChange());
	const auto* SetExpression = Node->GetMaterialExpression();
	ASSERT_NE(SetExpression, nullptr);
	EXPECT_EQ(SetExpression->GetInputName(Slot + 1), Definition->Name);
	EXPECT_EQ(SetExpression->GetInputValueType(Slot + 1), Definition->Semantics.Type);
	EXPECT_NE(SetExpression->GetInput(Slot + 1), nullptr);
	EXPECT_EQ(SetExpression->GetInput(1), nullptr);
	EXPECT_EQ(History->GetQueueLength(), 1u);
	EXPECT_EQ(Node->CanSetAttributeInput(Property, Testing::ResolvePin(*AuthoringGraph, Source)).Response,
		Schema.CanCreateConnection(Testing::ResolvePin(*AuthoringGraph, Source), Testing::ResolvePin(*AuthoringGraph, Pin)).Response);
	EXPECT_FALSE(Node->CanSetAttributeInput(Property, Testing::ResolvePin(*AuthoringGraph, WrongWidth)).Allows(true));
	EXPECT_FALSE(Schema.CanCreateConnection(Testing::ResolvePin(*AuthoringGraph, WrongWidth), Testing::ResolvePin(*AuthoringGraph, Pin)).Allows(true));
	EXPECT_EQ(Node->SetAttributeInput(Property, *Testing::ResolvePin(*AuthoringGraph, Source)).Status, EMaterialGraphCommandStatus::NoChange);
	EXPECT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(Testing::InputView(*AuthoringGraph, Pin));
	EXPECT_EQ(Testing::InputView(*AuthoringGraph, Pin)->Link.SourceNodeId, Source.SourceNodeId);
	ASSERT_TRUE(History->Undo());
	EXPECT_FALSE(Testing::InputView(*AuthoringGraph, Pin));
	ASSERT_TRUE(History->Redo());
	const auto* OtherOutput = Testing::ResolvePin(*AuthoringGraph, OtherSource);
	ASSERT_TRUE(OtherOutput);
	EXPECT_EQ(Node->CanSetAttributeInput(Property, OtherOutput).Response, EMaterialGraphConnectionResponse::ReplaceInput);
	EXPECT_EQ(Schema.CanCreateConnection(OtherOutput, Testing::ResolvePin(*AuthoringGraph, Pin)).Response, EMaterialGraphConnectionResponse::ReplaceInput);
	ASSERT_TRUE(Node->SetAttributeInput(Property, *OtherOutput).DidChange());
	EXPECT_EQ(Testing::InputView(*AuthoringGraph, Pin)->Link.SourceNodeId, OtherSource.SourceNodeId);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Testing::InputView(*AuthoringGraph, Pin)->Link.SourceNodeId, Source.SourceNodeId);
	EXPECT_FALSE(AuthoringGraph->FindNode(SetId)->PinDefaultValueChanged(Testing::ResolvePin(*AuthoringGraph->FindNode(SetId), Pin), {.Kind = EMaterialInputDefaultKind::Literal,
		.Type = EMaterialProgramValueType::Float3, .Literal = {.X = .5f}}));
	const auto Count = History->GetQueueLength() - History->GetUndoCount();
	ASSERT_TRUE(Node->ClearAttributeInput(Property));
	EXPECT_EQ(History->GetQueueLength(), Count + 1);
	EXPECT_FALSE(Testing::ResolvePin(*AuthoringGraph, Pin));
	EXPECT_TRUE(Cast<DMaterialExpressionSetMaterialAttributes>(Node->GetMaterialExpression())->Attributes.empty());
	EXPECT_EQ(Node->ClearAttributeInput(Property).Status, EMaterialGraphCommandStatus::NoChange);
	EXPECT_EQ(History->GetQueueLength(), Count + 1);
	ASSERT_TRUE(History->Undo());
	ASSERT_TRUE(Testing::InputView(*AuthoringGraph, Pin));
	EXPECT_FALSE(Testing::InputView(*AuthoringGraph, Pin)->bSupportsConstant);
	EXPECT_EQ(Testing::InputView(*AuthoringGraph, Pin)->Link.SourceNodeId, Source.SourceNodeId);
}

TEST(FMaterialGraphOperationsTests, ExtractOutputDefaultPreservesMaterialAttributesConnection)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto Graph = Testing::MakePBRMaterialExpressionsForTest();
	auto Packed = Testing::MakeGraphExpression<DMaterialExpressionMakeMaterialAttributes>();
	for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
		*Packed->GetExpressionInputForProperty(Field.Property) = Graph.Outputs.Get(Field.Property).Connection;
	Graph.Expressions.emplace_back(Packed.Get());
	Graph.Outputs.Attributes = {Packed.Get()};
	Graph.Outputs.Get(EMaterialProperty::MP_Metallic).Connection = {};
	Graph.Outputs.Get(EMaterialProperty::MP_Metallic).SetConstant({.7f});
	ASSERT_TRUE(Graph.Apply(*Material));
	TStrongObjectPtr<DMaterialGraph> EditorGraph(DMaterialGraph::Create(*Material));
	const FMaterialGraphNodePosition Position{EditorGraph->GetRootNode()->GetView().Node.Id, 600, 120};
	ASSERT_TRUE(EditorGraph->MoveSelection(std::span(&Position, 1), false));

	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const auto Before = Material->CaptureRootInputs();
	const auto Extracted = EditorGraph->FindNode(EditorGraph->GetRootNode()->GetView().Node.Id)->ExtractInputDefault(Testing::ResolvePin(*EditorGraph->FindNode(EditorGraph->GetRootNode()->GetView().Node.Id), EMaterialProperty::MP_Metallic)).transform(Testing::GraphNodeId);
	ASSERT_TRUE(Extracted) << FormatMaterialGraphCommandResult(Extracted);

	const auto After = Material->CaptureRootInputs();
	auto Expected = Before;
	Expected.Get(EMaterialProperty::MP_Metallic) = {FindMaterialExpression(Material->GetExpressionCollection().Expressions, Extracted.value())};
	EXPECT_EQ(After, Expected);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Material->CaptureRootInputs(), Before);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Material->CaptureRootInputs(), Expected);
	ASSERT_TRUE(MaterialEditing::SetUseMaterialAttributes(*Material, true, false));
	EXPECT_EQ(*Material->GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes), Before.Attributes);
	std::vector<DMaterialExpression*> Expressions;
	for (const auto& Expression : Material->GetExpressionCollection().Expressions) Expressions.push_back(Expression.Get());
	const auto Built = MIR::FGraphBuilder(Expressions).FinishSurface(Material->CaptureRootInputs());
	ASSERT_TRUE(Built);
	EXPECT_FALSE(Built.IR.bAggregateAttributes);
	EXPECT_TRUE(Built.IR.GetAttribute(EMaterialProperty::MP_BaseColor).bExpression);
}

TEST(FMaterialGraphOperationsTests, OutputModeKeepsRootPinsAndLinksAcrossUndoRedo)
{
	InitializeDObjectSystem();
	auto* Material = NewObject<DMaterial>();
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto Graph = Testing::MakePBRMaterialExpressionsForTest();
	auto Packed = Testing::MakeGraphExpression<DMaterialExpressionMakeMaterialAttributes>();
	for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
		*Packed->GetExpressionInputForProperty(Field.Property) = Graph.Outputs.Get(Field.Property).Connection;
	Graph.Expressions.emplace_back(Packed.Get());
	Graph.Outputs.Attributes = {Packed.Get()};
	ASSERT_TRUE(Graph.Apply(*Material));

	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const auto Before = Material->CaptureRootInputs();
	TStrongObjectPtr<DMaterialGraph> InspectionGraph(DMaterialGraph::Create(*Material));
	using P = EMaterialProperty;
	const FGuid ColorPin = InspectionGraph->FindRootPin(P::MP_BaseColor)->GetId();
	const FGuid PackedPin = InspectionGraph->FindRootPin(P::MP_MaterialAttributes)->GetId();
	const auto CheckPins = [&](bool bPacked) {
		const auto* Root = InspectionGraph->GetRootNode();
		ASSERT_TRUE(Root);
		EXPECT_EQ(Root->GetView().Inputs.size(), FMaterialAttributeDefinitionMap::GetDefinitions().size() + 1);
		for (auto [Property, Id, Expected] : {std::tuple{P::MP_BaseColor, ColorPin, Before.Get(P::MP_BaseColor).Connection.GetExpressionId()},
			std::tuple{P::MP_MaterialAttributes, PackedPin, Before.Attributes.GetExpressionId()}})
		{
			const auto* Pin = Root->FindInputPin(Property);
			ASSERT_TRUE(Pin);
			EXPECT_EQ(Pin, Root->FindPinById(Id));
			ASSERT_EQ(Pin->LinkedTo.size(), 1u);
			EXPECT_EQ(Pin->LinkedTo.front()->GetOwningNode()->GetView().Node.Id, Expected);
			EXPECT_EQ(Root->GetView().Inputs[Pin->DisplayIndex].bActive, bPacked == (Property == P::MP_MaterialAttributes));
		}
	};
	CheckPins(false);
	ASSERT_TRUE(MaterialEditing::SetUseMaterialAttributes(*Material, true));
	CheckPins(true);
	EXPECT_EQ(*Material->GetNumericInputForProperty(EMaterialProperty::MP_BaseColor), Before.Get(EMaterialProperty::MP_BaseColor));
	EXPECT_EQ(*Material->GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes), Before.Attributes);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Material->CaptureRootInputs(), Before);
	CheckPins(false);
	ASSERT_TRUE(Transactions->Redo());
	CheckPins(true);
	// Editing either stored connection set never switches the mode or clears the other.
	ASSERT_TRUE(Testing::WriteConnection(Material, EMaterialProperty::MP_BaseColor, FMaterialProgramLink{}, true, false).DidChange());
	EXPECT_TRUE(Material->UsesMaterialAttributes());
	EXPECT_EQ(*Material->GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes), Before.Attributes);
	ASSERT_TRUE(Testing::WriteConnection(Material, EMaterialProperty::MP_BaseColor, FMaterialProgramLink{Before.Get(EMaterialProperty::MP_BaseColor).Connection.GetExpressionId(), static_cast<uint8>(Before.Get(EMaterialProperty::MP_BaseColor).Connection.OutputIndex), Before.Get(EMaterialProperty::MP_BaseColor).Connection.GetOutputId()}, true, false).DidChange());
	ASSERT_TRUE(Testing::WriteConnection(Material, EMaterialProperty::MP_MaterialAttributes, FMaterialProgramLink{}, true, false).DidChange());
	EXPECT_EQ(*Material->GetNumericInputForProperty(EMaterialProperty::MP_BaseColor), Before.Get(EMaterialProperty::MP_BaseColor));
	// An empty packed input uses standard defaults, independently of retained individual values.
	std::vector<DMaterialExpression*> Expressions;
	for (const auto& Expression : Material->GetExpressionCollection().Expressions) Expressions.push_back(Expression.Get());
	const auto Built = MIR::FGraphBuilder(Expressions).FinishSurface(Material->CaptureRootInputs());
	ASSERT_TRUE(Built);
	EXPECT_FALSE(Built.IR.GetAttribute(EMaterialProperty::MP_BaseColor).bExpression);
	EXPECT_EQ(Built.IR.GetAttribute(EMaterialProperty::MP_BaseColor).Literal.X, 0.0f);
	ASSERT_TRUE(MaterialEditing::SetUseMaterialAttributes(*Material, false, false));
	auto Properties = Material->GetStaticProperties();
	Properties.ShadingModel = EMaterialShadingModel::Unlit;
	Properties.BlendMode = EMaterialBlendMode::Masked;
	ASSERT_TRUE(Material->SetStaticProperties(Properties));
	EXPECT_FALSE(Testing::InputView(*InspectionGraph, P::MP_Metallic)->bActive);
	EXPECT_FALSE(Testing::InputView(*InspectionGraph, P::MP_Opacity)->bActive);
	EXPECT_TRUE(Testing::InputView(*InspectionGraph, P::MP_OpacityMask)->bActive);
	EXPECT_EQ(*Material->GetNumericInputForProperty(EMaterialProperty::MP_BaseColor), Before.Get(EMaterialProperty::MP_BaseColor));
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, CreationRequestConnectsAndUndoesAsOneEdit)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);

	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	const auto Scalar = Testing::CreateGraphConstant(*AuthoringGraph, .25f);
	ASSERT_TRUE(Scalar);
	const auto Catalog = EnumerateCatalog();
	const auto Entry = std::ranges::find_if(Catalog, [](const auto& E) {
		return (E.ExpressionClass == DMaterialExpressionAdd::StaticClass());
	});
	ASSERT_NE(Entry, Catalog.end());
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const auto Before = CaptureExpressions(*Material);
	const auto Revision = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
	const auto Action = MakeCreationAction(*Entry);
	EXPECT_TRUE(AuthoringGraph->GetSchema().CanCreate(*Material, Action, EMaterialProgramValueType::Float));
	EXPECT_FALSE(AuthoringGraph->GetSchema().CanCreate(*Material, Action, EMaterialProgramValueType::MaterialAttributes));
	const auto Created = Action.PerformAction(*AuthoringGraph, 120, 240, Testing::ResolvePin(*AuthoringGraph, FMaterialProgramLink{Scalar.value()})).transform(Testing::GraphNodeId);
	ASSERT_TRUE(Created) << FormatMaterialGraphCommandResult(Created);
	const auto View = Testing::CaptureGraphView(*AuthoringGraph);
	const auto* Node = FindViewNode(View, Created.value());
	ASSERT_NE(Node, nullptr);
	EXPECT_EQ(Node->Inputs.front().Link.SourceNodeId, Scalar.value());
	EXPECT_EQ(Node->Presentation.X, 120);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision + 1);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), Before);
	EXPECT_FALSE(Transactions->CanUndo());
	ASSERT_TRUE(Transactions->Redo());
	const auto After = CaptureExpressions(*Material);
	Transactions->Reset();
	EXPECT_FALSE(Action.PerformAction(*AuthoringGraph, 0, 0, AuthoringGraph->FindRootPin(EMaterialProperty::MP_Roughness)));
	EXPECT_EQ(CaptureExpressions(*Material), After);
	EXPECT_FALSE(Transactions->CanUndo());
}

TEST(FMaterialGraphOperationsTests, RejectedExpressionReplacementLeavesTheOriginalAndHistoryIntact)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	auto Add = Testing::MakeGraphExpression<DMaterialExpressionAdd>();
	const auto Created = Graph->CreateExpression(*Add, 0, 0, false);
	ASSERT_TRUE(Created);
	auto* Live = (*Created)->GetMaterialExpression();
	Add->Id = Live->Id;
	auto Foreign = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>();
	Add->A = {Foreign.Get()};
	Tests::FTestEditorTransactorOwner History;
	EXPECT_FALSE(Graph->ReplaceExpression(*Add));
	EXPECT_FALSE(History->CanUndo());
	EXPECT_FALSE(Cast<DMaterialExpressionAdd>(Live)->A.IsConnected());
	Add->A = {};
	Add->ConstA = .75f;
	ASSERT_TRUE(Graph->ReplaceExpression(*Add));
	EXPECT_EQ(Graph->FindNode(Add->Id)->GetMaterialExpression(), Live);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Cast<DMaterialExpressionAdd>(Live)->ConstA, 0.f);
}

TEST(FMaterialGraphOperationsTests, NodeValueRejectionsReportFailureAndAllowRetry)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	const auto Created = Testing::CreateGraphConstant(*AuthoringGraph, .5f, 40, 80);
	ASSERT_TRUE(Created);
	const auto Id = Created.value();
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const auto Before = CaptureExpressions(*Material);
	const auto BadValue = AuthoringGraph->FindNode(Id)->SetConstantValue(FMaterialParameterValue::MakeScalar(std::numeric_limits<float>::infinity()));
	ASSERT_FALSE(BadValue);
	EXPECT_EQ(BadValue.Message.find("Constant values must be finite."), 0u);
	ASSERT_EQ(BadValue.Diagnostics.size(), 1u);
	EXPECT_EQ(BadValue.Diagnostics.front().Message, "Expression constant must be finite.");
	const auto WrongNode = AuthoringGraph->FindNode(Id)->SetComponentMask({true, false, false, false});
	EXPECT_EQ(WrongNode.Message.find("Select a Component Mask node."), 0u);
	EXPECT_EQ(CaptureExpressions(*Material), Before);
	EXPECT_FALSE(Transactions.Get()->CanUndo());
	ASSERT_TRUE(AuthoringGraph->FindNode(Id)->SetConstantValue(FMaterialParameterValue::MakeScalar(.75f)));
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), Before);
	EXPECT_EQ(BadValue.Message.find("Constant values must be finite."), 0u);
}

TEST(FMaterialGraphOperationsTests, RootConnectionsPreserveDefaultsAndRecordOnlyValidChanges)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);

	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	const auto First = Testing::CreateGraphConstant(*AuthoringGraph, .5f, 40, 80);
	const auto Second = Testing::CreateGraphConstant(*AuthoringGraph, .75f, 40, 160);
	ASSERT_TRUE(First);
	ASSERT_TRUE(Second);
	const auto Target = EMaterialProperty::MP_Roughness;
	const auto Original = FMaterialProgramLink{First.value()};
	const auto Source = FMaterialProgramLink{Second.value()};
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), Target, Original, true, false).DidChange());
	const auto Before = Material->CaptureRootInputs();
	Tests::FTestEditorTransactorOwner Transactions;
	const auto Occupied = Testing::WriteConnection(Material.Get(), Target, Source, false, true);
	EXPECT_EQ(Occupied.Status, EMaterialGraphCommandStatus::Rejected);
	EXPECT_EQ(Occupied.Message, "The graph input is already connected.");
	EXPECT_EQ(Testing::WriteConnection(Material.Get(), Target, Original, false).Status, EMaterialGraphCommandStatus::NoChange);
	const auto InvalidOutput = GraphEditInternals::WriteRootConnection(Material.Get(), Target,
		{Testing::FindExpression(Material.Get(), Second.value()), 256}, true, true);
	EXPECT_EQ(InvalidOutput.Status, EMaterialGraphCommandStatus::Rejected);
	EXPECT_EQ(InvalidOutput.Message, "The source output no longer exists.");
	const auto MissingSource = Testing::WriteConnection(Material.Get(), Target, FMaterialProgramLink{FGuid::NewGuid()}, true, true);
	EXPECT_EQ(MissingSource.Status, EMaterialGraphCommandStatus::Rejected);
	EXPECT_EQ(MissingSource.Message, "The source output no longer exists.");
	const auto InvalidProperty = Testing::WriteConnection(Material.Get(), static_cast<EMaterialProperty>(254), Source, true, true);
	EXPECT_EQ(InvalidProperty.Status, EMaterialGraphCommandStatus::Rejected);
	EXPECT_EQ(InvalidProperty.Message, "The material attribute pin is invalid.");
	EXPECT_EQ(Material->CaptureRootInputs(), Before);
	EXPECT_FALSE(Transactions->CanUndo());
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), Target, Source, true).DidChange());
	ASSERT_NE(Testing::InputView(*AuthoringGraph, Target), nullptr);
	EXPECT_EQ(Testing::InputView(*AuthoringGraph, Target)->Link, Source);
	EXPECT_EQ(Testing::WriteConnection(Material.Get(), Target, Source, true).Status, EMaterialGraphCommandStatus::NoChange);
	EXPECT_EQ(Transactions->GetQueueLength(), 1u);
	const auto Default = Before.Get(Target).Constant;
	EXPECT_TRUE(std::ranges::equal(Material->GetNumericInputForProperty(Target)->Constant, Default));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Material->CaptureRootInputs(), Before);
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), Target, FMaterialProgramLink{}, true).DidChange());
	EXPECT_FALSE(Material->GetNumericInputForProperty(Target)->Connection.IsConnected());
	EXPECT_TRUE(std::ranges::equal(Material->GetNumericInputForProperty(Target)->Constant, Default));
	const auto* RootPin = AuthoringGraph->FindRootPin(Target);
	EXPECT_FALSE(AuthoringGraph->GetSchema().TryCreateConnection(RootPin, RootPin, true, false));
}

TEST(FMaterialGraphOperationsTests, DocumentStructureRejectionsPreserveState)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	const auto Created = Testing::CreateGraphConstant(*AuthoringGraph, .5f, 40, 80);
	ASSERT_TRUE(Created);
	Tests::FTestEditorTransactorOwner Transactions;
	const auto Before = CaptureExpressions(*Material);
	const auto OutputId = AuthoringGraph->GetRootNode()->GetView().Node.Id;
	const auto Output = AuthoringGraph->RemoveNodes(std::array{OutputId});
	EXPECT_EQ(Output.Message.find("The material root cannot be removed."), 0u);
	const std::vector<FGuid> Oversized(MaterialProgramMaxNodeCount + 1);
	const auto Bounds = AuthoringGraph->RemoveNodes(Oversized);
	EXPECT_EQ(Bounds.Message.find("The removal selection exceeds the graph bound."), 0u);
	auto Replacement = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>();
	const auto Missing = AuthoringGraph->ReplaceExpression(*Replacement);
	EXPECT_EQ(Missing.Message.find("The expression no longer exists."), 0u);
	EXPECT_EQ(CaptureExpressions(*Material), Before);
	EXPECT_FALSE(Transactions->CanUndo());
	Replacement->Id = Created.value();
	Replacement->Value = .75f;
	ASSERT_TRUE(AuthoringGraph->ReplaceExpression(*Replacement));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), Before);
}

TEST(FMaterialGraphOperationsTests, CommandStatusAndFailurePresentationAreIndependent)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);

	TStrongObjectPtr<DMaterialGraph> EditorGraph(DMaterialGraph::Create(*Material));
	auto Rejected = EditorGraph->FindNode(EditorGraph->GetRootNode()->GetView().Node.Id)->SetComponentMask({}, false);
	ASSERT_FALSE(Rejected);
	EXPECT_EQ(Rejected.GetStatus(), EMaterialGraphCommandStatus::Rejected);
	Rejected.Message.clear();
	ASSERT_FALSE(Rejected);
	EXPECT_FALSE(FormatMaterialGraphCommandResult(Rejected).empty());
	const auto NoChange = EditorGraph->RemoveNodes({}, false);
	EXPECT_TRUE(NoChange);
	EXPECT_FALSE(NoChange.HasError());
	EXPECT_EQ(NoChange.GetStatus(), EMaterialGraphCommandStatus::NoChange);
	EXPECT_TRUE(FormatMaterialGraphCommandResult(NoChange).empty());
}

TEST(FMaterialGraphOperationsTests, RootDefaultEditsValidateAndReplayRetainedConstants)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);

	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const auto Pin = EMaterialProperty::MP_Roughness;
	const auto Before = Material->CaptureRootInputs();
	const auto Missing = Testing::WriteInputDefault(Material.Get(), Testing::ExpressionInput(FGuid::NewGuid(), 3), {});
	ASSERT_FALSE(Missing);
	EXPECT_TRUE(Missing.Message.starts_with("The input owner is unavailable."));
	const auto NonNumeric = GraphEditInternals::WriteInputDefault(Material.Get(), Pin,
		{.Kind = EMaterialInputDefaultKind::Literal, .Type = EMaterialProgramValueType::Texture2D});
	EXPECT_FALSE(NonNumeric);
	EXPECT_TRUE(NonNumeric.Message.starts_with("The input default is not numeric."));
	const FMaterialInputDefault Wide{.Kind = EMaterialInputDefaultKind::Literal,
		.Type = EMaterialProgramValueType::Float3, .Literal = {1, 2, 3}};
	const auto Width = GraphEditInternals::WriteInputDefault(Material.Get(), Pin, Wide);
	EXPECT_FALSE(Width);
	EXPECT_TRUE(Width.Message.starts_with("The input default has an incompatible width."));
	EXPECT_FALSE(GraphEditInternals::WriteInputDefault(Material.Get(), static_cast<EMaterialProperty>(254), Wide));
	EXPECT_EQ(Material->CaptureRootInputs(), Before);
	EXPECT_FALSE(Transactions->CanUndo());

	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	ASSERT_TRUE(MaterialEditing::SetUseMaterialAttributes(*Material, true, false));
	ASSERT_NE(Testing::InputView(*Graph, Pin), nullptr);
	EXPECT_FALSE(Testing::InputView(*Graph, Pin)->bActive);
	const auto PackedBefore = Material->CaptureRootInputs();
	const FMaterialInputDefault Default{.Kind = EMaterialInputDefaultKind::Literal,
		.Type = EMaterialProgramValueType::Float, .Literal = {.625f}};
	auto* Root = Graph->GetRootNode();
	ASSERT_NE(Root, nullptr);
	ASSERT_TRUE(Root->PinDefaultValueChanged(Testing::ResolvePin(*Root, Pin), Default));
	EXPECT_TRUE(Material->GetNumericInputForProperty(Pin)->UseConstant);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Material->CaptureRootInputs(), PackedBefore);
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(Root->SetPinUseConstant(Testing::ResolvePin(*Root, Pin), false));
	EXPECT_FALSE(Material->GetNumericInputForProperty(Pin)->UseConstant);
	EXPECT_TRUE(std::ranges::equal(Material->GetNumericInputForProperty(Pin)->Constant, std::array{.625f}));
	EXPECT_EQ(GraphEditInternals::SetInputConstantEnabled(Material.Get(), Pin, false, false).GetStatus(), EMaterialGraphCommandStatus::NoChange);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_TRUE(Material->GetNumericInputForProperty(Pin)->UseConstant);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_FALSE(Material->GetNumericInputForProperty(Pin)->UseConstant);
	ASSERT_TRUE(MaterialEditing::SetUseMaterialAttributes(*Material, false, false));
	const auto* Visible = Testing::InputView(*Graph, Pin);
	ASSERT_NE(Visible, nullptr);
	EXPECT_TRUE(Visible->bActive);
	EXPECT_FALSE(Visible->bUseConstant);
	EXPECT_EQ(Visible->RetainedConstant, Default);
	ASSERT_TRUE(GraphEditInternals::SetInputConstantEnabled(Material.Get(), Pin, true, false));
	EXPECT_TRUE(Material->GetNumericInputForProperty(Pin)->UseConstant);
	EXPECT_TRUE(std::ranges::equal(Material->GetNumericInputForProperty(Pin)->Constant, std::array{.625f}));
}

TEST(FMaterialGraphOperationsTests, TextureSamplingModeUsesSharedUndoAndRetainsInactivePins)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	Durin::Tests::FTestEditorTransactorOwner Transactions;

	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	auto Sample = Testing::MakeGraphExpression<DMaterialExpressionTextureSampleParameter2D>();
	Sample->Metadata = {.Id = FGuid::NewGuid(), .Name = "Sample"};
	Sample->MipValue.SetConstant({2.f});
	Sample->DDX.SetConstant({.1f,.2f});
	const auto Created = AuthoringGraph->CreateExpression(*Sample);
	ASSERT_TRUE(Created);
	Sample->Id = Testing::GraphNodeId(*Created);
	const auto Before = CaptureExpressions(*Material);
	auto* ReadMode = Sample->GetTextureSampleReadMode();
	ASSERT_NE(ReadMode, nullptr);
	*ReadMode = EMaterialTextureReadMode::Grad;
	ASSERT_TRUE(AuthoringGraph->ReplaceExpression(*Sample));
	const auto After = CaptureExpressions(*Material);
	const auto View = Testing::CaptureGraphView(*AuthoringGraph);
	const auto* Node = FindViewNode(View, Sample->Id);
	ASSERT_NE(Node, nullptr);
	ASSERT_EQ(Node->Inputs.size(), 4u);
	EXPECT_FALSE(Node->Inputs[1].bActive);
	EXPECT_TRUE(Node->Inputs[2].bActive);
	EXPECT_TRUE(Node->Inputs[3].bActive);
	EXPECT_FLOAT_EQ(Node->Inputs[1].RetainedConstant.Literal.X, 2.f);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), Before);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(CaptureExpressions(*Material), After);

	auto Clipboard = AuthoringGraph->CopySelection(std::array{Sample->Id});
	ASSERT_TRUE(Clipboard);
	ASSERT_TRUE(AuthoringGraph->Paste(*Clipboard, 200, 200));
	const auto& Expressions = Material->GetExpressionCollection().Expressions;
	EXPECT_EQ(std::ranges::count_if(Expressions, [](const auto& E) {
		const auto* S = Cast<DMaterialExpressionTextureSampleParameter2D>(E.Get());
		return S && S->ReadMode == EMaterialTextureReadMode::Grad && S->MipValue.Constant == std::vector<float>{2.f};
	}), 2);
}
