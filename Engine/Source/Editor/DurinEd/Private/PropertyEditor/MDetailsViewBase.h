#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/IDetailsViewPrivate.h"
#include "PropertyEditor/DetailColumns.h"
#include "PropertyEditor/DetailRowBindings.h"
#include "PropertyEditor/DetailFilters.h"
#include "PropertyEditor/MonaDetailsView.h"
#include "Delegates/Delegate.h"

namespace Durin
{
	class DTransactor;

	class MDetailsViewBase : public MCompoundWidget, public IDetailsViewPrivate
	{
	public:
		explicit MDetailsViewBase(FDetailsViewArgs InArgs) : Args(std::move(InArgs)) {}
		auto SetObject(DObject* Object, bool bForceRefresh) -> void override;
		auto SetObjects(std::span<DObject* const> Objects, bool bForceRefresh) -> void override;
		auto ForceRefresh() -> void override;
		~MDetailsViewBase() override;
		auto Construct() -> void override;
		auto AsWidget() -> std::shared_ptr<MWidget> override { return shared_from_this(); }
		auto Tick() -> void override;
		auto FocusSearch() -> void override;
		auto FinishActiveEdit(bool bCommit) -> bool override;
		auto Close() -> void override;

	protected:
		virtual auto UpdatePropertyMaps(std::span<DObject* const> Objects) -> void = 0;
		FDetailsViewArgs Args;
		std::vector<std::shared_ptr<IDetailLayoutBuilder>> DetailLayouts;

	private:
		auto WeakView() -> std::weak_ptr<MDetailsViewBase> { return std::static_pointer_cast<MDetailsViewBase>(shared_from_this()); }
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }
		auto IsCurrent() const -> bool;
		auto Prepare() -> bool;
		auto ReportError(std::string Error) -> void;
		auto Build() -> void;
		auto ShowRows() -> void;
		class MDetailsForm;
		using FBinding = PropertyEditor::FNumericPropertyEdit;
		auto WidgetContext(DObject& Owner) -> FDetailWidgetContext;
		auto MakeValueWidget(DObject& Owner, const PropertyEditor::FRetainedPropertyRow& Row,
			std::shared_ptr<MButton>& OutReset) -> std::shared_ptr<MWidget>;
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
		FDelegateHandle PropertyChanged, Transacted, TransactionChanged, UndoBufferChanged;
		TWeakObjectPtr<DTransactor> CommandHistory;
		std::vector<std::weak_ptr<MWidget>> CommandAttributes;
		PropertyEditor::FDetailRowBindings Rows;
		std::shared_ptr<FBinding> Active;
		uint64 RowGeneration = 0;
	};
}
