#pragma once

#include "PropertyEditor/DetailColumns.h"
#include "PropertyEditor/DetailFilters.h"
#include "PropertyEditor/PropertyEditorFactory.h"

namespace Durin::PropertyEditor
{
	class MDetailGroupRow : public MVerticalBox
	{
	public:
		auto Initialize(const FDetailGroup& Group, size_t Depth, bool Expanded, std::function<void(bool)> InSave,
			bool Favorite, const std::shared_ptr<FDetailColumnSizeData>& Size) -> void;
		auto SetExpanded(bool Open) -> void;
		auto AddCell(const std::shared_ptr<MWidget>& Cell) -> void;
		auto ComponentReset(const FDetailMenuHost& Menu, const FDetailWidgetContext& Context,
			const FDetailFilterTarget& Target) -> std::shared_ptr<MButton>&;

	private:
		bool bFavorite = false;
		std::function<void(bool)> Save;
		auto OnStyleChanged() -> void override;
		auto UpdateCaption() -> void;
		// Widget visibility changes are deferred while input is dispatched.
		bool bExpanded = true;
		auto HasDynamicChildren() const -> bool override { return true; }
		auto UpdateChildrenAfterLayout() -> void override;
		size_t GroupDepth = 0;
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

	class MDetailCategoryTableRow final : public MDetailGroupRow
	{
	public:
		auto SetMenu(FDetailMenuHost Menu, std::function<std::vector<FDetailMenuItem>()> Actions) -> void;
	};

	class MDetailSingleItemRow final : public MDetailRow
	{
	public:
		struct FItem
		{
			std::shared_ptr<MWidget> Control;
			std::shared_ptr<MWidget> Widget;
		};

		static auto Create(const FRetainedPropertyRow& Property, const FDetailFilterTarget& Target, bool Starred,
			const FPropertyEditorFactory& Factory, const FDetailMenuHost& Menu,
			const std::shared_ptr<FDetailColumnSizeData>& Size, MDetailGroupRow* InlineGroup, size_t Depth) -> FItem;
	};

	struct FDetailRowInstance
	{
		FDetailBindingSet Bindings;
		std::vector<std::shared_ptr<MWidget>> Controls;
		std::shared_ptr<MWidget> Custom;
	};
}
