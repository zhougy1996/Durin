#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectKey.h"
#include "Delegates/Delegate.h"

namespace Durin
{
	class DTransactor;
}

namespace Durin
{
	class FNotificationManager;
	struct FNotification;
}

namespace Durin::MainFrame
{
	// Identifies an editor-host status-bar tool action selected this frame.
	enum class EEditorStatusBarAction : uint8
	{
		None,
		ContentBrowser,
		Console,
		ActivityHistory,
	};

	// Draws active notifications and transaction feedback over the editor.
	class FEditorNotificationOverlay final
	{
	public:
		FEditorNotificationOverlay() = default;
		~FEditorNotificationOverlay();
		// Publishes transaction presentation feedback without requiring an ImGui frame.
		auto Tick(FNotificationManager& Notifications, DTransactor& Transactions) -> void;
		auto GetStatusBarHeight() const -> float;
		auto DrawStatusBar(
			FNotificationManager& Notifications,
			EEditorStatusBarAction SelectedDrawer,
			uint32 ConsoleUnreadCount) -> EEditorStatusBarAction;
		static auto VisibleToasts(const FNotificationManager& Notifications) -> std::vector<FNotification>;
		auto DrawToasts(FNotificationManager& Notifications) -> void;

	private:
		auto UnbindTransactions() -> void;
		static auto PublishTransaction(FNotificationManager& Notifications, std::string Message, bool bUndo, bool bSucceeded) -> void;
		FObjectKey TransactionSource;
		FDelegateHandle StateHandle;
		FDelegateHandle UndoHandle;
		FDelegateHandle RedoHandle;
	};
}
