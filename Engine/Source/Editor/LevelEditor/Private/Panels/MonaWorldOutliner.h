#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class MEditableText;
	class MTreeView;
	class MWindow;
	class MWidget;
}

namespace Durin::LevelEditor
{
	struct FLevelEditorCommands;
	struct FLevelEditorContext;

	// Each opening owns a fresh hierarchy, input bridge and retained widget tree.
	class FMonaWorldOutliner : public std::enable_shared_from_this<FMonaWorldOutliner>
	{
	public:
		FMonaWorldOutliner(FLevelEditorContext& InContext, std::function<bool()> Before, std::weak_ptr<const FLevelEditorCommands> InCommands)
			: Context(InContext), BeforeSelection(std::move(Before)), Commands(std::move(InCommands)) {}
		~FMonaWorldOutliner();
		auto Open(std::function<bool()> Activate) -> void;
		auto Attach(const std::shared_ptr<MWindow>& Panel) -> bool;
		auto Content() -> std::shared_ptr<MWidget>;
		auto IsOpen() const -> bool;
		auto Refresh() -> void;
		auto Close() -> void;
		auto GetTree() const -> std::shared_ptr<MTreeView>;
		auto GetSearch() const -> std::shared_ptr<MEditableText>;

	private:
		struct FView;
		FLevelEditorContext& Context;
		std::function<bool()> BeforeSelection;
		std::weak_ptr<const FLevelEditorCommands> Commands;
		std::weak_ptr<MWindow> Window;
		std::shared_ptr<FView> View;
		std::shared_ptr<MWidget> Body;
	};
}
