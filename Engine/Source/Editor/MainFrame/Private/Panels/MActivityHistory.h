#pragma once

#include "DObject/WeakObjectPtr.h"
#include "Widgets/MWidget.h"

namespace Durin { class DEditorEngine; class MButton; class MLabel; }

namespace Durin::MainFrame
{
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
