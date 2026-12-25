#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "PropertyEditor/ReferenceActions.h"

namespace Durin
{
	class MWidget;

	// Copied into callbacks. The host checks the selection, owner and row generation
	// again after settling other edits, immediately before accepting a write.
	struct FDetailWidgetContext
	{
		bool bReadOnly = false;
		std::function<bool()> IsCurrent;
		std::function<bool()> PrepareWrite;
		std::function<void(std::string)> ReportError;
		PropertyEditor::FReferenceActions ReferenceActions;
	};

	struct FDetailWidgetContent
	{
		std::shared_ptr<MWidget> Widget;
		// Update passive content in place. Return false when the row needs rebuilding.
		std::function<bool()> Refresh;

		DURINED_API static auto Text(std::function<std::string()> Read) -> FDetailWidgetContent;
		DURINED_API static auto Button(const FDetailWidgetContext& Context, std::string Label,
			std::function<void()> Execute) -> FDetailWidgetContent;
	};

	class FDetailWidgetRow
	{
	public:
		using FFactory = std::function<FDetailWidgetContent(const FDetailWidgetContext&)>;
		auto WholeRowContent(FFactory Factory) -> FDetailWidgetRow& { return ValueContent({}, std::move(Factory)); }
		auto ValueContent(std::string_view Name, FFactory Factory) -> FDetailWidgetRow&
		{
			Label = Name;
			Build = std::move(Factory);
			return *this;
		}
		auto IsEnabled(std::function<bool()> Predicate) -> FDetailWidgetRow&
		{
			Enabled = std::move(Predicate);
			return *this;
		}
		auto CanEdit() const -> bool { return !Enabled || Enabled(); }
		auto HasContent() const -> bool { return bool(Build); }
		DURINED_API auto Create(const FDetailWidgetContext& Context) const -> FDetailWidgetContent;

	private:
		std::string Label;
		FFactory Build;
		std::function<bool()> Enabled;
	};
}
