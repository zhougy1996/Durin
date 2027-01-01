#pragma once

#include "PropertyEditor/DetailGroup.h"
#include "PropertyEditor/DetailRowBindings.h"
#include "Math/NumericValue.h"
#include "Widgets/MButton.h"
#include "Widgets/MNumericDrag.h"

namespace Durin::PropertyEditor
{
	struct FPropertyValueWidget
	{
		std::shared_ptr<MWidget> Control;
		bool bWholeRow = false;
	};

	// Construction only. Retained callbacks capture the binding and the host
	// operations they need, never the factory or a reference to a projected row.
	struct FPropertyEditorFactory
	{
		using FEditNumber = std::function<std::optional<FNumericValue>(
			const std::shared_ptr<FNumericPropertyEdit>&, EMonaEdit, FNumericValue)>;

		FDetailBindingSet& Rows;
		const FDetailWidgetContext& Context;
		TObjectKey<AActor> ContextActor;
		const FEditNumber& EditNumber;
		const FDetailGroup* ParentGroup;
		std::shared_ptr<FCollectionPropertyEdit> ElementActions;
		EPropertyEditState EditState;

		auto MakeArrayRow(const std::shared_ptr<FCollectionPropertyEdit>& Binding, TAttribute<std::string> Label,
			const std::shared_ptr<MWidget>& Value) const -> std::shared_ptr<MWidget>;

		auto Create(const FDetailPropertyBinding& Row, const std::string& Axis, std::shared_ptr<MButton>& Reset) const
			-> FPropertyValueWidget;

	private:
		template<typename T>
		auto Submit(const std::shared_ptr<T>& Binding) const
		{
			return [Binding, Prepare = Context.PrepareWrite, Report = Context.ReportError](auto Proposal) {
				if (!Prepare()) return false;
				std::string Error;
				if (Binding->Submit(std::move(Proposal), Error)) return true;
				Report(std::move(Error));
				return false;
			};
		}

		struct FReset
		{
			std::shared_ptr<MButton> Button;
			std::shared_ptr<IPropertyHandle> Handle;
			auto Update() const -> void
			{
				if (Button) Button->SetCollapsed(!Handle->CanResetToDefault());
			}
		};

		template<typename T>
		struct TEditor
		{
			std::shared_ptr<T> Binding;
			decltype(Binding->ReadState()) Initial;
			FReset Reset;

			template<typename F>
			auto Observe(FDetailBindingSet& Rows, F Display) const
			{
				return Rows.Observe(Binding, Initial, [Reset = Reset, Display = std::move(Display)](const auto& State) {
					Display(State);
					Reset.Update();
				});
			}
			auto Observe(FDetailBindingSet& Rows) const
			{
				return Observe(Rows, [](const auto&) {});
			}
		};

		auto MakeColor(const TEditor<FColorPropertyEdit>& Editor) const -> std::shared_ptr<MWidget>;
		auto MakeNumeric(const TEditor<FNumericPropertyEdit>& Editor, const std::string& Axis) const -> std::shared_ptr<MWidget>;
		auto MakeBool(const TEditor<FBoolPropertyEdit>& Editor) const -> std::shared_ptr<MWidget>;
		auto MakeEnum(const TEditor<FEnumPropertyEdit>& Editor) const -> std::shared_ptr<MWidget>;
		auto MakeObject(const TEditor<FObjectPropertyEdit>& Editor) const -> std::shared_ptr<MWidget>;
		auto MakeText(const TEditor<FNamePropertyEdit>& Editor) const -> std::shared_ptr<MWidget>;
		auto MakeText(const TEditor<FStringPropertyEdit>& Editor) const -> std::shared_ptr<MWidget>;
		auto MakeCollection(const std::shared_ptr<FCollectionPropertyEdit>& Binding, const std::string& Label) const
			-> std::shared_ptr<MWidget>;
	};
}
