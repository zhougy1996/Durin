#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "Application/MonaUICommandList.h"
#include "Misc/FeedbackContext.h"
#include "Widgets/MonaAttribute.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class FNotificationManager;
	class MEditorTool;
	class MMenuAnchor;

	// One source per host. The modal presenter and the strip share the same slow task sample.
	struct FStatusBarSource
	{
		FMonaUICommand ContentDrawer, Console, Activity;
		TAttribute<uint32> Unread;
		TAttribute<FNotificationManager*> Notifications;
		std::optional<FSlowTaskSnapshot> SlowTask;
	};

	class MStatusBar final : public MVerticalBox
	{
	public:
		DURINED_API static auto Create(std::weak_ptr<const FStatusBarSource> Source, std::weak_ptr<FMonaUICommandList> Actions,
			std::shared_ptr<MWidget> Document = {}) -> std::shared_ptr<MStatusBar>;
		DURINED_API auto IsChoosingDrawer() const -> bool;

	private:
		struct FCounts
		{
			uint32 Unread = 0;
			size_t Active = 0;
			auto operator==(const FCounts&) const -> bool = default;
		};
		auto Initialize(std::shared_ptr<MWidget> Document) -> void;
		auto IsBound() const -> bool { return !Source.expired() && !Actions.expired(); }
		auto IsCompact() const -> bool { return GetSurfaceSize().x < 500; }
		std::weak_ptr<const FStatusBarSource> Source;
		std::weak_ptr<FMonaUICommandList> Actions;
		std::shared_ptr<MMenuAnchor> Overflow;
		std::shared_ptr<MEditorTool> Content, Console;
		TMonaAttribute<FCounts, EMonaInvalidateWidgetReason::None> Counts;
		std::string ConsoleLabel, ActivityLabel;
	};
}
