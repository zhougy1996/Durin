#pragma once

#include "CoreMinimal.h"
#include "ILevelEditor.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Workspace/LevelEditorContext.h"

namespace Durin::Tests
{
	// Supplies the fixture's document and selection to modes without opening a toolkit window.
	class FLevelEditorModeTestHost final : public LevelEditor::ILevelEditor
	{
	public:
		explicit FLevelEditorModeTestHost(LevelEditor::FLevelEditorContext& InWorkspace, DAssetEditorSubsystem* InAssetEditors = nullptr)
			: Workspace(InWorkspace), AssetEditors(InAssetEditors) {}
		auto GetAssetEditorSubsystem() const -> DAssetEditorSubsystem* override { return AssetEditors.Get(); }
		auto GetSelectionSet() const -> const LevelEditor::FLevelEditorSelectionSet* override { return &Workspace.GetSelectionSet(); }
		auto GetMutableSelectionSet() -> LevelEditor::FLevelEditorSelectionSet* override { return &Workspace.GetMutableSelectionSet(); }
		auto GetElementSelection() const -> const LevelEditor::FComponentElementSelection* override { return &Workspace.ElementSelection; }
		auto GetMutableElementSelection() -> LevelEditor::FComponentElementSelection* override { return &Workspace.ElementSelection; }
		auto GetLevel() const -> DLevel* override { return Workspace.GetLevel(); }
		auto IsReadOnly() const -> bool override { return Workspace.IsReadOnly(); }
		auto GetActorEditor() const -> DEditorActorSubsystem* override { return Workspace.GetActorEditor(); }
		auto ActivateViewportEditMode(std::string_view Id) -> bool override
		{
			return Workspace.Viewport && Workspace.Viewport->ActivateEditMode && Workspace.Viewport->ActivateEditMode(Id);
		}
		void EndModeTransform(const LevelEditor::DEdMode& Mode, bool bDeactivating) override
		{
			if (Workspace.Viewport && Workspace.Viewport->EndModeTransform)
				Workspace.Viewport->EndModeTransform(Mode, bDeactivating);
		}
		auto CancelViewportTransform() -> bool override
		{
			return !Workspace.Viewport || !Workspace.Viewport->CancelTransform || Workspace.Viewport->CancelTransform();
		}
		auto ReportEditError(std::string Message) -> void override { Workspace.SetError(std::move(Message)); }
	private:
		LevelEditor::FLevelEditorContext& Workspace;
		TStrongObjectPtr<DAssetEditorSubsystem> AssetEditors;
	};
}
