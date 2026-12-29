#pragma once

#include "PropertyEditor/MDetailRows.h"
#include "PropertyEditor/IDetailTreeNode.h"

namespace Durin::PropertyEditor
{
	// Borrowed for one projection. Only the individual callbacks survive construction.
	struct FDetailRowProjection
	{
		FDetailRowBindings& Rows;
		const FDetailFilters& Filters;
		bool Searching;
		const std::map<std::vector<std::string>, bool>& Expansion;
		std::shared_ptr<FDetailColumnSizeData> ColumnSize;
		FDetailMenuHost Menu;
		TObjectKey<AActor> ContextActor;
		std::function<FDetailWidgetContext(DObject&, std::weak_ptr<FDetailRowInstance>)> WidgetContext;
		std::function<std::optional<FNumericValue>(std::weak_ptr<FDetailRowInstance>,
			const std::shared_ptr<FNumericPropertyEdit>&, EMonaEdit, FNumericValue)> EditNumber;
		std::function<void(const std::vector<std::string>&, bool)> SaveExpansion;
		std::function<void()> ModifiedChanged;

		auto Filtering() const -> bool { return Searching || Filters.RestrictsRows(); }
	};

	class MDetailsRows final : public MScrollBox
	{
	public:
		auto Populate(FDetailTreeNodes Roots, std::string RootId, const FDetailRowProjection& Args) -> void;
		auto CategoryActions() -> std::vector<FDetailMenuItem>;
		auto HasCapturedRow() const -> bool;

	private:
		friend struct FDetailRowContext;
		auto HasDynamicChildren() const -> bool override { return true; }
		auto UpdateChildrenAfterLayout() -> void override;

		std::vector<std::shared_ptr<MDetailCategoryTableRow>> Categories;
		std::shared_ptr<MDetailRowBox> Body = std::make_shared<MDetailRowBox>();
		std::vector<std::shared_ptr<FDetailRowInstance>> Items;
		std::shared_ptr<FDetailColumnSizeData> ColumnSize;
		float PreviousWidth = 0;
	};
}
