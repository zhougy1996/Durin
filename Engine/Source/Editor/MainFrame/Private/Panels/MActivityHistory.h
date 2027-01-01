#pragma once

#include "CoreMinimal.h"
#include "DObject/WeakObjectPtr.h"
#include "Widgets/MIndexListView.h"

namespace Durin { class DEditorEngine; class FNotificationManager; struct FNotification; class MButton; class MLabel; }

namespace Durin::MainFrame
{
	class MActivityToasts final : public MVerticalBox
	{
	public:
		struct FArguments { DEditorEngine& Editor; };
		auto Construct(FArguments Args) -> void;
		static auto VisibleToasts(const FNotificationManager& Notifications) -> std::vector<FNotification>;

	private:
		auto OnRootChanged() -> void override { RequestWidgetUpdate(); }
		auto OnWidgetUpdate() -> void override;
		TWeakObjectPtr<DEditorEngine> Host;
		auto IsSelfHitTestVisible() const -> bool override { return false; }
	};

	class MActivityHistory final : public MVerticalBox
	{
	public:
		struct FArguments { DEditorEngine& Editor; };
		auto Construct(FArguments Args) -> void;

	private:
		auto OnRootChanged() -> void override { RequestWidgetUpdate(); }
		auto OnWidgetUpdate() -> void override;
		TWeakObjectPtr<DEditorEngine> Host;
		std::shared_ptr<MButton> Clear;
		std::shared_ptr<MLabel> Summary;
		std::shared_ptr<MIndexListView> List;
		uint64 Newest = 0;
		size_t Count = 0;
	};
}
