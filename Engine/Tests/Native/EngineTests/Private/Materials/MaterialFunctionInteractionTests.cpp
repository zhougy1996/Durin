#include "MaterialGraph.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "MaterialFunctionTestSupport.h"

TEST(FMaterialFunctionInteractionTests, PreviewSnapshotsCompileEveryOutputTypeWithoutChangingTheFunction)
{
	using namespace Durin;
	using namespace Durin::MaterialEditor;
	FScopedOfflinePreparation Offline;
	auto* Function = NewObject<DMaterialFunction>();
	auto* Preview = NewObject<DMaterial>(DMaterial::StaticClass(), GetTransientPackage(), NAME_None, EObjectFlags::Transient);
	Preview->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	constexpr auto LastOutputType = static_cast<uint32>(EMaterialProgramValueType::MaterialAttributes);
	for (uint32 Index = 0; Index <= LastOutputType + 1; ++Index)
	{
		const bool bNormalFallback = Index > LastOutputType;
		const auto Type = bNormalFallback ? EMaterialProgramValueType::Texture2D : static_cast<EMaterialProgramValueType>(Index);
		auto Input = Testing::MakeGraphExpression<DMaterialExpressionFunctionInput>();
		Input->Port = FunctionPort(1, Type, "Input");
		Input->Port.bRequired = !bNormalFallback;
		if (bNormalFallback)
		{
			Input->Port.Default.Kind = EMaterialFunctionDefaultKind::Texture;
			Input->Port.Default.TextureFallback = EMaterialTextureFallback::FlatRGNormal;
		}
		auto Output = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>();
		Output->Port = FunctionPort(2, Type, "Output");
		Output->Source = {Input.Get()};
		ASSERT_TRUE(Function->SetFunctionExpressions(std::array<DMaterialExpression*, 2>{Input.Get(), Output.Get()}));
		const auto Revision = Function->GetFunctionRevision();
		const auto Built = BuildMaterialFunctionPreview(*Function, Output->Port.Id, *Preview);
		ASSERT_TRUE(Built) << ::Durin::MaterialEditor::FormatMaterialGraphCommandResult(Built);
		EXPECT_TRUE(Preview->GetExpressionCollection().Expressions.empty());
		EXPECT_EQ(Preview->GetFunctionPreviewSource(), Function);
		EXPECT_EQ(Preview->GetFunctionPreviewOutput(), Output->Port.Id);
		ASSERT_TRUE(Preview->CompileEdits()) << "type " << Index << ": " << FormatMaterialProgramDiagnostics(Preview->GetMaterialCompileDiagnostics());
		ASSERT_TRUE(Preview->GetGameThreadShaderMap());
		if (bNormalFallback)
		{
			const auto Snapshot = SnapshotMaterialCompilerInput(*Preview, {.CompilerIdentity = "FunctionPreview"});
			ASSERT_TRUE(Snapshot);
			ASSERT_EQ(Snapshot.Snapshot->FunctionOwners.size(), 1u);
			EXPECT_EQ(Snapshot.Snapshot->FunctionOwners.front().Owner, FObjectKey(Function));
			const auto& IR = Snapshot.Snapshot->Input.IR;
			const auto& Root = IR.GetAttribute(EMaterialProperty::MP_EmissiveColor);
			ASSERT_TRUE(Root.bExpression);
			EXPECT_TRUE(MIR::Matches(IR.Nodes.at(Root.ExpressionIndex).GetInstruction(), MIR::EOperator::DecodeNormalRG));
		}
		EXPECT_EQ(Function->GetFunctionRevision(), Revision);
	}
	const auto BeforeOutput = Preview->GetFunctionPreviewOutput();
	const auto Accepted = Preview->GetGameThreadShaderMap();
	const auto Missing = BuildMaterialFunctionPreview(*Function, FGuid::NewGuid(), *Preview);
	ASSERT_FALSE(Missing);
	EXPECT_FALSE(Missing.Message.empty());
	EXPECT_EQ(Preview->GetFunctionPreviewOutput(), BeforeOutput);
	EXPECT_EQ(Preview->GetGameThreadShaderMap(), Accepted);
	ASSERT_TRUE(BuildMaterialFunctionPreview(*Function, Function->GetFunctionSignature().Outputs.front().Id, *Preview));
	MarkAsGarbage(Preview); MarkAsGarbage(Function); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialFunctionInteractionTests, PreviewOnlyExpandsCallsNeededByTheSelectedOutput)
{
	using namespace Durin;
	using namespace Durin::MaterialEditor;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterial> Preview(NewObject<DMaterial>(DMaterial::StaticClass(), GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	auto Input = Testing::MakeGraphExpression<DMaterialExpressionFunctionInput>();
	Input->Port = FunctionPort(1, EMaterialProgramValueType::Float, "Value");
	Input->Port.bRequired = true;
	auto Valid = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>();
	Valid->Port = FunctionPort(2, Input->Port.Type, "Valid");
	Valid->Source = {Input.Get()};
	auto Missing = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
	Missing->FunctionOutputs.push_back({FGuid::NewGuid(), Input->Port.Type});
	auto Broken = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>();
	Broken->Port = FunctionPort(3, Input->Port.Type, "Broken");
	Broken->Source = {Missing.Get()};
	ASSERT_TRUE(Function->SetFunctionExpressions(std::array<DMaterialExpression*, 4>{Input.Get(), Valid.Get(), Missing.Get(), Broken.Get()}));
	ASSERT_TRUE(BuildMaterialFunctionPreview(*Function, Valid->Port.Id, *Preview));
	ASSERT_TRUE(Preview->CompileEdits());
	ASSERT_TRUE(BuildMaterialFunctionPreview(*Function, Broken->Port.Id, *Preview));
	EXPECT_FALSE(Preview->CompileEdits());
	ASSERT_FALSE(Preview->GetMaterialCompileDiagnostics().empty());
	EXPECT_EQ(Preview->GetMaterialCompileDiagnostics().front().NodeId, Missing->Id);
}

TEST(FMaterialFunctionInteractionTests, PreviewInvalidationTracksTransitiveEditsAndExplicitRequests)
{
	using namespace Durin;
	using namespace Durin::MaterialEditor;
	TStrongObjectPtr<DMaterialFunction> Leaf(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Wrapper(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Root(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Other(NewObject<DMaterialFunction>());
	ASSERT_TRUE(DMaterialGraph::Create(*Wrapper)->InsertFunctionCall(*Leaf, 0, 100, false));
	ASSERT_TRUE(DMaterialGraph::Create(*Root)->InsertFunctionCall(*Wrapper, 0, 100, false));
	FMaterialFunctionPreviewInvalidation First, Second;
	First.SetFunction(Root.Get());
	Second.SetFunction(Root.Get());
	EXPECT_TRUE(First.ConsumeRefreshRequest());
	EXPECT_TRUE(Second.ConsumeRefreshRequest());
	EXPECT_FALSE(First.ConsumeRefreshRequest());
	auto Presentation = Leaf->GetFunctionPresentation();
	Presentation.Nodes.push_back({Leaf->GetExpressionCollection().Expressions.front()->Id, 55, 44});
	ASSERT_TRUE(Leaf->SetFunctionPresentation(Presentation));
	EXPECT_FALSE(First.ConsumeRefreshRequest());
	TStrongObjectPtr<DMaterialGraph> OtherGraph(DMaterialGraph::Create(*Other));
	auto* OtherOutput = Testing::FindFunctionTerminal<DMaterialExpressionFunctionOutput>(*OtherGraph, Other->GetFunctionSignature().Outputs.front().Id);
	ASSERT_TRUE(OtherOutput);
	ASSERT_TRUE(OtherOutput->OnRenameNode("Unrelated edit", false));
	EXPECT_FALSE(First.ConsumeRefreshRequest());

	Tests::FTestEditorTransactorOwner Transactions;
	TStrongObjectPtr<DMaterialGraph> LeafGraph(DMaterialGraph::Create(*Leaf));
	auto* LeafOutput = Testing::FindFunctionTerminal<DMaterialExpressionFunctionOutput>(*LeafGraph, Leaf->GetFunctionSignature().Outputs.front().Id);
	ASSERT_TRUE(LeafOutput);
	ASSERT_TRUE(LeafOutput->OnRenameNode("Transitive edit"));
	EXPECT_TRUE(First.ConsumeRefreshRequest());
	EXPECT_TRUE(Second.ConsumeRefreshRequest());
	EXPECT_FALSE(First.ConsumeRefreshRequest());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_TRUE(First.ConsumeRefreshRequest());
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_TRUE(First.ConsumeRefreshRequest());
	First.RequestRefresh();
	First.RequestRefresh();
	EXPECT_TRUE(First.ConsumeRefreshRequest());
	EXPECT_FALSE(First.ConsumeRefreshRequest());
	First.SetFunction(Other.Get());
	EXPECT_TRUE(First.ConsumeRefreshRequest());
	First.SetFunction(Other.Get());
	EXPECT_FALSE(First.ConsumeRefreshRequest());
	ASSERT_TRUE(LeafOutput->OnRenameNode("Former dependency", false));
	EXPECT_FALSE(First.ConsumeRefreshRequest());
	EXPECT_TRUE(Second.ConsumeRefreshRequest());
	Transactions->Reset();
}
