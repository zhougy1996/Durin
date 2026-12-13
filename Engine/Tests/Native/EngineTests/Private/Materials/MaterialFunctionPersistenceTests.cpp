#include "NativePropertyControlTestSupport.h"
#include "MaterialProxyTestAccess.h"
#include "MaterialResourceTestSupport.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Editor/AssetEditorTestHost.h"
#include "Editor/AssetEditorTestQueries.h"
#include "Misc/UnifiedError.h"
#include "Misc/FileHelper.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "FunctionPortTestFixture.h"
#include "MaterialGraph.h"
#include "MaterialFunctionTestSupport.h"
#include "Toolkits/ToolkitManager.h"
#include "Asset/PackageReload.h"
#include "Asset/Load.h"
#include "Asset/AssetCompilingManager.h"
#include "AssetRegistry/Catalog.h"
#include "Materials/MaterialExpressionEditing.h"

namespace Durin::MaterialEditor
{
	struct FMaterialFunctionPreviewTestAccess
	{
		static auto GetMaterial(const FMaterialFunctionPreviewController& Preview) -> DMaterial*
		{ return Preview.Material.Get(); }
		static auto GetViewport(const FMaterialFunctionPreviewController& Preview) -> std::weak_ptr<FMaterialPreview>
		{ return Preview.Viewport; }
	};
}

TEST(FMaterialFunctionPersistenceTests, WorkspaceSavesAndReloadsFunctionsAcrossOpenDocuments)
{
	using namespace Durin;
	using namespace Durin;
	using namespace Durin::MaterialEditor;
	InitializeDObjectSystem();
	const auto Root = Testing::CreateTestFixtureDirectory("FunctionWorkspace");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/FunctionWorkspace/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid());
	ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath FirstPath, SecondPath;
	ASSERT_TRUE(FPackagePath::TryCreate("/FunctionWorkspace/First", FirstPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/FunctionWorkspace/Second", SecondPath));
	DMaterialFunction* First = nullptr;
	DMaterialFunction* Second = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(FirstPath, First));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(SecondPath, Second));
	auto TerminalIds = [](const DMaterialFunction& Function) {
		const auto& Signature = Function.GetFunctionSignature();
		const auto& Nodes = Function.GetExpressionCollection().Expressions;
		return std::array{Signature.Inputs.at(0).Id, Signature.Outputs.at(0).Id,
			Nodes.at(0)->Id, Nodes.at(1)->Id};
	};
	const auto FirstIds = TerminalIds(*First);
	std::unordered_set<FGuid> UniqueIds;
	for (const auto& Ids : {FirstIds, TerminalIds(*Second)})
		for (const auto& Id : Ids)
		{
			EXPECT_TRUE(Id.IsValid());
			EXPECT_TRUE(UniqueIds.insert(Id).second);
		}
	ASSERT_TRUE(DMaterialGraph::Create(*Second)->InsertFunctionCall(*First, 0, 300, false));
	ASSERT_TRUE(SavePackage(First->GetPackage()));
	ASSERT_TRUE(SavePackage(Second->GetPackage()));
	FMaterialEditorModule Module;
	FModuleTestHarness Harness("MaterialEditor");
	Harness.Start(Module);
	Testing::FScopedAssetEditorTestHost TestHost;
	ASSERT_NE(nullptr, TestHost.GetAssetEditorSubsystem());
	const auto Class = DMaterialFunction::StaticClass()->GetQualifiedName().ToString();
	const auto Resource = First->GetObjectPath();
	ASSERT_TRUE(TestHost.Open(Resource, Class));
	ASSERT_TRUE(TestHost.Open(Resource, Class));
	ASSERT_EQ(Durin::Testing::GetReflectedEditors(TestHost.GetAssetEditorSubsystem()).size(), 1u);
	auto* FirstEditor = Durin::Testing::GetReflectedEditors(TestHost.GetAssetEditorSubsystem()).front().Get();
	ASSERT_TRUE(TestHost.Open(Second->GetObjectPath(), Class));
	ASSERT_EQ(Durin::Testing::GetReflectedEditors(TestHost.GetAssetEditorSubsystem()).size(), 2u);
	auto Workspace = FirstEditor->GetToolkit();
	ASSERT_TRUE(Workspace);
	auto* Working = FMaterialFunctionEditorTestAccess::GetFunctionSession(*Workspace, Resource).Function();
	ASSERT_NE(First, Working);
	auto& Session = FMaterialFunctionEditorTestAccess::GetFunctionSession(*Workspace, Resource);
	const auto OutputId = Working->GetFunctionSignature().Outputs.front().Id;
	auto* OutputNode = Testing::FindFunctionTerminal<DMaterialExpressionFunctionOutput>(*Session.Graph, OutputId);
	ASSERT_TRUE(OutputNode);
	ASSERT_TRUE(OutputNode->OnRenameNode("Saved Surface", false));
	EXPECT_TRUE(Workspace->IsAssetDirty(*First));
	EXPECT_FALSE(Workspace->RequestCloseAsset(*First));
	const auto Prompt = Workspace->GetPendingClosePrompt();
	ASSERT_TRUE(Prompt);
	EXPECT_TRUE(Workspace->ResolvePendingClose(Prompt->RequestId, EAssetEditorCloseResponse::Cancel));
	EXPECT_NE(First->GetFunctionSignature().Outputs[0].Name, "Saved Surface");
	std::string ApplyError;
	ASSERT_TRUE(FMaterialFunctionEditorTestAccess::GetFunctionSession(*Workspace, Resource).Publish(ApplyError)) << ApplyError;
	EXPECT_TRUE(First->GetPackage()->IsDirty());
	ASSERT_TRUE(Workspace->SaveAsset(*First));
	EXPECT_FALSE(Workspace->IsAssetDirty(*First));
	const auto CopiedCallId = GetFunctionCalls(*Second)[0]->Id;

	TStrongObjectPtr<DMaterialGraph> SecondEditorGraph(DMaterialGraph::Create(*Second));
	auto Clipboard = SecondEditorGraph->CopySelection(std::span(&CopiedCallId, 1));
	ASSERT_TRUE(Clipboard);
	FMaterialFunctionPreviewInvalidation PreviewInvalidation;
	PreviewInvalidation.SetFunction(Second);
	EXPECT_TRUE(PreviewInvalidation.ConsumeRefreshRequest());
	OutputNode = Testing::FindFunctionTerminal<DMaterialExpressionFunctionOutput>(*Session.Graph, OutputId);
	ASSERT_TRUE(OutputNode);
	ASSERT_TRUE(OutputNode->OnRenameNode("Discarded Surface", false));
	EXPECT_FALSE(PreviewInvalidation.ConsumeRefreshRequest());
	const bool Discarded = Workspace->DiscardAsset(*First);
	if (!Discarded)
	{
		const auto Error = Workspace->GetLastOperationError();
		TestHost.Shutdown(); Workspace.reset(); Harness.Shutdown();
		FAIL() << Error;
	}
	DMaterialFunction* Reloaded = nullptr;
	{
		auto LoadedValue = LoadObject<DMaterialFunction>(Testing::MakePackageLeafAssetObjectPathForTests(FirstPath), Durin::EObjectLoadFlags::NoWarn);
		Reloaded = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	ASSERT_NE(Reloaded, nullptr);
	EXPECT_EQ(TerminalIds(*Reloaded), FirstIds);
	EXPECT_EQ(Reloaded->GetFunctionSignature().Outputs[0].Name, "Saved Surface");
	EXPECT_EQ(GetFunctionCalls(*Second)[0]->Function.Get(), Reloaded);
	EXPECT_FALSE(PreviewInvalidation.ConsumeRefreshRequest());
	const auto Pasted = SecondEditorGraph->Paste(*Clipboard, 300, 300, false);
	EXPECT_FALSE(Pasted.empty());
	EXPECT_EQ(GetFunctionCalls(*Second).back()->Function.Get(), Reloaded);
	EXPECT_FALSE(Workspace->IsAssetDirty(*First));
	TestHost.Shutdown(); Workspace.reset();
	Harness.Shutdown();
}

namespace
{
	using namespace Durin;
	using namespace Durin::MaterialEditor;
	class FMaterialFunctionDocumentTests : public testing::Test
	{
	protected:
		auto SetUp() -> void override
		{
			InitializeDObjectSystem();
			Testing::RegisterMountPointForTests("/FunctionSessions/", (Testing::GetTestWorkDirectory() / "FunctionSessions").generic_string() + "/");
			FPackagePath Path;
			ASSERT_TRUE(FPackagePath::TryCreate("/FunctionSessions/" + FGuid::NewGuid().ToString(), Path));
			DMaterialFunction* Value = nullptr;
			ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Value));
			Source = Value;
			ASSERT_TRUE(SavePackage(Source->GetPackage()));
			Harness = std::make_unique<FModuleTestHarness>("MaterialEditor");
			Harness->Start(Module);
			Host = std::make_unique<Testing::FScopedAssetEditorTestHost>();
			Resource = Source->GetObjectPath();
			ASSERT_TRUE(Host->Open(Resource, Source->GetClass()->GetQualifiedName().ToString()));
			Toolkit = Host->GetAssetEditorSubsystem()->GetActiveAssetToolkit();
			ASSERT_TRUE(Toolkit);
		}
		auto TearDown() -> void override
		{
			if (Host) Host->Shutdown();
			Toolkit.reset();
			Host.reset();
			if (Harness) Harness->Shutdown();
			if (Source) MarkObjectHierarchyAsGarbage(Source->GetPackage());
			Source.Reset();
			CollectGarbage(Durin::EObjectFlags::Standalone);
		}
		auto& Document()
		{ return FMaterialFunctionEditorTestAccess::GetFunctionSession(*Toolkit, Resource); }
		auto Rename(DMaterialFunction& Function, const char* Name, bool bTransactional = false) -> bool
		{
			TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(Function));
			auto* Terminal = Testing::FindFunctionTerminal<DMaterialExpressionFunctionOutput>(*Graph, Function.GetFunctionSignature().Outputs.front().Id);
			if (!Terminal) return false;
			if (!bTransactional) return static_cast<bool>(Terminal->OnRenameNode(Name, false));
			FScopedEditorTransactionContext Context(Host->GetAssetEditorSubsystem()->GetEditor());
			return static_cast<bool>(Terminal->OnRenameNode(Name));
		}
		Testing::FScopedMountRegistryFixture Registry;
		TStrongObjectPtr<DMaterialFunction> Source;
		FMaterialEditorModule Module;
		std::unique_ptr<FModuleTestHarness> Harness;
		std::unique_ptr<Testing::FScopedAssetEditorTestHost> Host;
		std::shared_ptr<FAssetEditorToolkit> Toolkit;
		std::string Resource;
	};
}

TEST_F(FMaterialFunctionDocumentTests, NestedFunctionCommitRefreshesOnlyStaticPermutationOwners)
{
	using namespace Durin;
	using namespace Durin::MaterialEditor;
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	auto* Leaf = Source.Get();
	auto& Session = Document();
	std::string Error;
	auto Body = CaptureFunctionExpressions(*Session.Function());
	const FGuid ValueId = FGuid::NewGuid();
	auto Value = Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>(ValueId);
	auto Set = Testing::MakeGraphExpression<DMaterialExpressionSetMaterialAttributes>(FGuid::NewGuid());
	Set->Surface = {Body.Expressions.front().Get()};
	Set->Attributes = {{EMaterialProperty::MP_Metallic, {Value.Get()}}};
	Cast<DMaterialExpressionFunctionOutput>(Body.Expressions[1].Get())->Source = {Set.Get()};
	Body.Expressions.emplace_back(Value.Get());
	Body.Expressions.emplace_back(Set.Get());
	ASSERT_TRUE(Body.Apply(*Session.Function()));
	ASSERT_TRUE(Session.Publish(Error)) << Error;
	TStrongObjectPtr<DMaterialFunction> Wrapper(NewObject<DMaterialFunction>());
	ASSERT_NO_FATAL_FAILURE(AddFunctionCall(*Wrapper, *Leaf));
	TStrongObjectPtr<DMaterial> Base(NewObject<DMaterial>());
	Base->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(PublishRootFunction(*Base, *Wrapper, FGuid::NewGuid()));
	const auto Call = Base->GetExpressionCollection().Expressions.front();
	auto Parameter = Testing::MakeGraphExpression<DMaterialExpressionScalarParameter>(FGuid::NewGuid());
	Parameter->Metadata.Id = FGuid::NewGuid();
	Parameter->Metadata.Name = "SurfaceRoughness";
	auto Surface = Testing::MakeGraphExpression<DMaterialExpressionSetMaterialAttributes>(FGuid::NewGuid());
	Surface->Surface = Base->CaptureRootInputs().Attributes;
	Surface->Attributes = {{EMaterialProperty::MP_Roughness, {Parameter.Get()}}};
	auto Outputs = Base->CaptureRootInputs();
	Outputs.Attributes = {Surface.Get()};
	const std::array<DMaterialExpression*, 3> Nodes{Call.Get(), Parameter.Get(), Surface.Get()};
	ASSERT_TRUE(Base->SetMaterialExpressions(Nodes, Outputs));
	TStrongObjectPtr<DMaterialInstanceConstant> Static(NewObject<DMaterialInstanceConstant>());
	TStrongObjectPtr<DMaterialInstanceConstant> Inherited(NewObject<DMaterialInstanceConstant>());
	ASSERT_TRUE(Static->SetParentEditorOnly(Base.Get()));
	FMaterialPropertyOverrides Masked;
	Masked.bOverrideBlendMode = true;
	Masked.Values.BlendMode = EMaterialBlendMode::Masked;
	ASSERT_TRUE(Static->SetPropertyOverrides(Masked));
	ASSERT_TRUE(Inherited->SetParentEditorOnly(Static.Get()));
	ASSERT_TRUE(Inherited->SetScalarParameterValue("SurfaceRoughness", .75f));
	ASSERT_TRUE(Base->CompileEdits());
	auto& Manager = FAssetCompilingManager::Get();
	Manager.FinishAllCompilation();
	const bool StartThread = !IsRenderingThreadRunning();
	if (StartThread) InitRenderingThread();
	struct FRenderScope { bool Owns; ~FRenderScope() { if (Owns) ShutdownRenderingThread(); } } RenderScope{StartThread};
	const auto Proxy = Inherited->GetRenderProxy();
	ASSERT_TRUE(Proxy);
	ASSERT_NE(Proxy, Static->GetRenderProxy());
	constexpr auto PreviewLevel = ERHIFeatureLevel::ES3_1;
	const auto CheckInheritedMap = [&] {
		const auto Map = Static->GetGameThreadShaderMap();
		ASSERT_TRUE(Map);
		EXPECT_EQ(Inherited->GetMaterialResource(), Static->GetMaterialResource());
		EXPECT_EQ(Inherited->GetMaterialResource(PreviewLevel, EMaterialQualityLevel::Low),
			Static->GetMaterialResource(PreviewLevel, EMaterialQualityLevel::Low));
		EXPECT_EQ(Inherited->GetGameThreadShaderMap(), Map);
		EXPECT_EQ(Testing::CaptureMaterialRenderData(*Inherited).ShaderMap, Map);
	};
	CheckInheritedMap();
	const auto ParentRequest = Static->GetMaterialCompileDebugInfo().RequestId;
	const auto High = Inherited->RequestPreviewProgramCompile(EMaterialQualityLevel::High, PreviewLevel);
	ASSERT_TRUE(High);
	const auto Low = Inherited->RequestPreviewProgramCompile(EMaterialQualityLevel::Low, PreviewLevel);
	ASSERT_TRUE(Low);
	ASSERT_NE(Low, High);
	ASSERT_EQ(High->GetCompileStatus().State, EMaterialCompileState::Running);
	ASSERT_EQ(Low->GetCompileStatus().State, EMaterialCompileState::Running);
	CheckInheritedMap();
	Low->CancelCompilation();
	EXPECT_EQ(Low->GetCompileStatus().State, EMaterialCompileState::Canceled);
	EXPECT_EQ(High->GetCompileStatus().State, EMaterialCompileState::Running);
	CheckInheritedMap();
	High->FinishCompilation();
	Manager.FinishAllCompilation();
	EXPECT_TRUE(High->GetCompileStatus().IsCurrent());
	EXPECT_EQ(Low->GetCompileStatus().State, EMaterialCompileState::Canceled);
	EXPECT_EQ(Static->GetMaterialCompileDebugInfo().RequestId, ParentRequest);
	CheckInheritedMap();
	Base->SetEditCompileMode(EMaterialEditCompileMode::Automatic);
	for (int Step = 0; Step < 3; ++Step)
	{
		const bool ApplyDraft = Step == 0;
		const bool Manual = Step == 2;
		SCOPED_TRACE(Step);
		if (Manual) Base->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		auto* Edited = ApplyDraft ? Session.Function() : Leaf;
		auto* Constant = Cast<DMaterialExpressionScalarConstant>(FindMaterialExpression(
			Edited->GetExpressionCollection().Expressions, ValueId));
		ASSERT_TRUE(Constant);
		const auto Revision = Leaf->GetFunctionRevision();
		const auto BaseId = Base->GetMaterialCompileDebugInfo().RequestId;
		const auto StaticId = Static->GetMaterialCompileDebugInfo().RequestId;
		const auto Previous = Static->GetGameThreadShaderMap();
		ASSERT_TRUE(Previous);
		PropertyEditor::FPropertyControl Gesture;
		ASSERT_TRUE(Gesture.BeginGesture(PropertyEditor::MakePropertyHandle(*Constant, "Value"), false));
		for (float Offset : {.125f, .25f})
		{
			ASSERT_TRUE(Testing::ApplyControlInput(Gesture, Offset + Step * .25f));
			Manager.ProcessAsyncTasks();
			EXPECT_EQ(Leaf->GetFunctionRevision(), Revision);
			EXPECT_EQ(Base->GetMaterialCompileDebugInfo().RequestId, BaseId);
			EXPECT_EQ(Static->GetMaterialCompileDebugInfo().RequestId, StaticId);
			EXPECT_FALSE(Base->GetMaterialCompileStatus().HasScheduledEdits());
			EXPECT_FALSE(Static->GetMaterialCompileStatus().HasScheduledEdits());
		}
		ASSERT_TRUE(Gesture.Finish(false));
		if (ApplyDraft)
		{
			EXPECT_EQ(Leaf->GetFunctionRevision(), Revision);
			EXPECT_EQ(Static->GetGameThreadShaderMap(), Previous);
			ASSERT_TRUE(Session.Publish(Error)) << Error;
		}
		EXPECT_EQ(Leaf->GetFunctionRevision(), Revision + 1);
		EXPECT_FALSE(High->GetCompileStatus().IsCurrent());
		EXPECT_EQ(Base->GetMaterialCompileStatus().HasScheduledEdits(), !Manual);
		EXPECT_EQ(Static->GetMaterialCompileStatus().HasScheduledEdits(), !Manual);
		EXPECT_EQ(Base->GetMaterialCompileDebugInfo().RequestId, BaseId);
		EXPECT_EQ(Static->GetMaterialCompileDebugInfo().RequestId, StaticId);
		EXPECT_EQ(FMaterialProxyTestAccess::LocalResourceCount(*Inherited), 0u);
		if (Manual) ASSERT_TRUE(Base->CompileEdits());
		Manager.FinishAllCompilation();
		EXPECT_EQ(Base->GetMaterialCompileDebugInfo().RequestId, BaseId + 1);
		EXPECT_EQ(Static->GetMaterialCompileDebugInfo().RequestId, StaticId + 1);
		const auto Replacement = Static->GetGameThreadShaderMap();
		ASSERT_TRUE(Base->GetGameThreadShaderMap());
		ASSERT_TRUE(Replacement);
		EXPECT_NE(Replacement, Previous);
		EXPECT_NE(Replacement, Base->GetGameThreadShaderMap());
		EXPECT_EQ(Inherited->GetGameThreadShaderMap(), Replacement);
		EXPECT_EQ(Proxy, Inherited->GetRenderProxy());
		EXPECT_EQ(Testing::CaptureMaterialRenderData(*Inherited).ShaderMap, Replacement);
		EXPECT_EQ(FMaterialProxyTestAccess::LocalResourceCount(*Inherited), 0u);
	}
	FMaterialPropertyOverrides Opaque;
	Opaque.bOverrideBlendMode = true;
	Opaque.Values.BlendMode = EMaterialBlendMode::Opaque;
	ASSERT_TRUE(Inherited->SetPropertyOverrides(Opaque));
	ASSERT_TRUE(Base->CompileEdits());
	Manager.FinishAllCompilation();
	const auto OwnMap = Inherited->GetGameThreadShaderMap();
	ASSERT_TRUE(OwnMap);
	EXPECT_NE(Inherited->GetMaterialResource(), Static->GetMaterialResource());
	EXPECT_NE(OwnMap, Static->GetGameThreadShaderMap());
	EXPECT_EQ(Testing::CaptureMaterialRenderData(*Inherited).ShaderMap, OwnMap);
	ASSERT_TRUE(Inherited->SetPropertyOverrides({}));
	CheckInheritedMap();
}

TEST_F(FMaterialFunctionDocumentTests, PreviewRequestsRetireOnGraphEditAndDocumentClose)
{
	if (!FAssetCompilingManager::Get().IsAcceptingRequests()) InitializeAssetCompilingManager();
	auto& Session = Document();
	TStrongObjectPtr<DMaterial> Preview(FMaterialFunctionPreviewTestAccess::GetMaterial(Session.Preview));
	ASSERT_TRUE(Preview);
	auto* Working = Session.Function();
	const auto Output = Working->GetFunctionSignature().Outputs.front().Id;
	const auto Compile = [&] {
		Session.Preview.Refresh();
		ASSERT_NE(Session.Preview.GetConfiguration(), nullptr);
		ASSERT_TRUE(*Session.Preview.GetConfiguration());
		EXPECT_EQ(Preview->GetFunctionPreviewOutput(), Output);
		EXPECT_EQ(Preview->GetMaterialCompileStatus().State, EMaterialCompileState::Running);
	};

	ASSERT_NO_FATAL_FAILURE(Compile());
	ASSERT_TRUE(Rename(*Working, "Revised preview output"));
	FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_EQ(Preview->GetMaterialCompileStatus().State, EMaterialCompileState::Canceled);
	EXPECT_FALSE(Preview->GetGameThreadShaderMap());

	ASSERT_NO_FATAL_FAILURE(Compile());
	FAssetCompilingManager::Get().FinishCompilationForObject(*Preview);
	ASSERT_TRUE(Preview->GetMaterialCompileStatus().IsCurrent());
	ASSERT_TRUE(Preview->GetGameThreadShaderMap());
	EXPECT_EQ(Preview->GetFunctionPreviewSource(), Working);
	EXPECT_TRUE(Preview->GetExpressionCollection().Expressions.empty());

	std::string Error;
	ASSERT_TRUE(Session.Publish(Error)) << Error;
	Session.Preview.RequestRefresh();
	ASSERT_NO_FATAL_FAILURE(Compile());
	const auto Resource = Preview->GetMaterialResource()->shared_from_this();
	ASSERT_TRUE(Resource->HasPendingPreparation());
	const auto Installed = Resource->GetGameThreadShaderMap();
	ASSERT_TRUE(Toolkit->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
	FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_FALSE(Preview);
	EXPECT_FALSE(Resource->HasPendingPreparation());
	EXPECT_EQ(Resource->Outcome, EMaterialCompileState::Canceled);
	EXPECT_EQ(Resource->GetGameThreadShaderMap(), Installed);
}

TEST_F(FMaterialFunctionDocumentTests, PreviewFallsBackByDisplayOrderAndKeepsTheFallbackOnUndo)
{
	FScopedOfflinePreparation Offline;
	auto& Session = Document();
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
	const auto* Preview = FMaterialFunctionPreviewTestAccess::GetMaterial(Session.Preview);
	ASSERT_NE(Preview, nullptr);
	EXPECT_EQ(Preview->GetFunctionPreviewOutput(), Selected.Id);
	{
		FScopedEditorTransactionContext Context(Host->GetAssetEditorSubsystem()->GetEditor());
		ASSERT_TRUE(Session.Graph->RemovePort(true, Selected.Id));
	}
	Session.Preview.Refresh();
	EXPECT_EQ(Session.Preview.GetOutput(), Fallback.Id);
	EXPECT_EQ(Preview->GetFunctionPreviewOutput(), Fallback.Id);
	ASSERT_TRUE(Toolkit->Undo());
	EXPECT_TRUE(std::ranges::contains(Session.Function()->GetFunctionSignature().Outputs, Selected.Id, &FMaterialFunctionPort::Id));
	Session.Preview.Refresh();
	EXPECT_EQ(Session.Preview.GetOutput(), Fallback.Id);
	EXPECT_EQ(Preview->GetFunctionPreviewOutput(), Fallback.Id);
}

TEST_F(FMaterialFunctionDocumentTests, PreviewClearsItsPresentationWhenThereAreNoOutputs)
{
	FScopedOfflinePreparation Offline;
	auto& Session = Document();
	Session.Preview.Refresh();
	ASSERT_TRUE(Session.Preview.GetOutput().IsValid());
	ASSERT_NE(Session.Preview.GetConfiguration(), nullptr);
	ASSERT_TRUE(*Session.Preview.GetConfiguration());
	const auto* Preview = FMaterialFunctionPreviewTestAccess::GetMaterial(Session.Preview);
	ASSERT_NE(Preview, nullptr);
	const auto Request = Preview->GetMaterialCompileDebugInfo().RequestId;

	// Exercise an outputless preview target without relaxing the function graph's storage rules.
	auto& Expressions = FMaterialExpressionEditing::GetExpressions(*Session.Function());
	std::erase_if(Expressions, [](const auto& Expression) { return Cast<DMaterialExpressionFunctionOutput>(Expression.Get()) != nullptr; });
	FMaterialExpressionEditing::Publish(*Session.Function());
	ASSERT_TRUE(Session.Function()->GetFunctionSignature().Outputs.empty());
	Session.Preview.Refresh();
	EXPECT_FALSE(Session.Preview.GetOutput().IsValid());
	EXPECT_EQ(Session.Preview.GetConfiguration(), nullptr);
	EXPECT_TRUE(Session.Preview.GetCompileDiagnostics().empty());
	EXPECT_EQ(Preview->GetMaterialCompileDebugInfo().RequestId, Request);
}

TEST_F(FMaterialFunctionDocumentTests, ApplyAndClosePublishesWithoutSaving)
{
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate(Source->GetPackage()->GetPackagePath(), Path));
	const auto Data = FindPackageExact(Path);
	ASSERT_TRUE(Data);
	const auto SavedBytes = FFileHelper::LoadFileToArray(Data->PhysicalPath);
	ASSERT_TRUE(SavedBytes);

	ASSERT_TRUE(Rename(*Document().Function(), "Applied on close"));
	EXPECT_NE(Source->GetFunctionSignature().Outputs.front().Name, "Applied on close");
	ASSERT_FALSE(Toolkit->RequestCloseAsset(*Source));
	const auto Prompt = Toolkit->GetPendingClosePrompt();
	ASSERT_TRUE(Prompt);
	ASSERT_TRUE(Toolkit->ResolvePendingClose(Prompt->RequestId, EAssetEditorCloseResponse::Apply));
	EXPECT_FALSE(Toolkit->GetPendingClosePrompt());
	EXPECT_TRUE(Toolkit->GetEditingObjects().empty());
	EXPECT_EQ(Source->GetFunctionSignature().Outputs.front().Name, "Applied on close");
	EXPECT_TRUE(Source->GetPackage()->IsDirty());
	const auto ClosedBytes = FFileHelper::LoadFileToArray(Data->PhysicalPath);
	ASSERT_TRUE(ClosedBytes);
	EXPECT_EQ(*ClosedBytes, *SavedBytes);
}

TEST_F(FMaterialFunctionDocumentTests, DiscardDraftAndClosePreservesAppliedFunctionWithoutSaving)
{
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate(Source->GetPackage()->GetPackagePath(), Path));
	const auto Data = FindPackageExact(Path);
	ASSERT_TRUE(Data);
	const auto SavedBytes = FFileHelper::LoadFileToArray(Data->PhysicalPath);
	ASSERT_TRUE(SavedBytes);
	ASSERT_TRUE(Rename(*Document().Function(), "Applied output"));
	std::string Error;
	ASSERT_TRUE(Document().Publish(Error)) << Error;
	ASSERT_TRUE(Rename(*Document().Function(), "Discarded output"));
	const auto AppliedRevision = Source->GetFunctionRevision();

	ASSERT_FALSE(Toolkit->RequestCloseAsset(*Source));
	const auto Prompt = Toolkit->GetPendingClosePrompt();
	ASSERT_TRUE(Prompt);
	ASSERT_TRUE(Toolkit->ResolvePendingClose(Prompt->RequestId, EAssetEditorCloseResponse::Discard));
	EXPECT_FALSE(Toolkit->GetPendingClosePrompt());
	EXPECT_TRUE(Toolkit->GetEditingObjects().empty());
	EXPECT_EQ(Source->GetFunctionSignature().Outputs.front().Name, "Applied output");
	EXPECT_EQ(Source->GetFunctionRevision(), AppliedRevision);
	EXPECT_TRUE(Source->GetPackage()->IsDirty());
	const auto ClosedBytes = FFileHelper::LoadFileToArray(Data->PhysicalPath);
	ASSERT_TRUE(ClosedBytes);
	EXPECT_EQ(*ClosedBytes, *SavedBytes);
}

TEST_F(FMaterialFunctionDocumentTests, OpeningWorkingCopyPreservesMissingNestedCallBinding)
{
	ASSERT_TRUE(Toolkit->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
	TStrongObjectPtr<DMaterialFunction> Callee(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialGraph> Graph(DMaterialGraph::Create(*Source));
	const auto Node = Graph->InsertFunctionCall(*Callee, 100, 200, false);
	ASSERT_TRUE(Node);
	auto* OriginalCall = Cast<DMaterialExpressionFunctionCall>(Node->GetMaterialExpression());
	ASSERT_TRUE(OriginalCall);
	ASSERT_FALSE(OriginalCall->FunctionInputs.empty());
	OriginalCall->FunctionInputs.clear();
	const FGuid CallId = OriginalCall->Id;

	ASSERT_TRUE(Host->Open(Resource, Source->GetClass()->GetQualifiedName().ToString()));
	Toolkit = Host->GetAssetEditorSubsystem()->GetActiveAssetToolkit();
	ASSERT_TRUE(Toolkit);
	auto& Session = Document();
	auto* CopiedNode = Session.Graph->FindNode(CallId);
	ASSERT_TRUE(CopiedNode);
	auto* CopiedCall = Cast<DMaterialExpressionFunctionCall>(CopiedNode->GetMaterialExpression());
	ASSERT_TRUE(CopiedCall);
	EXPECT_TRUE(CopiedCall->FunctionInputs.empty());
	EXPECT_EQ(CopiedCall->FunctionOutputs, OriginalCall->FunctionOutputs);
	EXPECT_EQ(CopiedCall->GetOuter(), Session.Function());
	EXPECT_FALSE(Session.HasUnappliedChanges());
}

TEST_F(FMaterialFunctionDocumentTests, LayoutOnlyApplyPreservesExpressionsAndFunctionRevision)
{
	ASSERT_FALSE(Source->GetExpressionCollection().Expressions.empty());
	const auto* Original = Source->GetExpressionCollection().Expressions.front().Get();
	const auto Revision = Source->GetFunctionRevision();
	const FMaterialFunctionPresentation Layout{.Nodes = {{Original->Id, 120, -70, "Function input"}}};
	ASSERT_TRUE(Document().Function()->SetFunctionPresentation(Layout));
	EXPECT_EQ(Document().GetDraftChange(), EMaterialDraftChange::LayoutOnly);
	EXPECT_NE(Source->GetFunctionPresentation(), Layout);
	std::string Error;
	ASSERT_TRUE(Document().Publish(Error)) << Error;
	EXPECT_FALSE(Document().HasUnappliedChanges());
	EXPECT_EQ(Source->GetExpressionCollection().Expressions.front().Get(), Original);
	EXPECT_EQ(Source->GetFunctionPresentation(), Layout);
	EXPECT_EQ(Source->GetFunctionRevision(), Revision);
	EXPECT_EQ(Document().GetDraftChange(), EMaterialDraftChange::None);
}

TEST_F(FMaterialFunctionDocumentTests, LayoutOnlyApplyAllowsAnUnboundInputInADependency)
{
	ASSERT_TRUE(Toolkit->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
	TStrongObjectPtr<DMaterialFunction> Dependency(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Nested(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialGraph> SourceGraph(DMaterialGraph::Create(*Source));
	ASSERT_TRUE(SourceGraph->InsertFunctionCall(*Dependency, 100, 200, false));
	ASSERT_TRUE(Host->Open(Resource, Source->GetClass()->GetQualifiedName().ToString()));
	Toolkit = Host->GetAssetEditorSubsystem()->GetActiveAssetToolkit();
	ASSERT_TRUE(Toolkit);

	TStrongObjectPtr<DMaterialGraph> NestedGraph(DMaterialGraph::Create(*Nested));
	auto Required = FunctionPort(90, EMaterialProgramValueType::Float, "Required value");
	Required.bRequired = true;
	ASSERT_TRUE(NestedGraph->AddPort(false, Required, {}, 0, 0, false));
	TStrongObjectPtr<DMaterialGraph> DependencyGraph(DMaterialGraph::Create(*Dependency));
	ASSERT_TRUE(DependencyGraph->InsertFunctionCall(*Nested, 100, 200, false));

	const auto* Expression = Source->GetExpressionCollection().Expressions.front().Get();
	const auto Revision = Source->GetFunctionRevision();
	const auto InitialName = Source->GetFunctionSignature().Outputs.front().Name;
	const FMaterialFunctionPresentation Layout{.Nodes = {{Expression->Id, 120, -70, "Moved input"}}};
	ASSERT_TRUE(Document().Function()->SetFunctionPresentation(Layout));
	std::string Error;
	ASSERT_TRUE(Document().Publish(Error)) << Error;
	EXPECT_EQ(Source->GetFunctionPresentation(), Layout);
	EXPECT_EQ(Source->GetExpressionCollection().Expressions.front().Get(), Expression);
	EXPECT_EQ(Source->GetFunctionRevision(), Revision);
	EXPECT_FALSE(Document().HasUnappliedChanges());

	ASSERT_TRUE(Rename(*Document().Function(), "Semantic change"));
	EXPECT_FALSE(Document().Publish(Error));
	EXPECT_NE(Error.find("non-recursive function dependencies"), std::string::npos);
	EXPECT_EQ(Source->GetFunctionSignature().Outputs.front().Name, InitialName);
	EXPECT_TRUE(Document().HasUnappliedChanges());
}

TEST_F(FMaterialFunctionDocumentTests, EditorGraphFollowsTheFunctionSessionLifetime)
{
	auto* Graph = Document().Graph.Get();
	ASSERT_TRUE(Graph);
	ASSERT_EQ(Graph->GetMaterialOrFunction(), Document().Function());
	ASSERT_NE(Graph->GetMaterialOrFunction(), Source.Get());
	auto* History = Host->GetAssetEditorSubsystem()->GetEditor()->GetTransactor();
	const auto Before = History->GetUndoCount();
	for (int Pass = 0; Pass < 2; ++Pass)
	{
		Graph->RebuildGraph();
		ASSERT_FALSE(Graph->GetNodes().empty());
		for (const auto& Node : Graph->GetNodes())
		{
			EXPECT_FALSE(Node->GetView().Node.bMaterialOutput);
			ASSERT_TRUE(Node->GetMaterialExpression());
			EXPECT_EQ(Node->GetMaterialExpression()->GetOuter(), Document().Function());
		}
		EXPECT_FALSE(Document().HasUnappliedChanges());
		EXPECT_EQ(History->GetUndoCount(), Before);
	}
	TWeakObjectPtr<DMaterialGraph> RetiredGraph(Graph);
	TWeakObjectPtr<DMaterialGraphNode> RetiredNode(Graph->GetNodes().front().Get());
	FToolkitManager::Get().CloseToolkit(*Toolkit);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_FALSE(RetiredGraph.IsValid());
	EXPECT_FALSE(RetiredNode.IsValid());
}

TEST_F(FMaterialFunctionDocumentTests, WorkingEditsAndHistoryStayIsolatedUntilApply)
{
	auto* Working = Document().Function();
	ASSERT_NE(Working, Source.Get());
	EXPECT_NE(Working->GetPackage(), Source->GetPackage());
	const auto Initial = Source->GetFunctionSignature().Outputs.front();
	auto* Terminal = Testing::FindFunctionTerminal<DMaterialExpressionFunctionOutput>(*Document().Graph, Initial.Id);
	ASSERT_NE(Terminal, nullptr);
	FMaterialFunctionPreviewInvalidation Invalidation;
	Invalidation.SetFunction(Source.Get());
	EXPECT_TRUE(Invalidation.ConsumeRefreshRequest());
	auto Edited = Initial;
	Edited.Name = "Edited output";
	++Edited.DisplayOrder;
	{
		FScopedEditorTransactionContext Context(Host->GetAssetEditorSubsystem()->GetEditor());
		ASSERT_TRUE(Terminal->SetFunctionPort(Edited));
	}
	EXPECT_EQ(Initial, Source->GetFunctionSignature().Outputs.front());
	EXPECT_FALSE(Source->GetPackage()->IsDirty());
	EXPECT_TRUE(Toolkit->IsAssetDirty(*Source));
	EXPECT_FALSE(Toolkit->RequestCloseAsset(*Source));
	const auto Prompt = Toolkit->GetPendingClosePrompt();
	ASSERT_TRUE(Prompt);
	EXPECT_TRUE(Toolkit->ResolvePendingClose(Prompt->RequestId, EAssetEditorCloseResponse::Cancel));
	EXPECT_EQ(Edited, Working->GetFunctionSignature().Outputs.front());
	EXPECT_FALSE(Invalidation.ConsumeRefreshRequest());
	ASSERT_TRUE(Toolkit->CanUndo());
	ASSERT_TRUE(Toolkit->Undo());
	EXPECT_EQ(Initial, Working->GetFunctionSignature().Outputs.front());
	EXPECT_FALSE(Document().HasUnappliedChanges());
	ASSERT_TRUE(Toolkit->Redo());
	EXPECT_EQ(Edited, Working->GetFunctionSignature().Outputs.front());
	EXPECT_EQ(Initial, Source->GetFunctionSignature().Outputs.front());
	EXPECT_FALSE(Source->GetPackage()->IsDirty());
	EXPECT_TRUE(Document().HasUnappliedChanges());
	EXPECT_FALSE(Invalidation.ConsumeRefreshRequest());
	std::string Error;
	ASSERT_TRUE(Document().Publish(Error)) << Error;
	EXPECT_EQ(Edited, Source->GetFunctionSignature().Outputs.front());
	EXPECT_TRUE(Source->GetPackage()->IsDirty());
	EXPECT_FALSE(Document().HasUnappliedChanges());
	EXPECT_TRUE(Invalidation.ConsumeRefreshRequest());
	ASSERT_TRUE(Toolkit->SaveAsset(*Source)) << Toolkit->GetLastOperationError();
	EXPECT_FALSE(Source->GetPackage()->IsDirty());
	EXPECT_FALSE(Working->GetPackage()->IsDirty());
	EXPECT_FALSE(Toolkit->IsAssetDirty(*Source));
}

TEST_F(FMaterialFunctionDocumentTests, SeparateRolesCannotOverwriteAppliedSourceChanges)
{
	auto* FirstEditor = Toolkit->GetOwningAssetEditor();
	auto* Editors = Host->GetAssetEditorSubsystem();
	auto* Second = Editors->OpenAssetEditor(FirstEditor->GetClass(), {
		.OpenArgs = {.AssetEditors = Editors, .InstanceRole = "OtherFunctionRole"}, .Assets = {Source.Get()}});
	ASSERT_NE(nullptr, Second);
	const auto Other = Second->GetToolkit();
	auto& OtherDocument = FMaterialFunctionEditorTestAccess::GetFunctionSession(*Other, Resource);
	const auto Initial = Source->GetFunctionSignature().Outputs.front().Name;
	ASSERT_TRUE(Rename(*Document().Function(), "First role"));
	EXPECT_EQ(Initial, OtherDocument.Function()->GetFunctionSignature().Outputs.front().Name);
	EXPECT_EQ(Initial, Source->GetFunctionSignature().Outputs.front().Name);
	// Saving the original package cannot include the isolated draft.
	ASSERT_TRUE(SavePackage(Source->GetPackage()));
	EXPECT_EQ(Initial, Source->GetFunctionSignature().Outputs.front().Name);
	std::string Error;
	ASSERT_TRUE(Document().Publish(Error)) << Error;
	ASSERT_TRUE(Rename(*OtherDocument.Function(), "Second role"));
	EXPECT_FALSE(OtherDocument.Publish(Error));
	EXPECT_NE(Error.find("changed outside"), std::string::npos);
	EXPECT_EQ("First role", Source->GetFunctionSignature().Outputs.front().Name);
	EXPECT_EQ("First role", OtherDocument.GetSource()->GetFunctionSignature().Outputs.front().Name);
}

TEST_F(FMaterialFunctionDocumentTests, DiscardDropsOnlyTheDraftAndPreservesAppliedSource)
{
	const auto Initial = Source->GetFunctionSignature().Outputs.front().Name;
	ASSERT_TRUE(Rename(*Document().Function(), "Unapplied", true));
	auto* Original = Source.Get();
	ASSERT_TRUE(Toolkit->DiscardAsset(*Source)) << Toolkit->GetLastOperationError();
	EXPECT_EQ(Original, Document().GetSource());
	EXPECT_EQ(Initial, Document().Function()->GetFunctionSignature().Outputs.front().Name);
	EXPECT_FALSE(Toolkit->IsAssetDirty(*Source));
	EXPECT_TRUE(Toolkit->CanUndo());
	ASSERT_TRUE(Rename(*Document().Function(), "Applied but unsaved"));
	std::string Error;
	ASSERT_TRUE(Document().Publish(Error)) << Error;
	EXPECT_TRUE(Source->GetPackage()->IsDirty());
	EXPECT_FALSE(Document().HasUnappliedChanges());
	EXPECT_TRUE(Toolkit->IsAssetDirty(*Source));
	ASSERT_TRUE(Rename(*Document().Function(), "Discard this draft", true));
	EXPECT_TRUE(Document().HasUnappliedChanges());
	ASSERT_TRUE(Toolkit->DiscardAsset(*Source)) << Toolkit->GetLastOperationError();
	EXPECT_EQ(Original, Document().GetSource());
	EXPECT_EQ("Applied but unsaved", Source->GetFunctionSignature().Outputs.front().Name);
	EXPECT_EQ("Applied but unsaved", Document().Function()->GetFunctionSignature().Outputs.front().Name);
	EXPECT_TRUE(Source->GetPackage()->IsDirty());
	EXPECT_FALSE(Document().HasUnappliedChanges());
	EXPECT_TRUE(Toolkit->IsAssetDirty(*Source));
	EXPECT_EQ(Toolkit->GetUnsavedChanges().size(), 1u);
	EXPECT_TRUE(Toolkit->CanUndo());
	ASSERT_TRUE(Toolkit->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed));
	EXPECT_EQ("Applied but unsaved", Source->GetFunctionSignature().Outputs.front().Name);
	EXPECT_TRUE(Source->GetPackage()->IsDirty());
}

TEST_F(FMaterialFunctionDocumentTests, DiscardAndClosePreserveMixedHistoryAcrossGC)
{
	auto* Editor = Host->GetAssetEditorSubsystem()->GetEditor();
	auto* History = Editor->GetTransactor();
	TStrongObjectPtr<DObject> External(NewObject<DObject>());
	External->SetFlags(EObjectFlags::Transactional);
	const auto SetExternalName = [&](const char* Name) {
		return External->Modify() && External->Rename(Name);
	};
	ASSERT_GE(Editor->BeginTransaction("Before draft edit"), 0);
	ASSERT_TRUE(SetExternalName("BeforeDraft"));
	Editor->EndTransaction();
	History->SetUndoBarrier();
	const auto Barrier = History->GetCurrentUndoBarrier();
	ASSERT_GT(Barrier, 0);

	TWeakObjectPtr<DMaterialFunction> OldDraft(Document().Function());
	const auto Initial = Source->GetFunctionSignature().Outputs.front().Name;
	ASSERT_GE(Editor->BeginTransaction("Edit function draft and external object"), 0);
	ASSERT_TRUE(SetExternalName("WithDraft"));
	ASSERT_TRUE(Rename(*OldDraft.Get(), "Draft output", true));
	Editor->EndTransaction();
	const auto MixedId = History->GetUndoContext().TransactionId;
	ASSERT_GE(Editor->BeginTransaction("After draft edit"), 0);
	ASSERT_TRUE(SetExternalName("AfterDraft"));
	Editor->EndTransaction();
	ASSERT_TRUE(History->Undo());
	const auto RedoId = History->GetRedoContext().TransactionId;
	const auto Length = History->GetQueueLength();
	const auto UndoCount = History->GetUndoCount();

	const auto CheckRelease = [&](auto Release) {
		int Broadcasts = 0;
		const auto Handle = History->OnUndoBufferChanged().AddLambda([&] { ++Broadcasts; });
		const bool Released = Release();
		History->OnUndoBufferChanged().Remove(Handle);
		EXPECT_TRUE(Released);
		EXPECT_EQ(Broadcasts, 0);
		EXPECT_EQ(History->GetQueueLength(), Length);
		EXPECT_EQ(History->GetUndoCount(), UndoCount);
		EXPECT_EQ(History->GetCurrentUndoBarrier(), Barrier);
		EXPECT_EQ(History->GetUndoContext().TransactionId, MixedId);
		EXPECT_EQ(History->GetRedoContext().TransactionId, RedoId);
	};
	CheckRelease([&] { return Toolkit->DiscardAsset(*Source); });
	ASSERT_NE(Document().Function(), OldDraft.Get());
	const auto ReplayMixed = [&] {
		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_TRUE(OldDraft.IsValid());
		ASSERT_TRUE(History->Undo());
		EXPECT_EQ(External->GetFName(), FName("BeforeDraft"));
		EXPECT_EQ(OldDraft.Get()->GetFunctionSignature().Outputs.front().Name, Initial);
		EXPECT_FALSE(History->CanUndo());
		ASSERT_TRUE(History->Redo());
		EXPECT_EQ(External->GetFName(), FName("WithDraft"));
		EXPECT_EQ(OldDraft.Get()->GetFunctionSignature().Outputs.front().Name, "Draft output");
		EXPECT_EQ(Source->GetFunctionSignature().Outputs.front().Name, Initial);
		EXPECT_FALSE(Source->GetPackage()->IsDirty());
	};
	ReplayMixed();
	EXPECT_EQ(Document().Function()->GetFunctionSignature().Outputs.front().Name, Initial);
	EXPECT_FALSE(Document().HasUnappliedChanges());
	CheckRelease([&] { return Toolkit->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed); });
	ReplayMixed();
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(External->GetFName(), FName("AfterDraft"));
	History->Reset("Release retained draft");
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(OldDraft.IsValid());
}

TEST_F(FMaterialFunctionDocumentTests, ApplyRejectsProspectiveSourceRecursionWithoutMutation)
{
	const auto Initial = Source->GetFunctionSignature().Outputs.front().Name;
	ASSERT_TRUE(Rename(*Document().Function(), "Recursive draft"));
	ASSERT_TRUE(Document().Graph->InsertFunctionCall(*Source, 0, 100, false));
	std::string Error;
	EXPECT_FALSE(Document().Publish(Error));
	EXPECT_NE(Error.find("non-recursive"), std::string::npos);
	EXPECT_EQ(Initial, Source->GetFunctionSignature().Outputs.front().Name);
	EXPECT_FALSE(Source->GetPackage()->IsDirty());
	EXPECT_TRUE(Document().HasUnappliedChanges());
	EXPECT_FALSE(Toolkit->SaveAsset(*Source));
	EXPECT_FALSE(Source->GetPackage()->IsDirty());
	ASSERT_TRUE(Toolkit->DiscardAsset(*Source));
	EXPECT_FALSE(Document().HasUnappliedChanges());
}

TEST_F(FMaterialFunctionDocumentTests, ApplyRejectsReentrantPublicationFromDependencyNotifications)
{
	ASSERT_TRUE(Rename(*Document().Function(), "Published once"));
	bool bReentrantSucceeded = true;
	int Notifications = 0;
	const auto Handle = GetMaterialFunctionChangedEvent().AddLambda([&](const DMaterialFunctionInterface& Changed) {
		if (&Changed != Source.Get()) return;
		++Notifications;
		std::string Error;
		bReentrantSucceeded = Document().Publish(Error);
	});
	std::string Error;
	const bool Applied = Document().Publish(Error);
	GetMaterialFunctionChangedEvent().Remove(Handle);
	ASSERT_TRUE(Applied) << Error;
	EXPECT_EQ(1, Notifications);
	EXPECT_FALSE(bReentrantSucceeded);
	EXPECT_EQ("Published once", Source->GetFunctionSignature().Outputs.front().Name);
}

TEST_F(FMaterialFunctionDocumentTests, RelocationKeepsTheDraftAndPublishesToTheRenamedSource)
{
	auto* Working = Document().Function();
	ASSERT_TRUE(Rename(*Working, "Draft across relocation"));
	const auto Profile = Toolkit->GetLayoutProfileKey();
	const auto PackageName = Source->GetPackage()->GetPackagePath();
	FPackagePath Destination;
	ASSERT_TRUE(FPackagePath::TryCreate(PackageName + "Moved", Destination));
	const auto Text = Destination.ToString();
	const FAssetRenameData Data{TWeakObjectPtr<DObject>(Source.Get()), Text.substr(0, Text.find_last_of('/')), Destination.GetPackageName()};
	ASSERT_TRUE(IAssetTools::Get().RenameAssets(std::span{&Data, 1}));
	Resource = Source->GetObjectPath();
	EXPECT_EQ(Resource, Toolkit->GetActiveAsset()->GetObjectPath());
	EXPECT_EQ(Working, Document().Function());
	EXPECT_EQ(Profile, Toolkit->GetLayoutProfileKey());
	EXPECT_EQ(Destination.ToString(), Document().GetSource()->GetPackage()->GetPackagePath());
	ASSERT_TRUE(Toolkit->SaveAsset(*Source)) << Toolkit->GetLastOperationError();
	EXPECT_EQ("Draft across relocation", Source->GetFunctionSignature().Outputs.front().Name);
	EXPECT_FALSE(Toolkit->IsAssetDirty(*Source));
}

TEST_F(FMaterialFunctionDocumentTests, SaveRejectsReentrantDiscardCloseAndUndo)
{
	ASSERT_TRUE(Rename(*Document().Function(), "Saved despite callbacks", true));
	auto* Working = Document().Function();
	int Notifications = 0;
	const auto Handle = GetMaterialFunctionChangedEvent().AddLambda([&](const DMaterialFunctionInterface& Changed) {
		if (&Changed != Source.Get()) return;
		++Notifications;
		EXPECT_FALSE(Toolkit->DiscardAsset(*Source));
		EXPECT_FALSE(Toolkit->RequestCloseAsset(*Source));
		EXPECT_FALSE(Toolkit->Undo());
		EXPECT_EQ(Working, Document().Function());
	});
	const bool Saved = Toolkit->SaveAsset(*Source);
	GetMaterialFunctionChangedEvent().Remove(Handle);
	ASSERT_TRUE(Saved) << Toolkit->GetLastOperationError();
	EXPECT_EQ(1, Notifications);
	EXPECT_EQ("Saved despite callbacks", Source->GetFunctionSignature().Outputs.front().Name);
	EXPECT_FALSE(Source->GetPackage()->IsDirty());
	EXPECT_FALSE(Toolkit->IsAssetDirty(*Source));
}

TEST_F(FMaterialFunctionDocumentTests, ForcedCloseDuringSaveRetiresPreviewAndSkipsDiskSave)
{
	ASSERT_TRUE(Rename(*Document().Function(), "Applied during close", true));
	const auto Preview = FMaterialFunctionPreviewTestAccess::GetViewport(Document().Preview);
	int Notifications = 0;
	const auto Handle = GetMaterialFunctionChangedEvent().AddLambda([&](const DMaterialFunctionInterface& Changed) {
		if (&Changed != Source.Get()) return;
		++Notifications;
		FToolkitManager::Get().CloseToolkit(*Toolkit);
		EXPECT_TRUE(Toolkit->IsClosed());
		EXPECT_TRUE(Preview.expired());
		CollectGarbage(Durin::EObjectFlags::Standalone);
	});
	const bool Saved = Toolkit->SaveAsset(*Source);
	GetMaterialFunctionChangedEvent().Remove(Handle);
	EXPECT_FALSE(Saved);
	EXPECT_EQ(1, Notifications);
	EXPECT_EQ("Applied during close", Source->GetFunctionSignature().Outputs.front().Name);
	EXPECT_TRUE(Source->GetPackage()->IsDirty());
	EXPECT_TRUE(Preview.expired());
	EXPECT_EQ(nullptr, Toolkit->GetOwningAssetEditor());
	EXPECT_TRUE(Host->GetAssetEditorSubsystem()->GetEditor()->GetTransactor()->CanUndo());
}

TEST_F(FMaterialFunctionDocumentTests, PublicationKeepsNewDraftEditsFromNotificationCallbacks)
{
	ASSERT_TRUE(Rename(*Document().Function(), "Published"));
	const auto Handle = GetMaterialFunctionChangedEvent().AddLambda([&](const DMaterialFunctionInterface& Changed) {
		if (&Changed == Source.Get()) EXPECT_TRUE(Rename(*Document().Function(), "Newer draft"));
	});
	std::string Error;
	const bool Applied = Document().Publish(Error);
	GetMaterialFunctionChangedEvent().Remove(Handle);
	ASSERT_TRUE(Applied) << Error;
	EXPECT_EQ("Published", Source->GetFunctionSignature().Outputs.front().Name);
	EXPECT_EQ("Newer draft", Document().Function()->GetFunctionSignature().Outputs.front().Name);
	EXPECT_TRUE(Toolkit->IsAssetDirty(*Source));
	ASSERT_TRUE(Document().Publish(Error)) << Error;
	EXPECT_EQ("Newer draft", Source->GetFunctionSignature().Outputs.front().Name);
	EXPECT_FALSE(Document().HasUnappliedChanges());
	EXPECT_TRUE(Toolkit->IsAssetDirty(*Source));
}

TEST_F(FMaterialFunctionDocumentTests, UndoRedoAfterApplyRestoreOnlyTheWorkingGraph)
{
	const auto Initial = Source->GetFunctionSignature().Outputs.front().Name;
	ASSERT_TRUE(Rename(*Document().Function(), "Applied transaction", true));
	ASSERT_TRUE(Toolkit->SaveAsset(*Source)) << Toolkit->GetLastOperationError();
	ASSERT_TRUE(Toolkit->Undo());
	EXPECT_EQ(Initial, Document().Function()->GetFunctionSignature().Outputs.front().Name);
	EXPECT_EQ("Applied transaction", Source->GetFunctionSignature().Outputs.front().Name);
	EXPECT_FALSE(Document().Function()->GetPackage()->IsDirty());
	EXPECT_EQ(Document().GetDraftChange(), EMaterialDraftChange::Semantic);
	EXPECT_TRUE(Toolkit->IsAssetDirty(*Source));
	EXPECT_FALSE(Source->GetPackage()->IsDirty());
	ASSERT_TRUE(Toolkit->Redo());
	EXPECT_EQ("Applied transaction", Document().Function()->GetFunctionSignature().Outputs.front().Name);
	EXPECT_EQ("Applied transaction", Source->GetFunctionSignature().Outputs.front().Name);
	EXPECT_EQ(Document().GetDraftChange(), EMaterialDraftChange::None);
	EXPECT_FALSE(Toolkit->IsAssetDirty(*Source));
	EXPECT_FALSE(Source->GetPackage()->IsDirty());
	ASSERT_TRUE(Toolkit->Undo());
	std::string Error;
	ASSERT_TRUE(Document().Publish(Error)) << Error;
	EXPECT_EQ(Initial, Source->GetFunctionSignature().Outputs.front().Name);
	EXPECT_FALSE(Document().HasUnappliedChanges());
	EXPECT_TRUE(Toolkit->IsAssetDirty(*Source));
	EXPECT_TRUE(Source->GetPackage()->IsDirty());
}

TEST_F(FMaterialFunctionDocumentTests, ExplicitReloadRejectsDirtyDraftAndRebasesCleanDocument)
{
	const auto Initial = Source->GetFunctionSignature().Outputs.front().Name;
	ASSERT_TRUE(Rename(*Document().Function(), "Unapplied"));
	auto Reload = [&] {
		auto* Previous = Document().GetSource()->GetPackage();
		FPackageReloadRequest Request{.Packages = {Previous}};
		EXPECT_TRUE(Host->GetAssetEditorSubsystem()->GetEditor()->PreparePackageReload(Request));
		Source.Reset();
		const auto Result = ReloadPackages(Request).Wait();
		Source = Document().GetSource();
		return Result;
	};
	EXPECT_FALSE(Reload().Succeeded());
	EXPECT_EQ("Unapplied", Document().Function()->GetFunctionSignature().Outputs.front().Name);
	ASSERT_TRUE(Toolkit->DiscardAsset(*Source));
	ASSERT_TRUE(Rename(*Document().Function(), "Applied but unsaved"));
	std::string Error;
	ASSERT_TRUE(Document().Publish(Error)) << Error;
	const auto Result = Reload();
	ASSERT_TRUE(Result.Succeeded()) << (Result.Diagnostics.empty() ? "" : FormatPackageReloadDiagnostic(Result.Diagnostics.front()));
	EXPECT_EQ(Initial, Source->GetFunctionSignature().Outputs.front().Name);
	EXPECT_EQ(Initial, Document().Function()->GetFunctionSignature().Outputs.front().Name);
	EXPECT_FALSE(Toolkit->IsAssetDirty(*Source));
}

TEST_F(FMaterialFunctionDocumentTests, GlobalHistoryRestoresOnlyTheAffectedDraft)
{
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/FunctionSessions/" + FGuid::NewGuid().ToString(), Path));
	DMaterialFunction* OtherSource = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, OtherSource));
	ASSERT_TRUE(SavePackage(OtherSource->GetPackage()));
	ASSERT_TRUE(Host->Open(OtherSource->GetObjectPath(), OtherSource->GetClass()->GetQualifiedName().ToString()));
	const auto OtherToolkit = Host->GetAssetEditorSubsystem()->GetActiveAssetToolkit();
	auto& OtherDocument = FMaterialFunctionEditorTestAccess::GetFunctionSession(*OtherToolkit, OtherSource->GetObjectPath());
	const auto FirstInitial = Source->GetFunctionSignature().Outputs.front().Name;
	const auto OtherInitial = OtherSource->GetFunctionSignature().Outputs.front().Name;
	ASSERT_TRUE(Rename(*OtherDocument.Function(), "Other transaction", true));
	ASSERT_TRUE(Rename(*Document().Function(), "Unrelated draft"));
	ASSERT_TRUE(Toolkit->Undo());
	EXPECT_EQ(OtherInitial, OtherDocument.Function()->GetFunctionSignature().Outputs.front().Name);
	EXPECT_EQ(OtherInitial, OtherSource->GetFunctionSignature().Outputs.front().Name);
	EXPECT_EQ(FirstInitial, Source->GetFunctionSignature().Outputs.front().Name);
	EXPECT_TRUE(Document().HasUnappliedChanges());
	ASSERT_TRUE(Toolkit->Redo());
	EXPECT_EQ("Other transaction", OtherDocument.Function()->GetFunctionSignature().Outputs.front().Name);
	EXPECT_EQ(OtherInitial, OtherSource->GetFunctionSignature().Outputs.front().Name);
	EXPECT_EQ(FirstInitial, Source->GetFunctionSignature().Outputs.front().Name);
	EXPECT_TRUE(Document().HasUnappliedChanges());
	ASSERT_TRUE(Toolkit->DiscardAsset(*Source));
}

TEST_F(FMaterialFunctionDocumentTests, ReloadAdmissionRejectsPublicationAndChangesAfterPreparation)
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
	ASSERT_TRUE(Rename(*Document().Function(), "Changed after prepare"));
	EXPECT_FALSE(Participant->Validate());
	Participant->Abort();
	int Notifications = 0;
	const auto Handle = GetMaterialFunctionChangedEvent().AddLambda([&](const DMaterialFunctionInterface& Changed) {
		if (&Changed != Source.Get()) return;
		++Notifications;
		auto Reentrant = Toolkit->CreateReloadParticipant();
		const auto Prepared = Reentrant->Prepare(Map);
		EXPECT_FALSE(Prepared.has_value());
		if (!Prepared) EXPECT_EQ(EObjectReplacementError::Busy, Prepared.error().Code);
		Reentrant->Abort();
	});
	std::string Error;
	const bool Applied = Document().Publish(Error);
	GetMaterialFunctionChangedEvent().Remove(Handle);
	ASSERT_TRUE(Applied) << Error;
	EXPECT_EQ(1, Notifications);
}
