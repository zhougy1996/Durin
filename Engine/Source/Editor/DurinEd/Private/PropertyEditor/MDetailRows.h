#pragma once

#include "PropertyEditor/DetailColumns.h"
#include "Widgets/MTableRowBase.h"
#include "PropertyEditor/DetailFilters.h"
#include "PropertyEditor/PropertyEditorFactory.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"

namespace Durin::PropertyEditor
{
	class MDetailGroupRow : public MVerticalBox
	{
	public:
		struct FArguments
		{
			const FDetailGroup& Group;
			int32 Depth;
			TAttribute<bool> Expanded;
			std::function<void(bool)> Save;
			bool Favorite;
			std::shared_ptr<FDetailColumnSizeData> Size;
		};
		auto Construct(FArguments Args) -> void;
		auto RefreshHeader(const FDetailGroup& Group, bool Favorite) -> void;
		auto CanExpand() const -> bool { return bool(Save); }
		auto AddCell(const std::shared_ptr<MWidget>& Cell) -> void;
		auto ComponentReset(const FDetailMenuHost& Menu, const FDetailWidgetContext& Context,
			const FDetailFilterTarget& Target) -> std::shared_ptr<MButton>&;

	private:
		bool bFavorite = false;
		std::function<void(bool)> Save;
		auto OnStyleChanged() -> void override;
		auto UpdateCaption() -> void;
		// Widget visibility changes are deferred while input is dispatched.
		TAttribute<bool> IsExpanded;
		auto HasDynamicChildren() const -> bool override { return true; }
		auto UpdateChildrenAfterLayout() -> void override;
		int32 GroupDepth = 0;
		std::optional<bool> Wide;
		std::shared_ptr<MHorizontalBox> Header;
		std::shared_ptr<MEllipsisLabel> Caption;
		std::shared_ptr<MImage> Arrow;
		std::shared_ptr<MSizeBox> ActionSlot;
		std::shared_ptr<MVerticalBox> Body;
		std::shared_ptr<MDetailColumns> Components;
		std::shared_ptr<MButton> Reset;

	protected:
		std::shared_ptr<MDetailRow> Band;
		std::shared_ptr<MWidget> Title;
	};

	class MDetailCategoryHeader final : public MDetailGroupRow
	{
	public:
		auto SetMenu(FDetailMenuHost Menu, std::function<std::vector<FDetailMenuItem>()> Actions) -> void;
	};

	class MDetailValueCell final : public MDetailRow
	{
	public:
		struct FItem
		{
			std::shared_ptr<MWidget> Control;
			std::shared_ptr<MWidget> Widget;
		};

		static auto Create(const FDetailPropertyBinding& Property, const FDetailFilterTarget& Target, TAttribute<bool> Starred,
			const FPropertyEditorFactory& Factory, const FDetailMenuHost& Menu,
			const std::shared_ptr<FDetailColumnSizeData>& Size, MDetailGroupRow* InlineGroup, size_t Depth) -> FItem;
	};

}
namespace Durin
{
	class FDetailTreeNode;
	class MDetailTableRowBase : public MTableRowBase
	{
	public:
		PropertyEditor::FDetailBindingSet Bindings;
		std::vector<std::shared_ptr<MWidget>> Controls;
		std::shared_ptr<PropertyEditor::MDetailGroupRow> Header;
		std::weak_ptr<FDetailTreeNode> Node;
		auto HasCapturedControl() const -> bool
		{
			return std::ranges::any_of(Controls, [](const auto& Control) { return Control->HasCapture(); });
		}
		auto CanReuseRow() const -> bool override { return Bindings.Current; }
		auto ResetRow() -> void override { Bindings.Current = false; }
		auto ReleaseContent() -> void
		{
			SetContent(nullptr);
			Controls.clear();
			Header.reset();
			Bindings.Clear();
		}
	};

	class MDetailCategoryTableRow final : public MDetailTableRowBase {};
	class MDetailSingleItemRow final : public MDetailTableRowBase {};
}
