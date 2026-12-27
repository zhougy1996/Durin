#pragma once

#include "Toolkits/MonaAssetEditorToolkit.h"
#include "Toolkits/AssetEditorSession.h"

namespace Durin
{
	// Property-only editors share document commands and the active Details binding.
	class DURINED_API FDetailsAssetToolkit : public FMonaAssetEditorToolkit
	{
	public:
		auto GetLastOperationError() const -> std::string override { return Error; }
		auto GetUndoDescription() const -> std::string override { return Session.GetUndoDescription(); }
		auto GetRedoDescription() const -> std::string override { return Session.GetRedoDescription(); }

	protected:
		virtual auto DescribeAsset(DObject&) -> std::string { return {}; }
		auto PostInitAssetEditor() -> void override;
		auto CanEditAssets() const -> bool override;
		auto CreatePanels() -> FAssetEditorPanels override;
		auto UpdatePanels(DObject& Asset) -> void override;
		auto CustomizeDetails(IDetailLayoutBuilder&) -> void override {}
		auto SetError(std::string Message) -> void override { Error = std::move(Message); }
		auto OnActivateAsset(DObject& Object) -> void override;
		auto OnSaveAsset(DObject& Object) -> bool override;
		auto OnDiscardAsset(DObject& Object) -> bool override;
		auto OnIsAssetDirty(const DObject& Object) const -> bool override { return Session.IsDirty(&Object); }
		auto OnCanSaveAsset(const DObject& Object) const -> bool override;
		auto OnCanUndo() const -> bool override { return Session.CanUndo(); }
		auto OnCanRedo() const -> bool override { return Session.CanRedo(); }
		auto OnUndo() -> bool override { return RequestDeactivate() && Session.Undo(); }
		auto OnRedo() -> bool override { return RequestDeactivate() && Session.Redo(); }

	private:
		FAssetEditorSession Session;
		std::shared_ptr<MButton> Save;
		std::shared_ptr<MWrappedLabel> Description, Issue;
		std::string Error;
	};
}
