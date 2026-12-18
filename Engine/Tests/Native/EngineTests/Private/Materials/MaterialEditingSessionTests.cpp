#include "DObject/Class.h"
#include "MaterialGraphPinTestSupport.h"
#include "Graph/MaterialGraphCatalog.h"
#include "Graph/MaterialGraphCommands.h"
#include "Graph/MaterialEditingOperations.h"
#include "MaterialGraph.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionEditing.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "FunctionPortTestFixture.h"
#include "TypedMaterialGraphTestFixture.h"
#include "Widgets/MaterialEditingSession.h"
#include "MaterialGraphOperations.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Editor/AssetEditorTestHost.h"
#include "FMaterialEditor.h"
#include "MaterialEditorModule.h"
#include "Asset/AssetCompilingManager.h"
#include "Asset/OfflinePreparation.h"
#include "Asset/PackageReload.h"
#include "AssetRegistry/Catalog.h"
#include "DObject/Package.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/ObjectGraphReplacement.h"
#include "DObject/ObjectLifecycle.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialFunction.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "Misc/FileHelper.h"
#include "NativeDObjectTestSupport.h"
#include "Asset/PackageSerialization.h"
#include "NativeTestSupport.h"
#include "DObject/DObjectGlobals.h"
#include "Misc/MountPathTestSupport.h"

#include <gtest/gtest.h>

namespace Durin::MaterialEditor
{
	struct FMaterialEditingSessionTestAccess
	{
		static auto Session(FAssetEditorToolkit& Toolkit) -> FMaterialEditingSession&
		{ return *static_cast<FMaterialEditor&>(Toolkit).GetMaterialSession(); }
		static auto Graph(FAssetEditorToolkit& Toolkit) -> DMaterialGraph&
		{ return *Session(Toolkit).Graph; }
	};
}

namespace
{
	using namespace Durin;
	using namespace Durin::MaterialEditor;

	class FMaterialEditingSessionTests : public testing::Test
	{
	protected:
		auto SetUp() -> void override
		{
			FModuleManager::Get().LoadModule("RenderCore");
			Testing::RegisterMountPointForTests("/SessionTests/",
				Testing::GetTestWorkDirectory().generic_string() + "/");
			FPackagePath Path;
			ASSERT_TRUE(FPackagePath::TryCreate(std::format("/SessionTests/{}",
				FGuid::NewGuid().ToString()), Path));
			Package = CreatePackage(Path);
			ASSERT_TRUE(Package);
			Source = NewObject<DMaterial>(Package, "Material");
			ASSERT_TRUE(Source);
			Package->ClearDirty();
		}
		auto TearDown() -> void override
		{
			MarkAsGarbage(Source);
			MarkAsGarbage(Package);
			CollectGarbage(Durin::EObjectFlags::Standalone);
		}
		auto Edit(DMaterial& Material, float Roughness) -> void
		{
			auto Outputs = Material.CaptureRootInputs();
			Outputs.Get(EMaterialProperty::MP_Roughness).SetConstant({Roughness});
			std::vector<DMaterialExpression*> Expressions;
			for (const auto& Expression : Material.GetExpressionCollection().Expressions) Expressions.push_back(Expression.Get());
			ASSERT_TRUE(Material.SetMaterialExpressions(Expressions, Outputs));
		}
		DPackage* Package = nullptr;
		DMaterial* Source = nullptr;
		Testing::FScopedMountRegistryFixture MountRegistry;
	};

	class FMaterialDocumentApplyTests : public testing::Test
	{
	protected:
		auto SetUp() -> void override
		{
			Testing::RegisterMountPointForTests("/MaterialApply/", Testing::GetTestWorkDirectory().generic_string() + "/");
			ASSERT_TRUE(FPackagePath::TryCreate("/MaterialApply/" + FGuid::NewGuid().ToString(), Path));
			ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Source));
			ASSERT_TRUE(SavePackage(Source->GetPackage()));
			Harness.Start(Module);
			Host = std::make_unique<Testing::FScopedAssetEditorTestHost>();
			ASSERT_TRUE(Host->Open(Source->GetObjectPath(), Source->GetClass()->GetQualifiedName().ToString()));
			Toolkit = Host->GetAssetEditorSubsystem()->GetActiveAssetToolkit();
			ASSERT_TRUE(Toolkit);
		}

		auto TearDown() -> void override
		{
			if (Host) Host->Shutdown();
			Toolkit.reset();
			Host.reset();
			Harness.Shutdown();
			if (Source) MarkObjectHierarchyAsGarbage(Source->GetPackage());
			CollectGarbage(EObjectFlags::Standalone);
		}

		auto EditDraft(float Roughness) -> void
		{
			auto& Graph = FMaterialEditingSessionTestAccess::Graph(*Toolkit);
			FScopedEditorTransactionContext Context(Host->GetAssetEditorSubsystem()->GetEditor());
			ASSERT_TRUE(Graph.GetRootNode()->PinDefaultValueChanged(Testing::ResolvePin(Graph, EMaterialProperty::MP_Roughness),
				{.Kind = EMaterialInputDefaultKind::Literal, .Literal = {.X = Roughness}}));
		}

		FScopedOfflinePreparation Offline;
		Testing::FScopedMountRegistryFixture MountRegistry;
		FPackagePath Path;
		DMaterial* Source = nullptr;
		FMaterialEditorModule Module;
		FModuleTestHarness Harness{"MaterialEditor"};
		std::unique_ptr<Testing::FScopedAssetEditorTestHost> Host;
		std::shared_ptr<FAssetEditorToolkit> Toolkit;
	};
}

TEST_F(FMaterialDocumentApplyTests, UndoRedoRestoreOnlyDraftAndApplyAndCloseDoesNotSave)
{
	const auto& Session = FMaterialEditingSessionTestAccess::Session(*Toolkit);
	const auto GetRoughness = [&] { return Source->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Capture(); };
	const auto GetDraftRoughness = [&] {
		return Session.GetWorkingMaterial()->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Capture();
	};
	const auto Original = GetRoughness();
	ASSERT_NO_FATAL_FAILURE(EditDraft(.32f));
	EXPECT_EQ(GetRoughness(), Original);
	ASSERT_TRUE(Toolkit->SaveAsset(*Source)) << Toolkit->GetLastOperationError();
	const auto Applied = GetRoughness();
	ASSERT_NE(Applied, Original);
	const auto Data = FindPackageExact(Path);
	ASSERT_TRUE(Data);
	const auto SavedBytes = FFileHelper::LoadFileToArray(Data->PhysicalPath);
	ASSERT_TRUE(SavedBytes);

	ASSERT_TRUE(Toolkit->Undo());
	EXPECT_EQ(GetDraftRoughness(), Original);
	EXPECT_EQ(GetRoughness(), Applied);
	EXPECT_FALSE(Session.GetWorkingMaterial()->GetPackage()->IsDirty());
	EXPECT_EQ(Session.GetDraftChange(), EMaterialDraftChange::Semantic);
	EXPECT_FALSE(Source->GetPackage()->IsDirty());
	EXPECT_TRUE(Toolkit->IsAssetDirty(*Source));
	ASSERT_TRUE(Toolkit->Redo());
	EXPECT_EQ(GetDraftRoughness(), Applied);
	EXPECT_EQ(Session.GetDraftChange(), EMaterialDraftChange::None);
	EXPECT_EQ(GetRoughness(), Applied);
	EXPECT_FALSE(Source->GetPackage()->IsDirty());
	EXPECT_FALSE(Toolkit->IsAssetDirty(*Source));
	EXPECT_FALSE(Toolkit->CanRedo());

	ASSERT_NO_FATAL_FAILURE(EditDraft(.67f));
	EXPECT_EQ(GetRoughness(), Applied);
	ASSERT_FALSE(Toolkit->RequestCloseAsset(*Source));
	const auto Prompt = Toolkit->GetPendingClosePrompt();
	ASSERT_TRUE(Prompt);
	ASSERT_TRUE(Toolkit->ResolvePendingClose(Prompt->RequestId, EAssetEditorCloseResponse::Apply));
	EXPECT_FALSE(Toolkit->GetPendingClosePrompt());
	EXPECT_TRUE(Toolkit->GetEditingObjects().empty());
	EXPECT_NE(GetRoughness(), Applied);
	EXPECT_TRUE(Source->GetPackage()->IsDirty());
	const auto ClosedBytes = FFileHelper::LoadFileToArray(Data->PhysicalPath);
	ASSERT_TRUE(ClosedBytes);
	EXPECT_EQ(*ClosedBytes, *SavedBytes);
}

TEST_F(FMaterialDocumentApplyTests, ApplyAndCloseRetainsPromptOnSourceConflict)
{
	ASSERT_NO_FATAL_FAILURE(EditDraft(.32f));
	const auto Property = EMaterialProperty::MP_Roughness;
	TStrongObjectPtr<DMaterialGraph> SourceGraph(DMaterialGraph::Create(*Source));
	ASSERT_TRUE(SourceGraph->GetRootNode()->PinDefaultValueChanged(Testing::ResolvePin(*SourceGraph, Property),
		{.Kind = EMaterialInputDefaultKind::Literal, .Literal = {.X = .73f}}, false));
	const auto External = Source->GetNumericInputForProperty(Property)->Capture();

	ASSERT_FALSE(Toolkit->RequestCloseAsset(*Source));
	const auto Prompt = Toolkit->GetPendingClosePrompt();
	ASSERT_TRUE(Prompt);
	EXPECT_FALSE(Toolkit->ResolvePendingClose(Prompt->RequestId, EAssetEditorCloseResponse::Apply));
	const auto Failed = Toolkit->GetPendingClosePrompt();
	ASSERT_TRUE(Failed);
	EXPECT_EQ(Failed->RequestId, Prompt->RequestId);
	EXPECT_NE(Failed->Error.find("source material changed"), std::string::npos);
	EXPECT_EQ(Source->GetNumericInputForProperty(Property)->Capture(), External);
	EXPECT_TRUE(Toolkit->IsAssetDirty(*Source));
	EXPECT_TRUE(Toolkit->ResolvePendingClose(Prompt->RequestId, EAssetEditorCloseResponse::Cancel));
}

TEST_F(FMaterialDocumentApplyTests, DiscardDraftPreservesAppliedMaterialUntilExplicitReload)
{
	const auto Property = EMaterialProperty::MP_Roughness;
	const auto Read = [Property](DMaterial& Material) { return Material.GetNumericInputForProperty(Property)->Capture(); };
	const auto Saved = Read(*Source);
	ASSERT_NO_FATAL_FAILURE(EditDraft(.32f));
	std::string Error;
	ASSERT_TRUE(FMaterialEditingSessionTestAccess::Session(*Toolkit).FinishAndApply(Error)) << Error;
	const auto Applied = Read(*Source);
	ASSERT_NE(Applied, Saved);
	ASSERT_TRUE(Source->GetPackage()->IsDirty());
	ASSERT_NO_FATAL_FAILURE(EditDraft(.67f));
	const auto Draft = [&] { return FMaterialEditingSessionTestAccess::Session(*Toolkit).GetWorkingMaterial(); };
	ASSERT_NE(Read(*Draft()), Applied);
	const TWeakObjectPtr<DMaterial> Original(Source);
	const auto Reload = [&] {
		FPackageReloadRequest Request{.Packages = {Source->GetPackage()}};
		EXPECT_TRUE(Host->GetAssetEditorSubsystem()->GetEditor()->PreparePackageReload(Request));
		const auto Result = ReloadPackages(Request).Wait();
		Source = Cast<DMaterial>(Toolkit->GetActiveAsset());
		return Result.Succeeded();
	};
	EXPECT_FALSE(Reload());
	ASSERT_EQ(Original.Get(), Source);
	ASSERT_NE(Read(*Draft()), Applied);

	ASSERT_TRUE(Toolkit->DiscardAsset(*Source)) << Toolkit->GetLastOperationError();
	ASSERT_EQ(Original.Get(), Toolkit->GetActiveAsset());
	EXPECT_EQ(Read(*Source), Applied);
	EXPECT_EQ(Read(*Draft()), Applied);
	EXPECT_FALSE(FMaterialEditingSessionTestAccess::Session(*Toolkit).HasUnappliedChanges());
	EXPECT_TRUE(Source->GetPackage()->IsDirty());
	EXPECT_TRUE(Toolkit->IsAssetDirty(*Source));
	EXPECT_EQ(Toolkit->GetUnsavedChanges().size(), 1u);

	ASSERT_TRUE(Reload());
	ASSERT_NE(nullptr, Source);
	EXPECT_EQ(Read(*Source), Saved);
	EXPECT_EQ(Read(*Draft()), Saved);
	EXPECT_FALSE(Toolkit->IsAssetDirty(*Source));
}

TEST_F(FMaterialDocumentApplyTests, ReloadRejectsARevisionChangedAfterPreparation)
{
	TStrongObjectPtr<DMaterial> Replacement(NewObject<DMaterial>(Source->GetPackage(), "ReloadReplacement", EObjectFlags::Transient));
	const std::array Entries{
		FObjectReplacementMap::FEntry{.Previous = Source, .Replacement = Replacement.Get()}};
	FObjectReplacementMap Map;
	ASSERT_TRUE(Map.BuildFromObjects(Entries));
	auto Participant = Toolkit->CreateReloadParticipant();
	ASSERT_TRUE(Participant->Prepare(Map));
	ASSERT_TRUE(Participant->Validate());

	ASSERT_NO_FATAL_FAILURE(EditDraft(.32f));
	ASSERT_TRUE(Toolkit->Undo());
	ASSERT_FALSE(FMaterialEditingSessionTestAccess::Session(*Toolkit).HasUnappliedChanges());
	EXPECT_FALSE(Participant->Validate());

	ASSERT_TRUE(Participant->Prepare(Map));
	ASSERT_TRUE(Participant->Validate());
	Replacement->SetRootPosition(120, -70);
	EXPECT_FALSE(Participant->Validate());

	ASSERT_TRUE(Participant->Prepare(Map));
	ASSERT_TRUE(Participant->Validate());
	ASSERT_TRUE(Toolkit->DiscardAsset(*Source));
	EXPECT_FALSE(Participant->Validate());
	ASSERT_TRUE(Participant->Prepare(Map));
	EXPECT_TRUE(Participant->Validate());
}

TEST_F(FMaterialDocumentApplyTests, DiscardDraftAndClosePreservesAppliedMaterialWithoutSaving)
{
	const auto Data = FindPackageExact(Path);
	ASSERT_TRUE(Data);
	const auto SavedBytes = FFileHelper::LoadFileToArray(Data->PhysicalPath);
	ASSERT_TRUE(SavedBytes);
	const auto Property = EMaterialProperty::MP_Roughness;
	const auto ReadSource = [&] { return Source->GetNumericInputForProperty(Property)->Capture(); };
	const auto Saved = ReadSource();
	ASSERT_NO_FATAL_FAILURE(EditDraft(.32f));
	std::string Error;
	ASSERT_TRUE(FMaterialEditingSessionTestAccess::Session(*Toolkit).FinishAndApply(Error)) << Error;
	const auto Applied = ReadSource();
	ASSERT_NE(Applied, Saved);
	ASSERT_TRUE(Source->GetPackage()->IsDirty());
	ASSERT_NO_FATAL_FAILURE(EditDraft(.67f));
	const TWeakObjectPtr<DMaterial> Original(Source);

	ASSERT_FALSE(Toolkit->RequestCloseAsset(*Source));
	const auto Prompt = Toolkit->GetPendingClosePrompt();
	ASSERT_TRUE(Prompt);
	EXPECT_FALSE(Toolkit->ResolvePendingClose(Prompt->RequestId, EAssetEditorCloseResponse::Save));
	ASSERT_TRUE(Toolkit->ResolvePendingClose(Prompt->RequestId, EAssetEditorCloseResponse::Discard));
	EXPECT_FALSE(Toolkit->GetPendingClosePrompt());
	EXPECT_TRUE(Toolkit->GetEditingObjects().empty());
	ASSERT_EQ(Original.Get(), Source);
	EXPECT_EQ(ReadSource(), Applied);
	EXPECT_TRUE(Source->GetPackage()->IsDirty());
	const auto ClosedBytes = FFileHelper::LoadFileToArray(Data->PhysicalPath);
	ASSERT_TRUE(ClosedBytes);
	EXPECT_EQ(*ClosedBytes, *SavedBytes);
}

TEST_F(FMaterialEditingSessionTests, EditorGraphsRebuildFromWorkingAssetsWithoutEditingThem)
{
	Tests::FTestEditorTransactorOwner Transactions;
	TStrongObjectPtr<DMaterialFunction> Callee(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialGraph> FunctionAuthoringGraph(DMaterialGraph::Create(*Callee));
	const FMaterialFunctionPort Port{.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::Float, .Name = "Result"};
	ASSERT_TRUE(FunctionAuthoringGraph->AddPort(true, Port, {}, 10, 20, false));

	TStrongObjectPtr<DMaterialGraph> MaterialAuthoringGraph(DMaterialGraph::Create(*Source));
	const auto Call = Testing::CreatedNodeId(MaterialAuthoringGraph->InsertFunctionCall(*Callee, 100, 200, false));
	ASSERT_TRUE(Call);
	const auto ResultLink = FMaterialProgramLink{Call.value(), 0, Port.Id};
	ASSERT_TRUE(Testing::WriteConnection(Source, EMaterialProperty::MP_Roughness, ResultLink, true, false).DidChange());
	DMaterialExpressionFunctionCall* Expression = nullptr;
	for (const auto& Entry : Source->GetExpressionCollection().Expressions)
		if (Entry->Id == Call.value()) Expression = Cast<DMaterialExpressionFunctionCall>(Entry.Get());
	ASSERT_TRUE(Expression);
	const auto Missing = FGuid::NewGuid();
	Expression->FunctionOutputs.push_back({Missing, EMaterialProgramValueType::Float});
	Package->ClearDirty();
	TWeakObjectPtr<DMaterialGraph> RetiredGraph;
	TWeakObjectPtr<DMaterialGraphNode> RetiredNode;
	{
		FMaterialEditingSession Session;
		std::string Error;
		ASSERT_TRUE(Session.Initialize(*Source, EMaterialEditCompileMode::Manual, Error)) << Error;
		TStrongObjectPtr<DMaterialGraph> FunctionGraph(DMaterialGraph::Create(*Callee));
		for (auto* Graph : {Session.Graph.Get(), FunctionGraph.Get()})
		{
			ASSERT_TRUE(Graph);
			const auto Expected = Testing::CaptureGraphView(*Graph);
			const auto History = Transactions.Get()->GetUndoCount();
			for (int Pass = 0; Pass < 2; ++Pass)
			{
				Graph->RebuildGraph();
				Graph->LinkGraphNodesFromMaterial();
				ASSERT_EQ(Graph->GetNodes().size(), Expected.Nodes.size());
				for (const auto& View : Expected.Nodes)
				{
					auto* Node = Graph->FindNode(View.Node.Id);
					ASSERT_TRUE(Node);
					if (View.Node.bMaterialOutput) EXPECT_EQ(Graph->GetRootNode(), Node);
					else { ASSERT_TRUE(Node->GetMaterialExpression()); EXPECT_EQ(Graph->AddExpression(*Node->GetMaterialExpression()), Node); }
					Node->ReconstructNode();
					EXPECT_EQ(Node->GetView().Presentation, View.Presentation);
					EXPECT_EQ(Cast<DMaterialGraphNode_Root>(Node) != nullptr, View.Node.bMaterialOutput);
					ASSERT_EQ(Node->GetView().Inputs.size(), View.Inputs.size());
					for (size_t I = 0; I < View.Inputs.size(); ++I)
					{
						const auto& Pin = Node->GetView().Inputs[I];
						EXPECT_EQ(Node->FindInputPin(Pin), Node->FindInputPin(View.Inputs[I]));
						EXPECT_EQ(Pin.Link, View.Inputs[I].Link);
						EXPECT_EQ(Pin.AcceptedTypes, View.Inputs[I].AcceptedTypes);
					}
					ASSERT_EQ(Node->GetView().Outputs.size(), View.Outputs.size());
					for (size_t I = 0; I < View.Outputs.size(); ++I)
					{
						const auto& Pin = Node->GetView().Outputs[I];
						EXPECT_EQ(Pin.PortId, View.Outputs[I].PortId);
						EXPECT_EQ(Pin.Type, View.Outputs[I].Type);
					}
				}
			}
			EXPECT_EQ(Transactions.Get()->GetUndoCount(), History);
		}
		auto* Node = Session.Graph->FindNode(Expression->Id);
		ASSERT_TRUE(Node);
		ASSERT_TRUE(Session.Graph->FindOutputPin(ResultLink));
		EXPECT_EQ(Session.Graph->FindOutputPin(ResultLink)->PortId, Port.Id);
		EXPECT_FALSE(std::ranges::contains(Node->GetView().Outputs, Missing, &FMaterialGraphOutputPinView::PortId));
		EXPECT_FALSE(Session.GetWorkingMaterial()->GetPackage()->IsDirty());
		RetiredGraph = Session.Graph.Get();
		RetiredNode = Node;
	}
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(RetiredGraph.IsValid());
	EXPECT_FALSE(RetiredNode.IsValid());
}

TEST_F(FMaterialEditingSessionTests, RebuildRestoresTextureChannelsAndSparseMaterialAttributeSlots)
{
	auto& Expressions = FMaterialExpressionEditing::GetExpressions(*Source);
	auto Root = Source->CaptureRootInputs();
	auto* Sample = NewObject<DMaterialExpressionTextureSample2D>(Source, NAME_None);
	auto* Make = NewObject<DMaterialExpressionMakeMaterialAttributes>(Source, NAME_None);
	auto* Get = NewObject<DMaterialExpressionGetMaterialAttributes>(Source, NAME_None);
	for (DMaterialExpression* Expression : std::array<DMaterialExpression*, 3>{Sample, Make, Get})
	{
		Expression->Id = FGuid::NewGuid();
		Expressions.emplace_back(Expression);
	}
	const auto Roughness = EMaterialProperty::MP_Roughness;
	const auto Metallic = EMaterialProperty::MP_Metallic;
	Get->AttributeIDs = {FMaterialAttributeDefinitionMap::GetID(Roughness)};
	Get->Surface.Connect(0, Make);
	const int32 Green = static_cast<int32>(EMaterialSampleOutput::G);
	Make->GetExpressionInputForProperty(Metallic)->Connect(Green, Sample);
	Root.Get(Roughness).Connection.Connect(static_cast<int32>(Roughness), Get);
	Root.Get(Metallic).Connection.Connect(Green, Sample);
	Root.Attributes.Connect(0, Make);
	FMaterialExpressionEditing::SetRootInputs(*Source, Root);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Source));
	const auto CheckRoot = [&](EMaterialProperty Property, const DMaterialExpression& Upstream, int32 SourceIndex, size_t Fanout) {
		const auto* Input = Testing::ResolvePin(*Graph, Property);
		ASSERT_TRUE(Input);
		ASSERT_EQ(Input->LinkedTo.size(), 1u);
		const auto* Output = Input->LinkedTo.front();
		EXPECT_EQ(Output->Direction, EMaterialGraphPinDirection::Output);
		EXPECT_EQ(Output->GetOwningNode(), Graph->FindNode(Upstream.Id));
		EXPECT_EQ(Output->SourceIndex, SourceIndex);
		EXPECT_EQ(Output->LinkedTo.size(), Fanout);
		EXPECT_TRUE(std::ranges::contains(Output->LinkedTo, &*Input));
	};
	for (int Pass = 0; Pass < 2; ++Pass)
	{
		Graph->RebuildGraph();
		auto* SampleNode = Graph->FindNode(Sample->Id);
		ASSERT_TRUE(SampleNode);
		const auto Before = SampleNode->GetView().Presentation;
		EXPECT_EQ(Before.NodeId, Sample->Id);
		SampleNode->ReconstructNode();
		EXPECT_EQ(SampleNode->GetView().Presentation, Before);
		CheckRoot(Metallic, *Sample, Green, 2);
		CheckRoot(Roughness, *Get, static_cast<int32>(Roughness), 1);
	}
	const auto* OldOutput = Graph->FindNode(Sample->Id)->GetOutputPin(2);
	Root.Get(Metallic).Connection.Connect(static_cast<int32>(EMaterialSampleOutput::A), Sample);
	FMaterialExpressionEditing::SetRootInputs(*Source, Root);
	Graph->LinkGraphNodesFromMaterial();
	EXPECT_EQ(OldOutput, Graph->FindNode(Sample->Id)->GetOutputPin(2));
	ASSERT_EQ(OldOutput->LinkedTo.size(), 1u);
	CheckRoot(Metallic, *Sample, static_cast<int32>(EMaterialSampleOutput::A), 1);
	Root.bUseMaterialAttributes = true;
	FMaterialExpressionEditing::SetRootInputs(*Source, Root);
	Graph->RebuildGraph();
	CheckRoot(EMaterialProperty::MP_MaterialAttributes, *Make, 0, 2);
	const auto* Channel = Graph->FindNode(Sample->Id)->GetOutputPin(2); // RGB, R, G in display order.
	ASSERT_TRUE(Channel);
	EXPECT_EQ(Channel->SourceIndex, Green);
	ASSERT_EQ(Channel->LinkedTo.size(), 1u);
	EXPECT_EQ(Channel->LinkedTo.front()->GetOwningNode(), Graph->FindNode(Make->Id));
}

TEST_F(FMaterialEditingSessionTests, FunctionGraphRelinksWideOutputSlotsByObjectIdentity)
{
	TStrongObjectPtr<DMaterialFunction> Caller(NewObject<DMaterialFunction>(Package, "WideCaller"));
	TStrongObjectPtr<DMaterialFunction> Callee(NewObject<DMaterialFunction>(Package, "WideCallee"));
	auto& Expressions = FMaterialExpressionEditing::GetExpressions(*Caller);
	const auto Terminal = std::ranges::find_if(Expressions, [](const auto& E) { return Cast<DMaterialExpressionFunctionOutput>(E.Get()); });
	ASSERT_NE(Terminal, Expressions.end());
	auto* Result = Cast<DMaterialExpressionFunctionOutput>(Terminal->Get());
	auto* Call = NewObject<DMaterialExpressionFunctionCall>(Caller.Get(), NAME_None);
	Call->Id = FGuid::NewGuid();
	Call->Function = Callee.Get();
	constexpr int32 Slot = 256;
	for (int32 I = 0; I < Slot; ++I)
		Call->FunctionOutputs.push_back({FGuid::NewGuid(), EMaterialProgramValueType::Float});
	const auto Port = Callee->GetFunctionSignature().Outputs.front();
	Call->FunctionOutputs.push_back({Port.Id, Port.Type});
	Expressions.emplace_back(Call);
	Result->Source.Connect(Slot, Call);
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Caller));
	const auto* Input = Graph->FindNode(Result->Id)->GetInputPin(0);
	const auto* Output = Graph->FindNode(Call->Id)->GetOutputPin(0);
	ASSERT_TRUE(Input && Output);
	EXPECT_EQ(Output->SourceIndex, Slot);
	ASSERT_EQ(Input->LinkedTo.size(), 1u);
	EXPECT_EQ(Input->LinkedTo.front(), Output);
	ASSERT_EQ(Output->LinkedTo.size(), 1u);
	EXPECT_EQ(Output->LinkedTo.front(), Input);

	Tests::FTestEditorTransactorOwner History;
	const auto TerminalPin = [&] { return Graph->FindNode(Result->Id)->GetInputPin(0); };
	const auto WidePin = [&] { return Graph->FindNode(Call->Id)->GetOutputPin(0); };
	Graph->GetSchema().BreakPinLinks(TerminalPin());
	EXPECT_FALSE(Result->Source.IsConnected());
	const auto Connect = Graph->GetSchema().TryCreateConnection(WidePin(), TerminalPin());
	ASSERT_TRUE(Connect);
	EXPECT_EQ(Result->Source.Expression.Get(), Call);
	EXPECT_EQ(Result->Source.OutputIndex, Slot);
	ASSERT_TRUE(History->Undo());
	EXPECT_FALSE(Result->Source.IsConnected());
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(Result->Source.OutputIndex, Slot);

	auto* Foreign = NewObject<DMaterialExpressionFunctionCall>(Callee.Get(), NAME_None);
	Foreign->Id = Call->Id;
	Foreign->FunctionOutputs = Call->FunctionOutputs;
	Result->Source.Connect(Slot, Foreign);
	Graph->LinkGraphNodesFromMaterial();
	EXPECT_TRUE(TerminalPin()->LinkedTo.empty());
	EXPECT_TRUE(WidePin()->LinkedTo.empty());
	EXPECT_FALSE(Graph->FindNode(Result->Id)->GetView().Inputs.front().Link.SourceNodeId.IsValid());
}

TEST_F(FMaterialEditingSessionTests, ReconstructNodeReadsRenamedFunctionPinsAndRetainsMaterialRootBinding)
{
	Tests::FTestEditorTransactorOwner Transactions;
	const auto Mode = false;
	TStrongObjectPtr<DMaterialFunction> Callee(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialGraph> FunctionAuthoringGraph(DMaterialGraph::Create(*Callee));
	FMaterialFunctionPort Port{.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::Float, .Name = "Value"};
	FMaterialFunctionPort InputPort{.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::Float, .Name = "Amount"};
	InputPort.bRequired = true;
	const auto SourceTerminal = Testing::CreatedNodeId(FunctionAuthoringGraph->AddPort(false, InputPort, {}, 0, 0, Mode));
	ASSERT_TRUE(SourceTerminal);
	const FMaterialProgramLink InternalLink{SourceTerminal.value()};
	const auto Terminal = Testing::CreatedNodeId(FunctionAuthoringGraph->AddPort(true, Port, InternalLink, 0, 0, Mode));
	ASSERT_TRUE(Terminal);


	Edit(*Source, 0.375f);
	TStrongObjectPtr<DMaterialGraph> CallerAuthoringGraph(DMaterialGraph::Create(*Source));
	const auto Constant = Testing::CreateGraphConstant(*CallerAuthoringGraph, 0.5f);
	ASSERT_TRUE(Constant);
	const FMaterialProgramLink CallerSource{Constant.value()};
	const std::array Bindings{FMaterialFunctionInputBinding{InputPort.Id, InputPort.Type, CallerSource}};
	const auto Call = Testing::CreatedNodeId(CallerAuthoringGraph->InsertFunctionCall(*Callee, 0, 0, Bindings, Mode));
	ASSERT_TRUE(Call);

	const FMaterialProgramLink Link{Call.value(), 0, Port.Id};
	const auto RootAddress = EMaterialProperty::MP_Roughness;
	ASSERT_TRUE(Testing::TryCreateConnection(*CallerAuthoringGraph, Link, RootAddress, true, Mode));

	auto* CallNode = CallerAuthoringGraph->FindNode(Link.SourceNodeId);
	auto* OutputNode = FunctionAuthoringGraph->FindNode(Terminal.value());
	auto* Root = CallerAuthoringGraph->GetRootNode();
	ASSERT_TRUE(CallNode && OutputNode && Root);
	Port.Name = "Renamed";
	const auto InputAddress = Testing::ExpressionInput(Link.SourceNodeId, 0, InputPort.Id);
	auto* InputNode = FunctionAuthoringGraph->FindNode(InternalLink.SourceNodeId);
	ASSERT_TRUE(InputNode);
	ASSERT_TRUE(CallNode->FindInputPin(InputPort.Id));
	ASSERT_TRUE(CallerAuthoringGraph->FindOutputGraphPin(Link));
	const FGuid CallInputId = CallNode->FindInputPin(InputPort.Id)->GetId();
	const FGuid CallOutputId = CallerAuthoringGraph->FindOutputGraphPin(Link)->GetId();
	const auto CheckBindings = [&](std::string_view InputName, std::string_view OutputName) {
		const auto Signature = Callee->GetFunctionSignature();
		const auto In = std::ranges::find(Signature.Inputs, InputPort.Id, &FMaterialFunctionPort::Id);
		const auto Out = std::ranges::find(Signature.Outputs, Port.Id, &FMaterialFunctionPort::Id);
		ASSERT_NE(In, Signature.Inputs.end());
		ASSERT_NE(Out, Signature.Outputs.end());
		EXPECT_EQ(InputNode->GetMaterialExpression()->GetEditableName(), InputName);
		EXPECT_EQ(OutputNode->GetMaterialExpression()->GetEditableName(), OutputName);
		EXPECT_EQ(In->Name, InputName);
		EXPECT_EQ(Out->Name, OutputName);
		const auto* CallInput = Testing::InputView(*CallerAuthoringGraph, InputAddress);
		const auto* CallOutput = CallerAuthoringGraph->FindOutputPin(Link);
		const auto* RootInput = Testing::InputView(*CallerAuthoringGraph, RootAddress);
		ASSERT_TRUE(CallInput && CallOutput && RootInput);
		EXPECT_EQ(CallNode->FindPinById(CallInputId), CallNode->FindInputPin(InputPort.Id));
		EXPECT_EQ(CallNode->FindPinById(CallOutputId), CallerAuthoringGraph->FindOutputGraphPin(Link));
		EXPECT_EQ(CallInput->Name, InputName);
		EXPECT_EQ(CallInput->Link, CallerSource);
		EXPECT_EQ(CallOutput->Name, OutputName);
		EXPECT_EQ(RootInput->Link, Link);
		ASSERT_EQ(OutputNode->GetView().Inputs.size(), 1u);
		EXPECT_EQ(OutputNode->GetView().Inputs.front().Link, InternalLink);
		const auto* TerminalPin = OutputNode->GetInputPin(0);
		const auto* InputPortPin = InputNode->GetOutputPin(0);
		ASSERT_TRUE(TerminalPin && InputPortPin);
		ASSERT_EQ(TerminalPin->LinkedTo.size(), 1u);
		ASSERT_EQ(InputPortPin->LinkedTo.size(), 1u);
		EXPECT_EQ(TerminalPin->LinkedTo.front(), InputPortPin);
		EXPECT_EQ(InputPortPin->LinkedTo.front(), TerminalPin);
	};
	ASSERT_TRUE(InputNode->GetMaterialExpression()->CanRenameNode());
	ASSERT_TRUE(OutputNode->GetMaterialExpression()->CanRenameNode());
	EXPECT_FALSE(CallNode->GetMaterialExpression()->CanRenameNode());
	const auto BeforeRename = Transactions->GetQueueLength();
	EXPECT_FALSE(CallNode->OnRenameNode("Unsupported"));
	EXPECT_FALSE(OutputNode->OnRenameNode(""));
	EXPECT_EQ(InputNode->OnRenameNode("Amount").Status, EMaterialGraphCommandStatus::NoChange);
	EXPECT_EQ(Transactions->GetQueueLength(), BeforeRename);
	ASSERT_TRUE(InputNode->OnRenameNode("Factor"));
	EXPECT_EQ(Transactions->GetUndoContext().Description, "Rename Function Port");
	ASSERT_TRUE(OutputNode->SetFunctionPort(Port));
	EXPECT_EQ(Transactions->GetUndoContext().Description, "Rename Function Port");
	EXPECT_EQ(Transactions->GetQueueLength(), BeforeRename + 2);
	CheckBindings("Factor", "Renamed");
	ASSERT_TRUE(Transactions->Undo());
	CheckBindings("Factor", "Value");
	ASSERT_TRUE(Transactions->Undo());
	CheckBindings("Amount", "Value");
	ASSERT_TRUE(Transactions->Redo());
	CheckBindings("Factor", "Value");
	ASSERT_TRUE(Transactions->Redo());
	CheckBindings("Factor", "Renamed");
	Package->ClearDirty();
	const auto History = Transactions.Get()->GetQueueLength();
	for (int Pass = 0; Pass < 2; ++Pass)
	{
		OutputNode->ReconstructNode();
		CallNode->ReconstructNode();
		Root->AllocateDefaultPins();
		ASSERT_EQ(OutputNode->GetView().Inputs.size(), 1u);
		EXPECT_EQ(OutputNode->GetView().Inputs.front().Name, Port.Name);
		ASSERT_EQ(CallNode->GetView().Outputs.size(), Callee->GetFunctionSignature().Outputs.size());
		const auto* Output = CallerAuthoringGraph->FindOutputPin(Link);
		ASSERT_TRUE(Output);
		EXPECT_EQ(Output->Name, Port.Name);
		EXPECT_EQ(CallNode->FindPinById(CallInputId), CallNode->FindInputPin(InputPort.Id));
		EXPECT_EQ(CallNode->FindPinById(CallOutputId), CallerAuthoringGraph->FindOutputGraphPin(Link));
		const auto* Input = Testing::InputView(*CallerAuthoringGraph, RootAddress);
		ASSERT_TRUE(Input);
		EXPECT_EQ(Input->Link, Link);
		EXPECT_FLOAT_EQ(Input->RetainedConstant.Literal.X, 0.375f);
		EXPECT_TRUE(Root->GetView().Outputs.empty());
	}
	EXPECT_FALSE(Package->IsDirty());
	Port.Type = EMaterialProgramValueType::Float3;
	ASSERT_TRUE(OutputNode->SetFunctionPort(Port, Mode));
	ASSERT_TRUE(CallerAuthoringGraph->FindOutputPin(Link));
	EXPECT_EQ(CallerAuthoringGraph->FindOutputPin(Link)->Type, Port.Type);
	ASSERT_TRUE(Testing::InputView(*CallerAuthoringGraph, RootAddress));
	EXPECT_EQ(Testing::InputView(*CallerAuthoringGraph, RootAddress)->SourceType, Port.Type);
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_EQ(Transactions.Get()->GetQueueLength(), History);

	FMaterialFunctionPort SecondPort{.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::Float,
		.Name = "Second", .DisplayOrder = 1};
	ASSERT_TRUE(FunctionAuthoringGraph->AddPort(true, SecondPort, InternalLink, 0, 0, Mode));
	const FMaterialProgramLink SecondLink{Call.value(), 0, SecondPort.Id};
	const auto* SecondPin = CallerAuthoringGraph->FindOutputGraphPin(SecondLink);
	ASSERT_TRUE(SecondPin);
	const auto SecondId = SecondPin->GetId();
	ASSERT_TRUE(CallNode->FindPinById(CallOutputId));
	const auto OriginalIndex = CallNode->FindPinById(CallOutputId)->DisplayIndex;
	const auto SecondIndex = SecondPin->DisplayIndex;
	ASSERT_LT(OriginalIndex, SecondIndex);
	Port.DisplayOrder = 2;
	ASSERT_TRUE(OutputNode->SetFunctionPort(Port));
	ASSERT_TRUE(CallNode->FindPinById(CallOutputId));
	ASSERT_TRUE(CallNode->FindPinById(SecondId));
	EXPECT_EQ(CallNode->FindPinById(CallOutputId)->DisplayIndex, SecondIndex);
	EXPECT_EQ(CallNode->FindPinById(SecondId)->DisplayIndex, OriginalIndex);
	EXPECT_EQ(Testing::InputView(*CallerAuthoringGraph, RootAddress)->Link, Link);
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(CallNode->FindPinById(CallOutputId));
	EXPECT_EQ(CallNode->FindPinById(CallOutputId)->DisplayIndex, OriginalIndex);
	ASSERT_TRUE(Transactions->Redo());
	ASSERT_TRUE(CallNode->FindPinById(CallOutputId));
	EXPECT_EQ(CallNode->FindPinById(CallOutputId)->DisplayIndex, SecondIndex);

	ASSERT_TRUE(FunctionAuthoringGraph->RemovePort(true, SecondPort.Id));
	EXPECT_FALSE(CallNode->FindPinById(SecondId));
	ASSERT_TRUE(Transactions->Undo());
	ASSERT_TRUE(CallerAuthoringGraph->FindOutputGraphPin(SecondLink));
	EXPECT_NE(CallerAuthoringGraph->FindOutputGraphPin(SecondLink)->GetId(), SecondId);
	EXPECT_EQ(Testing::InputView(*CallerAuthoringGraph, RootAddress)->Link, Link);
}

TEST_F(FMaterialEditingSessionTests, TypedExpressionCopiesStayIndependentAcrossApplyDiscardAndCollection)
{
	TStrongObjectPtr<DMaterial> SourceOwner(Source);
	TStrongObjectPtr<DMaterialExpressionScalarParameter> Parameter(
		NewObject<DMaterialExpressionScalarParameter>());
	Parameter->Id = FGuid::NewGuid();
	Parameter->Metadata.Id = FGuid::NewGuid();
	Parameter->Metadata.Name = FName("SessionValue");
	Parameter->DefaultValue = 0.23f;
	DMaterialExpression* Inputs[] = {Parameter.Get()};
	auto Outputs = Source->CaptureRootInputs();
	Outputs.Get(EMaterialProperty::MP_Roughness).Connection.Expression = Parameter.Get();
	ASSERT_TRUE(Source->SetMaterialExpressions(Inputs, Outputs));
	Package->ClearDirty();
	TWeakObjectPtr<DMaterialExpression> RetiredDraftExpression;
	Tests::FTestEditorTransactorOwner Transactions;
	{
		FMaterialEditingSession Session;
		std::string Error;
		ASSERT_TRUE(Session.Initialize(*Source, EMaterialEditCompileMode::Manual, Error)) << Error;
		auto* Draft = Session.GetWorkingMaterial();
		auto* Original = Cast<DMaterialExpressionScalarParameter>(Source->GetExpressionCollection().Expressions[0].Get());
		auto* Edited = Cast<DMaterialExpressionScalarParameter>(Draft->GetExpressionCollection().Expressions[0].Get());
		ASSERT_NE(Original, nullptr);
		ASSERT_NE(Edited, nullptr);
		EXPECT_NE(Original, Edited);
		EXPECT_EQ(Original->GetOuter(), Source);
		EXPECT_EQ(Edited->GetOuter(), Draft);
		EXPECT_EQ(Original->Id, Edited->Id);
		EXPECT_FALSE(Session.HasUnappliedChanges());
		Edited->DefaultValue = 0.64f;
		Edited->Metadata.DisplayName = "Edited parameter";
		Edited->MarkPackageDirty();
		Edited->PostEditChangeProperty({});
		EXPECT_TRUE(Session.HasUnappliedChanges());
		EXPECT_FLOAT_EQ(Original->DefaultValue, 0.23f);
		CollectGarbage(Durin::EObjectFlags::Standalone);
		ASSERT_TRUE(Session.FinishAndApply(Error)) << Error;
		auto* Applied = Cast<DMaterialExpressionScalarParameter>(Source->GetExpressionCollection().Expressions[0].Get());
		ASSERT_NE(Applied, nullptr);
		EXPECT_NE(Applied, Edited);
		EXPECT_EQ(Applied->GetOuter(), Source);
		EXPECT_FLOAT_EQ(Applied->DefaultValue, 0.64f);
		EXPECT_EQ(Applied->Metadata.DisplayName, "Edited parameter");
		EXPECT_FALSE(Session.HasUnappliedChanges());
		ASSERT_TRUE(Testing::WritePreviewParameter(*Draft, Edited->Metadata.Id, .91f));
		EXPECT_TRUE(Session.HasUnappliedChanges());
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_FLOAT_EQ(Edited->DefaultValue, 0.64f);
		EXPECT_FALSE(Session.HasUnappliedChanges());
		RetiredDraftExpression = Edited;
	}
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(RetiredDraftExpression.IsValid());
	ASSERT_TRUE(Transactions->Redo());
	auto* Applied = Cast<DMaterialExpressionScalarParameter>(Source->GetExpressionCollection().Expressions[0].Get());
	ASSERT_NE(Applied, nullptr);
	EXPECT_FLOAT_EQ(Applied->DefaultValue, 0.64f);
}

TEST_F(FMaterialEditingSessionTests, PreviewCompilationIsIsolatedAndApplyPreservesSourceIdentity)
{
	FMaterialEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, EMaterialEditCompileMode::Manual, Error)) << Error;
	auto* Draft = Session.GetWorkingMaterial();
	ASSERT_NE(Draft, Source);
	EXPECT_FALSE(Session.HasUnappliedChanges());
	const auto Original = Source->CaptureRootInputs();
	const auto Generation = Source->GetMaterialCompileDebugInfo().RequestId;
	auto* Child = NewObject<DMaterialInstanceConstant>();
	TStrongObjectPtr<DMaterialInstance> ChildRoot(Child);
	ASSERT_TRUE(Child->SetParentEditorOnly(Source));
	const auto ChildRevision = Child->GetMaterialCompileDebugInfo().AuthoredRevision;
	Edit(*Draft, 0.37f);
	ASSERT_TRUE(Draft->CompileEdits());
	FAssetCompilingManager::Get().FinishCompilationForObject(*Draft);
	ASSERT_TRUE(Draft->GetMaterialCompileStatus().IsCurrent());
	ASSERT_TRUE(Draft->GetGameThreadShaderMap());
	EXPECT_EQ(Source->CaptureRootInputs(), Original);
	EXPECT_EQ(Source->GetMaterialCompileDebugInfo().RequestId, Generation);
	EXPECT_EQ(Child->GetMaterialCompileDebugInfo().AuthoredRevision, ChildRevision);
	EXPECT_FALSE(Package->IsDirty());
	ASSERT_TRUE(Session.HasUnappliedChanges());
	ASSERT_TRUE(Session.FinishAndApply(Error)) << Error;
	EXPECT_EQ(Child->GetParent(), Source);
	EXPECT_EQ(CaptureMaterialOutputBindings(*Source), CaptureMaterialOutputBindings(*Draft));
	EXPECT_GT(Child->GetMaterialCompileDebugInfo().AuthoredRevision, ChildRevision);
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_FALSE(Session.HasUnappliedChanges());
	const auto AppliedGeneration = Source->GetMaterialCompileDebugInfo().RequestId;
	ASSERT_TRUE(Session.FinishAndApply(Error)) << Error;
	EXPECT_EQ(Source->GetMaterialCompileDebugInfo().RequestId, AppliedGeneration);
	Edit(*Draft, 0.62f);
	EXPECT_TRUE(Session.HasUnappliedChanges());
	EXPECT_FLOAT_EQ(Source->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Constant[0], 0.37f);
	MarkAsGarbage(Child);
}

TEST_F(FMaterialEditingSessionTests, WorkingCopyDefersFirstCompileUntilSessionInitialization)
{
	const TStrongObjectPtr<DPackage> DraftPackage(NewObject<DPackage>());
	const auto Duplicate = Source->DuplicateForEditing(*DraftPackage);
	ASSERT_TRUE(Duplicate) << Duplicate.error();
	const TStrongObjectPtr<DMaterial> Working(*Duplicate);
	EXPECT_EQ(Working->GetMaterialCompileDebugInfo().RequestId, 0u);
	EXPECT_EQ(Working->CaptureRootInputs(), Source->CaptureRootInputs());

	FMaterialEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, EMaterialEditCompileMode::Manual, Error)) << Error;
	auto* Preview = Session.GetWorkingMaterial();
	ASSERT_TRUE(Session.Graph->GetRootNode());
	EXPECT_EQ(Preview->GetEditCompileMode(), EMaterialEditCompileMode::Manual);
	EXPECT_EQ(Preview->GetMaterialCompileDebugInfo().RequestId, 1u);
	FAssetCompilingManager::Get().FinishCompilationForObject(*Preview);
	EXPECT_TRUE(Preview->GetMaterialCompileStatus().IsCurrent());
	EXPECT_FALSE(Session.HasUnappliedChanges());
}

TEST_F(FMaterialEditingSessionTests, FunctionCallDraftIsCompleteAndAppliesBindingsAtomically)
{
	auto* First = NewObject<DMaterialFunction>(Package, "FirstFunction");
	auto* Second = NewObject<DMaterialFunction>(Package, "SecondFunction");
	auto Signature = Second->GetFunctionSignature();
	Signature.Inputs[0].Default.Surface.Get(EMaterialProperty::MP_Roughness).Literal.X = 0.23f;
	std::vector<DMaterialExpression*> Body;
	for (const auto& Expression : Second->GetExpressionCollection().Expressions) Body.push_back(Expression.Get());
	ASSERT_TRUE(Second->SetFunctionExpressions(Durin::Testing::WithFunctionPorts(Signature, Body)));
	Source->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	const auto Output = First->GetFunctionSignature().Outputs[0];
	const FGuid CallId{72, 1, 1, 1};
	TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>());
	Call->Id = CallId; Call->Function = First; Call->FunctionOutputs = {{Output.Id, Output.Type}};
	const std::array<DMaterialExpression*, 1> Expressions{Call.Get()};
	FMaterialRootInputs Outputs;
	Outputs.Attributes = {Call.Get(), 0, Output.Id}; Outputs.bUseMaterialAttributes = true;
	ASSERT_TRUE(Source->SetMaterialExpressions(Expressions, Outputs));
	const auto GetCall = [](DMaterial& Material) {
		return Cast<DMaterialExpressionFunctionCall>(Material.GetExpressionCollection().Expressions.at(0).Get());
	};
	Tests::FTestEditorTransactorOwner Transactions;
	FMaterialEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, EMaterialEditCompileMode::Manual, Error)) << Error;
	auto* Draft = Session.GetWorkingMaterial();
	ASSERT_EQ(Draft->GetExpressionCollection().Expressions.size(), 1u);
	EXPECT_EQ(GetCall(*Draft)->Function.Get(), First);
	EXPECT_EQ(GetCall(*Draft)->FunctionInputs, GetCall(*Source)->FunctionInputs);
	EXPECT_FALSE(Session.HasUnappliedChanges());
	{
		FScopedTransaction Rename("Rename Call");
		GetCall(*Draft)->SetFlags(EObjectFlags::Transactional);
		ASSERT_TRUE(GetCall(*Draft)->Modify(false));
		ASSERT_NE(Draft->SetMaterialGraphPresentation({.Nodes = {{CallId, 0, 0, "Reusable Surface"}}}),
			EMaterialGraphPresentationResult::Rejected);
	}
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(CaptureMaterialOutputBindings(*Draft), CaptureMaterialOutputBindings(Outputs));
	ASSERT_TRUE(Transactions.Get()->Redo());
	const auto Layout = Draft->GetMaterialGraphPresentation();
	const auto Label = std::ranges::find(Layout.Nodes, CallId, &FMaterialGraphNodePresentation::NodeId);
	ASSERT_NE(Label, Layout.Nodes.end());
	EXPECT_EQ(Label->DisplayName, "Reusable Surface");
	EXPECT_EQ(GetCall(*Draft)->Function.Get(), First);
	Call->Function = Second;
	const auto& ReplacementOutput = Second->GetFunctionSignature().Outputs[0];
	Call->FunctionOutputs = {{ReplacementOutput.Id, ReplacementOutput.Type}};
	Outputs.Attributes = {Call.Get(), 0, ReplacementOutput.Id};
	ASSERT_TRUE(Draft->SetMaterialExpressions(Expressions, Outputs));
	EXPECT_TRUE(Session.HasUnappliedChanges());
	EXPECT_EQ(GetCall(*Source)->Function.Get(), First);
	ASSERT_TRUE(Session.FinishAndApply(Error)) << Error;
	EXPECT_EQ(GetCall(*Source)->Function.Get(), Second);
	EXPECT_FALSE(Session.HasUnappliedChanges());
	const auto Revision = Source->GetMaterialCompileDebugInfo().AuthoredRevision;
	Outputs.Attributes.Expression = GetCall(*Draft);
	EXPECT_FALSE(Source->SetMaterialExpressions(Expressions, Outputs));
	EXPECT_EQ(Source->GetMaterialCompileDebugInfo().AuthoredRevision, Revision);
	EXPECT_EQ(GetCall(*Source)->Id, CallId);
}

TEST_F(FMaterialEditingSessionTests, ParameterDefaultsAndStaticPropertiesStayInTheDraftUntilApply)
{
	FMaterialEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, EMaterialEditCompileMode::Manual, Error)) << Error;
	auto* Draft = Session.GetWorkingMaterial();
	const auto OriginalProperties = Source->GetStaticProperties();
	FMaterialParameterDefinition Definition;
	Definition.Id = FGuid::NewGuid();
	Definition.Name = FName("DraftValue");
	Definition.Type = EMaterialParameterType::Scalar;
	Definition.Value.GetScalar() = 0.23f;
	TStrongObjectPtr<DMaterialExpressionScalarParameter> Parameter(NewObject<DMaterialExpressionScalarParameter>());
	Parameter->Id = FGuid::NewGuid(); Parameter->Metadata = {.Id = Definition.Id, .Name = Definition.Name};
	Parameter->DefaultValue = Definition.Value.GetScalar();
	const std::array<DMaterialExpression*, 1> Expressions{Parameter.Get()};
	ASSERT_TRUE(Draft->SetMaterialExpressions(Expressions, Draft->CaptureRootInputs()));
	auto Properties = OriginalProperties;
	Properties.bTwoSided = !Properties.bTwoSided;
	ASSERT_TRUE(Draft->SetStaticProperties(Properties));
	EXPECT_EQ(Source->GetStaticProperties(), OriginalProperties);
	EXPECT_EQ(Source->FindParameterDefinition(Definition.Id), nullptr);
	ASSERT_TRUE(Session.FinishAndApply(Error)) << Error;
	EXPECT_EQ(Source->GetStaticProperties(), Properties);
	ASSERT_NE(Source->FindParameterDefinition(Definition.Id), nullptr);
	EXPECT_FLOAT_EQ(Source->FindParameterDefinition(Definition.Id)->Value.GetScalar(), 0.23f);
}

TEST_F(FMaterialEditingSessionTests, LayoutOnlyApplyPreservesExpressionsAndCompileRevision)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialGraph> SourceGraph(DMaterialGraph::Create(*Source));
	ASSERT_TRUE(Testing::CreateGraphConstant(*SourceGraph, 0.31f));
	ASSERT_FALSE(Source->GetExpressionCollection().Expressions.empty());
	const auto* Expression = Source->GetExpressionCollection().Expressions.front().Get();
	const auto Id = Expression->Id;
	const auto SourceRevision = Source->GetMaterialCompileDebugInfo().AuthoredRevision;
	const auto SourceProgramRevision = Source->GetMaterialProgramRevision();
	FMaterialEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, EMaterialEditCompileMode::Manual, Error)) << Error;
	auto* Draft = Session.GetWorkingMaterial();
	const auto DraftRevision = Draft->GetMaterialCompileDebugInfo().AuthoredRevision;
	const FMaterialGraphPresentation Layout{.Nodes = {{Id, 120, -70, "Parameter label"}}};
	ASSERT_EQ(Draft->SetMaterialGraphPresentation(Layout), EMaterialGraphPresentationResult::Changed);
	EXPECT_EQ(Session.GetDraftChange(), EMaterialDraftChange::LayoutOnly);
	EXPECT_NE(Source->GetMaterialGraphPresentation(), Layout);
	ASSERT_TRUE(Session.FinishAndApply(Error)) << Error;
	EXPECT_FALSE(Session.HasUnappliedChanges());
	EXPECT_EQ(Source->GetExpressionCollection().Expressions.front().Get(), Expression);
	EXPECT_EQ(Source->GetMaterialGraphPresentation(), Layout);
	EXPECT_EQ(Source->GetMaterialCompileDebugInfo().AuthoredRevision, SourceRevision);
	EXPECT_EQ(Source->GetMaterialProgramRevision(), SourceProgramRevision);
	EXPECT_EQ(Draft->GetMaterialCompileDebugInfo().AuthoredRevision, DraftRevision);
	EXPECT_EQ(Session.GetDraftChange(), EMaterialDraftChange::None);
}

TEST_F(FMaterialEditingSessionTests, ExternalSourceChangeRejectsApplyWithoutOverwritingEitherSide)
{
	FMaterialEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, EMaterialEditCompileMode::Manual, Error)) << Error;
	Edit(*Source, 0.72f);
	EXPECT_EQ(Session.GetDraftChange(), EMaterialDraftChange::None);
	Session.GetWorkingMaterial()->SetRootPosition(120, -30);
	EXPECT_EQ(Session.GetDraftChange(), EMaterialDraftChange::LayoutOnly);
	Edit(*Session.GetWorkingMaterial(), 0.31f);
	EXPECT_EQ(Session.GetDraftChange(), EMaterialDraftChange::Semantic);
	EXPECT_FALSE(Session.FinishAndApply(Error));
	EXPECT_NE(Error.find("outside"), std::string::npos);
	EXPECT_FLOAT_EQ(Source->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Constant[0], 0.72f);
	EXPECT_FLOAT_EQ(Session.GetWorkingMaterial()->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Constant[0], 0.31f);
	EXPECT_TRUE(Session.HasUnappliedChanges());
}

TEST_F(FMaterialEditingSessionTests, FailedSourcePublicationLeavesDraftDirtyAndSourceIntact)
{
	Tests::FTestEditorTransactorOwner Transactions;
	FMaterialEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, EMaterialEditCompileMode::Manual, Error)) << Error;
	auto* Draft = Session.GetWorkingMaterial();
	FAssetCompilingManager::Get().FinishCompilationForObject(*Draft);
	ASSERT_TRUE(Draft->GetMaterialCompileStatus().IsCurrent());

	// Introduce an invalid retained link after preview compilation.
	const auto Original = Source->CaptureRootInputs();
	auto Invalid = Draft->CaptureRootInputs();
	Invalid.Get(EMaterialProperty::MP_Roughness).Connection.OutputIndex = -1;
	ASSERT_TRUE(FMaterialExpressionEditing::SetRootInputs(*Draft, std::move(Invalid)));
	Draft->MarkPackageDirty();
	const auto SourceMode = Source->GetEditCompileMode();
	EXPECT_FALSE(Session.FinishAndApply(Error));
	EXPECT_FALSE(Error.empty());
	EXPECT_EQ(Source->CaptureRootInputs(), Original);
	EXPECT_EQ(Source->GetEditCompileMode(), SourceMode);
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_TRUE(Session.HasUnappliedChanges());
	EXPECT_FALSE(Transactions->CanUndo());

	ASSERT_TRUE(FMaterialExpressionEditing::SetRootInputs(*Draft, Original));
	Edit(*Draft, 0.61f);
	Error.clear();
	ASSERT_TRUE(Session.FinishAndApply(Error)) << Error;
	EXPECT_FALSE(Session.HasUnappliedChanges());
	EXPECT_FLOAT_EQ(Source->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Constant[0], 0.61f);
}

TEST_F(FMaterialEditingSessionTests, ApplyPreservesDraftEditsMadeDuringSourcePublication)
{
	Tests::FTestEditorTransactorOwner Transactions;
	FMaterialEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, EMaterialEditCompileMode::Manual, Error)) << Error;
	auto* Draft = Session.GetWorkingMaterial();
	Edit(*Draft, 0.31f);
	bool bEditedDuringApply = false;
	auto& Changes = Source->GetGraphChanges();
	const auto Handle = Changes.Subscribe(*Source, [&](const FMaterialGraphChangeSet&) {
		if (!std::exchange(bEditedDuringApply, true)) Edit(*Draft, 0.72f);
	});
	const bool bApplied = Session.FinishAndApply(Error);
	Changes.Unsubscribe(Handle);
	ASSERT_TRUE(bApplied) << Error;
	EXPECT_TRUE(bEditedDuringApply);
	EXPECT_TRUE(Session.HasUnappliedChanges());
	EXPECT_FLOAT_EQ(Source->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Constant[0], 0.31f);
	EXPECT_FLOAT_EQ(Draft->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Constant[0], 0.72f);
	ASSERT_TRUE(Session.FinishAndApply(Error)) << Error;
	EXPECT_FALSE(Session.HasUnappliedChanges());
	EXPECT_FLOAT_EQ(Source->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Constant[0], 0.72f);
}

TEST_F(FMaterialEditingSessionTests, ConnectingDraftPinsSubmitsOnlyTheAutomaticPreview)
{
	for (const auto Mode : {EMaterialEditCompileMode::Automatic, EMaterialEditCompileMode::Manual})
	{
		SCOPED_TRACE(static_cast<int>(Mode));
		FMaterialEditingSession Session;
		std::string Error;
		ASSERT_TRUE(Session.Initialize(*Source, Mode, Error)) << Error;
		auto& Draft = *Session.GetWorkingMaterial();
		const auto Constant = Testing::CreateGraphConstant(*Session.Graph, .37f);
		ASSERT_TRUE(Constant);
		const auto Before = Draft.GetMaterialCompileDebugInfo().RequestId;
		const auto SourceRequest = Source->GetMaterialCompileDebugInfo().RequestId;
		const auto Connect = [&] {
			return Testing::TryCreateConnection(*Session.Graph, EMaterialProperty::MP_Roughness,
				FMaterialProgramLink{*Constant}, true, false);
		};
		ASSERT_TRUE(Connect());
		const bool Automatic = Mode == EMaterialEditCompileMode::Automatic;
		EXPECT_EQ(Draft.GetMaterialCompileDebugInfo().RequestId, Before + (Automatic ? 1u : 0u));
		EXPECT_EQ(Draft.GetMaterialCompileStatus().HasUnsubmittedEdits(), !Automatic);
		if (Automatic)
		{
			EXPECT_FALSE(Draft.GetMaterialCompileStatus().HasScheduledEdits());
			FAssetCompilingManager::Get().FinishCompilationForObject(Draft);
			EXPECT_TRUE(Draft.GetMaterialCompileStatus().IsCurrent());
		}
		EXPECT_FALSE(Connect());
		EXPECT_EQ(Draft.GetMaterialCompileDebugInfo().RequestId, Before + (Automatic ? 1u : 0u));
		EXPECT_EQ(Source->GetMaterialCompileDebugInfo().RequestId, SourceRequest);
	}
}

TEST_F(FMaterialEditingSessionTests, ApplyNotifiesObserversAfterGraphConfigurationAndRootPositionAreWritten)
{
	FMaterialEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, EMaterialEditCompileMode::Manual, Error)) << Error;
	auto& Draft = *Session.GetWorkingMaterial();
	const auto Constant = Testing::CreateGraphConstant(*Session.Graph, .37f);
	ASSERT_TRUE(Constant);
	ASSERT_TRUE(Testing::TryCreateConnection(*Session.Graph, EMaterialProperty::MP_Roughness,
		FMaterialProgramLink{*Constant}, true, false));
	auto Properties = Draft.GetStaticProperties();
	Properties.bTwoSided = !Properties.bTwoSided;
	ASSERT_TRUE(Draft.SetMaterialConfiguration({Draft.GetDomain(), Properties}));
	Draft.SetRootPosition(240, 65);
	const auto Roots = CaptureMaterialOutputBindings(Draft);
	const auto Position = Draft.GetRootPosition();
	const auto CheckSource = [&] {
		EXPECT_EQ(Source->GetStaticProperties(), Properties);
		EXPECT_EQ(CaptureMaterialOutputBindings(*Source), Roots);
		ASSERT_EQ(Source->GetExpressionCollection().Expressions.size(), 1u);
		EXPECT_EQ(Source->GetExpressionCollection().Expressions.front()->Id, *Constant);
		EXPECT_EQ(Source->GetRootPosition(), Position);
	};
	int PropertyNotifications = 0;
	const auto PropertyHandle = OnObjectPropertyChanged().AddLambda([&](DObject& Object, const FPropertyChangedEvent&) {
		if (&Object != Source) return;
		++PropertyNotifications;
		CheckSource();
	});
	int ParameterNotifications = 0;
	const auto ParameterHandle = Source->GetParameterChanges().AddLambda([&] {
		++ParameterNotifications;
		CheckSource();
	});
	const bool bApplied = Session.FinishAndApply(Error);
	Source->GetParameterChanges().Remove(ParameterHandle);
	OnObjectPropertyChanged().Remove(PropertyHandle);
	ASSERT_TRUE(bApplied) << Error;
	EXPECT_EQ(PropertyNotifications, 1);
	EXPECT_EQ(ParameterNotifications, 1);
	EXPECT_FALSE(Session.HasUnappliedChanges());
}

TEST_F(FMaterialEditingSessionTests, ClosingReleasesDraftOwnershipAndPreservesRedoWithoutChangingSource)
{
	TStrongObjectPtr<DMaterial> SourceRoot(Source);
	Tests::FTestEditorTransactorOwner Transactions;
	Transactions->SetUndoBarrier();
	int Broadcasts = 0;
	FDelegateHandle Handle;
	TWeakObjectPtr<DMaterial> RetiredDraft;
	const auto Original = Source->CaptureRootInputs();
	{
		FMaterialEditingSession Session;
		std::string Error;
		ASSERT_TRUE(Session.Initialize(*Source, EMaterialEditCompileMode::Manual, Error)) << Error;
		auto* Draft = Session.GetWorkingMaterial();
		RetiredDraft = Draft;
		const auto Pin = EMaterialProperty::MP_Roughness;
		ASSERT_TRUE(Session.Graph->GetRootNode()->PinDefaultValueChanged(Session.Graph->FindRootPin(Pin), {.Kind = EMaterialInputDefaultKind::Literal, .Type = EMaterialProgramValueType::Float, .Literal = {.X = 0.21f}}));
		EXPECT_TRUE(Session.HasUnappliedChanges());
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_FALSE(Session.HasUnappliedChanges());
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_TRUE(Session.HasUnappliedChanges());
		ASSERT_TRUE(Session.FinishAndApply(Error)) << Error;
		EXPECT_FALSE(Session.HasUnappliedChanges());
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_TRUE(Session.HasUnappliedChanges());
		EXPECT_NE(Source->CaptureRootInputs(), Original);
		ASSERT_TRUE(Transactions->Redo());
		EXPECT_FALSE(Session.HasUnappliedChanges());
		ASSERT_TRUE(Transactions->Undo());
		EXPECT_TRUE(Session.HasUnappliedChanges());
		ASSERT_EQ(Transactions->GetQueueLength(), 1u);
		ASSERT_EQ(Transactions->GetUndoCount(), 1u);
		Handle = Transactions->OnUndoBufferChanged().AddLambda([&] { ++Broadcasts; });
	}
	Transactions->OnUndoBufferChanged().Remove(Handle);
	EXPECT_EQ(Broadcasts, 0);
	EXPECT_EQ(Transactions->GetQueueLength(), 1u);
	EXPECT_EQ(Transactions->GetUndoCount(), 1u);
	EXPECT_EQ(Transactions->GetCurrentUndoBarrier(), 0);
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_TRUE(RetiredDraft.IsValid());
	EXPECT_FALSE(Transactions->CanUndo());
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_FLOAT_EQ(RetiredDraft.Get()->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Constant[0], 0.21f);
	EXPECT_FLOAT_EQ(Source->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Constant[0], 0.21f);
}

TEST_F(FMaterialEditingSessionTests, DiscardWithoutApplyLeavesSourceClean)
{
	const auto Original = Source->CaptureRootInputs();
	{
		FMaterialEditingSession Session;
		std::string Error;
		ASSERT_TRUE(Session.Initialize(*Source, EMaterialEditCompileMode::Automatic, Error)) << Error;
		Edit(*Session.GetWorkingMaterial(), 0.19f);
	}
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_EQ(Source->CaptureRootInputs(), Original);
}

TEST_F(FMaterialEditingSessionTests, RelocationDoesNotInvalidateAnUnchangedSource)
{
	FMaterialEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, EMaterialEditCompileMode::Manual, Error)) << Error;
	Edit(*Session.GetWorkingMaterial(), 0.46f);
	FPackagePath Destination;
	ASSERT_TRUE(FPackagePath::TryCreate(std::format("/SessionTests/Moved{}",
		FGuid::NewGuid().ToString()), Destination));
	ASSERT_TRUE(Package->RelocateAssetPackage(Destination));
	ASSERT_TRUE(Session.FinishAndApply(Error)) << Error;
	EXPECT_FLOAT_EQ(Source->GetNumericInputForProperty(EMaterialProperty::MP_Roughness)->Constant[0], 0.46f);
}
