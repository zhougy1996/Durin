#include "PropertyEditor/DetailTreeNode.h"
#include "PropertyEditor/DetailLayoutNode.h"
#include "PropertyEditor/MDetailsRows.h"
#include "Engine/Actor.h"

namespace Durin
{
	using namespace PropertyEditor;

	auto FDetailLayoutNode::ProjectRows(FDetailRowContext& Context) const -> void
	{
		auto Group = GetGroup();
		if (Group.Id.empty())
		{
			for (auto* Node : GetChildren()) Node->ProjectRows(Context);
			return;
		}

		const auto Index = Context.Rows.size();
		auto& Row = Context.Add();
		Context.Path.push_back(Group.Id);
		Row.Group = std::move(Group);
		if (!Context.Args.Filtering() && (!Row.Group.bInlineComponents || Row.Group.bInitiallyCollapsed))
		{
			Row.Path = Context.Path;
			const auto It = Context.Args.Expansion.find(Row.Path);
			Row.Expanded = It == Context.Args.Expansion.end() ? !Row.Group.bInitiallyCollapsed : It->second;
		}

		Context.Parent = Index;
		for (auto* Node : GetChildren()) Node->ProjectRows(Context);
		Context.Path.pop_back();
		auto& Heading = Context.Rows[Index];
		Context.Parent = Heading.Parent;
		Heading.Expandable = Context.Rows.size() > Index + 1;
		if (!Heading.Expandable && Heading.Cells.empty()) Context.Rows.pop_back();
		else Context.List.AssignId(Heading, PlacementId);
	}

	auto FDetailItemNode::ProjectRows(FDetailRowContext& Context) const -> void
	{
		if (Editor) ProjectProperty(Context);
		else if (CustomWidget) ProjectCustom(Context);
		else FDetailLayoutNode::ProjectRows(Context);
	}

	auto FDetailItemNode::ProjectProperty(FDetailRowContext& Context) const -> void
	{
		if (!Editor->Owner.Get()) return;
		const auto& Args = Context.Args;
		const auto Handle = Editor->GetHandle();
		// Permissions can change while the editor is offscreen or its branch is collapsed.
		Context.Watches.Bind(Handle);
		if (Handle && Handle->GetEditState() == EPropertyEditState::Hidden) return;
		const bool Inline = Context.Parent != FDetailPlacement::Root && Context.Rows[Context.Parent].Group.bInlineComponents;
		FDetailFilterTarget Target(*Editor, Inline);
		const bool Starred = Target.IsFavorite();
		if (Args.Filters.Favorites && !Starred) return;
		if (Target.Advanced && !Args.Filters.Advanced && !Args.Filtering()) return;
		if (Args.Filters.Modified && !Target.MatchesModified(Context.Watches, Args.ModifiedChanged)) return;

		auto& Row = Inline || bCollectionHeader ? Context.Rows[Context.Parent] : Context.Add();
		Row.Cells.push_back({*Editor, std::move(Target), ElementActions, Starred});
		if (!Inline && !bCollectionHeader) Context.List.AssignId(Row, PlacementId);
	}

	auto FDetailItemNode::ProjectCustom(FDetailRowContext& Context) const -> void
	{
		auto* Object = GetObject();
		const auto& Args = Context.Args;
		if (!Object || Args.Filters.RestrictsRows()) return;
		// Custom factories can decline a placement. Resolve them before pruning empty groups.
		auto Instance = Widget.lock();
		if (!Instance)
		{
			Instance = std::make_shared<FDetailRowInstance>();
			auto Control = CustomWidget->Create(Args.Factory.WidgetContext(*Object, Instance));
			if (!Control) return;
			Instance->Custom = Control;
			Widget = Instance;
		}
		auto& Row = Context.Add();
		Row.Custom = std::move(Instance);
		Context.List.AssignId(Row, PlacementId);
	}
}
