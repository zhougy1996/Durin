#include "DObject/Package.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Graph/MaterialEditingOperations.h"
#include "Graph/MaterialEditorPreviewParameter.h"
#include "Graph/MaterialGraphCatalog.h"
#include "Graph/MaterialGraphCommands.h"
#include "Graph/MaterialGraphInteraction.h"
#include "MaterialGraph.h"
#include "MaterialGraphPinTestSupport.h"
#include "MaterialGraphTestSupport.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "NativePropertyControlTestSupport.h"
#include "PropertyEditor/PropertyEditing.h"

TEST(FMaterialGraphOperationsTests, DeclarationAndFloat4ReferenceUndoTogether)
{
	InitializeDObjectSystem();
	auto* Material = NewObject<DMaterial>();
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	FMaterialParameterDefinition Definition;
	Definition.Id = FGuid::NewGuid();
	Definition.Name = "LayerTint";
	Definition.Type = EMaterialParameterType::Vector4;
	Definition.Value = FMaterialParameterValue::MakeVector4({0.1, 0.2, 0.3, 0.4});
	auto Parameter = Testing::MakeGraphExpression<DMaterialExpressionVector4Parameter>();
	Parameter->Metadata.Id = Definition.Id;
	Parameter->Metadata.Name = Definition.Name;
	Parameter->DefaultValue = Definition.Value.GetVector4();
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	const auto Original = CaptureExpressions(*Material);
	const uint64 Revision = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
	const auto Created = AuthoringGraph->CreateExpression(*Parameter, 0, 0).transform(Testing::GraphNodeId);
	ASSERT_TRUE(Created);
	const auto Program = CaptureExpressions(*Material);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision + 1);
	ASSERT_NE(Material->FindParameterDefinition(Definition.Id), nullptr);
	EXPECT_EQ(Material->FindParameterDefinition(Definition.Id)->Value.GetVector4(),
		Definition.Value.GetVector4());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Material->FindParameterDefinition(Definition.Id), nullptr);
	EXPECT_EQ(CaptureExpressions(*Material), Original);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(CaptureExpressions(*Material), Program);
	ASSERT_NE(Material->FindParameterDefinition(Definition.Id), nullptr);
	EXPECT_EQ(Material->FindParameterDefinition(Definition.Id)->Type, EMaterialParameterType::Vector4);
	const auto NoChange = AuthoringGraph->ReplaceExpression(*AuthoringGraph->FindNode(*Created)->GetMaterialExpression());
	EXPECT_EQ(NoChange.GetStatus(), EMaterialGraphCommandStatus::NoChange);
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, PromoteInputUsesItsDefaultAndReplaysConnection)
{
	InitializeDObjectSystem();
	using Type = EMaterialProgramValueType;
	constexpr auto Setup = false;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	TStrongObjectPtr<DMaterialFunction> Callee(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialGraph> CalleeGraph(DMaterialGraph::Create(*Callee));
	const FMaterialFunctionPort Port{.Id = FGuid::NewGuid(), .Type = Type::Float3, .Name = "Tint",
		.Default = {.Kind = EMaterialFunctionDefaultKind::Numeric, .Numeric = {.X = .25f, .Y = .5f, .Z = .75f}}};
	ASSERT_TRUE(CalleeGraph->AddPort(false, Port, {}, 0, 0, Setup));
	const auto CallResult = Graph->InsertFunctionCall(*Callee, 0, 0, Setup).transform(Testing::GraphNodeId);
	ASSERT_TRUE(CallResult) << FormatMaterialGraphCommandResult(CallResult);
	auto* Call = Cast<DMaterialExpressionFunctionCall>(Graph->FindNode(CallResult.value())->GetMaterialExpression());
	ASSERT_TRUE(Call);
	auto Draft = Testing::MakeGraphExpression<DMaterialExpressionAdd>();
	Draft->ConstA = .625f;
	const auto Added = Graph->CreateExpression(*Draft, 0, 0, Setup).transform(Testing::GraphNodeId);
	ASSERT_TRUE(Added);
	auto* Add = Cast<DMaterialExpressionAdd>(Graph->FindNode(Added.value())->GetMaterialExpression());
	ASSERT_TRUE(Add);
	auto Attribute = Testing::MakeGraphExpression<DMaterialExpressionMakeMaterialAttributes>();
	const auto Make = Graph->CreateExpression(*Attribute, 0, 0, Setup).transform(Testing::GraphNodeId);
	ASSERT_TRUE(Make);
	const auto AttributeInput = Testing::ExpressionInput(*Make, uint32(EMaterialProperty::MP_Roughness));
	const auto* AttributeView = Testing::InputView(*Graph, AttributeInput);
	ASSERT_NE(AttributeView, nullptr);
	EXPECT_FALSE(AttributeView->bSupportsConstant);

	struct FPromotionCase
	{
		const char* Label;
		Testing::FTestExpressionInput Address;
		FMaterialParameterValue Expected;
	};
	const FPromotionCase Cases[] = {
		{"ordinary expression", Testing::ExpressionInput(Add->Id, 0), FMaterialParameterValue::MakeScalar(.625f)},
		{"function call", Testing::ExpressionInput(Call->Id, 0, Port.Id), FMaterialParameterValue::MakeVector4({.25, .5, .75, 0})},
		{"material attribute", AttributeInput, FMaterialParameterValue::MakeScalar(.5f)},
	};
	for (const auto& [Label, Address, Expected] : Cases)
	{
		SCOPED_TRACE(Label);
		const bool IsCall = Address.first == Call->Id;
		const bool IsAdd = Address.first == Add->Id;
		const auto Before = CaptureExpressions(*Material);
		const auto Revision = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
		const auto Requests = Material->GetMaterialCompileDebugInfo().RequestId;
		Durin::Tests::FTestEditorTransactorOwner History;
		const auto Promotion = Graph->PromoteInputToParameter(Testing::ResolvePin(*Graph, Address)).transform(Testing::NodeIds);
		ASSERT_TRUE(Promotion) << FormatMaterialGraphCommandResult(Promotion);
		ASSERT_EQ(Promotion->size(), 1u);

		const auto* PromotedParameter = FindExpression<DMaterialExpressionParameter>(*Material, Promotion->front());
		ASSERT_NE(PromotedParameter, nullptr);
		const auto* Definition = Material->FindParameterDefinition(PromotedParameter->Metadata.Id);
		ASSERT_TRUE(Definition);
		if (IsCall) EXPECT_EQ(Definition->Name, FName("Tint"));
		if (IsAdd) EXPECT_EQ(Definition->Name, FName("A"));
		EXPECT_EQ(Definition->Value, Expected);
		const auto CheckConnection = [&]() {
			const auto* Pin = Testing::ResolvePin(*Graph, Address);
			ASSERT_TRUE(Pin);
			ASSERT_EQ(Pin->LinkedTo.size(), 1u);
			const auto* Output = Pin->LinkedTo.front();
			EXPECT_EQ(Output->SourceIndex, PromotedParameter->GetOutput(0)->StoredIndex.value_or(0));
			auto* Source = Output->GetOwningNode()->GetMaterialExpression();
			EXPECT_EQ(Source->Id, Promotion->back());
			if (IsCall)
			{
				const auto Binding = std::ranges::find(Call->FunctionInputs, Port.Id, &FMaterialExpressionFunctionInputBinding::InputId);
				ASSERT_NE(Binding, Call->FunctionInputs.end());
				EXPECT_EQ(Binding->Input, (FMaterialExpressionInput{Source, Output->SourceIndex}));
			}
			if (IsAdd) EXPECT_EQ(Add->A, (FMaterialExpressionInput{Source, 0}));
		};
		CheckConnection();
		EXPECT_FALSE(Graph->PromoteInputToParameter(Testing::ResolvePin(*Graph, Address)));
		EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision + 1);
		EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId, Requests + 1);
		ASSERT_TRUE(History->Undo());
		EXPECT_EQ(CaptureExpressions(*Material), Before);
		EXPECT_FALSE(History->CanUndo());
		if (IsCall) EXPECT_TRUE(std::ranges::none_of(Call->FunctionInputs, [](const auto& Binding) { return Binding.Input.IsConnected() || !Binding.InputDefault.empty(); }));
		EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision + 2);
		EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId, Requests + 2);
		ASSERT_TRUE(History->Redo());
		CheckConnection();
		EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision + 3);
		EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId, Requests + 3);
	}
}

TEST(FMaterialGraphOperationsTests, GenericParametersCreateIndependentDeclarationsAndUndoAtomically)
{
	InitializeDObjectSystem();
	DMaterial* Material = NewObject<DMaterial>();
	ASSERT_NE(Material, nullptr);
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto Entries = EnumerateCatalog();
	const auto IsParameter = [](const FMaterialGraphCatalogEntry& Entry) {
		return (Entry.ExpressionClass == DMaterialExpressionScalarParameter::StaticClass() || Entry.ExpressionClass == DMaterialExpressionVector4Parameter::StaticClass())
			|| (Entry.ExpressionClass == DMaterialExpressionTextureParameter::StaticClass());
	};
	std::erase_if(Entries, [&](const auto& Entry) { return !IsParameter(Entry); });
	ASSERT_EQ(Entries.size(), 3u);
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	for (const auto& Entry : Entries)
	{
		ASSERT_NE(Entry.ExpressionClass, nullptr);
		EXPECT_TRUE(Entry.ExpressionClass->IsChildOf(DMaterialExpressionParameter::StaticClass()));
		const auto Before = CaptureExpressions(*Material);
		const auto BeforePresentation = Material->GetMaterialGraphPresentation();
		const std::vector<FMaterialParameterDefinition> BeforeDefinitions(
			Material->GetParameterDefinitions().begin(), Material->GetParameterDefinitions().end());
		const auto Created = Testing::CreateGraphCatalogNode(*DMaterialGraph::Create(*Material), Entry, 400, 200, {});
		ASSERT_TRUE(Created) << FormatMaterialGraphCommandResult(Created);
		ASSERT_EQ(Created->size(), 1u);

		EXPECT_EQ(Material->GetParameterDefinitions().size(), BeforeDefinitions.size() + 1);
		const auto After = CaptureExpressions(*Material);
		const auto AfterPresentation = Material->GetMaterialGraphPresentation();
		const auto* Parameter = Cast<DMaterialExpressionParameter>(After.Expressions.back().Get());
		ASSERT_NE(Parameter, nullptr);
		EXPECT_EQ(Parameter->Id, Created->front());
		const bool bVectorParameter = Cast<DMaterialExpressionVector4Parameter>(Parameter) != nullptr;
		EXPECT_EQ(Parameter->GetOutputValueType(0), bVectorParameter ? EMaterialProgramValueType::Float3
			: Cast<DMaterialExpressionTextureParameter>(Parameter) ? EMaterialProgramValueType::Texture2D : EMaterialProgramValueType::Float);
		EXPECT_FALSE(Parameter->GetOutput(bVectorParameter ? 6 : 1));
		EXPECT_EQ(Parameter->GetInput(0), nullptr);
		const auto FirstId = Parameter->Metadata.Id;
		EXPECT_TRUE(FirstId.IsValid());
		EXPECT_EQ(Parameter->GetClass(), Entry.ExpressionClass);
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_EQ(CaptureExpressions(*Material), Before);
		EXPECT_EQ(Material->GetMaterialGraphPresentation(), BeforePresentation);
		EXPECT_TRUE(std::ranges::equal(Material->GetParameterDefinitions(), BeforeDefinitions));
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_EQ(CaptureExpressions(*Material), After);
		EXPECT_EQ(Material->GetMaterialGraphPresentation(), AfterPresentation);

		const auto Second = Testing::CreateGraphCatalogNode(*DMaterialGraph::Create(*Material), Entry, 0, 0, {});
		ASSERT_TRUE(Second) << FormatMaterialGraphCommandResult(Second);
		ASSERT_EQ(Second->size(), 1u);
		const auto* SecondParameter = FindExpression<DMaterialExpressionParameter>(*Material, Second->front());
		ASSERT_NE(SecondParameter, nullptr);
		const auto SecondId = SecondParameter->Metadata.Id;
		EXPECT_NE(SecondId, FirstId);
		const auto* FirstDefinition = Material->FindParameterDefinition(FirstId);
		const auto* SecondDefinition = Material->FindParameterDefinition(SecondId);
		ASSERT_NE(FirstDefinition, nullptr);
		ASSERT_NE(SecondDefinition, nullptr);
		EXPECT_NE(FirstDefinition->Name, SecondDefinition->Name);
		TStrongObjectPtr<DMaterialExpression> SharedNode(DuplicateObject(Material->GetExpressionCollection().Expressions.back().Get(), Durin::GetTransientPackage(), NAME_None).value());
		Cast<DMaterialExpressionParameter>(SharedNode.Get())->Metadata.Id = FirstDefinition->Id;
		EXPECT_FALSE(DMaterialGraph::Create(*Material)->ReplaceExpression(*SharedNode.Get()));
		EXPECT_EQ(Cast<DMaterialExpressionParameter>(Material->GetExpressionCollection().Expressions.back().Get())->Metadata.Id, SecondId);
	}
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests,
	ParameterEditSessionPublishesOnlyCommittedValueWithoutCompiling)
{
	InitializeDObjectSystem();
	auto* Material = NewObject<DMaterial>();
	ASSERT_NE(Material, nullptr);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	const auto Root = EMaterialProperty::MP_BaseColor;
	ASSERT_TRUE(Graph->GetRootNode()->PinDefaultValueChanged(Testing::ResolvePin(*Graph->GetRootNode(), Root), {.Kind = EMaterialInputDefaultKind::Literal, .Type = EMaterialProgramValueType::Float3, .Literal = {0.2f, 0.3f, 0.4f, 0.0f}}, false));
	ASSERT_TRUE(Graph->PromoteInputToParameter(Graph->FindRootPin(Root), false));

	const FGuid ParameterId = Material->GetParameterDefinitions().front().Id;
	const uint64 CompileGeneration =
		Material->GetMaterialCompileDebugInfo().RequestId;
	FVector4 OriginalBaseColor;
	ASSERT_TRUE(ReadVector4Parameter(*Material,
		Material->FindParameterDefinition(ParameterId)->Name, OriginalBaseColor));
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	FMaterialEditorPreviewParameters Parameters(Material);
	auto Preview = Parameters.Find(ParameterId);
	ASSERT_TRUE(Preview);
	PropertyEditor::FPropertyControl Session;
	ASSERT_TRUE(Session.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(Preview->GetEditTarget()), true));
	ASSERT_TRUE(Durin::Testing::ApplyControlInput(Session, FVector4{0.4, 0.5, 0.6, 0}));
	FVector4 BaseColor;
	ASSERT_TRUE(ReadVector4Parameter(*Material,
		Material->FindParameterDefinition(ParameterId)->Name, BaseColor));
	EXPECT_EQ(BaseColor, OriginalBaseColor);
	EXPECT_EQ(Preview->GetValue().GetVector4(), FVector4(0.4, 0.5, 0.6, 0));
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId,
		CompileGeneration);
	ASSERT_TRUE(Durin::Testing::ApplyControlInput(Session, FVector4{0.7, 0.8, 0.9, 0}));
	ASSERT_TRUE(ReadVector4Parameter(*Material,
		Material->FindParameterDefinition(ParameterId)->Name, BaseColor));
	EXPECT_EQ(BaseColor, OriginalBaseColor);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId,
		CompileGeneration);
	ASSERT_TRUE(Session.Finish(false));
	ASSERT_TRUE(Graph->MoveSelection(std::array{FMaterialGraphNodePosition{Graph->GetRootNode()->GetView().Node.Id, 713, -91}}, false));

	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(ReadVector4Parameter(*Material,
		Material->FindParameterDefinition(ParameterId)->Name, BaseColor));
	EXPECT_EQ(BaseColor, OriginalBaseColor);
	EXPECT_EQ(Material->GetRootPosition().first, 713);
	EXPECT_EQ(Material->GetRootPosition().second, -91);
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(ReadVector4Parameter(*Material,
		Material->FindParameterDefinition(ParameterId)->Name, BaseColor));
	EXPECT_EQ(BaseColor, FVector4(0.7, 0.8, 0.9, 0));

	Parameters.RegenerateArrays();
	Preview = Parameters.Find(ParameterId);
	ASSERT_TRUE(Preview);
	ASSERT_TRUE(Session.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(Preview->GetEditTarget()), true, true));
	ASSERT_TRUE(Durin::Testing::ApplyControlInput(Session, FVector4{0.1, 0.1, 0.1, 0}));
	ASSERT_TRUE(Session.Finish(true));
	ASSERT_TRUE(ReadVector4Parameter(*Material,
		Material->FindParameterDefinition(ParameterId)->Name, BaseColor));
	EXPECT_EQ(BaseColor, FVector4(0.7, 0.8, 0.9, 0));
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId,
		CompileGeneration);
	Transactions->Reset();
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, DeclarationCommandsAndConstantPromotionShareAtomicHistory)
{
	InitializeDObjectSystem();
	DMaterial* Material = NewObject<DMaterial>();
	ASSERT_TRUE(Material->SetMaterialExpressions({}, {}));
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const auto Missing = MaterialEditing::RenameParameter(*Material, FGuid::NewGuid(), "NewName");
	EXPECT_EQ(Missing.Message.find("Parameter owner is unavailable."), 0u);
	EXPECT_TRUE(Material->GetParameterDefinitions().empty());
	EXPECT_FALSE(Transactions->CanUndo());
	FMaterialParameterDefinition Definition;
	Definition.Name = "Amount";
	Definition.DisplayName = "Amount";
	Definition.Value = FMaterialParameterValue::MakeScalar(0.25f);
	const auto Created = MaterialEditing::CreateParameter(*Material, Definition).transform(Testing::ExpressionNodeId);
	ASSERT_TRUE(Created);

	const auto* CreatedParameter = FindExpression<DMaterialExpressionParameter>(*Material, Created.value());
	ASSERT_NE(CreatedParameter, nullptr);
	const auto Id = CreatedParameter->Metadata.Id;
	ASSERT_TRUE(Id.IsValid());
	Definition.Value = FMaterialParameterValue::MakeScalar(0.75f);
	const auto Reused = MaterialEditing::CreateParameter(*Material, Definition).transform(Testing::ExpressionNodeId);
	ASSERT_TRUE(Reused);

	const auto* ReusedParameter = FindExpression<DMaterialExpressionParameter>(*Material, Reused.value());
	ASSERT_NE(ReusedParameter, nullptr);
	EXPECT_EQ(ReusedParameter->Metadata.Id, Id);
	EXPECT_EQ(Material->GetParameterDefinitions().size(), 1u);
	EXPECT_EQ(Material->FindParameterDefinition(Id)->Value.GetScalar(), 0.25f);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Material->GetExpressionCollection().Expressions.size(), 1u);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_TRUE(Material->GetParameterDefinitions().empty());
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(MaterialEditing::RenameParameter(*Material, Id, "BlendAmount"));
	EXPECT_EQ(Material->FindParameterDefinition(Id)->Name, FName("BlendAmount"));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Material->FindParameterDefinition(Id)->Name, FName("Amount"));
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(MaterialEditing::DeleteParameter(*Material, Id));
	EXPECT_TRUE(Material->GetParameterDefinitions().empty());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_NE(Material->FindParameterDefinition(Id), nullptr);
	Transactions->Reset();

	auto Constant = Testing::MakeGraphExpression<DMaterialExpressionVector4Constant>();
	Constant->Value = {1, 2, 3, 4};
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Constant.Get()}, {}));
	const auto Original = CaptureExpressions(*Material);
	const auto Revision = Material->GetMaterialCompileDebugInfo().AuthoredRevision;
	const auto Promoted = MaterialEditing::ConvertConstantToParameter(*Material, Constant->Id, "Tint");
	ASSERT_TRUE(Promoted) << FormatMaterialGraphCommandResult(Promoted);

	const auto* Tint = FindExpression<DMaterialExpressionParameter>(*Material, Constant->Id);
	ASSERT_NE(Tint, nullptr);
	const auto TintId = Tint->Metadata.Id;
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().AuthoredRevision, Revision + 1);
	EXPECT_EQ(Material->FindParameterDefinition(TintId)->Value.GetVector4(), FVector4(1, 2, 3, 4));
	EXPECT_EQ(Material->GetExpressionCollection().Expressions.front()->Id, Constant->Id);
	EXPECT_EQ(Material->FindParameterDefinition("Tint")->Id, TintId);
	ASSERT_TRUE(MaterialEditing::DeleteParameter(*Material, TintId));
	EXPECT_TRUE(Material->GetParameterDefinitions().empty());
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Material->FindParameterDefinition(TintId), nullptr);
	EXPECT_EQ(CaptureExpressions(*Material), Original);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Material->FindParameterDefinition("Tint")->Id, TintId);
	Transactions->Reset();
	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, SharedParametersSynchronizeRebindAndUndo)
{
	InitializeDObjectSystem();
	auto* Material = NewObject<DMaterial>();
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	Durin::Tests::FTestEditorTransactorOwner Transactions;

	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	FMaterialParameterDefinition Definition;
	Definition.Name = "Amount"; Definition.Value = FMaterialParameterValue::MakeScalar(.25f);
	const auto A = MaterialEditing::CreateParameter(*Material, Definition, false).transform(Testing::ExpressionNodeId);
	ASSERT_TRUE(A);

	const auto* CreatedParameter = FindExpression<DMaterialExpressionParameter>(*Material, A.value());
	ASSERT_NE(CreatedParameter, nullptr);
	const auto Id = CreatedParameter->Metadata.Id;
	const auto B = AuthoringGraph->CreateExpression(*CreatedParameter, 100, 0, false).transform(Testing::GraphNodeId);
	ASSERT_TRUE(B) << FormatMaterialGraphCommandResult(B);
	EXPECT_NE(*B, *A);
	ASSERT_EQ(Material->GetParameterDefinitions().size(), 1u);
	ASSERT_TRUE(Testing::WriteConnection(Material, EMaterialProperty::MP_Metallic, FMaterialProgramLink{A.value()}, true, false).DidChange());
	ASSERT_TRUE(Testing::WriteConnection(Material, EMaterialProperty::MP_Roughness, FMaterialProgramLink{*B}, true, false).DidChange());
	std::vector<DMaterialExpression*> Expressions;
	for (const auto& E : Material->GetExpressionCollection().Expressions) Expressions.push_back(E.Get());
	const auto Built = MIR::FGraphBuilder(Expressions).FinishSurface(Material->CaptureRootInputs());
	ASSERT_TRUE(Built.Diagnostics.empty());
	ASSERT_EQ(Built.Parameters.size(), 1u);
	EXPECT_EQ(Built.Parameters.front().Id, Material->FindParameterDefinition(Id)->Name.ToString());
	auto* Instance = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Material));
	ASSERT_TRUE(Instance->SetParameterValueByInfo({.Name = CreatedParameter->Metadata.Name}, FMaterialParameterValue::MakeScalar(.8f)));
	ASSERT_TRUE(Testing::WritePreviewParameter(*Material, Id, .6f));
	ASSERT_EQ(Transactions->GetQueueLength(), 1u);
	EXPECT_EQ(Transactions->GetTransaction(0)->GetRecordCount(), 3u);
	for (const auto& E : Material->GetExpressionCollection().Expressions)
		if (const auto* Parameter = Cast<DMaterialExpressionScalarParameter>(E.Get())) EXPECT_FLOAT_EQ(Parameter->DefaultValue, .6f);
	ASSERT_TRUE(Transactions->Undo());
	for (const auto& E : Material->GetExpressionCollection().Expressions)
		if (const auto* Parameter = Cast<DMaterialExpressionScalarParameter>(E.Get())) EXPECT_FLOAT_EQ(Parameter->DefaultValue, .25f);
	ASSERT_TRUE(Transactions->Redo());

	TStrongObjectPtr<DMaterialExpressionScalarParameter> Edit(Cast<DMaterialExpressionScalarParameter>(
		DuplicateObject(Material->GetExpressionCollection().Expressions.back().Get(), Durin::GetTransientPackage(), NAME_None).value()));
	Edit->Metadata.GroupName = "Shared Group";
	ASSERT_TRUE(AuthoringGraph->ReplaceExpression(*Edit.Get()));
	EXPECT_EQ(Cast<DMaterialExpressionParameter>(Material->GetExpressionCollection().Expressions.front().Get())->Metadata.GroupName, FName("Shared Group"));
	Edit->Metadata.Name = "OtherAmount";
	ASSERT_TRUE(AuthoringGraph->ReplaceExpression(*Edit.Get()));
	ASSERT_EQ(Material->GetParameterDefinitions().size(), 2u);
	const auto OtherId = Material->FindParameterDefinition("OtherAmount")->Id;
	EXPECT_NE(OtherId, Id);
	Edit->Metadata.Name = "Amount";
	Edit->DefaultValue = .1f;
	ASSERT_TRUE(AuthoringGraph->ReplaceExpression(*Edit.Get()));
	EXPECT_EQ(Material->GetParameterDefinitions().size(), 1u);
	EXPECT_FLOAT_EQ(Cast<DMaterialExpressionScalarParameter>(Material->GetExpressionCollection().Expressions.back().Get())->DefaultValue, .6f);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_NE(Material->FindParameterDefinition(OtherId), nullptr);
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(MaterialEditing::RenameParameter(*Material, Id, "RenamedAmount"));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_NE(Material->FindParameterDefinition("Amount"), nullptr);
	ASSERT_TRUE(Transactions->Redo());
	const auto* Renamed = Material->FindParameterDefinition("RenamedAmount");
	ASSERT_NE(Renamed, nullptr);
	EXPECT_EQ(Renamed->Id, Id);
	EXPECT_EQ(AuthoringGraph->FindNode(*A)->GetView().PrimaryLabel, Renamed->DisplayName);
	FResolvedMaterialParameter Resolved;
	ASSERT_TRUE(Instance->ResolveParameterValueByInfo(Instance->FindParameterDefinition(Id)->GetParameterInfo(), Resolved));
	EXPECT_FLOAT_EQ(Resolved.Value.GetScalar(), .8f);
	EXPECT_EQ(Resolved.Definition->Name, FName("RenamedAmount"));
	ASSERT_TRUE(AuthoringGraph->RemoveNodes(std::array{*B}));
	EXPECT_EQ(Material->GetParameterDefinitions().size(), 1u);
	ASSERT_TRUE(AuthoringGraph->RemoveNodes(std::array{A.value()}));
	EXPECT_TRUE(Material->GetParameterDefinitions().empty());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_NE(Material->FindParameterDefinition(Id), nullptr);
	Transactions->Reset();
	MarkAsGarbage(Instance); MarkAsGarbage(Material); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphOperationsTests, InvalidParameterCommandsLeaveDeclarationsUnchanged)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto A = Testing::MakeGraphExpression<DMaterialExpressionScalarParameter>();
	A->Metadata = {FGuid::NewGuid(), "Amount"};
	A->DefaultValue = .4f;
	auto B = Testing::MakeGraphExpression<DMaterialExpressionScalarParameter>();
	B->Metadata = A->Metadata;
	B->DefaultValue = A->DefaultValue;
	const std::array<DMaterialExpression*, 2> Nodes{A.Get(), B.Get()};
	ASSERT_TRUE(Material->SetMaterialExpressions(Nodes, {}));
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	const auto Before = CaptureExpressions(*Material);

	B->DefaultValue = .7f;
	EXPECT_FALSE(Material->SetMaterialExpressions(Nodes, {}));
	EXPECT_FALSE(MIR::FGraphBuilder(Nodes).FinishSurface({}).Diagnostics.empty());
	EXPECT_EQ(CaptureExpressions(*Material), Before);
	B->DefaultValue = A->DefaultValue;
	B->Metadata.Id = FGuid::NewGuid();
	EXPECT_FALSE(Material->SetMaterialExpressions(Nodes, {}));
	EXPECT_EQ(CaptureExpressions(*Material), Before);

	FMaterialParameterDefinition Definition;
	Definition.Id = FGuid::NewGuid();
	Definition.Type = EMaterialParameterType::Vector;
	Definition.Value = FMaterialParameterValue::MakeVector({1, 1, 1});
	const auto MissingName = MaterialEditing::CreateParameter(*Material, Definition, false);
	ASSERT_FALSE(MissingName);
	EXPECT_EQ(MissingName.error().Message.find("The parameter definition is invalid."), 0u);
	Definition.Name = "Amount";
	const auto ConflictingType = MaterialEditing::CreateParameter(*Material, Definition, false);
	ASSERT_FALSE(ConflictingType);
	EXPECT_EQ(ConflictingType.error().Message.find("A parameter with this name already exists with a different type."), 0u);
	EXPECT_EQ(CaptureExpressions(*Material), Before);
	Definition.Name = "IndependentAmount";
	const auto Created = MaterialEditing::CreateParameter(*Material, Definition, false);
	ASSERT_TRUE(Created) << FormatMaterialGraphCommandResult(Created);
	const auto* Normalized = Material->FindParameterDefinition(Definition.Id);
	ASSERT_NE(Normalized, nullptr);
	EXPECT_EQ(Normalized->Type, EMaterialParameterType::Vector4);
	EXPECT_EQ(Normalized->Value.GetVector4(), FVector4(1, 1, 1, 0));

	const auto* Existing = Cast<DMaterialExpressionParameter>(Material->GetExpressionCollection().Expressions.front().Get());
	ASSERT_NE(Existing, nullptr);
	TStrongObjectPtr<DMaterialExpressionParameter> Draft(DuplicateObject(Existing, Durin::GetTransientPackage(), NAME_None).value());
	Draft->Metadata.Name = NAME_None;
	const auto BeforeReplacement = CaptureExpressions(*Material);
	const auto InvalidReplacement = Graph->ReplaceExpression(*Draft, false);
	EXPECT_FALSE(InvalidReplacement);
	EXPECT_EQ(InvalidReplacement.Message.find("The parameter definition is invalid."), 0u);
	EXPECT_EQ(CaptureExpressions(*Material), BeforeReplacement);
	Draft->Metadata.Name = "ValidRetry";
	ASSERT_TRUE(Graph->ReplaceExpression(*Draft, false));
}

TEST(FMaterialGraphOperationsTests, VectorPromotionRebindsRGBAndReusesTheParameterForRG)
{
	InitializeDObjectSystem();
	auto* Material = NewObject<DMaterial>();
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	TStrongObjectPtr<DMaterialGraph> AuthoringGraph(DMaterialGraph::Create(*Material));
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	const auto Color = Testing::CreateGraphCatalogNode(*AuthoringGraph, Testing::GetConstantExpressionClass(EMaterialProgramValueType::Float3));
	ASSERT_TRUE(Color);
	const auto Id = Color->front();
	ASSERT_TRUE(AuthoringGraph->FindNode(Id)->SetConstantValue(FMaterialParameterValue::MakeVector({.2, .4, .6}), false));
	ASSERT_TRUE(Testing::WriteConnection(Material, EMaterialProperty::MP_BaseColor, FMaterialProgramLink{Id}, false).DidChange());
	auto Consumer = Testing::MakeGraphExpression<DMaterialExpressionComponentMask>();
	Consumer->Input = {AuthoringGraph->FindNode(Id)->GetMaterialExpression()};
	const auto ConsumerId = AuthoringGraph->CreateExpression(*Consumer, 200, 0, false).transform(Testing::GraphNodeId);
	ASSERT_TRUE(ConsumerId);
	const auto Before = CaptureExpressions(*Material);
	const auto Promoted = MaterialEditing::ConvertConstantToParameter(*Material, Id, "Tint");
	ASSERT_TRUE(Promoted) << FormatMaterialGraphCommandResult(Promoted);
	const auto* Definition = Material->FindParameterDefinition("Tint");
	ASSERT_NE(Definition, nullptr);
	EXPECT_EQ(Definition->Type, EMaterialParameterType::Vector4);
	EXPECT_NEAR(Definition->Value.GetVector4().z, .6, 1.e-6);
	const auto ParameterId = Definition->Id;
	const auto* Owner = FindExpression<DMaterialExpressionVector4Parameter>(*Material, Id);
	ASSERT_TRUE(Owner);
	const auto* Link = Material->GetExpressionInputForProperty(EMaterialProperty::MP_BaseColor);
	EXPECT_EQ(Link->GetExpressionId(), Id);
	const auto RGB = Owner->GetOutput(0)->StoredIndex.value_or(0);
	EXPECT_EQ(Link->OutputIndex, RGB);
	const auto ReadConsumer = [&] { return FindExpression<DMaterialExpressionComponentMask>(*Material, *ConsumerId)->Input; };
	EXPECT_EQ(ReadConsumer(), *Link);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(CaptureExpressions(*Material), Before);
	EXPECT_EQ(ReadConsumer().OutputIndex, 0);
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(ReadConsumer().OutputIndex, RGB);
	const auto UV = Testing::CreateGraphCatalogNode(*AuthoringGraph, Testing::GetConstantExpressionClass(EMaterialProgramValueType::Float2));
	ASSERT_TRUE(UV);
	const auto Reused = MaterialEditing::ConvertConstantToParameter(*Material, UV->front(), "Tint", false);
	ASSERT_TRUE(Reused) << FormatMaterialGraphCommandResult(Reused);
	EXPECT_EQ(Material->GetParameterDefinitions().size(), 1u);
	const auto* UVMask = FindExpression<DMaterialExpressionComponentMask>(*Material, UV->front());
	ASSERT_NE(UVMask, nullptr);
	const auto* MaskSource = Cast<DMaterialExpressionParameter>(UVMask->Input.Expression.Get());
	ASSERT_NE(MaskSource, nullptr);
	EXPECT_EQ(MaskSource->Metadata.Id, ParameterId);
	EXPECT_EQ(UVMask->GetChannels(), (std::array{true, true, false, false}));
}

TEST(FMaterialGraphOperationsTests, SharedScalarParameterWritesBothDeclarationsOnRelease)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	const auto Id = FGuid::NewGuid();
	const auto Node = MaterialEditing::CreateParameter(*Material, {.Id = Id, .Name = "SharedScalar",
		.Type = EMaterialParameterType::Scalar, .Value = FMaterialParameterValue::MakeScalar(.25f)},
		false).transform(Testing::ExpressionNodeId);
	ASSERT_TRUE(Node);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	ASSERT_TRUE(Graph->DuplicateNodes(std::array{*Node}, 100, 0, false));
	const auto CheckDeclarations = [&](float Expected) {
		ASSERT_EQ(Material->GetExpressionCollection().Expressions.size(), 2u);
		for (const auto& Expression : Material->GetExpressionCollection().Expressions)
			EXPECT_FLOAT_EQ(Cast<DMaterialExpressionScalarParameter>(Expression.Get())->GetParameterDefinition().Value.GetScalar(), Expected);
		EXPECT_FLOAT_EQ(Material->FindParameterDefinition(Id)->Value.GetScalar(), Expected);
	};
	Tests::FTestEditorTransactorOwner History;
	FMaterialEditorPreviewParameters Parameters(Material);
	auto Preview = Parameters.Find(Id);
	ASSERT_TRUE(Preview);
	PropertyEditor::FPropertyControl Edit;
	ASSERT_TRUE(Edit.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(Preview->GetEditTarget()), true));
	EXPECT_TRUE(History->IsActive());
	const auto Applied = Durin::Testing::ApplyControlInput(Edit, .75f);
	EXPECT_TRUE(Applied);
	CheckDeclarations(.25f);
	int Publications = 0;
	const auto Refresh = Material->GetGraphChanges().Subscribe(*Material, [&](const auto&) {
		++Publications;
		CheckDeclarations(.75f);
		EXPECT_EQ(Parameters.Find(Id), Preview);
		EXPECT_FALSE(Edit.IsActive());
		EXPECT_TRUE(Edit.Finish(true));
	});
	const auto Committed = Edit.Finish(false);
	Material->GetGraphChanges().Unsubscribe(Refresh);
	ASSERT_TRUE(Committed);
	EXPECT_EQ(Publications, 1);
	CheckDeclarations(.75f);
	ASSERT_EQ(History->GetQueueLength(), 1u);
	EXPECT_EQ(History->GetTransaction(0)->GetRecordCount(), 3u);
	ASSERT_TRUE(History->Undo());
	CheckDeclarations(.25f);
	ASSERT_TRUE(History->Redo());
	CheckDeclarations(.75f);

	// An unrelated outer edit survives cancellation of a nested preview.
	ASSERT_EQ(History->Begin("test", "Outer edit"), 0);
	const auto OtherId = FGuid::NewGuid();
	ASSERT_TRUE(MaterialEditing::CreateParameter(*Material, {.Id = OtherId, .Name = "OuterParameter",
		.Type = EMaterialParameterType::Scalar, .Value = FMaterialParameterValue::MakeScalar(.1f)}, false));
	Preview = Parameters.Find(Id);
	ASSERT_TRUE(Preview);
	ASSERT_TRUE(Edit.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(Preview->GetEditTarget()), true));
	ASSERT_TRUE(Durin::Testing::ApplyControlInput(Edit, .9f));
	ASSERT_TRUE(Edit.Finish(true));
	EXPECT_TRUE(History->IsActive());
	ASSERT_EQ(History->End(), 1);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(Material->FindParameterDefinition(OtherId), nullptr);
	CheckDeclarations(.75f);
}

TEST(FMaterialGraphOperationsTests, PreviewWritePublishesWithBusyOrCanceledHistory)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FMaterialParameterDefinition Definition;
	Definition.Name = "DirectValue";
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
	const auto Handle = PropertyEditor::MakePropertyHandle(Preview->GetEditTarget());
	Durin::FTransBufferTestAccess::SetHistoryBusy(*Transactions, true);
	ASSERT_EQ(Handle->SetValue(.5f), PropertyEditor::FPropertyAccess::Success);
	EXPECT_FALSE(Transactions->CanUndo());
	EXPECT_FLOAT_EQ(Material->FindParameterDefinition(ParameterId)->Value.GetScalar(), .5f);
	Durin::FTransBufferTestAccess::SetHistoryBusy(*Transactions, false);
	ASSERT_EQ(Handle->SetValue(.75f), PropertyEditor::FPropertyAccess::Success);

	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FLOAT_EQ(Material->FindParameterDefinition(ParameterId)->Value.GetScalar(), .5f);

	Parameters.RegenerateArrays();
	Preview = Parameters.Find(ParameterId);
	ASSERT_TRUE(Preview);
	const auto RetryHandle = PropertyEditor::MakePropertyHandle(Preview->GetEditTarget());
	int Publications = 0;
	const auto Observer = Material->GetGraphChanges().Subscribe(*Material, [&](const auto&) {
		++Publications;
		Transactions->Cancel();
	});
	EXPECT_EQ(RetryHandle->SetValue(.75f), PropertyEditor::FPropertyAccess::Success);
	Material->GetGraphChanges().Unsubscribe(Observer);
	EXPECT_EQ(Publications, 1);
	EXPECT_FLOAT_EQ(Preview->GetValue().GetScalar(), .75f);
	EXPECT_FLOAT_EQ(Material->FindParameterDefinition(ParameterId)->Value.GetScalar(), .75f);
	EXPECT_FALSE(Transactions->CanUndo());
}

TEST(FMaterialGraphOperationsTests, BaseParameterMutationRetainsFailuresBeforePublication)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	const auto Invalid = Material->SetParameterValueByInfo({}, FMaterialParameterValue::MakeScalar(.5f));
	EXPECT_FALSE(Invalid);
	const FName MissingName("MissingParameter");
	const auto Missing = Material->SetParameterValueByInfo({.Name = MissingName}, FMaterialParameterValue::MakeScalar(.5f));
	ASSERT_FALSE(Missing);
	EXPECT_NE(Missing.error().find(MissingName.ToString()), std::string::npos);
	FMaterialParameterDefinition Definition;
	Definition.Name = "MutationCause";
	Definition.Type = EMaterialParameterType::Scalar;
	Definition.Value = FMaterialParameterValue::MakeScalar(.25f);
	const auto Created = MaterialEditing::CreateParameter(*Material, Definition, false).transform(Testing::ExpressionNodeId);
	ASSERT_TRUE(Created);

	const auto* CreatedParameter = FindExpression<DMaterialExpressionParameter>(*Material, Created.value());
	ASSERT_NE(CreatedParameter, nullptr);
	const auto Id = CreatedParameter->Metadata.Id;
	auto* Owner = Cast<DMaterialExpressionScalarParameter>(Material->GetExpressionCollection().Expressions.front().Get());
	ASSERT_NE(Owner, nullptr);
	Owner->DefaultValue = .1f;
	const auto Mismatch = Material->SetScalarParameterValue("MutationCause", .75f);
	ASSERT_FALSE(Mismatch);
	EXPECT_NE(Mismatch.error().find(Id.ToString()), std::string::npos);
	EXPECT_FLOAT_EQ(Owner->DefaultValue, .1f);
	EXPECT_FLOAT_EQ(Material->FindParameterDefinition(Id)->Value.GetScalar(), .25f);
	Owner->DefaultValue = .25f;
	ASSERT_TRUE(Material->SetParameterValueByInfo(Definition.GetParameterInfo(), FMaterialParameterValue::MakeScalar(.75f)));
	EXPECT_FLOAT_EQ(Owner->DefaultValue, .75f);
}

TEST(FMaterialGraphOperationsTests, ExpressionParameterWritesMatchByNameAndTypeAndNotifyOnChange)
{
	InitializeDObjectSystem();
	using Flags = EMaterialExpressionSetParameterValueFlags;
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FMaterialParameterDefinition Definition;
	Definition.Id = FGuid::NewGuid();
	Definition.Name = "Weight";
	Definition.Value = FMaterialParameterValue::MakeScalar(.25f);
	ASSERT_TRUE(MaterialEditing::CreateParameter(*Material, Definition, false));
	auto* Parameter = Cast<DMaterialExpressionScalarParameter>(Material->GetExpressionCollection().Expressions.front().Get());
	ASSERT_NE(Parameter, nullptr);
	DMaterialExpression& Expression = *Parameter;
	FMaterialParameterMetadata Meta(FMaterialParameterValue::MakeScalar(.75f));
	Meta.Group = "Surface";
	Meta.SortPriority = 7;
	int Notifications = 0;
	const auto Observer = Material->GetGraphChanges().Subscribe(*Material, [&](const auto&) { ++Notifications; });
	EXPECT_FALSE(Expression.SetParameterValue("Other", Meta));
	EXPECT_FALSE(Expression.SetParameterValue("Weight", FMaterialParameterValue::MakeVector4(FVector4(1.0))));
	EXPECT_FLOAT_EQ(Parameter->DefaultValue, .25f);
	EXPECT_TRUE(Expression.SetParameterValue("Weight", Meta, Flags::SendPostEditChangeProperty));
	EXPECT_FLOAT_EQ(Parameter->DefaultValue, .75f);
	EXPECT_NE(Parameter->Metadata.GroupName, Meta.Group);
	EXPECT_EQ(Notifications, 1);
	EXPECT_TRUE(Expression.SetParameterValue("Weight", Meta, Flags::SendPostEditChangeProperty | Flags::AssignGroupAndSortPriority));
	EXPECT_EQ(Parameter->Metadata.GroupName, Meta.Group);
	EXPECT_EQ(Parameter->Metadata.SortOrder, Meta.SortPriority);
	EXPECT_EQ(Notifications, 1);
	Material->GetGraphChanges().Unsubscribe(Observer);
}

TEST(FMaterialGraphOperationsTests, ParameterDefinitionFailurePreservesExpressionAndAllowsRetry)
{
	InitializeDObjectSystem();
	auto Parameter = Testing::MakeGraphExpression<DMaterialExpressionScalarParameter>();
	Parameter->Metadata = {FGuid::NewGuid(), "DefinitionCause"};
	Parameter->DefaultValue = .25f;
	const auto Before = Parameter->GetParameterDefinition();
	auto Invalid = Before;
	Invalid.Value = FMaterialParameterValue::MakeScalar(std::numeric_limits<float>::infinity());
	const auto Rejected = Parameter->SetParameterDefinition(Invalid);
	ASSERT_FALSE(Rejected);
	EXPECT_NE(Rejected.error().find(Before.Id.ToString()), std::string::npos);
	EXPECT_EQ(Parameter->GetParameterDefinition(), Before);
	Invalid.Value = FMaterialParameterValue::MakeScalar(.75f);
	ASSERT_TRUE(Parameter->SetParameterDefinition(Invalid));
	EXPECT_FLOAT_EQ(Parameter->DefaultValue, .75f);
}

TEST(FMaterialGraphOperationsTests, SharedTextureSelectionRecordsPreviewAndDeclarationsAndRetainsTextures)
{
	InitializeDObjectSystem();
	TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	auto* Original = NewObject<DTexture2D>();
	auto* Replacement = NewObject<DTexture2D>();
	const TWeakObjectPtr<DTexture2D> Before(Original), After(Replacement);
	const auto Id = FGuid::NewGuid();
	const auto Parameter = MaterialEditing::CreateParameter(*Material, {.Id = Id, .Name = "SharedTexture",
		.Type = EMaterialParameterType::Texture, .Value = FMaterialParameterValue::MakeTexture(Original)},
		false).transform(Testing::ExpressionNodeId);
	ASSERT_TRUE(Parameter);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Material));
	ASSERT_TRUE(Graph->DuplicateNodes(std::array{*Parameter}, 100, 0, false));
	Tests::FTestEditorTransactorOwner History;
	FMaterialEditorPreviewParameters Parameters(Material);
	auto Preview = Parameters.Find(Id);
	ASSERT_TRUE(Preview);
	const auto Handle = PropertyEditor::MakePropertyHandle(Preview->GetEditTarget());
	ASSERT_EQ(Handle->SetValue(FMaterialParameterValue::MakeTexture(Replacement).GetTexture()), PropertyEditor::FPropertyAccess::Success);
	ASSERT_EQ(History->GetQueueLength(), 1u);
	EXPECT_EQ(History->GetTransaction(0)->GetRecordCount(), 3u);
	const auto RecordedObjects = History->GetTransaction(0)->GetTransactionObjects();
	EXPECT_FALSE(std::ranges::contains(RecordedObjects, Material.Get()));
	EXPECT_EQ(std::ranges::count_if(RecordedObjects, [](const auto* Object) {
		return Object && Object->IsA(DMaterialEditorPreviewParameter::StaticClass());
	}), 1);
	const auto CheckValue = [&](DTexture* Expected) {
		ASSERT_NE(Expected, nullptr);
		const auto* Definition = Material->FindParameterDefinition(Id);
		ASSERT_NE(Definition, nullptr);
		EXPECT_EQ(Definition->Value.GetTexture().Texture.Get(), Expected);
		for (const auto& Expression : Material->GetExpressionCollection().Expressions)
			EXPECT_EQ(Cast<DMaterialExpressionTextureParameter>(Expression.Get())->DefaultValue.Texture.Get(), Expected);
	};
	CollectGarbage(EObjectFlags::Standalone);
	CheckValue(After.Get());
	ASSERT_TRUE(History->Undo());
	CheckValue(Before.Get());
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_TRUE(History->Redo());
	CheckValue(After.Get());
}
