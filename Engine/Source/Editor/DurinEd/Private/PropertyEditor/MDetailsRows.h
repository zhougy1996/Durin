#pragma once

#include "PropertyEditor/DetailTreeNode.h"
#include "PropertyEditor/IDetailTreeNode.h"
#include "Widgets/MTreeView.h"

namespace Durin::PropertyEditor
{
	struct FDetailRowFactory
	{
		std::shared_ptr<FDetailColumnSizeData> ColumnSize;
		FDetailMenuHost Menu;
		TObjectKey<AActor> ContextActor;
		std::function<FDetailWidgetContext(DObject&, std::weak_ptr<FDetailRowInstance>)> WidgetContext;
		std::function<std::optional<FNumericValue>(std::weak_ptr<FDetailRowInstance>,
			const std::shared_ptr<FNumericPropertyEdit>&, EMonaEdit, FNumericValue)> EditNumber;
		std::function<void(const std::vector<std::string>&, bool)> SaveExpansion;
	};

	// Queries and filter references are borrowed only while projecting the layout.
	struct FDetailRowProjection
	{
		const FDetailFilters& Filters;
		bool Searching;
		const std::map<std::vector<std::string>, bool>& Expansion;
		FDetailRowFactory Factory;
		std::function<void()> ModifiedChanged;

		auto Filtering() const -> bool { return Searching || Filters.RestrictsRows(); }
	};

	class MDetailsRows final : public MCompoundWidget
	{
	public:
		auto InvalidateProperty(DObject& Owner, const FProperty* Member = nullptr) -> void;
		auto UpdateBindings() -> bool;
		auto AssignId(FDetailPlacement& Row, uint64& Id) -> void;
		auto Populate(FDetailTreeNodes Roots, std::string RootId, FDetailRowProjection Args) -> void;
		auto CategoryActions() -> std::vector<FDetailMenuItem>;
		auto HasCapturedRow() const -> bool;

	private:
		auto HasDynamicChildren() const -> bool override { return true; }
		auto UpdateChildrenAfterLayout() -> void override;
		auto InitializeTree() -> void;
		auto Generate(FMonaListItemId Id) -> std::shared_ptr<MWidget>;
		auto Release(const std::shared_ptr<MWidget>& Widget) -> void;
		auto Expand(FMonaListItemId Id, bool Open) -> void;
		auto WeakRows() -> std::weak_ptr<MDetailsRows> { return std::static_pointer_cast<MDetailsRows>(shared_from_this()); }

		std::unique_ptr<FDetailBindingSet> Watches;
		FDetailRowBindings FilterBindings;
		FDetailRowBindings EditorBindings;
		uint64 NextId = 0;
		std::shared_ptr<MTreeView> Tree;
		FDetailRowFactory Factory;
		std::vector<FDetailPlacement> Rows;
		std::unordered_map<uint64, size_t> Index;
		bool HasCategories = false;
		std::unordered_map<const MWidget*, std::shared_ptr<FDetailRowInstance>> Mounted;
		std::optional<MListView::FScrollAnchor> Anchor;
		float PreviousWidth = 0;
	};
}
