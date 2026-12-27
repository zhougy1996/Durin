#include "NativeDObjectTestSupport.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionTextureCoordinates.h"
#include "Graph/MaterialGraphCreationShortcuts.h"
#include "MaterialGraphPinTestSupport.h"
#include "MaterialGraph.h"
#include "Graph/MaterialGraphCommands.h"
#include "Graph/MaterialGraphCanvas.h"
#include "Graph/MMaterialGraph.h"
#include "Preview/OrbitAssetPreview.h"
#include "SceneView.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MControls.h"
#include "Widgets/MaterialNodeDetails.h"
#include "Materials/MaterialExpressionScene.h"
#include "Materials/MaterialExpressionCustomData.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "Texture/Texture2D.h"
#include "Thumbnail/ThumbnailManager.h"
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
#include "DObject/ObjectLifecycle.h"
#include "Graph/MaterialEditingOperations.h"
#include "MaterialGraphTestSupport.h"
#include "Settings/MaterialEditorProfileSettings.h"
#include "Misc/Paths.h"
#include "Misc/FileHelper.h"
#include "Asset/PackageSerialization.h"

namespace
{
	struct FScopedGraphClipboard
	{
		~FScopedGraphClipboard() { Durin::MaterialEditor::FMaterialGraphCanvas::ClearSharedClipboard(); }
	};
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
	std::vector<std::pair<int32, int32>> Positions;
	for (const auto& Id : Generated)
	{
		const auto* Node = AuthoringGraph->FindNode(Id);
		ASSERT_NE(Node, nullptr);
		const auto& Position = Node->GetView().Presentation;
		Positions.emplace_back(Position.X, Position.Y);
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
	EXPECT_TRUE(FirstCanvas.SelectAndFrameDiagnostic({.NodeId = *FirstNode}));
	EXPECT_TRUE(FirstCanvas.IsNodeSelected(*FirstNode));
	EXPECT_FALSE(SecondCanvas.HasSelection());
	EXPECT_TRUE(SecondCanvas.SelectAndFrame(*SecondNode));
	EXPECT_FALSE(SecondCanvas.SelectAndFrameDiagnostic({.NodeId = *FirstNode}));
	EXPECT_TRUE(SecondCanvas.IsNodeSelected(*SecondNode));
	EXPECT_FALSE(FirstCanvas.SelectAndFrame(*SecondNode));
	EXPECT_TRUE(FirstCanvas.IsNodeSelected(*FirstNode));

	EXPECT_TRUE(FirstCanvas.SelectAndFrameDiagnostic({
		.AttributeID = FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_Roughness)}));
	EXPECT_TRUE(FirstCanvas.IsMaterialRootSelected());
	EXPECT_FALSE(FirstCanvas.SelectAndFrameDiagnostic({}));
	EXPECT_TRUE(FirstCanvas.IsMaterialRootSelected());
	EXPECT_TRUE(FirstCanvas.SelectAndFrame(*RemovedNode));
	ASSERT_TRUE(FirstGraph->RemoveNodes(std::array{*RemovedNode}, false));
	EXPECT_FALSE(FirstCanvas.HasSelection());
	EXPECT_FALSE(FirstCanvas.SelectAndFrame(*RemovedNode));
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
	const auto* Metallic = Testing::InputView(*DocumentCommandGraph, Testing::ExpressionInput(Surface.value(), MetallicInput));
	ASSERT_NE(Metallic, nullptr);
	EXPECT_EQ(Metallic->Link, AmountSource);
	const auto Destination = Testing::CreateGraphCatalogNode(*DocumentCommandGraph, DMaterialExpressionSaturate::StaticClass(), {Constant.value()}, 350);
	ASSERT_TRUE(Destination);
	auto Presentation = Material->GetMaterialGraphPresentation();
	Material->SetRootPosition(700, 0);
	ASSERT_TRUE(Material->SetMaterialGraphPresentation(Presentation) != Durin::EMaterialGraphPresentationResult::Rejected);
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	auto* Graph = DMaterialGraph::Create(*Material);
	auto Canvas = std::make_shared<FMaterialGraphCanvas>(*Graph, FMaterialGraphEditorServices{
		.ReportError = [](std::string Message) { ADD_FAILURE() << Message; }});
	auto Widget = std::make_shared<MMaterialGraph>(Canvas, false);
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({1200, 720}, 1));
	ASSERT_TRUE(Root.SetContent(Widget->WithMenu()));
	Root.Update();
	const auto& Source = Graph->FindNode(*Call)->GetView();
	const FVector2f SecondOutput{40 + GraphNodeWidth(Source), 40 + GraphNodePinOffset(Source) + GraphNodePinRowHeight(Source)};
	const FVector2f Target{390, 40 + GraphNodePinOffset(Graph->FindNode(Destination->front())->GetView())};
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, SecondOutput}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, Target}));
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Up, .Position = Target, .Mods = EKeyModFlags::Shift}));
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
	MarkAsGarbage(Material); MarkAsGarbage(Function); CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialGraphInteractionTests, MaterialPreviewOrbitPanZoomAndFrameAreLocalToEachView)
{
	FOrbitAssetPreviewController Camera, Other;
	ASSERT_TRUE(Camera.FrameSphere(FVector3(0.0), 2, .8));
	ASSERT_TRUE(Other.FrameSphere(FVector3(0.0), 2, .8));
	Camera.ApplyInput({.MouseDeltaX = 30, .MouseDeltaY = 10, .bLeftDragging = true});
	EXPECT_NE(Camera.GetYawDegrees(), Other.GetYawDegrees());
	EXPECT_NE(Camera.GetPitchDegrees(), Other.GetPitchDegrees());
	Camera.ApplyInput({.MouseDeltaX = 5, .MouseDeltaY = 10, .bMiddleDragging = true});
	EXPECT_NE(Camera.GetTarget(), Other.GetTarget());
	Camera.ApplyInput({.MouseWheel = 1});
	EXPECT_LT(Camera.GetDistance(), Other.GetDistance());
	Camera.ApplyInput({.bFrame = true});
	EXPECT_EQ(Camera.GetTarget(), Other.GetTarget());
	EXPECT_EQ(Camera.GetDistance(), Other.GetDistance());
	EXPECT_EQ(Camera.GetYawDegrees(), Other.GetYawDegrees());
	EXPECT_EQ(Camera.GetPitchDegrees(), Other.GetPitchDegrees());
}

TEST(FMaterialGraphInteractionTests, PreviewFramingFitsBothAxesAcrossViewportShapes)
{
	for (const double Aspect : {0.2, 0.5, 1.0, 2.0, 5.0})
		for (const double Radius : {0.5, 1.0, 3.0})
		{
			FOrbitAssetPreviewViewportClient Client;
			Client.SetPreviewEnabled(true);
			auto& Camera = Client.GetController();
			ASSERT_TRUE(Camera.FrameSphere(FVector3(0.0), Radius, .8));
			FSceneViewInitOptions View;
			ASSERT_TRUE(Client.CalcSceneViewInitOptions(uint32(1000 * Aspect), 1000, View));
			const double Distance = Math::Length(View.ViewLocation);
			ASSERT_GT(Distance, Radius);
			const double ProjectedRadius = Radius / std::sqrt(Distance * Distance - Radius * Radius);
			const double VerticalTangent = std::tan(Math::DegreesToRadians(42.0) * 0.5);
			EXPECT_LE(ProjectedRadius / VerticalTangent, 0.800001);
			EXPECT_LE(ProjectedRadius / (VerticalTangent * Aspect), 0.800001);
		}
}

class FMonaNodeDetailsTests : public ::testing::Test
{
protected:
	TStrongObjectPtr<DMaterial> Material;
	TStrongObjectPtr<DMaterialGraph> Graph;
	TStrongObjectPtr<DMaterialParameterCollection> Collection;
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	FMonaWidgetRoot Root;

	void SetUp() override
	{
		Material = TStrongObjectPtr<DMaterial>(NewObject<DMaterial>());
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		Graph = TStrongObjectPtr<DMaterialGraph>(DMaterialGraph::Create(*Material));
		ASSERT_TRUE(Root.SetSurface({620, 1200}, 1));
	}

	void TearDown() override
	{
		Root.SetContent(nullptr);
		Transactions->Reset();
		Graph.Reset();
		MarkObjectHierarchyAsGarbage(Material.Get());
		Material.Reset();
		if (Collection)
		{
			MarkObjectHierarchyAsGarbage(Collection.Get());
			Collection.Reset();
			CollectGarbage(Durin::EObjectFlags::Standalone);
		}
	}

	void Inspect(FGuid Id)
	{
		auto* Node = Graph->FindNode(Id);
		ASSERT_TRUE(Node);
		auto Panel = std::make_shared<MVerticalBox>();
		Controls::BuildNodeDetails(*Panel, *Graph, *Node, [this, Id](Controls::FNodeCommand Command) {
			auto Result = Command(*Graph->FindNode(Id));
			EXPECT_TRUE(Result) << Result.Message;
			return bool(Result);
		}, [](auto Message) { ADD_FAILURE() << Message; });
		ASSERT_TRUE(Root.SetContent(Panel));
		Root.Update();
	}

	void Key(EKey Code)
	{
		EXPECT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, Code}));
		Root.Dispatch({EMonaInput::KeyUp, {}, Code});
		Root.Update();
	}

	void Focus(FName Name)
	{
		for (int Index = 0; Index < 48; ++Index)
		{
			Key(EKey::Tab);
			if (Root.GetFocus() && Root.GetFocus()->GetName() == Name) return;
		}
		FAIL() << "Missing " << Name.ToString();
	}

	void Choose(FName Name, int Offset)
	{
		ASSERT_NO_FATAL_FAILURE(Focus(Name));
		auto Box = std::dynamic_pointer_cast<MComboBox>(Root.GetFocus());
		ASSERT_TRUE(Box);
		Key(EKey::Down);
		ASSERT_TRUE(Box->IsOpen());
		for (int Index = 0; Index < std::abs(Offset); ++Index) Key(Offset > 0 ? EKey::Down : EKey::Up);
		Key(EKey::Enter);
		EXPECT_FALSE(Box->IsOpen());
	}
};

TEST_F(FMonaNodeDetailsTests, ParameterMetadataDoesNotChangeBindingIdentity)
{
	const auto Created = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionScalarParameter::StaticClass());
	ASSERT_TRUE(Created);
	const auto Id = Created->front();
	auto Definition = [&] { return Cast<DMaterialExpressionParameter>(Graph->FindNode(Id)->GetMaterialExpression())->GetParameterDefinition(); };
	const auto Original = Definition();
	Inspect(Id);
	Focus("Display name");
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::A, .Mods = EKeyModFlags::Control}));
	for (char C : std::string_view("Exposure")) ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(C)}));
	Key(EKey::Enter);
	EXPECT_EQ(Definition().DisplayName, "Exposure");
	EXPECT_EQ(Definition().Id, Original.Id);
	EXPECT_EQ(Definition().Name, Original.Name);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Definition(), Original);
}

TEST_F(FMonaNodeDetailsTests, ScalarDefaultKeepsTheProgramAcrossEditAndUndo)
{
	const auto Created = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionScalarParameter::StaticClass());
	ASSERT_TRUE(Created);
	const auto Id = Created->front();
	const auto Revision = Material->GetMaterialContentRevision();
	auto Default = [&] { return Cast<DMaterialExpressionScalarParameter>(Graph->FindNode(Id)->GetMaterialExpression())->DefaultValue; };
	const auto Original = Default();
	Transactions->Reset();
	Inspect(Id);
	ASSERT_NO_FATAL_FAILURE(Focus("Display"));
	Key(EKey::Tab); // Limit range
	Key(EKey::Tab); // Default value
	ASSERT_TRUE(std::dynamic_pointer_cast<MNumericDrag>(Root.GetFocus()));
	Key(EKey::Right);
	EXPECT_NE(Default(), Original);
	EXPECT_EQ(Material->GetMaterialContentRevision(), Revision);
	ASSERT_EQ(Transactions->GetQueueLength(), 1u);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Default(), Original);
	EXPECT_EQ(Material->GetMaterialContentRevision(), Revision);
}

TEST_F(FMonaNodeDetailsTests, StaticDefaultAndCustomReadWidthRoundTrip)
{
	const auto Switch = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionStaticSwitch::StaticClass());
	ASSERT_TRUE(Switch && Switch->size() == 2);
	const auto Id = Switch->back();
	auto Bool = [&] { return Cast<DMaterialExpressionStaticBool>(Graph->FindNode(Id)->GetMaterialExpression()); };
	const auto Original = Bool()->DefaultValue;
	const auto Declaration = Bool()->DeclarationId;
	Inspect(Id);
	Focus("Name");
	Key(EKey::Tab);
	Key(EKey::Enter);
	EXPECT_NE(Bool()->DefaultValue, Original);
	EXPECT_EQ(Bool()->DeclarationId, Declaration);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Bool()->DefaultValue, Original);

	auto Data = Testing::MakeGraphExpression<DMaterialExpressionPrimitiveCustomData>();
	auto* Created = Graph->CreateExpression(*Data, 0, 0, false);
	ASSERT_TRUE(Created);
	const auto ReadId = Created->GetView().Node.Id;
	Inspect(ReadId);
	Choose("Components", 2);
	EXPECT_EQ(Graph->FindNode(ReadId)->GetView().Outputs.at(0).Type, EMaterialProgramValueType::Float3);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Graph->FindNode(ReadId)->GetView().Outputs.at(0).Type, EMaterialProgramValueType::Float);
}

TEST_F(FMonaNodeDetailsTests, CollectionSelectorResolvesDeclarationById)
{
	Collection.Reset(NewObject<DMaterialParameterCollection>());
	FMaterialParameterCollectionDeclaration A{.Id = FGuid::NewGuid(), .Name = "Exposure"};
	FMaterialParameterCollectionDeclaration B{.Id = FGuid::NewGuid(), .Name = "Tint", .Type = EMaterialParameterType::Vector4};
	ASSERT_TRUE(Collection->SetDeclarations(std::array{A, B}));
	auto Expression = Testing::MakeGraphExpression<DMaterialExpressionCollectionParameter>();
	Expression->Collection = Collection.Get();
	Expression->ParameterId = A.Id;
	auto* Created = Graph->CreateExpression(*Expression, 0, 0, false);
	ASSERT_TRUE(Created);
	const auto Id = Created->GetView().Node.Id;
	auto Read = [&] { return Cast<DMaterialExpressionCollectionParameter>(Graph->FindNode(Id)->GetMaterialExpression()); };
	Inspect(Id);
	Choose("Parameter", 1);
	EXPECT_EQ(Read()->ParameterId, B.Id);
	EXPECT_EQ(Graph->FindNode(Id)->GetView().Outputs.at(0).Type, EMaterialProgramValueType::Float4);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Read()->ParameterId, A.Id);
}

TEST_F(FMonaNodeDetailsTests, FunctionChoicePreservesTheCallAndSupportsUndo)
{
	TStrongObjectPtr<DMaterialFunction> First(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Second(NewObject<DMaterialFunction>());
	auto* Call = Graph->InsertFunctionCall(*First, 0, 0, false);
	ASSERT_TRUE(Call);
	const auto Id = Call->GetView().Node.Id;
	Inspect(Id);
	auto Target = [&] { return Cast<DMaterialExpressionFunctionCall>(Graph->FindNode(Id)->GetMaterialExpression())->Function.Get(); };
	EXPECT_FALSE(GraphEditInternals::SetFunctionAsset(*Call, nullptr));
	EXPECT_FALSE(Transactions->CanUndo());
	ASSERT_TRUE(GraphEditInternals::SetFunctionAsset(*Call, Second.Get()));
	EXPECT_EQ(Target(), Second.Get());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Target(), First.Get());
}

TEST_F(FMonaNodeDetailsTests, TextureUsageAndCubeDimensionShareHistory)
{
	const auto Created = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionTextureParameter::StaticClass());
	ASSERT_TRUE(Created);
	const auto Id = Created->front();
	auto Texture = [&] { return Cast<DMaterialExpressionTextureParameter>(Graph->FindNode(Id)->GetMaterialExpression()); };
	Inspect(Id);
	Choose("Usage", 1);
	EXPECT_EQ(Texture()->TextureUsage, ETextureUsage::Normal);
	Inspect(Id);
	Choose("Dimension", 1);
	EXPECT_EQ(Texture()->DefaultValue.Dimension, EMaterialTextureDimension::TextureCube);
	EXPECT_EQ(Texture()->TextureUsage, ETextureUsage::Color);
	Inspect(Id);
	Choose("Usage", 1);
	EXPECT_EQ(Texture()->TextureUsage, ETextureUsage::DataMask);
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Texture()->DefaultValue.Dimension, EMaterialTextureDimension::Texture2D);
	EXPECT_EQ(Texture()->TextureUsage, ETextureUsage::Normal);
}

TEST_F(FMonaNodeDetailsTests, SamplingControlsSwitchActivePinsWithoutRemovingLinks)
{
	const auto Created = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionTextureSampleParameter2D::StaticClass());
	const auto Scalar = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionScalarConstant::StaticClass());
	ASSERT_TRUE(Created && Scalar);
	const auto Id = Created->front();
	auto Node = [&] { return Graph->FindNode(Id); };
	Inspect(Id);
	Choose("Sampling", 1);
	ASSERT_EQ(*Node()->GetMaterialExpression()->GetTextureSampleReadMode(), EMaterialTextureReadMode::Level);
	ASSERT_TRUE(Node()->GetView().Inputs.at(1).bActive);
	ASSERT_TRUE(Graph->GetSchema().TryCreateConnection(Node()->GetInputPin(1), Graph->FindNode(Scalar->front())->GetOutputPin(0)));
	Inspect(Id);
	Choose("Sampling", 2);
	EXPECT_FALSE(Node()->GetView().Inputs.at(1).bActive);
	EXPECT_TRUE(Node()->GetView().Inputs.at(2).bActive);
	EXPECT_TRUE(Node()->GetView().Inputs.at(3).bActive);
	EXPECT_EQ(Node()->GetView().Inputs[1].Link.SourceNodeId, Scalar->front());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_TRUE(Node()->GetView().Inputs.at(1).bActive);
	EXPECT_EQ(Node()->GetView().Inputs[1].Link.SourceNodeId, Scalar->front());
}

TEST_F(FMonaNodeDetailsTests, SceneDepthForcesPointAndUndoRestoresFilter)
{
	const auto Created = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionSceneTexture::StaticClass());
	ASSERT_TRUE(Created);
	const auto Id = Created->front();
	auto Scene = [&] { return Cast<DMaterialExpressionSceneTexture>(Graph->FindNode(Id)->GetMaterialExpression()); };
	Inspect(Id);
	Choose("Scene input", 2);
	EXPECT_EQ(Scene()->SceneTextureId, EMaterialSceneTextureId::SceneDepth);
	EXPECT_FALSE(Scene()->bFiltered);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Scene()->SceneTextureId, EMaterialSceneTextureId::PostProcessInput0);
	EXPECT_TRUE(Scene()->bFiltered);
	Inspect(Id);
	Key(EKey::Tab);
	Key(EKey::Tab);
	ASSERT_TRUE(std::dynamic_pointer_cast<MCheckBox>(Root.GetFocus()));
	Key(EKey::Enter);
	EXPECT_FALSE(Scene()->bFiltered);
}

TEST_F(FMonaNodeDetailsTests, AttributeSelectorsConnectClearAndToggleOutputs)
{
	const auto Source = Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionScalarConstant::StaticClass());
	auto Set = Testing::MakeGraphExpression<DMaterialExpressionSetMaterialAttributes>();
	auto* Created = Graph->CreateExpression(*Set, 0, 0, false);
	ASSERT_TRUE(Source && Created);
	const auto Id = Created->GetView().Node.Id;
	auto Bindings = [&]() -> const auto& {
		return Cast<DMaterialExpressionSetMaterialAttributes>(Graph->FindNode(Id)->GetMaterialExpression())->Attributes;
	};
	Inspect(Id);
	Choose("Roughness", 1);
	ASSERT_EQ(Bindings().size(), 1u);
	EXPECT_EQ(Bindings()[0].GetProperty(), EMaterialProperty::MP_Roughness);
	EXPECT_EQ(Bindings()[0].Input.Expression->Id, Source->front());
	Inspect(Id);
	Choose("Roughness", -1);
	EXPECT_TRUE(Bindings().empty());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Bindings().size(), 1u);

	auto Get = Testing::MakeGraphExpression<DMaterialExpressionGetMaterialAttributes>();
	Get->Surface = {Graph->FindNode(Id)->GetMaterialExpression()};
	auto* Reader = Graph->CreateExpression(*Get, 0, 0, false);
	ASSERT_TRUE(Reader);
	const auto ReaderId = Reader->GetView().Node.Id;
	const auto First = FMaterialAttributeDefinitionMap::GetDefinitions().front().Property;
	auto Enabled = [&] { return Cast<DMaterialExpressionGetMaterialAttributes>(Graph->FindNode(ReaderId)->GetMaterialExpression())->IsSelected(First); };
	const bool Initial = Enabled();
	Inspect(ReaderId);
	Key(EKey::Tab);
	Key(EKey::Enter);
	EXPECT_NE(Enabled(), Initial);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Enabled(), Initial);
}

TEST_F(FMonaNodeDetailsTests, InlineThumbnailsFollowVisibleTilesAndShareOnePoolReference)
{
	Testing::FScopedMountRegistryFixture MountRegistry;
	Testing::RegisterMountPointForTests("/GraphTiles/", Testing::GetTestWorkDirectory().generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate(std::format("/GraphTiles/T_{}", FGuid::NewGuid().ToString()), Path));
	DTexture2D* Texture = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Texture));
	for (int I = 0; I < 2; ++I)
	{
		auto Sample = Testing::MakeGraphExpression<DMaterialExpressionTextureSampleParameter2D>();
		Sample->Metadata.Id = FGuid::NewGuid();
		Sample->Metadata.Name = FName(std::format("Sample{}", I));
		Sample->Metadata.DisplayName = Sample->Metadata.Name.ToString();
		Sample->DefaultValue.Texture = Texture;
		ASSERT_TRUE(Graph->CreateExpression(*Sample.Get(), I * 300, 0, false));
	}
	ASSERT_TRUE(Testing::CreateGraphCatalogNode(*Graph, DMaterialExpressionTextureSampleParameterCube::StaticClass(), {}, 600, 0));
	auto Color = Testing::MakeGraphExpression<DMaterialExpressionVector4Parameter>();
	Color->Metadata.Id = FGuid::NewGuid();
	Color->Metadata.Name = "Color";
	Color->Metadata.DisplayName = "Color";
	Color->DefaultValue = {2, .5, -1, .1};
	ASSERT_TRUE(Graph->CreateExpression(*Color.Get(), 0, 300, false));

	auto& Pool = GetDefaultThumbnailManager().GetSharedPool();
	const auto Before = Pool.GetStats().Referencers;
	auto Canvas = std::make_shared<FMaterialGraphCanvas>(*Graph, FMaterialGraphEditorServices{});
	auto Widget = std::make_shared<MMaterialGraph>(Canvas, false);
	const FMonaRect Bounds{{0, 0}, {1100, 700}};
	auto Paint = [&](float Zoom, FMonaRect Clip) {
		Canvas->SetViewport(Zoom, {40, 40});
		FMonaWindowElementList Elements;
		Widget->OnPaint(Elements, Bounds, Clip);
		Widget->Refresh();
		return Elements;
	};
	const auto Full = Paint(1, Bounds);
	EXPECT_EQ(std::ranges::count(Full, 0xff4c433eu, &FMonaDrawElement::Color), 3);
	EXPECT_EQ(std::ranges::count(Full, 0xff0080ffu, &FMonaDrawElement::Color), 1);
	EXPECT_EQ(Pool.GetStats().Referencers, Before + 1);
	const FMonaRect Clip{{80, 0}, {230, 260}};
	const auto Partial = Paint(1.5f, Clip);
	auto Tile = std::ranges::find(Partial, 0xff4c433eu, &FMonaDrawElement::Color);
	ASSERT_NE(Tile, Partial.end());
	EXPECT_EQ(Tile->Clip, Clip);
	EXPECT_FLOAT_EQ(Tile->Bounds.Max.x - Tile->Bounds.Min.x, GraphTexturePreviewSize * 1.5f);
	EXPECT_EQ(Pool.GetStats().Referencers, Before + 1);
	Paint(1, {{0, 0}, {1100, 60}});
	EXPECT_EQ(Pool.GetStats().Referencers, Before);
	Paint(1, Bounds);
	EXPECT_EQ(Pool.GetStats().Referencers, Before + 1);
	const auto Overview = Paint(.25f, Bounds);
	EXPECT_EQ(std::ranges::count(Overview, 0xff4c433eu, &FMonaDrawElement::Color), 0);
	EXPECT_EQ(std::ranges::count(Overview, 0xff0080ffu, &FMonaDrawElement::Color), 0);
	EXPECT_EQ(Pool.GetStats().Referencers, Before);
	Paint(1, Bounds);
	EXPECT_EQ(Pool.GetStats().Referencers, Before + 1);
	Widget->ReleasePreviews();
	Widget->Refresh();
	EXPECT_EQ(Pool.GetStats().Referencers, Before);
	MarkObjectHierarchyAsGarbage(Texture->GetPackage());
}

class FMonaMaterialGraphTests : public ::testing::TestWithParam<bool>
{
protected:
	TStrongObjectPtr<DMaterialGraph> Graph;
	std::shared_ptr<FMaterialGraphCanvas> Canvas;
	std::shared_ptr<MMaterialGraph> Widget;
	Durin::Tests::FTestEditorTransactorOwner Transactions;
	FMonaWidgetRoot Root;
	FGuid Id, Target;
	FVector2f Input, Output;

	void SetUp() override
	{
		DObject* Owner = GetParam() ? static_cast<DObject*>(NewObject<DMaterialFunction>())
			: static_cast<DObject*>(NewObject<DMaterial>());
		Graph = TStrongObjectPtr<DMaterialGraph>(DMaterialGraph::Create(*Owner));
		std::vector<FMaterialGraphNodePosition> Positions;
		for (auto& Node : Graph->GetNodes())
			Positions.push_back({Node->GetView().Node.bMaterialOutput ? FMaterialGraphNodeAddress(EMaterialGraphEndpoint::MaterialRoot)
				: FMaterialGraphNodeAddress(Node->GetView().Node.Id), 1500, 900});
		if (!Positions.empty()) ASSERT_TRUE(Graph->MoveSelection(Positions, false));
		auto Source = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>();
		auto Consumer = Testing::MakeGraphExpression<DMaterialExpressionSaturate>();
		auto* First = Graph->CreateExpression(*Source.Get(), 0, 0, false);
		auto* Second = Graph->CreateExpression(*Consumer.Get(), 350, 0, false);
		ASSERT_TRUE(First && Second);
		Id = First->GetView().Node.Id;
		Target = Second->GetView().Node.Id;
		Canvas = std::make_shared<FMaterialGraphCanvas>(*Graph, FMaterialGraphEditorServices{
			.ReportError = [](std::string Message) { ADD_FAILURE() << Message; }});
		Widget = std::make_shared<MMaterialGraph>(Canvas, false);
		ASSERT_TRUE(Root.SetSurface({1100, 700}, 1));
		ASSERT_TRUE(Root.SetContent(Widget->WithMenu()));
		Root.Update();
		Input = {390, 40 + GraphNodePinOffset(Second->GetView())};
		Output = {40 + GraphNodeWidth(First->GetView()), 40 + GraphNodePinOffset(First->GetView())};
	}

	void Pointer(EMonaInput Type, FVector2f Point, EKeyModFlags Mods = EKeyModFlags::None)
	{
		EXPECT_TRUE(Root.Dispatch({.Type = Type, .Position = Point, .Mods = Mods}));
		Widget->Refresh();
		Root.Update();
	}

	auto Linked() const -> FGuid { return Graph->FindNode(Target)->GetView().Inputs.front().Link.SourceNodeId; }
};

INSTANTIATE_TEST_SUITE_P(MaterialAndFunction, FMonaMaterialGraphTests, ::testing::Bool());

TEST_P(FMonaMaterialGraphTests, MonaContextMenusCreateAndWireInOneEdit)
{
	auto Key = [&](EKey Code) {
		EXPECT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = Code}));
		Widget->Refresh();
		Root.Update();
	};
	auto Search = [&](std::string_view Query) {
		ASSERT_TRUE(Root.GetFocus());
		EXPECT_NE(Root.GetFocus(), Widget);
		EXPECT_FALSE(Root.GetCapture());
		for (char Letter : Query)
			EXPECT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(Letter)}));
		Root.Update();
	};
	const auto Count = Graph->GetNodes().size();
	const FVector2f Drop{820, 520};
	Pointer(EMonaInput::ContextMenu, Drop);
	Search("sat");
	Key(EKey::Down);
	Key(EKey::Up);
	Key(EKey::Escape);
	EXPECT_EQ(Root.GetFocus(), Widget);
	EXPECT_EQ(Graph->GetNodes().size(), Count);
	Pointer(EMonaInput::ContextMenu, Drop);
	Search("saturate");
	ASSERT_TRUE(Root.GetFocus());
	const auto Field = Root.GetFocus()->GetArrangedGeometry().Bounds;
	const FVector2f FirstResult{Field.Min.x + 30, Field.Max.y + 10};
	Pointer(EMonaInput::Down, FirstResult);
	Pointer(EMonaInput::Up, FirstResult);
	ASSERT_EQ(Graph->GetNodes().size(), Count + 1);
	auto Created = [&]() -> DMaterialGraphNode* {
		for (auto& Node : Graph->GetNodes())
			if (Canvas->IsNodeSelected(Node->GetView().Node.Id)) return Node.Get();
		return nullptr;
	};
	ASSERT_TRUE(Created());
	EXPECT_EQ(Created()->GetView().Presentation.X, 780);
	EXPECT_EQ(Created()->GetView().Presentation.Y, 480);
	ASSERT_TRUE(Transactions->Undo());
	Widget->Refresh();
	Root.Update();
	auto Drag = [&](FVector2f Pin) {
		Pointer(EMonaInput::Down, Pin);
		Pointer(EMonaInput::Move, Drop);
		Pointer(EMonaInput::Up, Drop);
	};
	Drag(Output);
	Search("constant");
	Key(EKey::Enter);
	EXPECT_EQ(Graph->GetNodes().size(), Count);
	Key(EKey::Escape);
	Drag(Output);
	Search("saturate");
	Key(EKey::Enter);
	ASSERT_TRUE(Created());
	ASSERT_FALSE(Created()->GetView().Inputs.empty());
	EXPECT_EQ(Created()->GetView().Inputs.front().Link.SourceNodeId, Id);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Graph->GetNodes().size(), Count);
	Widget->Refresh();
	Root.Update();
	Pointer(EMonaInput::Down, Output);
	Pointer(EMonaInput::Up, Input);
	ASSERT_EQ(Linked(), Id);
	Drag(Input);
	Search("constant");
	Key(EKey::Escape);
	EXPECT_EQ(Linked(), Id);
	Drag(Input);
	Search("constant");
	Key(EKey::Enter);
	ASSERT_EQ(Graph->GetNodes().size(), Count + 1);
	ASSERT_TRUE(Created());
	EXPECT_EQ(Linked(), Created()->GetView().Node.Id);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Linked(), Id);
	EXPECT_EQ(Graph->GetNodes().size(), Count);
	Widget->Refresh();
	Root.Update();
	Pointer(EMonaInput::ContextMenu, Output);
	Key(EKey::Enter);
	EXPECT_FALSE(Linked().IsValid());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Linked(), Id);
	Widget->Refresh();
	Root.Update();
	Drag(Output);
	ASSERT_TRUE(Transactions->Undo());
	Widget->Refresh();
	Root.Update();
	EXPECT_EQ(Root.GetFocus(), Widget);
	EXPECT_FALSE(Linked().IsValid());
	Pointer(EMonaInput::ContextMenu, {65, 52});
	EXPECT_TRUE(Canvas->IsNodeSelected(Id));
	Key(EKey::Escape);
	Drag(Output);
	Pointer(EMonaInput::Down, {10, 10});
	EXPECT_EQ(Root.GetFocus(), Widget);
	EXPECT_EQ(Graph->GetNodes().size(), Count);
	Transactions->Reset();
}

TEST_P(FMonaMaterialGraphTests, MarqueeClipboardAndCaptureLossPreserveGraphHistory)
{
	FScopedGraphClipboard Clipboard;
	auto Key = [&](EKey Code) {
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = Code, .Mods = EKeyModFlags::Control}));
		Widget->Refresh();
		Root.Update();
	};
	Pointer(EMonaInput::Down, Output);
	Pointer(EMonaInput::Up, Input);
	Pointer(EMonaInput::Down, {20, 20});
	Pointer(EMonaInput::Up, {590, 200});
	EXPECT_TRUE(Canvas->IsNodeSelected(Id));
	EXPECT_TRUE(Canvas->IsNodeSelected(Target));
	Pointer(EMonaInput::Down, {65, 52});
	Pointer(EMonaInput::Move, {110, 95});
	Root.LoseCapture();
	EXPECT_EQ(Graph->FindNode(Id)->GetView().Presentation.X, 0);
	EXPECT_EQ(Graph->FindNode(Target)->GetView().Presentation.X, 350);
	const auto Count = Graph->GetNodes().size();
	Key(EKey::C);
	Key(EKey::X);
	EXPECT_EQ(Graph->GetNodes().size(), Count - 2);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Linked(), Id);
	Widget->Refresh();
	Root.Update();
	Key(EKey::V);
	ASSERT_EQ(Graph->GetNodes().size(), Count + 2);
	for (const auto& Node : Graph->GetNodes())
	{
		const auto& View = Node->GetView();
		if (!Canvas->IsNodeSelected(View.Node.Id) || View.Inputs.empty()) continue;
		const auto Link = View.Inputs.front().Link.SourceNodeId;
		EXPECT_NE(Link, Id);
		EXPECT_TRUE(Canvas->IsNodeSelected(Link));
	}
	Key(EKey::V);
	EXPECT_EQ(Graph->GetNodes().size(), Count + 4);
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Graph->GetNodes().size(), Count);
	EXPECT_EQ(Linked(), Id);
}

TEST_P(FMonaMaterialGraphTests, CreationShortcutsRequireIdleCanvasAndRespectUndo)
{
	Pointer(EMonaInput::Down, {700, 330});
	const auto Count = Graph->GetNodes().size();
	Root.Dispatch({EMonaInput::KeyDown, {}, EKey::M});
	EXPECT_EQ(Graph->GetNodes().size(), Count);
	Pointer(EMonaInput::Up, {700, 330});
	for (const auto& Shortcut : MaterialGraphCreationShortcuts)
	{
		if (GetParam() && (Shortcut.Key == EKey::T || Shortcut.Key == EKey::S || Shortcut.Key == EKey::V)) continue;
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, Shortcut.Key}));
		Widget->Refresh();
		Root.Update();
		ASSERT_EQ(Graph->GetNodes().size(), Count + 1);
		ASSERT_TRUE(Canvas->GetSingleSelectedNode());
		const auto& Created = Canvas->GetSingleSelectedNode()->GetView();
		EXPECT_EQ(Created.Node.ExpressionClass, Shortcut.GetExpressionClass());
		EXPECT_EQ(Created.Presentation.X, 660);
		EXPECT_EQ(Created.Presentation.Y, 290);
		ASSERT_TRUE(Transactions->Undo());
		Widget->Refresh();
		Root.Update();
		EXPECT_EQ(Graph->GetNodes().size(), Count);
	}
}

TEST_P(FMonaMaterialGraphTests, ActiveCanvasRepaintsDuringGesturesAndReusesIdlePaint)
{
	using Clock = std::chrono::steady_clock;
	using Microseconds = std::chrono::duration<double, std::micro>;
	const char* Timing = std::getenv("DURIN_MATERIAL_GRAPH_TIMINGS");
	const bool Measure = Timing && std::string_view(Timing) == "1";
	std::string Csv = "expressions,gesture,sample,dispatch_us,refresh_us,update_us,total_us,elements,painted\n";
	Pointer(EMonaInput::Down, Output);
	Pointer(EMonaInput::Up, Input);
	ASSERT_EQ(Linked(), Id);
	Transactions->Reset();

	std::vector<FGuid> Expressions{Id, Target};
	auto Replay = [&](std::string_view Gesture, auto EventAt) {
		for (int Index = Measure ? -16 : 0; Index < (Measure ? 128 : 2); ++Index)
		{
			const auto Event = EventAt(Index + 16);
			const auto Begin = Clock::now();
			const bool Handled = !Event || Root.Dispatch(*Event);
			const auto Dispatched = Clock::now();
			Widget->Refresh();
			const auto Refreshed = Clock::now();
			const auto Paint = Root.Update();
			const auto End = Clock::now();
			ASSERT_TRUE(Handled) << Gesture;
			ASSERT_TRUE(Paint && !Paint->empty());
			const auto Painted = Root.GetLastPaintStats().Painted;
			ASSERT_EQ(Painted > 0, Event.has_value()) << Gesture;
			if (Measure && Index >= 0)
				Csv += std::format("{},{},{},{:.3f},{:.3f},{:.3f},{:.3f},{},{}\n", Expressions.size(), Gesture, Index,
					Microseconds(Dispatched - Begin).count(), Microseconds(Refreshed - Dispatched).count(),
					Microseconds(End - Refreshed).count(), Microseconds(End - Begin).count(), Paint->size(), Painted);
		}
	};
	auto Drag = [&](std::string_view Gesture, EMonaInput Down, FVector2f Start) {
		Pointer(Down, Start);
		Replay(Gesture, [Start](int Step) {
			const float Offset = float(32 - std::abs(Step % 64 - 32));
			return std::optional{FMonaInput{EMonaInput::Move, Start + FVector2f{Offset * 2, Offset}}};
		});
		if (Down == EMonaInput::MiddleDown) Pointer(EMonaInput::MiddleUp, Start);
		else Root.LoseCapture();
	};
	for (int Count : {2, 128})
	{
		if (!Measure && Count > 2) break;
		// Double the connected pairs in alternating axes to form an 8 by 8 grid.
		for (int Step = 1; Expressions.size() < size_t(Count); Step *= 2)
		{
			for (auto [X, Y] : {std::pair{700 * Step, 0}, std::pair{0, 180 * Step}})
			{
				auto Copies = Graph->DuplicateNodes(Expressions, X, Y, false);
				ASSERT_EQ(Copies.size(), Expressions.size());
				Expressions.insert(Expressions.end(), Copies.begin(), Copies.end());
			}
		}
		ASSERT_EQ(Expressions.size(), size_t(Count));
		Widget->Refresh();
		Root.Update();
		const auto Before = Canvas->GetViewport();
		Replay("idle", [](int) { return std::optional<FMonaInput>{}; });
		Drag("pan", EMonaInput::MiddleDown, {500, 300});
		EXPECT_EQ(Canvas->GetViewport(), Before);
		Drag("node", EMonaInput::Down, {65, 52});
		EXPECT_TRUE(Canvas->IsNodeSelected(Id));
		Drag("wire", EMonaInput::Down, Output);
		Drag("marquee", EMonaInput::Down, {20, 20});
		Replay("zoom", [](int Step) {
			return std::optional{FMonaInput{.Type = EMonaInput::Wheel, .Position = {550, 350}, .WheelDelta = Step % 2 ? -1.f : 1.f}};
		});
		EXPECT_NEAR(Canvas->GetViewport().first, Before.first, .0001f);
		EXPECT_EQ(Graph->FindNode(Id)->GetView().Presentation.X, 0);
		EXPECT_EQ(Linked(), Id);
		EXPECT_FALSE(Transactions->CanUndo());
		if (Count == 128)
		{
			Widget->Frame(false);
			Root.Update();
			ASSERT_LT(Canvas->GetViewport().first, Before.first);
			Drag("overview_pan", EMonaInput::MiddleDown, {500, 300});
		}
	}
	if (Measure)
	{
		const auto Directory = Testing::CreateTestWorkSubdirectory("ActiveMaterialGraph");
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Csv)), Directory / (GetParam() ? "function.csv" : "material.csv")));
	}
}

TEST_P(FMonaMaterialGraphTests, MonaRoutesSelectionLinksMovementHistoryAndZoom)
{
	Pointer(EMonaInput::Down, Output);
	Pointer(EMonaInput::Move, Input);
	EXPECT_FALSE(Linked().IsValid());
	Pointer(EMonaInput::Up, Input);
	EXPECT_EQ(Linked(), Id);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_FALSE(Linked().IsValid());
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Linked(), Id);
	Pointer(EMonaInput::Down, Input, EKeyModFlags::Alt);
	EXPECT_FALSE(Linked().IsValid());
	Pointer(EMonaInput::Down, Input);
	Pointer(EMonaInput::Up, Output);
	EXPECT_EQ(Linked(), Id);
	Pointer(EMonaInput::Down, {65, 52});
	Pointer(EMonaInput::Move, {95, 72});
	EXPECT_TRUE(Canvas->IsNodeSelected(Id));
	EXPECT_EQ(Graph->FindNode(Id)->GetView().Presentation.X, 0);
	Pointer(EMonaInput::Up, {95, 72});
	EXPECT_EQ(Graph->FindNode(Id)->GetView().Presentation.X, 30);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Graph->FindNode(Id)->GetView().Presentation.X, 0);
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Wheel, .Position = {100, 100}, .WheelDelta = 1}));
	EXPECT_GT(Canvas->GetViewport().first, 1.f);
	const auto Count = Graph->GetNodes().size();
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::D, .Mods = EKeyModFlags::Control}));
	EXPECT_EQ(Graph->GetNodes().size(), Count + 1);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Graph->GetNodes().size(), Count);
	Transactions->Reset();
}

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
	Port.Id = FGuid::NewGuid(); Port.Type = EMaterialProgramValueType::Float3; Port.Name = "Vector"; Port.DisplayOrder = 1;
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
	const auto Created = Testing::CreatedNodeId(Action.PerformAction(*AuthoringGraph, 32, 64, Testing::ResolvePin(*AuthoringGraph, FMaterialProgramLink{Scalar.value()}), true));
	ASSERT_TRUE(Created);
	const auto Id = Created.value();
	const auto* Pin = Testing::InputView(*AuthoringGraph, Testing::ExpressionInput(Id, 0, Port.Id));
	ASSERT_NE(Pin, nullptr);
	EXPECT_TRUE(FMaterialGraphSchema::Accepts(Pin->AcceptedTypes, EMaterialProgramValueType::Float));
	EXPECT_EQ(Pin->Link.SourceNodeId, Scalar.value());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(AuthoringGraph->FindNode(Id), nullptr);
	EXPECT_NE(AuthoringGraph->FindNode(Scalar.value()), nullptr);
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
	ASSERT_TRUE(Testing::WriteConnection(Material.Get(), Address, FMaterialProgramLink{}, true, true).DidChange());
	const auto* Retained = Testing::InputView(*AuthoringGraph, Address);
	ASSERT_NE(Retained, nullptr);
	EXPECT_FALSE(Retained->Link.SourceNodeId.IsValid());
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
