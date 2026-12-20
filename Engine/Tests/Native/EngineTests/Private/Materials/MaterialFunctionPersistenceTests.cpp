#include "NativeDObjectTestSupport.h"
#include "Modules/ModuleTestSupport.h"
#include "PropertyEditor/PropertyEditSession.h"
#include "MaterialResourceTestSupport.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Editor/AssetEditorTestHost.h"
#include "Misc/FileHelper.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "FunctionPortTestFixture.h"
#include "MaterialGraph.h"
#include "MaterialFunctionTestSupport.h"
#include "Toolkits/ToolkitManager.h"
#include "Asset/PackageReload.h"
#include "Asset/AssetCompilingManager.h"
#include "AssetRegistry/Catalog.h"
#include "MaterialFunctionEditingSession.h"
#include "MaterialEditorModule.h"
#include "ThirdParty/ImGui/imgui.h"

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
			Source = Value;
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
			const std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> Context(ImGui::CreateContext(), ImGui::DestroyContext);
			auto& IO = ImGui::GetIO();
			IO.IniFilename = nullptr;
			IO.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
			IO.DisplaySize = {1280, 800};
			IO.Fonts->Build();
			const auto Frame = [&] {
				ImGui::NewFrame();
				ImGui::SetNextWindowPos({0, 0});
				ImGui::SetNextWindowSize(IO.DisplaySize);
				Toolkit->DrawToolkit(true);
				ImGui::EndFrame();
			};
			// Use the graph's 1 + click shortcut in empty canvas space.
			IO.AddMousePosEvent(1050, 630);
			Frame();
			Frame();
			IO.AddKeyEvent(ImGuiKey_1, true);
			IO.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
			Frame();
			IO.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
			IO.AddKeyEvent(ImGuiKey_1, false);
			Frame();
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

TEST_F(FMaterialFunctionDocumentTests, NestedFunctionCommitRefreshesOnlyStaticPermutationOwners)
{
	FMaterialFunctionEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, Error)) << Error;
	auto* Leaf = Source.Get();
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
		EXPECT_EQ(Testing::CaptureMaterialShaderMap(*Inherited), Map);
	};
	CheckInheritedMap();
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
		const auto Previous = Static->GetGameThreadShaderMap();
		ASSERT_TRUE(Previous);
		PropertyEditor::FPropertyEditSession Gesture;
		ASSERT_TRUE(Gesture.Begin(PropertyEditor::MakePropertyHandle(*Constant, "Value"), false));
		for (float Offset : {.125f, .25f})
		{
			ASSERT_TRUE(Gesture.Update(Offset + Step * .25f));
			Manager.ProcessAsyncTasks();
			EXPECT_EQ(Leaf->GetFunctionRevision(), Revision);
			EXPECT_FALSE(Base->GetMaterialCompileStatus().HasScheduledEdits());
			EXPECT_FALSE(Static->GetMaterialCompileStatus().HasScheduledEdits());
		}
		ASSERT_TRUE(Gesture.Commit());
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
		if (Manual) ASSERT_TRUE(Base->CompileEdits());
		Manager.FinishAllCompilation();
		const auto Replacement = Static->GetGameThreadShaderMap();
		ASSERT_TRUE(Base->GetGameThreadShaderMap());
		ASSERT_TRUE(Replacement);
		EXPECT_NE(Replacement, Previous);
		EXPECT_NE(Replacement, Base->GetGameThreadShaderMap());
		EXPECT_EQ(Inherited->GetGameThreadShaderMap(), Replacement);
		EXPECT_EQ(Proxy, Inherited->GetRenderProxy());
		EXPECT_EQ(Testing::CaptureMaterialShaderMap(*Inherited), Replacement);
		EXPECT_EQ(Inherited->GetMaterialResource(), Static->GetMaterialResource());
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
	EXPECT_EQ(Testing::CaptureMaterialShaderMap(*Inherited), OwnMap);
	ASSERT_TRUE(Inherited->SetPropertyOverrides({}));
	CheckInheritedMap();
}

TEST_F(FMaterialFunctionDocumentTests, EditingTheFunctionCancelsItsPendingPreview)
{
	TStrongObjectPtr<DMaterial> Preview(NewObject<DMaterial>(DMaterial::StaticClass(), GetTransientPackage(), NAME_None, EObjectFlags::Transient));
	FMaterialFunctionPreviewInvalidation Invalidation;
	Invalidation.SetFunction(Source.Get(), Preview.Get());
	ASSERT_TRUE(Invalidation.ConsumeRefreshRequest());
	const auto Output = Source->GetFunctionSignature().Outputs.front().Id;
	ASSERT_TRUE(BuildMaterialFunctionPreview(*Source, Output, *Preview));
	ASSERT_TRUE(Preview->CompileEdits());
	ASSERT_TRUE(Rename(*Source, "Revised output"));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Preview);
	EXPECT_EQ(Preview->GetMaterialCompileStatus().State, EMaterialCompileState::Canceled);
	EXPECT_FALSE(Preview->GetGameThreadShaderMap());

	ASSERT_TRUE(BuildMaterialFunctionPreview(*Source, Output, *Preview));
	ASSERT_TRUE(Preview->CompileEdits());
	FAssetCompilingManager::Get().FinishCompilationForObject(*Preview);
	EXPECT_TRUE(Preview->GetMaterialCompileStatus().IsCurrent());
	EXPECT_TRUE(Preview->GetGameThreadShaderMap());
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

TEST_F(FMaterialFunctionEditorTests, ApplyAndClosePublishesWithoutSaving)
{
	const auto Before = Source->GetExpressionCollection().Expressions.size();
	ASSERT_NO_FATAL_FAILURE(AddConstant());
	ASSERT_FALSE(Toolkit->RequestCloseAsset(*Source));
	const auto Prompt = Toolkit->GetPendingClosePrompt();
	ASSERT_TRUE(Prompt);
	ASSERT_TRUE(Toolkit->ResolvePendingClose(Prompt->RequestId, EAssetEditorCloseResponse::Apply));
	EXPECT_FALSE(Toolkit->GetPendingClosePrompt());
	EXPECT_TRUE(Toolkit->GetEditingObjects().empty());
	EXPECT_EQ(Source->GetExpressionCollection().Expressions.size(), Before + 1);
	EXPECT_TRUE(Source->GetPackage()->IsDirty());
	ExpectFileUnchanged();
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
	EXPECT_EQ(CopiedCall->FunctionOutputs, OriginalCall->FunctionOutputs);
	EXPECT_EQ(CopiedCall->GetOuter(), Session.Function());
	EXPECT_FALSE(Session.HasUnappliedChanges());
}

TEST_F(FMaterialFunctionDocumentTests, LayoutOnlyApplyAllowsAnUnboundInputInADependency)
{
	TStrongObjectPtr<DMaterialFunction> Dependency(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialFunction> Nested(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterialGraph> SourceGraph(DMaterialGraph::Create(*Source));
	ASSERT_TRUE(SourceGraph->InsertFunctionCall(*Dependency, 100, 200, false));
	FMaterialFunctionEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, Error)) << Error;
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
	ASSERT_TRUE(Session.Function()->SetFunctionPresentation(Layout));
	ASSERT_TRUE(Session.Publish(Error)) << Error;
	EXPECT_EQ(Source->GetFunctionPresentation(), Layout);
	EXPECT_EQ(Source->GetExpressionCollection().Expressions.front().Get(), Expression);
	EXPECT_EQ(Source->GetFunctionRevision(), Revision);
	EXPECT_FALSE(Session.HasUnappliedChanges());

	ASSERT_TRUE(Rename(*Session.Function(), "Semantic change"));
	EXPECT_FALSE(Session.Publish(Error));
	EXPECT_NE(Error.find("non-recursive function dependencies"), std::string::npos);
	EXPECT_EQ(Source->GetFunctionSignature().Outputs.front().Name, InitialName);
	EXPECT_TRUE(Session.HasUnappliedChanges());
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
	FMaterialFunctionPreviewInvalidation Invalidation;
	Invalidation.SetFunction(Source.Get());
	EXPECT_TRUE(Invalidation.ConsumeRefreshRequest());
	auto Edited = Initial;
	Edited.Name = "Edited output";
	++Edited.DisplayOrder;
	ASSERT_TRUE(Terminal->SetFunctionPort(Edited));
	EXPECT_EQ(Initial, Source->GetFunctionSignature().Outputs.front());
	EXPECT_FALSE(Source->GetPackage()->IsDirty());
	EXPECT_EQ(Edited, Working->GetFunctionSignature().Outputs.front());
	EXPECT_FALSE(Invalidation.ConsumeRefreshRequest());
	ASSERT_TRUE(Transactions->CanUndo());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Initial, Working->GetFunctionSignature().Outputs.front());
	EXPECT_FALSE(Session.HasUnappliedChanges());
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_EQ(Edited, Working->GetFunctionSignature().Outputs.front());
	EXPECT_EQ(Initial, Source->GetFunctionSignature().Outputs.front());
	EXPECT_FALSE(Source->GetPackage()->IsDirty());
	EXPECT_TRUE(Session.HasUnappliedChanges());
	EXPECT_FALSE(Invalidation.ConsumeRefreshRequest());
	ASSERT_TRUE(Session.Publish(Error)) << Error;
	EXPECT_EQ(Edited, Source->GetFunctionSignature().Outputs.front());
	EXPECT_TRUE(Source->GetPackage()->IsDirty());
	EXPECT_FALSE(Session.HasUnappliedChanges());
	EXPECT_TRUE(Invalidation.ConsumeRefreshRequest());
	ASSERT_TRUE(Transactions->Undo());
	EXPECT_EQ(Initial, Working->GetFunctionSignature().Outputs.front());
	EXPECT_EQ(Edited, Source->GetFunctionSignature().Outputs.front());
	ASSERT_TRUE(Session.HasUnappliedChanges());
	ASSERT_TRUE(Transactions->Redo());
	EXPECT_FALSE(Session.HasUnappliedChanges());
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
	bool bReentrantSucceeded = true;
	bool Notified = false;
	const auto Handle = GetMaterialFunctionChangedEvent().AddLambda([&](const DMaterialFunctionInterface& Changed) {
		if (&Changed != Source.Get()) return;
		Notified = true;
		std::string ReentrantError;
		bReentrantSucceeded = Session.Publish(ReentrantError);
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
	ASSERT_TRUE(Saved) << Toolkit->GetLastOperationError();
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
		Source = Cast<DMaterialFunction>(Toolkit->GetActiveAsset());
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
	ASSERT_TRUE(Saved) << Toolkit->GetLastOperationError();
	EXPECT_TRUE(Notified);
}
