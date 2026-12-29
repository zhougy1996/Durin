#pragma once

#include "CoreMinimal.h"
#include "DObject/WeakObjectPtr.h"
#include "Widgets/MListView.h"

namespace Durin { class DEditorEngine; class FNotificationManager; struct FNotification; class MButton; class MLabel; }

namespace Durin::MainFrame
{
	class MActivityToasts final : public MVerticalBox
	{
	public:
		static auto Create(DEditorEngine& Editor) -> std::shared_ptr<MActivityToasts>;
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
		static auto Create(DEditorEngine& Editor) -> std::shared_ptr<MActivityHistory>;

	private:
		auto OnRootChanged() -> void override { RequestWidgetUpdate(); }
		auto OnWidgetUpdate() -> void override;
		auto Construct(DEditorEngine& Editor) -> void;
		TWeakObjectPtr<DEditorEngine> Host;
		std::shared_ptr<MButton> Clear;
		std::shared_ptr<MLabel> Summary;
		std::shared_ptr<MListView> List;
		uint64 Newest = 0;
		size_t Count = 0;
	};
}
