#pragma once

#include "CoreMinimal.h"
#include "Panels/WorldOutlinerHierarchyModel.h"

namespace Durin
{
	template<typename ItemType> class MTreeView;
	class MEditableText;
	class MWidget;
}

namespace Durin::LevelEditor
{
	struct FLevelEditorCommands;
	struct FLevelEditorContext;

	// Each opening owns a fresh hierarchy, input bridge and retained widget tree.
	class FMonaWorldOutliner final
	{
	public:
		FMonaWorldOutliner(FLevelEditorContext& InContext, std::function<bool()> Before, std::weak_ptr<const FLevelEditorCommands> InCommands)
			: Context(InContext), BeforeSelection(std::move(Before)), Commands(std::move(InCommands)) {}
		~FMonaWorldOutliner();
		auto Content() -> std::shared_ptr<MWidget>;
		auto Close() -> void;
		auto GetTree() const -> std::shared_ptr<MTreeView<FOutlinerItem>>;
		auto GetSearch() const -> std::shared_ptr<MEditableText>;

	private:
		struct FView;
		FLevelEditorContext& Context;
		std::function<bool()> BeforeSelection;
		std::weak_ptr<const FLevelEditorCommands> Commands;
		std::shared_ptr<FView> View;
		std::shared_ptr<MWidget> Body;
	};
}
