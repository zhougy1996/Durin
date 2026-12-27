#include "FMaterialEditor.h"
#include "MaterialEditorUI.h"
#include "MaterialFunctionEditingSession.h"
#include "Widgets/MaterialEditingSession.h"
#include "MaterialGraph.h"
#include "Misc/UnifiedError.h"
#include "Materials/Material.h"
#include "DObject/Class.h"
#include "DObject/Archive.h"
#include "Settings/MaterialEditorProfileSettings.h"
#include "Graph/MaterialGraphCanvas.h"
#include "Asset/Asset.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Editor/EditorEngine.h"
#include "Transactions/Transaction.h"
#include "Transactions/Transactor.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditor.h"

namespace Durin::MaterialEditor
{
	auto FMaterialEditor::RegisterUndo() -> void
	{
		if (UndoHandle.IsValid() || !EditorSession.GetEditor()) return;
		auto* Transactions = EditorSession.GetEditor()->GetTransactor();
		const auto Listener = [Weak = weak_from_this()](const FTransactionContext& Context, bool bSucceeded) {
			if (auto Owner = std::dynamic_pointer_cast<FMaterialEditor>(Weak.lock()); bSucceeded && Owner && Owner->IsEditorOpen())
				Owner->HandleTransaction(Context);
		};
		UndoHandle = Transactions->OnUndo().AddLambda(Listener);
		RedoHandle = Transactions->OnRedo().AddLambda(Listener);
	}

	auto FMaterialEditor::UnregisterUndo() -> void
	{
		if (UndoHandle.IsValid() && EditorSession.GetEditor())
		{
			auto* Transactions = EditorSession.GetEditor()->GetTransactor();
			Transactions->OnUndo().Remove(UndoHandle);
			Transactions->OnRedo().Remove(RedoHandle);
		}
		UndoHandle.Reset();
		RedoHandle.Reset();
	}

	auto FMaterialEditor::HandleTransaction(const FTransactionContext& Context) -> void
	{
		auto* Transactions = EditorSession.GetEditor()->GetTransactor();
		const auto Index = Transactions->FindTransactionIndex(Context.TransactionId);
		if (Index == INDEX_NONE) return;
		const auto* Entry = Transactions->GetTransaction(Index);
		const auto* Working = GetWorkingObject();
		if (!Working || !Entry || !std::ranges::contains(Entry->GetAffectedPackages(), Working->GetPackage())) return;

		std::visit([](auto Draft) {
			if (Draft->Graph) Draft->Graph->LinkGraphNodesFromMaterial();
		}, ActiveSession);
	}

	auto FMaterialEditor::ResetFunctionSession(DMaterialFunction& Source) -> bool
	{
		const auto Previous = GetFunctionSession();
		if (Previous && Previous->IsPublishing()) { SetError("Function publication is in progress."); return false; }
		if (!RequestDeactivate() || GetFunctionSession() != Previous || IsClosed()) return false;
		CaptureCanvasViewport();
		auto Session = std::make_shared<FMaterialFunctionEditingSession>();
		std::string Error;
		if (!Session->Initialize(Source, Error))
		{ SetError(std::move(Error)); return false; }
		auto* Function = Session->Function();
		Session->Canvas = std::make_unique<FMaterialGraphCanvas>(*Session->Graph,
			FMaterialGraphEditorServices{
				.ReportError = [this](std::string Message) { ErrorMessage = std::move(Message); },
				.OpenFunction = [this](std::string_view Path) { OpenReferencedMaterialAsset(*this, Path, DMaterialFunction::StaticClass()->GetQualifiedName().ToString()); }});
		if (const auto* State = ProfileSettings->FindViewport(Source.GetObjectPath()))
			Session->Canvas->SetViewport(State->Zoom, State->Pan);
		if (auto Initialized = Session->Preview.Initialize(*Function, GetWindowId()); !Initialized)
		{
			SetError(std::move(Initialized.error()));
			return false;
		}
		if (GetFunctionSession() != Previous || IsClosed()) return false;
		ReleaseActiveSession();
		if (IsClosed() || GetFunctionSession()) return false;
		std::get<FFunctionSessionPtr>(ActiveSession) = std::move(Session);
		return true;
	}

	auto FMaterialEditor::NavigateToNode(const FGuid& NodeId) -> bool
	{
		if (!IsFunctionEditor()) return false;
		const auto Session = GetFunctionSession();
		if (!IsEditorOpen() || !Session || !Session->Function()) return false;
		const auto& Nodes = Session->Function()->GetExpressionCollection().Expressions;
		return std::ranges::any_of(Nodes, [&](const auto& Node) { return Node->Id == NodeId; })
			&& Session->Canvas->SelectAndFrame(NodeId);
	}

}
