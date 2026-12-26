#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "DObject/WeakObjectPtr.h"
#include "PropertyEditor/ReferenceActions.h"

namespace Durin
{
	class MWidget;

	// Copied into callbacks. The host checks the selection, owner and row generation
	// again after settling other edits, immediately before accepting a write.
	struct FDetailWidgetContext
	{
		bool bReadOnly = false;
		bool bShowFunctions = true;
		std::function<bool()> IsCurrent;
		std::function<bool()> PrepareWrite;
		std::function<void(std::string)> ReportError;
		PropertyEditor::FReferenceActions ReferenceActions;
		// Actual customization targets, which can be external components of selected Actors.
		std::vector<TWeakObjectPtr<DObject>> Objects;
		// Passive refresh only. Actions must always call IsCurrent.
		std::function<bool()> IsRowCurrent;
		std::function<void()> RequestRefresh;
		std::string ChildFilter;
	};

	struct FDetailWidgetContent
	{
		std::shared_ptr<MWidget> Widget;
		// Update passive content in place. Return false when the row needs rebuilding.
		std::function<bool()> Refresh;

		DURINED_API static auto Text(std::function<std::string()> Read) -> FDetailWidgetContent;
		DURINED_API static auto ObjectText(const FDetailWidgetContext& Context,
			std::function<std::string(DObject&)> Read) -> FDetailWidgetContent;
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
		// Only explicitly paired rows participate. The multi-object factory owns operation policy.
		auto MultiObjectContent(std::string_view Id, DObject& Target, FFactory Factory) -> FDetailWidgetRow&
		{
			MultiId = Id;
			Objects = {&Target};
			MultiBuild = std::move(Factory);
			return *this;
		}
		auto ObjectText(std::string_view Id, DObject& Target, std::string_view Name,
			std::function<std::string(DObject&)> Read) -> FDetailWidgetRow&
		{
			FFactory Factory = [Read = std::move(Read)](const FDetailWidgetContext& Context) {
				return FDetailWidgetContent::ObjectText(Context, Read);
			};
			ValueContent(Name, Factory);
			return MultiObjectContent(Id, Target, std::move(Factory));
		}
		auto GetMultiObjectId() const -> std::string_view { return MultiId; }
		static auto Combine(std::span<const FDetailWidgetRow* const> Rows) -> FDetailWidgetRow;
		auto SetChildFilter(std::string_view Filter) -> void { ChildFilter = Filter; }
		auto SetSearchValidator(std::function<bool()> Validator) -> void { SearchValidator = std::move(Validator); }
		auto GetSearchValidator() const -> const std::function<bool()>& { return SearchValidator; }
		auto CanEdit() const -> bool { return !Enabled || Enabled(); }
		auto HasContent() const -> bool { return bool(Build); }
		DURINED_API auto Create(const FDetailWidgetContext& Context) const -> FDetailWidgetContent;

	private:
		std::string Label, ChildFilter;
		std::function<bool()> SearchValidator;
		FFactory Build, MultiBuild;
		std::string MultiId;
		std::vector<TWeakObjectPtr<DObject>> Objects;
		std::function<bool()> Enabled;
	};
}
