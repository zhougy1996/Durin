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
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditor.h"

namespace Durin::MaterialEditor
{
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
