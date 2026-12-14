#include "MaterialGraph.h"
#include "Materials/MaterialTranslatedProgram.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "FunctionPortTestFixture.h"
#include "MaterialFunctionTestSupport.h"
#include "MaterialProxyTestAccess.h"

TEST(FMaterialFunctionInteractionTests, PreviewSnapshotsCompileEveryOutputTypeWithoutChangingTheFunction)
{
	using namespace Durin;
	using namespace Durin::MaterialEditor;
	InitializeDObjectSystem();
	FScopedOfflinePreparation Offline;
	auto* Function = NewObject<DMaterialFunction>();
	auto* Preview = NewObject<DMaterial>(DMaterial::StaticClass(), GetTransientPackage(), NAME_None, EObjectFlags::Transient);
	Preview->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	constexpr auto LastOutputType = static_cast<uint32>(EMaterialProgramValueType::MaterialAttributes);
	for (uint32 Index = 0; Index <= LastOutputType + 1; ++Index)
	{
		const bool bNormalFallback = Index > LastOutputType;
		const auto Type = bNormalFallback ? EMaterialProgramValueType::Texture2D : static_cast<EMaterialProgramValueType>(Index);
		auto Input = FunctionPort(1, Type, "Input");
		Input.bRequired = !bNormalFallback;
		if (bNormalFallback)
		{
			Input.Default.Kind = EMaterialFunctionDefaultKind::Texture;
			Input.Default.TextureFallback = EMaterialTextureFallback::FlatRGNormal;
		}
		const auto Output = FunctionPort(2, Type, "Output");
		const FMaterialFunctionSignature Signature{{Input}, {Output}};
		auto* InputExpression = NewObject<DMaterialExpressionFunctionInput>();
		InputExpression->Id = {1, 1, 1, 1}; InputExpression->Port.Id = Input.Id;
		auto* OutputExpression = NewObject<DMaterialExpressionFunctionOutput>();
		OutputExpression->Id = {1, 1, 1, 2}; OutputExpression->Port.Id = Output.Id; OutputExpression->Source = {InputExpression};
		ASSERT_TRUE(Function->SetFunctionExpressions(Durin::Testing::WithFunctionPorts(Signature, std::array<DMaterialExpression*, 2>{InputExpression, OutputExpression})));
		const auto SourceExpressions = Function->GetExpressionCollection().Expressions;
		const auto Revision = Function->GetFunctionRevision();
		const auto Built = BuildMaterialFunctionPreview(*Function, Output.Id, *Preview);
		ASSERT_TRUE(Built) << ::Durin::MaterialEditor::FormatMaterialGraphCommandResult(Built);
		EXPECT_TRUE(Preview->GetExpressionCollection().Expressions.empty());
		EXPECT_EQ(Preview->GetFunctionPreviewSource(), Function);
		EXPECT_EQ(Preview->GetFunctionPreviewOutput(), Output.Id);
		for (const auto& Expression : SourceExpressions) EXPECT_EQ(Expression->GetOuter(), Function);
		ASSERT_TRUE(Preview->CompileEdits()) << "type " << Index << ": " << FormatMaterialProgramDiagnostics(Preview->GetMaterialCompileDiagnostics());
		ASSERT_TRUE(Preview->GetGameThreadShaderMap());
		if (bNormalFallback)
		{
			const auto Capture = FMaterialProxyTestAccess::GraphCapture(*Preview->GetMaterialResource());
			ASSERT_TRUE(Capture);
			const auto& Captured = Capture->Graph;
			const auto& Root = Captured.IR.GetAttribute(EMaterialProperty::MP_EmissiveColor);
			ASSERT_TRUE(Root.bExpression);
			EXPECT_TRUE(MIR::Matches(Captured.IR.Nodes.at(Root.ExpressionIndex).GetInstruction(), MIR::EOperator::DecodeNormalRG));
		}
		EXPECT_EQ(Function->GetFunctionSignature(), Signature);
		EXPECT_EQ(Function->GetExpressionCollection().Expressions, SourceExpressions);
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

TEST(FMaterialFunctionInteractionTests, PreviewInvalidationTracksTransitiveEditsAndExplicitRequests)
{
	using namespace Durin;
	using namespace Durin::MaterialEditor;
	InitializeDObjectSystem();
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
