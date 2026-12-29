#include "PropertyEditor/DetailTreeNode.h"
#include "PropertyEditor/DetailRowLayout.h"
#include "PropertyEditor/DetailLayoutNode.h"
#include "PropertyEditor/MDetailsRows.h"
#include "Engine/Actor.h"

namespace Durin
{
	using namespace PropertyEditor;

	auto FDetailLayoutNode::GenerateWidgetForTableView(FDetailRowContext& Context) const -> void
	{
		const auto Group = GetGroup();
		if (Group.Id.empty())
		{
			for (auto* Node : GetChildren()) Node->GenerateWidgetForTableView(Context);
			return;
		}
		FDetailRowContext Child{Context.List, Context.Args, Context.Path, &Context, &Group};
		Child.Section = GroupWidget.lock();
		if (Child.Section && (!Child.Section->IsMounted() ||
			(Context.Parent && (!Context.Section || !Context.Section->ContainsRow(*Child.Section)))))
			Child.Section.reset();
		Child.Path.push_back(Group.Id);
		for (auto* Node : GetChildren()) Node->GenerateWidgetForTableView(Child);
		if (Child.HeaderActions || !Child.Order.empty())
		{
			Child.Section->SetRows(std::move(Child.Order), Child.HeaderActions);
			Context.Order.push_back(Child.Section);
			GroupWidget = Child.Section;
		}
		else GroupWidget.reset();
	}

	auto FDetailItemNode::GenerateWidgetForTableView(FDetailRowContext& Context) const -> void
	{
		if (Editor) GeneratePropertyWidget(Context);
		else if (CustomWidget) GenerateCustomWidget(Context);
		else
		{
			// Inline channels share a reset button and menu. Retire them together.
			if (PropertyGroup.bInlineComponents && std::ranges::any_of(Children, [](const auto& Child) {
				auto Instance = Child->Widget.lock();
				return !Instance || Instance->Bindings.NeedsRebuild();
			})) GroupWidget.reset();
			FDetailLayoutNode::GenerateWidgetForTableView(Context);
		}
	}

	auto FDetailItemNode::GeneratePropertyWidget(FDetailRowContext& Context) const -> void
	{
		auto* Object = Editor->Owner.Get();
		if (!Object) return;
		const auto& Args = Context.Args;
		const auto Handle = Editor->GetHandle();
		if (Handle && Handle->GetEditState() == EPropertyEditState::Hidden)
		{
			// Keep watching the condition even when its entire group is absent.
			Args.Rows.Watches().Bind(Handle);
			return;
		}
		const bool Inline = Context.Group && Context.Group->bInlineComponents;
		const FDetailFilterTarget Target(*Editor, Inline);
		const bool Starred = Target.IsFavorite();
		if (Args.Filters.Favorites && !Starred) return;
		if (Target.Advanced && !Args.Filters.Advanced && !Args.Filtering()) return;
		if (Args.Filters.Modified && !Target.MatchesModified(Args.Rows.Watches(), Args.ModifiedChanged)) return;

		Context.Mount(Starred);
		auto Instance = Widget.lock();
		if (!Instance || Instance->Bindings.NeedsRebuild() || Instance->Starred != Starred || Instance->Parent.lock() != Context.Section)
		{
			Instance = std::make_shared<FDetailRowInstance>();
			Instance->Starred = Starred;
			Instance->Parent = Context.Section;
			const auto WidgetContext = Args.WidgetContext(*Object, Instance);
			const FPropertyEditorFactory::FEditNumber Edit = [Weak = std::weak_ptr(Instance), Submit = Args.EditNumber]
				(const auto& Binding, EMonaEdit Phase, FNumericValue Value) -> std::optional<FNumericValue> {
				return Submit(Weak, Binding, Phase, Value);
			};
			const FPropertyEditorFactory Factory{Instance->Bindings, WidgetContext, Args.ContextActor, Edit, Context.Group, ElementActions};
			Instance->Item = MDetailSingleItemRow::Create(*Editor, Target, Starred, Factory, Args.Menu, Args.ColumnSize,
				Inline ? Context.Section.get() : nullptr);
			Widget = Instance;
		}
		Context.AddItem(Instance, bCollectionHeader);
	}

	auto FDetailItemNode::GenerateCustomWidget(FDetailRowContext& Context) const -> void
	{
		auto* Object = GetObject();
		const auto& Args = Context.Args;
		if (!Object || Args.Filters.RestrictsRows()) return;
		auto Instance = Widget.lock();
		if (!Instance || Instance->Parent.lock() != Context.Section)
		{
			Instance = std::make_shared<FDetailRowInstance>();
			auto Control = CustomWidget->Create(Args.WidgetContext(*Object, Instance));
			if (!Control) return;
			Instance->Item = {Control, Control};
			if (auto Columns = std::dynamic_pointer_cast<MDetailColumnGroup>(Control))
			{
				Columns->ColumnSize = Args.ColumnSize;
				Columns->Menu = Args.Menu;
			}
			else
			{
				auto Row = std::make_shared<MSizeBox>();
				Row->SetContent(Control, {.Padding = std::dynamic_pointer_cast<MLabel>(Control) ? DetailTextPadding : DetailControlPadding});
				Instance->Item.Widget = Row;
			}
			Context.Mount();
			Instance->Parent = Context.Section;
			Widget = Instance;
		}
		else Context.Mount();
		Context.AddItem(Instance);
	}
}

namespace Durin::PropertyEditor
{
	auto FDetailRowContext::AddItem(const std::shared_ptr<FDetailRowInstance>& Instance, bool Header) -> void
	{
		Instance->Bindings.Current = true;
		List.Items.push_back(Instance);
		Args.Rows.Include(Instance->Bindings);
		if (Header) HeaderActions = Instance->Item.Widget;
		else Order.push_back(Instance->Item.Widget);
	}

	auto FDetailRowContext::Mount(bool Starred) -> void
	{
		if (!Parent || Mounted) return;
		Mounted = true;
		Parent->Mount();
		const auto Depth = Path.size() - 2;
		bool Expanded = true;
		std::function<void(bool)> Save;
		if (!Args.Filtering() && (!Group->bInlineComponents || Group->bInitiallyCollapsed))
		{
			const auto It = Args.Expansion.find(Path);
			Expanded = It == Args.Expansion.end() ? !Group->bInitiallyCollapsed : It->second;
			Save = [Write = Args.SaveExpansion, Key = Path](bool Open) { Write(Key, Open); };
		}
		const bool Favorite = Starred && Group->bInlineComponents;
		if (Section && Section->IsFavorite() != Favorite) Section.reset();
		if (Section) Section->UpdateHeader(*Group, Depth, Expanded, Save, Favorite);
		if (!Depth && !Group->bInlineComponents)
		{
			auto Category = std::static_pointer_cast<MDetailCategoryTableRow>(Section);
			if (!Category)
			{
				Category = std::make_shared<MDetailCategoryTableRow>();
				Category->Initialize(*Group, Depth, Expanded, Save, false, Args.ColumnSize);
			}
			if (Save)
			{
				List.Categories.push_back(Category);
				Category->SetMenu(Args.Menu, [Weak = List.weak_from_this()] {
					auto Rows = std::static_pointer_cast<MDetailsRows>(Weak.lock());
					return Rows ? Rows->CategoryActions() : std::vector<FDetailMenuItem>{};
				});
			}
			Section = Category;
		}
		else if (!Section)
		{
			Section = std::make_shared<MDetailGroupRow>();
			Section->Initialize(*Group, Depth, Expanded, std::move(Save), Favorite, Args.ColumnSize);
		}
	}
}
