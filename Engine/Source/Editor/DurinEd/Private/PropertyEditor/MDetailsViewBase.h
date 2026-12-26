#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/IDetailsViewPrivate.h"
#include "PropertyEditor/MonaDetailsView.h"
#include "Delegates/Delegate.h"

namespace Durin
{
	class MDetailsViewBase : public MCompoundWidget, public IDetailsViewPrivate
	{
	public:
		MDetailsViewBase(std::weak_ptr<IMonaDetailsHost> InHost, const FEditorHistoryCommands& InCommands,
			FDetailsProjection InProject)
			: Host(std::move(InHost)), Commands(InCommands), Project(InProject) {}
		~MDetailsViewBase() override;
		auto Construct(DTransactor& History) -> void;
		auto AsWidget() -> std::shared_ptr<MWidget> override { return shared_from_this(); }
		auto Tick() -> void override;
		auto FocusSearch() -> void override;
		auto FinishActiveEdit(bool bCommit) -> bool override;
		auto Close() -> void override;

	protected:
		virtual auto UpdatePropertyMaps(IMonaDetailsHost& Owner, std::span<DObject* const> Objects) -> void = 0;
		std::vector<std::shared_ptr<IDetailLayoutBuilder>> DetailLayouts;

	private:
		auto WeakView() -> std::weak_ptr<MDetailsViewBase> { return std::static_pointer_cast<MDetailsViewBase>(shared_from_this()); }
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }
		auto IsCurrent() const -> bool;
		auto Prepare() -> bool;
		auto ReportError(std::string Error) -> void;
		auto Build(IMonaDetailsHost& Owner) -> void;
		auto ShowRows() -> void;
		class MDetailsForm;
		using FBinding = PropertyEditor::FNumericPropertyEdit;
		auto WidgetContext(DObject& Owner) -> FDetailWidgetContext;
		auto MakeValueWidget(DObject& Owner, const PropertyEditor::FRetainedPropertyRow& Row,
			std::shared_ptr<MButton>& OutReset) -> std::shared_ptr<MWidget>;
		auto Edit(const std::shared_ptr<FBinding>& Binding, EMonaEdit Phase, FNumericValue Value) -> std::optional<FNumericValue>;

		std::weak_ptr<IMonaDetailsHost> Host;
		const FEditorHistoryCommands& Commands;
		FDetailsProjection Project;
		std::shared_ptr<MDetailsForm> Form;
		bool bReadOnly = false;
		bool bClosed = false;
		bool bUpdating = false;
		TObjectKey<AActor> ContextActor;
		PropertyEditor::FReferenceActions Actions;
		std::string Filter;
		std::map<std::vector<std::string>, bool> Expansion;
		TWeakObjectPtr<DTransactor> Transactions;
		FDelegateHandle PropertyChanged, Undo, Redo;
		PropertyEditor::FRetainedPropertyRefresh Rows;
		std::shared_ptr<FBinding> Active;
		uint64 RowGeneration = 0;
	};
}
