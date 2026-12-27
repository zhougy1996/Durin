#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "Application/MonaUICommandList.h"
#include "Notifications/Notification.h"

namespace Durin
{
	class FFeedbackContext;
	class MWidget;
	class MButton;
	class MEditorTool;
	class MStatusIndicator;
	class MMenuAnchor;
	class MLabel;

	struct FStatusBarAction
	{
		enum class EKind { None, Invoke, CancelProgress, CancelSlowTask };
		EKind Kind = EKind::None;
		uint64 Id = 0;
		auto operator==(const FStatusBarAction&) const -> bool = default;
		DURINED_API auto Execute(FNotificationManager& Notifications, FFeedbackContext& Feedback) const -> bool;
	};

	// One publication per editor host. Presenters never consume log or notification streams.
	struct FStatusBarState
	{
		FMonaUICommand ContentDrawer, Console, Activity;
		uint32 Unread = 0;
		size_t ActiveTasks = 0;
		std::optional<ENotificationType> StatusType;
		FStatusBarAction Target;
		std::string Message, Action;
		bool bEnabled = false;
		std::function<void(FStatusBarAction)> Invoke;
		DURINED_API auto Update(const FNotificationManager& Notifications, const FFeedbackContext& Feedback, uint32 UnreadCount) -> void;
	};

	class DURINED_API FStatusBar : public std::enable_shared_from_this<FStatusBar>
	{
	public:
		static auto Create(std::weak_ptr<const FStatusBarState> Source, std::weak_ptr<FMonaUICommandList> Actions,
			std::shared_ptr<MWidget> Document = {}) -> std::shared_ptr<FStatusBar>;
		auto AsWidget() const -> const std::shared_ptr<MWidget>& { return Strip; }
		auto Refresh(float Width) -> void;
		auto IsChoosingDrawer() const -> bool;

	private:
		auto Initialize(std::shared_ptr<MWidget> Document) -> void;
		auto Execute(FMonaUICommand Command) const -> void;
		std::weak_ptr<const FStatusBarState> Source;
		std::weak_ptr<FMonaUICommandList> Actions;
		std::shared_ptr<MWidget> Strip;
		std::shared_ptr<MMenuAnchor> Overflow;
		std::shared_ptr<MEditorTool> Content, Console, Activity;
		std::shared_ptr<MButton> Task;
		std::shared_ptr<MStatusIndicator> Indicator;
		std::shared_ptr<MLabel> Message, Badge;
		FStatusBarAction Displayed;
	};
}
