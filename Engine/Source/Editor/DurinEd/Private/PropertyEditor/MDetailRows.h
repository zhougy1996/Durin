#pragma once

#include "PropertyEditor/DetailColumns.h"
#include "PropertyEditor/DetailFilters.h"
#include "PropertyEditor/PropertyEditorFactory.h"

namespace Durin::PropertyEditor
{
	class MDetailRowBox final : public MVerticalBox
	{
	public:
		auto Reconcile(std::vector<std::shared_ptr<MWidget>> Order) -> void;
	};

	class MDetailGroupRow : public MVerticalBox
	{
	public:
		auto Initialize(const FDetailGroup& Group, size_t Depth, bool Expanded, std::function<void(bool)> InSave,
			bool Favorite, const std::shared_ptr<FDetailColumnSizeData>& Size) -> void;
		auto Expand(bool Open) -> void;
		auto SetRows(std::vector<std::shared_ptr<MWidget>> Order, const std::shared_ptr<MWidget>& Actions) -> void;
		auto UpdateHeader(const FDetailGroup& Group, size_t Depth, bool Expanded, std::function<void(bool)> InSave, bool Favorite) -> void;
		auto ContainsRow(const MWidget& Row) const -> bool { return Row.GetParent() == Body; }
		auto IsFavorite() const -> bool { return bFavorite; }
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
		std::shared_ptr<MDetailRowBox> Body = std::make_shared<MDetailRowBox>();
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
		MDetailSingleItemRow::FItem Item;
		std::weak_ptr<MDetailGroupRow> Parent;
		bool Starred = false;
	};
}
