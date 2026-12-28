#pragma once

#include "Toolkits/AssetEditorToolkit.h"
#include "PropertyEditor/MonaDetailsView.h"

namespace Durin
{
	class MWindow;
	class FStatusBar;
	class MDocumentTabWell;
	class MSplitter;

	struct FAssetEditorPanels
	{
		std::shared_ptr<MWidget> Toolbar;
		std::shared_ptr<MWidget> Preview;
		std::shared_ptr<MWidget> DocumentStatus;
		std::shared_ptr<MWidget> Inspector;
	};

	// Shared native presentation. Asset ownership and close admission remain in FAssetEditorToolkit.
	class DURINED_API FMonaAssetEditorToolkit : public FAssetEditorToolkit
	{
	public:
		auto OnClose() -> void override;
		auto OnPackageReloaded(DPackage* Previous, DPackage* Replacement) -> void final;
		auto Tick(float DeltaSeconds) -> void override;
		auto UsesNativeWindow() const -> bool final { return true; }
		auto RequestDeactivate() -> bool override;
		auto ResetLayout() -> void override;
		auto GetWorkspaceContent() -> std::shared_ptr<MWidget>;
		// Only present after mounting a workspace that uses the default inspector.
		auto GetDetailsView() const -> const std::shared_ptr<IMonaDetailsView>& { return DetailsView; }

	protected:
		using FMountWindow = std::function<bool(const std::shared_ptr<MWindow>&, const std::shared_ptr<MWidget>&)>;
		auto TryOpenWorkspace(const FMountWindow& Mount) -> bool;
		auto GetPresentedAsset() const -> DObject*;
		auto OnActivateAsset(DObject& Object) -> void override;
		auto FocusEditorView() -> void final;
		auto GetNativeHandle() const -> void* final;
		static auto MakeViewportPanel(std::shared_ptr<MWidget> Controls, std::shared_ptr<MWidget> Viewport,
			std::shared_ptr<MLabel>& OverlayText) -> std::shared_ptr<MWidget>;
		auto FinishActivePropertyEdit(bool bCommit) -> bool;
		virtual auto CreatePanels() -> FAssetEditorPanels = 0;
		virtual auto OnAssetReloaded(DObject&) -> void {}
		virtual auto CustomizeDetails(IDetailLayoutBuilder&) -> void {}
		virtual auto SetError(std::string Message) -> void;

	private:
		auto CreateInspector() -> void;
		auto CloseWindowSurface() -> void;
		std::shared_ptr<IMonaDetailsView> DetailsView;
		std::shared_ptr<MWindow> Window;
		std::shared_ptr<MVerticalBox> Root;
		std::shared_ptr<MSplitter> Splitter;
		std::shared_ptr<FStatusBar> StatusBar;
		std::shared_ptr<MDocumentTabWell> Tabs;
		bool bOpenFailed = false;
	};
}
