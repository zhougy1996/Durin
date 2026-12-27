#pragma once

#include "CoreMinimal.h"
#include "DObject/WeakObjectPtr.h"
#include "Widgets/MWidget.h"

namespace Durin { class DEditorEngine; class FNotificationManager; struct FNotification; class MButton; class MLabel; }

namespace Durin::MainFrame
{
	class MActivityToasts final : public MVerticalBox
	{
	public:
		explicit MActivityToasts(DEditorEngine& Editor);
		static auto VisibleToasts(const FNotificationManager& Notifications) -> std::vector<FNotification>;
		auto Refresh() -> void;

	private:
		TWeakObjectPtr<DEditorEngine> Host;
		auto IsSelfHitTestVisible() const -> bool override { return false; }
	};

	class MActivityHistory final : public MVerticalBox
	{
	public:
		static auto Create(DEditorEngine& Editor) -> std::shared_ptr<MActivityHistory>;
		auto Refresh() -> void;

	private:
		auto Construct(DEditorEngine& Editor) -> void;
		TWeakObjectPtr<DEditorEngine> Host;
		std::shared_ptr<MButton> Clear;
		std::shared_ptr<MLabel> Summary;
		std::shared_ptr<MListView> List;
		uint64 Newest = 0;
		size_t Count = 0;
	};
}
