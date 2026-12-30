#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/IDetailsViewPrivate.h"
#include "PropertyEditor/DetailColumns.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "PropertyEditor/DetailFilters.h"
#include "PropertyEditor/MonaDetailsView.h"
#include "Delegates/Delegate.h"
#include "PropertyEditor/MDetailRows.h"
#include "Widgets/MTreeView.h"


namespace Durin
{
	class FDetailItemNode;
	class MDetailsViewBase : public MCompoundWidget, public IDetailsViewPrivate
	{
	public:
		using FArguments = FDetailsViewArgs;
		auto Construct(FArguments InArgs) -> void;
		auto SetObject(DObject* Object, bool bForceRefresh) -> void override;
		auto SetObjects(std::span<DObject* const> Objects, bool bForceRefresh) -> void override;
		auto ForceRefresh() -> void override;
		~MDetailsViewBase() override;
		auto AsWidget() -> std::shared_ptr<MWidget> override { return shared_from_this(); }
		auto FocusSearch() -> void override;
		auto FinishActiveEdit(bool bCommit) -> bool override;
		auto Close() -> void override;

	protected:
		virtual auto UpdatePropertyMaps(std::span<DObject* const> Objects) -> void = 0;
		FDetailsViewArgs Args;
		FDetailLayoutData DetailLayouts;

	private:
		auto CanTick() const -> bool override { return true; }
		auto Tick(const FMonaGeometry&, double, float) -> void override;
		auto WeakView() -> std::weak_ptr<MDetailsViewBase> { return std::static_pointer_cast<MDetailsViewBase>(shared_from_this()); }
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }
		auto IsCurrent() const -> bool;
		auto Prepare() -> bool;
		auto ReportError(std::string Error) -> void;
		auto Build() -> void;
		friend class FDetailTreeNode;
		friend class FDetailItemNode;
		auto ConstructTreeView() -> void;
		auto UpdateFilteredDetails() -> void;
		auto RetireTree() -> void;
		auto HasCapturedRow() const -> bool;
		auto HasDynamicChildren() const -> bool override { return true; }
		auto UpdateChildrenAfterLayout() -> void override;
		auto CategoryActions() -> std::vector<PropertyEditor::FDetailMenuItem>;
		auto OnGetChildrenForDetailTree(FMonaListItemId Parent, std::vector<FMonaTreeItemsSource::FChild>& Out) const -> void;
		auto OnGenerateRowForDetailTree(const std::shared_ptr<FDetailTreeNode>& Node, const std::shared_ptr<MTreeView>& OwnerTable)
			-> std::shared_ptr<MDetailTableRowBase>;
		auto OnRowReleasedForDetailTree(const std::shared_ptr<MDetailTableRowBase>& Row) -> void;
		auto OnItemExpansionChanged(FMonaListItemId Id, bool Open) -> void;
		auto SetNodeExpansionState(const std::shared_ptr<FDetailTreeNode>& Node, bool Open) -> void;
		auto PublishDetails(bool Filtering) -> void;
		std::shared_ptr<MTreeView> DetailTree;
		FDetailNodeList RootTreeNodes;
		std::unordered_map<uint64, std::shared_ptr<FDetailTreeNode>> Nodes;
		std::shared_ptr<FMonaTreeItemsSource::FProvider> Provider;
		std::optional<MListViewBase::FScrollAnchor> Anchor;
		uint64 NextId = 0;
		float PreviousWidth = 0;
		PropertyEditor::FDetailMenuHost MenuHost;
		uint64 PermissionEpoch = 0;
		std::vector<std::shared_ptr<FDetailItemNode>> Permissions;
		std::unique_ptr<PropertyEditor::FDetailBindingSet> Watches;
		PropertyEditor::FDetailRowBindings FilterBindings, EditorBindings;
		class MDetailsForm;
		using FBinding = PropertyEditor::FNumericPropertyEdit;
		auto WidgetContext(DObject& Owner, std::weak_ptr<MDetailTableRowBase> Row) -> FDetailWidgetContext;
		auto Edit(const std::shared_ptr<FBinding>& Binding, EMonaEdit Phase, FNumericValue Value) -> std::optional<FNumericValue>;

		std::vector<TWeakObjectPtr<DObject>> SelectedObjects;
		std::shared_ptr<MDetailsForm> Form;
		std::shared_ptr<PropertyEditor::FDetailColumnSizeData> ColumnSize = std::make_shared<PropertyEditor::FDetailColumnSizeData>();
		bool bReadOnly = false;
		bool bClosed = false;
		bool bUpdating = false;
		TObjectKey<AActor> ContextActor;
		PropertyEditor::FReferenceActions Actions;
		PropertyEditor::FDetailFilters Filters;
		std::string Filter;
		std::map<std::vector<std::string>, bool> Expansion;
		FDelegateHandle PropertyChanged, Transacted;
		std::shared_ptr<FBinding> Active;
		std::weak_ptr<MDetailTableRowBase> ActiveRow;
		uint64 RowGeneration = 0;
	};
}
