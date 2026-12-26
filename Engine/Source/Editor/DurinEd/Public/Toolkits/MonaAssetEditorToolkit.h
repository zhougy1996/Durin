#pragma once

#include "Toolkits/AssetEditorToolkit.h"
#include "PropertyEditor/MonaDetailsView.h"

namespace Durin
{
	class MWindow;
	class MSplitter;

	struct FAssetEditorPanels
	{
		std::shared_ptr<MWidget> Toolbar;
		std::shared_ptr<MWidget> Preview;
	};

	// Shared native presentation. Asset ownership and close admission remain in FAssetEditorToolkit.
	class DURINED_API FMonaAssetEditorToolkit : public FBaseAssetToolkit
	{
	public:
		auto OnClose() -> void override;
		auto OnPackageReloaded(DPackage* Previous, DPackage* Replacement) -> void final;
		auto OnDrawToolkit(bool bActive) -> bool final;
		auto RequestDeactivate() -> bool override;
		auto ResetLayout() -> void override;
		auto GetWorkspaceContent() -> std::shared_ptr<MWidget>;
		auto RefreshWorkspace() -> void;
		auto GetDetailsView() const -> const std::shared_ptr<IMonaDetailsView>& { return DetailsView; }

	protected:
		auto PostInitAssetEditor() -> void override;
		auto OnActivateAsset(DObject& Object) -> void override;
		auto FocusEditorView() -> void final;
		auto GetNativeHandle() const -> void*;
		auto FinishActivePropertyEdit(bool bCommit) -> bool;
		virtual auto CreatePanels() -> FAssetEditorPanels = 0;
		virtual auto UpdatePanels(DObject& Asset) -> void = 0;
		virtual auto OnAssetReloaded(DObject&) -> void {}
		virtual auto SuspendPreview() -> void {}
		virtual auto CustomizeDetails(IDetailLayoutBuilder& Builder) -> void = 0;
		virtual auto SetError(std::string Message) -> void;

	private:
		auto OpenWorkspace() -> bool;
		auto UpdateTabs(DObject& Asset) -> void;
		auto CloseWindowSurface() -> void;
		std::shared_ptr<IMonaDetailsView> DetailsView;
		std::shared_ptr<MWindow> Window;
		std::shared_ptr<MVerticalBox> Root;
		std::shared_ptr<MSplitter> Splitter;
		std::shared_ptr<MBorder> Tabs;
		std::vector<std::pair<FObjectKey, std::string>> Documents;
		FObjectKey SelectedTab;
		bool bOpenFailed = false;
	};
}
