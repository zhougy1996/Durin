#include "Materials/MaterialShaderMap.h"
#include "SurfaceFunctionTestSupport.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "AssetTools/IAssetTools.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Asset/OfflinePreparation.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeAssetTestSupport.h"
#include "NativeTestSupport.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionTypes.h"
#include "Materials/MaterialParameterTypes.h"
#include "Materials/MaterialParameters.h"
#include "Materials/MaterialProperties.h"
#include "Asset/PackageSerialization.h"
#include "NativeDObjectTestSupport.h"
#include "Modules/ModuleTestSupport.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Editor/AssetEditorTestHost.h"
#include "Misc/FileHelper.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "MaterialGraph.h"
#include "MaterialExpressionTestFactory.h"
#include "Materials/Material.h"
#include "Graph/MaterialEditingOperations.h"
#include "TypedMaterialGraphTestFixture.h"
#include "MaterialFunctionTestSupport.h"
#include "Toolkits/ToolkitManager.h"
#include "Asset/PackageReload.h"
#include "AssetRegistry/Catalog.h"
#include "MaterialFunctionEditingSession.h"
#include "MaterialEditorModule.h"
#include "Toolkits/MonaAssetEditorToolkit.h"
#include "Widgets/MonaWidgetRoot.h"
#include <gtest/gtest.h>

namespace
{
	using namespace Durin;
	using namespace Durin::MaterialEditor;

	class FMaterialFunctionDocumentTests : public testing::Test
	{
	protected:
		auto SetUp() -> void override
		{
			Testing::RegisterMountPointForTests("/FunctionSessions/", (Testing::GetTestWorkDirectory() / "FunctionSessions").generic_string() + "/");
			ASSERT_TRUE(FPackagePath::TryCreate("/FunctionSessions/" + FGuid::NewGuid().ToString(), Path));
			DMaterialFunction* Value = nullptr;
			ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Value));
			Source.Reset(Value);
			ASSERT_TRUE(SavePackage(Source->GetPackage()));
		}

		auto TearDown() -> void override
		{
			if (Source) MarkObjectHierarchyAsGarbage(Source->GetPackage());
			Source.Reset();
			CollectGarbage(EObjectFlags::Standalone);
		}

		static auto Rename(DMaterialFunction& Function, const char* Name) -> bool
		{
			TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(Function));
			auto* Terminal = Testing::FindFunctionTerminal<DMaterialExpressionFunctionOutput>(*Graph, Function.GetFunctionSignature().Outputs.front().Id);
			return Terminal && Terminal->OnRenameNode(Name, false);
		}

		Testing::FScopedMountRegistryFixture Registry;
		FPackagePath Path;
		TStrongObjectPtr<DMaterialFunction> Source;
	};

	class FMaterialFunctionEditorTests : public FMaterialFunctionDocumentTests
	{
	protected:
		auto SetUp() -> void override
		{
			ASSERT_NO_FATAL_FAILURE(FMaterialFunctionDocumentTests::SetUp());
			Harness.Start(Module);
			Host = std::make_unique<Testing::FScopedAssetEditorTestHost>();
			ASSERT_TRUE(Host->Open(Source->GetObjectPath(), Source->GetClass()->GetQualifiedName().ToString()));
			Toolkit = Host->GetAssetEditorSubsystem()->GetActiveAssetToolkit();
			ASSERT_TRUE(Toolkit);
			const auto Data = FindPackageExact(Path);
			ASSERT_TRUE(Data);
			const auto Bytes = FFileHelper::LoadFileToArray(Data->PhysicalPath);
			ASSERT_TRUE(Bytes);
			SavedBytes = *Bytes;
		}

		auto TearDown() -> void override
		{
			if (Host)
			{
				Host->Shutdown();
				Toolkit.reset();
				Host.reset();
				Harness.Shutdown();
			}
			FMaterialFunctionDocumentTests::TearDown();
		}

		auto ExpectFileUnchanged() const -> void
		{
			const auto Data = FindPackageExact(Path);
			ASSERT_TRUE(Data);
			const auto Bytes = FFileHelper::LoadFileToArray(Data->PhysicalPath);
			ASSERT_TRUE(Bytes);
			EXPECT_EQ(*Bytes, SavedBytes);
		}

		auto AddConstant() -> void
		{
			auto Native = std::dynamic_pointer_cast<FMonaAssetEditorToolkit>(Toolkit);
			ASSERT_TRUE(Native);
			FMonaWidgetRoot Root;
			ASSERT_TRUE(Root.SetSurface({1280, 800}, 1));
			ASSERT_TRUE(Root.SetContent(Native->GetWorkspaceContent()));
			Native->Tick(0.f);
			Root.Update();
			ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {560, 440}}));
			ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {560, 440}}));
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Num1}));
			Native->Tick(0.f);
			Root.Update();
			ASSERT_TRUE(Toolkit->IsAssetDirty(*Source));
			ASSERT_FALSE(Source->GetPackage()->IsDirty());
		}

		FByteBuffer SavedBytes;
		FMaterialEditorModule Module;
		FModuleTestHarness Harness{"MaterialEditor"};
		std::unique_ptr<Testing::FScopedAssetEditorTestHost> Host;
		std::shared_ptr<FAssetEditorToolkit> Toolkit;
	};
}

TEST_F(FMaterialFunctionDocumentTests, PreviewFallsBackByDisplayOrderAndKeepsTheFallbackOnUndo)
{
	FMaterialFunctionEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, Error)) << Error;
	FScopedOfflinePreparation Offline;
	Tests::FTestEditorTransactorOwner Transactions;
	ASSERT_TRUE(Session.Preview.Initialize(*Session.Function(), "OutputFallback"));
	const auto& Signature = Session.Function()->GetFunctionSignature();
	const FGuid Original = Signature.Outputs.front().Id;
	const auto* Input = Testing::FindFunctionTerminal<DMaterialExpressionFunctionInput>(*Session.Graph, Signature.Inputs.front().Id);
	ASSERT_NE(Input, nullptr);
	const auto InputNode = Input->GetView().Node.Id;
	const FMaterialFunctionPort Selected{.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::MaterialAttributes,
		.Name = "Selected", .DisplayOrder = -20};
	const FMaterialFunctionPort Fallback{.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::MaterialAttributes,
		.Name = "Fallback", .DisplayOrder = -10};
	ASSERT_TRUE(Session.Graph->AddPort(true, Selected, {InputNode}, 400, 100, false));
	ASSERT_TRUE(Session.Graph->AddPort(true, Fallback, {InputNode}, 400, 200, false));
	Session.Preview.Refresh();
	EXPECT_EQ(Session.Preview.GetOutput(), Original);
	ASSERT_TRUE(Session.Preview.SelectOutput(Selected.Id));
	Session.Preview.Refresh();
	ASSERT_EQ(Session.Preview.GetOutput(), Selected.Id);
	ASSERT_TRUE(Session.Graph->RemovePort(true, Selected.Id));
	Session.Preview.Refresh();
	EXPECT_EQ(Session.Preview.GetOutput(), Fallback.Id);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_TRUE(std::ranges::contains(Session.Function()->GetFunctionSignature().Outputs, Selected.Id, &FMaterialFunctionPort::Id));
	Session.Preview.Refresh();
	EXPECT_EQ(Session.Preview.GetOutput(), Fallback.Id);
}

TEST_F(FMaterialFunctionDocumentTests, OpeningWorkingCopyPreservesMissingNestedCallBinding)
{
	TStrongObjectPtr<DMaterialFunction> Callee(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Source));
	const auto Node = Graph->InsertFunctionCall(*Callee, 100, 200, false);
	ASSERT_TRUE(Node);
	auto* OriginalCall = Cast<DMaterialExpressionFunctionCall>(Node->GetMaterialExpression());
	ASSERT_TRUE(OriginalCall);
	ASSERT_FALSE(OriginalCall->FunctionInputs.empty());
	OriginalCall->FunctionInputs.clear();
	const FGuid CallId = OriginalCall->Id;

	FMaterialFunctionEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, Error)) << Error;
	auto* CopiedNode = Session.Graph->FindNode(CallId);
	ASSERT_TRUE(CopiedNode);
	auto* CopiedCall = Cast<DMaterialExpressionFunctionCall>(CopiedNode->GetMaterialExpression());
	ASSERT_TRUE(CopiedCall);
	EXPECT_TRUE(CopiedCall->FunctionInputs.empty());
	EXPECT_GE(CopiedCall->FindOutputBindingIndex(Callee->GetFunctionSignature().Outputs.front().Id), 0);
	EXPECT_EQ(CopiedCall->GetOuter(), Session.Function());
	EXPECT_FALSE(Session.HasUnappliedChanges());
}

TEST_F(FMaterialFunctionDocumentTests, ApplyAllowsAnUnboundInputOnADisconnectedCall)
{
	TStrongObjectPtr<DMaterialFunction> Dependency(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Nested(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialGraph> SourceGraph(DMaterialGraph::Create(*Source));
	ASSERT_TRUE(SourceGraph->InsertFunctionCall(*Dependency, 100, 200, false));
	FMaterialFunctionEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, Error)) << Error;
	TStrongObjectPtr<DMaterialGraph> NestedGraph(DMaterialGraph::Create(*Nested));
	auto Required = Testing::FunctionPort(90, EMaterialProgramValueType::Float, "Required value");
	ASSERT_TRUE(NestedGraph->AddPort(false, Required, {}, 0, 0, false));
	TStrongObjectPtr<DMaterialGraph> DependencyGraph(DMaterialGraph::Create(*Dependency));
	ASSERT_TRUE(DependencyGraph->InsertFunctionCall(*Nested, 100, 200, false));

	const auto* Expression = Source->GetExpressionCollection().Expressions.front().Get();
	const auto StateId = Source->GetStateId();
	const auto InitialName = Source->GetFunctionSignature().Outputs.front().Name;
	const FMaterialFunctionPresentation Layout{.Nodes = {{Expression->Id, 120, -70, "Moved input"}}};
	ASSERT_TRUE(Session.Function()->SetFunctionPresentation(Layout));
	ASSERT_TRUE(Session.Publish(Error)) << Error;
	EXPECT_EQ(Source->GetFunctionPresentation(), Layout);
	EXPECT_EQ(Source->GetExpressionCollection().Expressions.front().Get(), Expression);
	EXPECT_EQ(Source->GetStateId(), StateId);
	EXPECT_FALSE(Session.HasUnappliedChanges());

	ASSERT_TRUE(Rename(*Session.Function(), "Semantic change"));
	ASSERT_TRUE(Session.Publish(Error)) << Error;
	EXPECT_NE(Source->GetFunctionSignature().Outputs.front().Name, InitialName);
	EXPECT_FALSE(Session.HasUnappliedChanges());
}

TEST_F(FMaterialFunctionDocumentTests, ParameterRenameStaysLocalUntilApplyAndPreservesCallBindings)
{
	const auto Id = FGuid::NewGuid();
	ASSERT_TRUE(Testing::SetSurfaceWeight(*Source, Id, .25f));
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	TStrongObjectPtr<DMaterial> Caller(NewObject<DMaterial>());
	auto Call = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
	ASSERT_TRUE(Call->SetMaterialFunction(Source.Get()));
	const auto Port = Source->GetFunctionSignature().Outputs.front().Id;
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Call.Get(), 0, Port};
	ASSERT_TRUE(Caller->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Call.Get()}, Outputs));
	FMaterialFunctionEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, Error)) << Error;
	Tests::FTestEditorTransactorOwner Transactions;
	auto* Weight = Cast<DMaterialExpressionScalarParameter>(Session.Function()->GetExpressionCollection().Expressions.front().Get());
	ASSERT_TRUE(Weight);
	auto Draft = Testing::MakeGraphExpression<DMaterialExpressionScalarParameter>();
	Draft->Id = Weight->Id;
	Draft->Metadata = Weight->Metadata;
	Draft->DefaultValue = .875f;
	ASSERT_TRUE(Session.Graph->ReplaceExpression(*Draft));
	EXPECT_FLOAT_EQ(Caller->FindParameterDefinition(EMaterialParameterType::Scalar, "Weight")->Value.GetScalar(), .25f);
	EXPECT_FALSE(Source->GetPackage()->IsDirty());
	ASSERT_TRUE(Session.Publish(Error)) << Error;
	ASSERT_TRUE(Caller->FindParameterDefinition(EMaterialParameterType::Scalar, "Weight"));
	EXPECT_FLOAT_EQ(Caller->FindParameterDefinition(EMaterialParameterType::Scalar, "Weight")->Value.GetScalar(), .875f);
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	ASSERT_TRUE(MaterialEditing::RenameParameter(*Session.Function(), Id, "BlendWeight"));
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_TRUE(Session.HasUnappliedChanges());
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_TRUE(Session.HasUnappliedChanges());
	EXPECT_FALSE(Source->GetPackage()->IsDirty());
	ASSERT_TRUE(Caller->FindParameterDefinition(EMaterialParameterType::Scalar, "Weight"));
	ASSERT_TRUE(Session.Publish(Error)) << Error;
	ASSERT_TRUE(Caller->FindParameterDefinition(EMaterialParameterType::Scalar, "BlendWeight"));
	EXPECT_EQ(Caller->FindParameterDefinition(EMaterialParameterType::Scalar, "BlendWeight")->Id, Id);
	EXPECT_TRUE(Source->GetFunctionSignature().Inputs.empty());
	EXPECT_EQ(Source->GetFunctionSignature().Outputs.front().Id, Port);
	EXPECT_TRUE(Caller->CaptureRootInputs().Get(EMaterialProperty::MP_Roughness).Connection.IsConnected());
	FMaterialFunctionEditingSession Reopened;
	ASSERT_TRUE(Reopened.Initialize(*Source, Error)) << Error;
	const auto* Restored = Cast<DMaterialExpressionScalarParameter>(Reopened.Function()->GetExpressionCollection().Expressions.front().Get());
	ASSERT_TRUE(Restored);
	EXPECT_EQ(Restored->Metadata.Name, FName("BlendWeight"));
	EXPECT_FLOAT_EQ(Restored->DefaultValue, .875f);
}

TEST_F(FMaterialFunctionDocumentTests, WorkingEditsAndHistoryStayIsolatedUntilApply)
{
	FMaterialFunctionEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, Error)) << Error;
	Tests::FTestEditorTransactorOwner Transactions;
	auto* Working = Session.Function();
	ASSERT_NE(Working, Source.Get());
	EXPECT_NE(Working->GetPackage(), Source->GetPackage());
	const auto Initial = Source->GetFunctionSignature().Outputs.front();
	auto* Terminal = Testing::FindFunctionTerminal<DMaterialExpressionFunctionOutput>(*Session.Graph, Initial.Id);
	ASSERT_NE(Terminal, nullptr);
	const auto SourceState = Source->GetStateId();
	auto Edited = Initial;
	Edited.Name = "Edited output";
	++Edited.DisplayOrder;
	ASSERT_TRUE(Terminal->SetFunctionPort(Edited));
	EXPECT_EQ(Initial, Source->GetFunctionSignature().Outputs.front());
	EXPECT_FALSE(Source->GetPackage()->IsDirty());
	EXPECT_EQ(Edited, Working->GetFunctionSignature().Outputs.front());
	EXPECT_EQ(Source->GetStateId(), SourceState);
	ASSERT_TRUE(Transactions->CanUndo());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Initial, Working->GetFunctionSignature().Outputs.front());
	EXPECT_TRUE(Session.HasUnappliedChanges());
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Edited, Working->GetFunctionSignature().Outputs.front());
	EXPECT_EQ(Initial, Source->GetFunctionSignature().Outputs.front());
	EXPECT_FALSE(Source->GetPackage()->IsDirty());
	EXPECT_TRUE(Session.HasUnappliedChanges());
	EXPECT_EQ(Source->GetStateId(), SourceState);
	ASSERT_TRUE(Session.Publish(Error)) << Error;
	EXPECT_EQ(Edited, Source->GetFunctionSignature().Outputs.front());
	EXPECT_TRUE(Source->GetPackage()->IsDirty());
	EXPECT_FALSE(Session.HasUnappliedChanges());
	EXPECT_NE(Source->GetStateId(), SourceState);
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Initial, Working->GetFunctionSignature().Outputs.front());
	EXPECT_EQ(Edited, Source->GetFunctionSignature().Outputs.front());
	ASSERT_TRUE(Session.HasUnappliedChanges());
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_TRUE(Session.HasUnappliedChanges());
}

TEST_F(FMaterialFunctionDocumentTests, SeparateDraftsCannotOverwriteAppliedSourceChanges)
{
	FMaterialFunctionEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, Error)) << Error;
	FMaterialFunctionEditingSession OtherDocument;
	ASSERT_TRUE(OtherDocument.Initialize(*Source, Error)) << Error;
	const auto Initial = Source->GetFunctionSignature().Outputs.front().Name;
	ASSERT_TRUE(Rename(*Session.Function(), "First role"));
	EXPECT_EQ(Initial, OtherDocument.Function()->GetFunctionSignature().Outputs.front().Name);
	EXPECT_EQ(Initial, Source->GetFunctionSignature().Outputs.front().Name);
	// Saving the original package cannot include the isolated draft.
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	EXPECT_EQ(Initial, Source->GetFunctionSignature().Outputs.front().Name);
	ASSERT_TRUE(Session.Publish(Error)) << Error;
	ASSERT_TRUE(Rename(*OtherDocument.Function(), "Second role"));
	EXPECT_FALSE(OtherDocument.Publish(Error));
	EXPECT_NE(Error.find("changed outside"), std::string::npos);
	EXPECT_EQ("First role", Source->GetFunctionSignature().Outputs.front().Name);
	EXPECT_EQ("Second role", OtherDocument.Function()->GetFunctionSignature().Outputs.front().Name);
}

TEST_F(FMaterialFunctionDocumentTests, ApplyRejectsProspectiveSourceRecursionWithoutMutation)
{
	FMaterialFunctionEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, Error)) << Error;
	const auto Initial = Source->GetFunctionSignature().Outputs.front().Name;
	ASSERT_TRUE(Rename(*Session.Function(), "Recursive draft"));
	ASSERT_TRUE(Session.Graph->InsertFunctionCall(*Source, 0, 100, false));
	EXPECT_FALSE(Session.Publish(Error));
	EXPECT_NE(Error.find("non-recursive"), std::string::npos);
	EXPECT_EQ(Initial, Source->GetFunctionSignature().Outputs.front().Name);
	EXPECT_FALSE(Source->GetPackage()->IsDirty());
	EXPECT_TRUE(Session.HasUnappliedChanges());
}

TEST_F(FMaterialFunctionDocumentTests, ApplyRejectsReentrantPublicationFromDependencyNotifications)
{
	FMaterialFunctionEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, Error)) << Error;
	ASSERT_TRUE(Rename(*Session.Function(), "Published once"));
	FMaterialFunctionEditingSession Other;
	ASSERT_TRUE(Other.Initialize(*Source, Error)) << Error;
	ASSERT_TRUE(Rename(*Other.Function(), "Competing draft"));
	bool bReentrantSucceeded = true;
	bool Notified = false;
	const auto Handle = GetMaterialFunctionChangedEvent().AddLambda([&](const DMaterialFunctionInterface& Changed) {
		if (&Changed != Source.Get()) return;
		Notified = true;
		std::string ReentrantError;
		bReentrantSucceeded = Session.Publish(ReentrantError);
		EXPECT_FALSE(Other.Publish(ReentrantError));
	});
	const bool Applied = Session.Publish(Error);
	GetMaterialFunctionChangedEvent().Remove(Handle);
	ASSERT_TRUE(Applied) << Error;
	EXPECT_TRUE(Notified);
	EXPECT_FALSE(bReentrantSucceeded);
	EXPECT_EQ("Published once", Source->GetFunctionSignature().Outputs.front().Name);
}

TEST_F(FMaterialFunctionDocumentTests, RelocationKeepsTheDraftAndPublishesToTheRenamedSource)
{
	FMaterialFunctionEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, Error)) << Error;
	auto* Working = Session.Function();
	ASSERT_TRUE(Rename(*Working, "Draft across relocation"));
	const auto PackageName = Source->GetPackage()->GetPackagePath();
	FPackagePath Destination;
	ASSERT_TRUE(FPackagePath::TryCreate(PackageName + "Moved", Destination));
	const auto Text = Destination.ToString();
	const FAssetRenameData Data{TWeakObjectPtr<DObject>(Source.Get()), Text.substr(0, Text.find_last_of('/')), Destination.GetPackageName()};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Data, 1}));
	EXPECT_EQ(Destination.ToString(), Session.GetSource()->GetPackage()->GetPackagePath());
	ASSERT_TRUE(Session.Publish(Error)) << Error;
	EXPECT_EQ("Draft across relocation", Source->GetFunctionSignature().Outputs.front().Name);
}

TEST_F(FMaterialFunctionEditorTests, DiscardedDraftHistoryCannotChangeTheReopenedFunction)
{
	const auto Before = Source->GetExpressionCollection().Expressions.size();
	ASSERT_NO_FATAL_FAILURE(AddConstant());
	ASSERT_TRUE(Toolkit->DiscardAsset(*Source));
	ASSERT_TRUE(Toolkit->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
	Toolkit.reset();
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_TRUE(Host->Open(Source->GetObjectPath(), Source->GetClass()->GetQualifiedName().ToString()));
	Toolkit = Host->GetAssetEditorSubsystem()->GetActiveAssetToolkit();
	ASSERT_TRUE(Toolkit);
	ASSERT_TRUE(Toolkit->Undo());
	EXPECT_FALSE(Toolkit->IsAssetDirty(*Source));
	ASSERT_TRUE(Toolkit->Redo());
	EXPECT_FALSE(Toolkit->IsAssetDirty(*Source));
	EXPECT_EQ(Source->GetExpressionCollection().Expressions.size(), Before);
}

TEST_F(FMaterialFunctionEditorTests, SaveRejectsReentrantDiscardCloseAndUndo)
{
	const auto Before = Source->GetExpressionCollection().Expressions.size();
	ASSERT_NO_FATAL_FAILURE(AddConstant());
	bool Notified = false;
	const auto Handle = GetMaterialFunctionChangedEvent().AddLambda([&](const DMaterialFunctionInterface& Changed) {
		if (&Changed != Source.Get()) return;
		Notified = true;
		EXPECT_FALSE(Toolkit->DiscardAsset(*Source));
		EXPECT_FALSE(Toolkit->RequestCloseAsset(*Source));
		EXPECT_FALSE(Toolkit->Undo());
	});
	const bool Saved = Toolkit->SaveAsset(*Source);
	GetMaterialFunctionChangedEvent().Remove(Handle);
	ASSERT_TRUE(Saved);
	EXPECT_TRUE(Notified);
	EXPECT_EQ(Source->GetExpressionCollection().Expressions.size(), Before + 1);
	EXPECT_FALSE(Source->GetPackage()->IsDirty());
	EXPECT_FALSE(Toolkit->IsAssetDirty(*Source));
}

TEST_F(FMaterialFunctionEditorTests, ForcedCloseDuringPublicationSkipsDiskSave)
{
	ASSERT_NO_FATAL_FAILURE(AddConstant());
	bool Notified = false;
	const auto Handle = GetMaterialFunctionChangedEvent().AddLambda([&](const DMaterialFunctionInterface& Changed) {
		if (&Changed != Source.Get()) return;
		Notified = true;
		FToolkitManager::Get().CloseToolkit(*Toolkit);
		EXPECT_TRUE(Toolkit->IsClosed());
		CollectGarbage(Durin::EObjectFlags::Standalone);
	});
	const bool Saved = Toolkit->SaveAsset(*Source);
	GetMaterialFunctionChangedEvent().Remove(Handle);
	EXPECT_FALSE(Saved);
	EXPECT_TRUE(Notified);
	EXPECT_TRUE(Source->GetPackage()->IsDirty());
	ExpectFileUnchanged();
	EXPECT_EQ(nullptr, Toolkit->GetOwningAssetEditor());
	EXPECT_TRUE(Host->GetAssetEditorSubsystem()->GetEditor()->GetTransactor()->CanUndo());
}

TEST_F(FMaterialFunctionDocumentTests, PublicationKeepsNewDraftEditsFromNotificationCallbacks)
{
	FMaterialFunctionEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, Error)) << Error;
	ASSERT_TRUE(Rename(*Session.Function(), "Published"));
	const auto Handle = GetMaterialFunctionChangedEvent().AddLambda([&](const DMaterialFunctionInterface& Changed) {
		if (&Changed == Source.Get()) EXPECT_TRUE(Rename(*Session.Function(), "Newer draft"));
	});
	const bool Applied = Session.Publish(Error);
	GetMaterialFunctionChangedEvent().Remove(Handle);
	ASSERT_TRUE(Applied) << Error;
	EXPECT_EQ("Published", Source->GetFunctionSignature().Outputs.front().Name);
	EXPECT_EQ("Newer draft", Session.Function()->GetFunctionSignature().Outputs.front().Name);
	EXPECT_TRUE(Session.HasUnappliedChanges());
	ASSERT_TRUE(Session.Publish(Error)) << Error;
	EXPECT_EQ("Newer draft", Source->GetFunctionSignature().Outputs.front().Name);
	EXPECT_FALSE(Session.HasUnappliedChanges());
	EXPECT_TRUE(Source->GetPackage()->IsDirty());
}

TEST_F(FMaterialFunctionEditorTests, ExplicitReloadRejectsDirtyDraftAndRebasesCleanDocument)
{
	const auto Initial = Source->GetFunctionSignature().Outputs.front().Name;
	ASSERT_NO_FATAL_FAILURE(AddConstant());
	auto Reload = [&] {
		auto* Previous = Source->GetPackage();
		FPackageReloadRequest Request{.Packages = {Previous}};
		EXPECT_TRUE(Host->GetAssetEditorSubsystem()->GetEditor()->PreparePackageReload(Request));
		Source.Reset();
		const auto Result = ReloadPackages(Request).Wait();
		Source.Reset(Cast<DMaterialFunction>(Toolkit->GetActiveAsset()));
		return Result;
	};
	EXPECT_FALSE(Reload().Succeeded());
	ASSERT_TRUE(Source);
	EXPECT_TRUE(Toolkit->IsAssetDirty(*Source));
	ASSERT_TRUE(Toolkit->DiscardAsset(*Source));
	ASSERT_FALSE(Toolkit->IsAssetDirty(*Source));
	ASSERT_TRUE(Rename(*Source, "Unsaved change"));
	ASSERT_NE(Initial, Source->GetFunctionSignature().Outputs.front().Name);
	const auto Result = Reload();
	ASSERT_TRUE(Result.Succeeded()) << (Result.Diagnostics.empty() ? "" : FormatPackageReloadDiagnostic(Result.Diagnostics.front()));
	ASSERT_TRUE(Source);
	EXPECT_EQ(Initial, Source->GetFunctionSignature().Outputs.front().Name);
	EXPECT_FALSE(Toolkit->IsAssetDirty(*Source));
}

TEST_F(FMaterialFunctionEditorTests, ReloadAdmissionRejectsPublicationAndChangesAfterPreparation)
{
	TStrongObjectPtr<DMaterialFunction> Replacement(NewObject<DMaterialFunction>(Source->GetPackage(), "ReloadReplacement", EObjectFlags::Transient));
	FObjectReplacementMap Map;
	const std::array Entries{
		FObjectReplacementMap::FEntry{.Previous = Source.Get(), .Replacement = Replacement.Get()}};
	ASSERT_TRUE(Map.BuildFromObjects(Entries));
	auto Participant = Toolkit->CreateReloadParticipant();
	ASSERT_TRUE(Participant->Prepare(Map));
	ASSERT_TRUE(Participant->Validate());
	ASSERT_TRUE(Rename(*Replacement, "Replacement changed after prepare"));
	EXPECT_FALSE(Participant->Validate());
	ASSERT_TRUE(Participant->Prepare(Map));
	ASSERT_TRUE(Participant->Validate());
	ASSERT_NO_FATAL_FAILURE(AddConstant());
	EXPECT_FALSE(Participant->Validate());
	Participant->Abort();
	bool Notified = false;
	const auto Handle = GetMaterialFunctionChangedEvent().AddLambda([&](const DMaterialFunctionInterface& Changed) {
		if (&Changed != Source.Get()) return;
		Notified = true;
		auto Reentrant = Toolkit->CreateReloadParticipant();
		const auto Prepared = Reentrant->Prepare(Map);
		EXPECT_FALSE(Prepared.has_value());
		if (!Prepared) EXPECT_EQ(EObjectReplacementError::Busy, Prepared.error().Code);
		Reentrant->Abort();
	});
	const bool Saved = Toolkit->SaveAsset(*Source);
	GetMaterialFunctionChangedEvent().Remove(Handle);
	ASSERT_TRUE(Saved);
	EXPECT_TRUE(Notified);
}

TEST(FMaterialFunctionPreviewTests, PreviewOnlyExpandsCallsNeededByTheSelectedOutput)
{
	using namespace Durin;
	using namespace Durin::MaterialEditor;
	FScopedOfflinePreparation Offline;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterial> Preview(NewObject<DMaterial>(DMaterial::StaticClass(), GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	auto Input = Testing::MakeGraphExpression<DMaterialExpressionFunctionInput>();
	Input->Port = Testing::FunctionPort(1, EMaterialProgramValueType::Float, "Value");
	auto Valid = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>();
	Valid->Port = Testing::FunctionPort(2, Input->Port.Type, "Valid");
	Valid->Source = {Input.Get()};
	auto Missing = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
	Missing->FunctionOutputs.push_back({FGuid::NewGuid(), Input->Port.Type});
	auto Broken = Testing::MakeGraphExpression<DMaterialExpressionFunctionOutput>();
	Broken->Port = Testing::FunctionPort(3, Input->Port.Type, "Broken");
	Broken->Source = {Missing.Get()};
	ASSERT_TRUE(Function->SetFunctionExpressions(std::array<DMaterialExpression*, 4>{Input.Get(), Valid.Get(), Missing.Get(), Broken.Get()}));
	ASSERT_TRUE(Preview->SetFunctionPreview(*Function, Valid->Port.Id));
	ASSERT_TRUE(RequestMaterialRecompile(*Preview));
	ASSERT_TRUE(Preview->SetFunctionPreview(*Function, Broken->Port.Id));
	EXPECT_FALSE(RequestMaterialRecompile(*Preview));
	ASSERT_FALSE(Preview->GetMaterialResourceDiagnostics().empty());
	EXPECT_EQ(Preview->GetMaterialResourceDiagnostics().front().NodeId, Missing->Id);
}

TEST_F(FMaterialFunctionDocumentTests, PreviewRecompilesTheSelectedOutputAfterNestedDefaultEdits)
{
	FScopedOfflinePreparation Offline;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DMaterialFunction> Leaf(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Wrapper(NewObject<DMaterialFunction>());
	ASSERT_TRUE(Testing::SetSurfaceWeight(*Leaf, FGuid::NewGuid(), .25f));
	// Give each output the scalar type before wiring the nested calls.
	ASSERT_TRUE(Testing::SetSurfaceWeight(*Wrapper, FGuid::NewGuid(), 0.f));
	ASSERT_TRUE(Testing::SetSurfaceCall(*Wrapper, Leaf.Get()));
	ASSERT_TRUE(Testing::SetSurfaceWeight(*Source, FGuid::NewGuid(), 0.f));
	ASSERT_TRUE(Testing::SetSurfaceCall(*Source, Wrapper.Get()));

	FMaterialFunctionEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, Error)) << Error;
	auto& Preview = Session.Preview;
	ASSERT_TRUE(Preview.Initialize(*Session.Function(), "NestedDefaults"));
	Preview.Refresh();
	auto* Material = Preview.GetMaterial();
	ASSERT_TRUE(Material);
	const auto Original = Material->GetGameThreadShaderMap();
	ASSERT_TRUE(Original);
	const auto Selected = Preview.GetOutput();
	auto Layout = Leaf->GetFunctionPresentation();
	Layout.Nodes.push_back({Leaf->GetExpressionCollection().Expressions.front()->Id, 55, 44});
	ASSERT_TRUE(Leaf->SetFunctionPresentation(Layout));
	TStrongObjectPtr<DMaterialFunction> Other(NewObject<DMaterialFunction>());
	ASSERT_TRUE(Testing::SetSurfaceWeight(*Other, FGuid::NewGuid(), .75f));
	Preview.Refresh();
	EXPECT_EQ(Material->GetGameThreadShaderMap(), Original);

	auto* Weight = Cast<DMaterialExpressionScalarParameter>(Leaf->GetExpressionCollection().Expressions.front().Get());
	ASSERT_TRUE(Weight);
	ASSERT_TRUE(Weight->SetParameterValue("Weight", FMaterialParameterMetadata{.Value = FMaterialParameterValue::MakeScalar(.5f)},
		EMaterialExpressionSetParameterValueFlags::SendPostEditChangeProperty));
	Preview.Refresh();
	EXPECT_EQ(Preview.GetOutput(), Selected);
	ASSERT_TRUE(Material->GetGameThreadShaderMap());
	EXPECT_NE(Material->GetGameThreadShaderMap()->GetShaderMapId(), Original->GetShaderMapId());
	ASSERT_EQ(Material->GetParameterDefinitions().size(), 1u);
	EXPECT_FLOAT_EQ(Material->GetParameterDefinitions().front().Value.GetScalar(), .5f);

	const auto CheckInput = [&](FName Name) {
		Preview.Refresh();
		const auto Map = Material->GetGameThreadShaderMap();
		ASSERT_TRUE(Map);
		EXPECT_TRUE(Map->FindParameterInput(EMaterialParameterType::Scalar, {.Name = Name}));
	};
	ASSERT_TRUE(MaterialEditing::RenameParameter(*Leaf, Weight->Metadata.Id, "BlendWeight"));
	CheckInput("BlendWeight");
	ASSERT_TRUE(History->Undo());
	CheckInput("Weight");
	ASSERT_TRUE(History->Redo());
	CheckInput("BlendWeight");
	EXPECT_FALSE(Session.HasUnappliedChanges());
}
