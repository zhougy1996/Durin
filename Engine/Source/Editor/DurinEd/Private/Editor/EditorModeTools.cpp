#include "EditorModeManager.h"
#include "ILevelEditor.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Editor/EditorEngine.h"
#include "Threading/RunnableThread.h"

namespace Durin::LevelEditor
{
	FEditorModeTools::FEditorModeTools()
	{
	}

	FEditorModeTools::~FEditorModeTools()
	{
		try { DeactivateAllModes(); }
		catch (const std::exception& Error) { DURIN_ERROR("Editor mode shutdown failed: {}", Error.what()); }
	}

	void FEditorModeTools::ExitActiveMode(ILevelEditor& Editor, bool bDeactivating)
	{
		Editor.EndModeTransform(*ActiveMode, bDeactivating);
		ActiveMode->Exit(Editor, bDeactivating);
	}

	auto FEditorModeTools::Activate(std::string_view Id, ILevelEditor& Editor) -> bool
	{
		auto* AssetEditors = Editor.GetAssetEditorSubsystem();
		if (!AssetEditors) return false;
		if (ActiveMode && GetActiveModeId() == Id)
		{
			const auto* Mode = AssetEditors->FindAvailableMode(Id, Editor);
			if (!Mode) return false;
			if (ActiveMode->GetClass() == Mode->GetClass()) return true;
		}
		TStrongObjectPtr<DEdMode> NextMode(AssetEditors->CreateEditorMode(Id, Editor));
		if (!NextMode) return false;
		if (ActiveMode) ExitActiveMode(Editor, false);
		ActiveMode = std::move(NextMode);
		LastEditor = &Editor;
		ActiveMode->Enter(Editor);
		return true;
	}

	auto FEditorModeTools::Synchronize(ILevelEditor& Editor) -> void
	{
		LastEditor = &Editor;
		auto* AssetEditors = Editor.GetAssetEditorSubsystem();
		const auto* Default = ActiveMode && AssetEditors ? AssetEditors->FindAvailableMode(GetActiveModeId(), Editor) : nullptr;
		if (ActiveMode && (!Default || Default->GetClass() != ActiveMode->GetClass()))
		{
			ExitActiveMode(Editor, true);
			ActiveMode.Reset();
		}
		if (!ActiveMode) Activate("Select", Editor);
	}

	auto FEditorModeTools::Tick(ILevelEditor& Editor, FLevelEditorViewportClient& Client, const FSceneView& View,
		FLevelEditorViewportInput& Input, DTransactor* Transactions) -> bool
	{
		Synchronize(Editor);
		if (!ActiveMode) return false;
		const bool bHandled = ActiveMode->Tick(Editor, Client, View, Input, Transactions);
		if (ActiveMode && ActiveMode->ShouldExit()) Activate("Select", Editor);
		return bHandled;
	}

	auto FEditorModeTools::DeactivateAllModes(ILevelEditor* Editor) -> void
	{
		if (ActiveMode && (Editor || LastEditor)) ExitActiveMode(Editor ? *Editor : *LastEditor, true);
		ActiveMode.Reset();
		LastEditor = nullptr;
	}

	auto FEditorModeTools::ForgetEditor(const ILevelEditor& Editor) -> void
	{
		if (LastEditor != &Editor) return;
		ActiveMode.Reset();
		LastEditor = nullptr;
	}
} // namespace Durin::LevelEditor

namespace Durin
{
	auto GLevelEditorModeTools(DEditorEngine& Editor) -> LevelEditor::FEditorModeTools&
	{
		CheckGameThread();
		if (!Editor.LevelEditorModeTools) Editor.LevelEditorModeTools = std::make_unique<LevelEditor::FEditorModeTools>();
		return *Editor.LevelEditorModeTools;
	}
}
