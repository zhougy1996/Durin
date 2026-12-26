#pragma once

#include "CoreMinimal.h"
#include "Panels/ContentBrowserPanel.h"
#include "Panels/ContentBrowserDrag.h"

namespace Durin::ContentBrowser::Private
{
	// Only gesture and traversal state lives as long as this presenter.
	class FContentBrowserImGuiView final
	{
	public:
		explicit FContentBrowserImGuiView(FContentBrowserPanel& InBrowser) : Browser(InBrowser) {}
		auto DrawBrowserContents() -> void;
		auto HasActiveDrag() const -> bool;
		auto ResetDrag() -> void { DragSnapshot.reset(); }

	private:
		friend struct FContentBrowserPanelTestAccess;
		FContentBrowserPanel& Browser;
		std::shared_ptr<const FDragSnapshot> DragSnapshot;
		auto QueueTreeAction(std::function<void()> Action) -> void;
		auto QueueContentAction(std::function<void()> Action) -> void;
		auto ExecuteTreeAction() -> void;
		auto ExecuteContentAction() -> void;
		auto DrawToolbar() -> void;
		auto DrawDirectoryTree() -> void;
		auto DrawDirectoryNode(const std::filesystem::path& Path, std::string_view Label, bool bMountRoot) -> void;
		auto DrawContentArea() -> void;
		auto DrawGrid() -> void;
		auto DrawDetails() -> void;
		auto DrawActions(std::vector<FBrowserAction> Actions) -> void;
		auto DrawBackgroundContextMenu() -> void;
		auto DrawSelectionDetails() -> void;
		auto DrawDialogs() -> void;
		auto BeginAssetDragDrop(const FContentBrowserItem& Item) -> void;
		auto AcceptAssetDrop(std::string_view DestinationDirectory, bool bPhysicalDirectory = false) -> void;
		auto SelectItem(size_t Index) -> void;
		auto DrawRenameEditor(const FContentBrowserItem& Item) -> void;
		bool bContentItemHovered = false;
		bool bBackgroundContextPending = false;
		bool bRenameEditorHovered = false;
		std::function<void()> DeferredTreeAction;
		std::function<void()> DeferredContentAction;
	};
}
