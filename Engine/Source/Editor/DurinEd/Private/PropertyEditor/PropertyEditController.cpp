#include "PropertyEditor/PropertyEditController.h"
#include "PropertyEditor/PropertyValueDraft.h"
#include "Logging/LogMacros.h"

namespace Durin
{
	using PropertyEditor::EEditEndReason;

	auto FPropertyEditController::ReportEditError(const FPropertyViewContext& Context, std::string Error) -> void
	{
		if (Error.empty()) return;
		if (Context.ReportPropertyError) Context.ReportPropertyError(std::move(Error));
		else if (Context.ReportError) Context.ReportError(std::move(Error));
		else DURIN_ERROR("Property edit failed: {}", Error);
	}

	auto FPropertyEditController::FinishActiveEdit(const FPropertyViewContext* Context, EEditEndReason Reason) -> bool
	{
		return FinishSession(Context, Reason);
	}

	auto FPropertyEditController::PreparePropertyWrite(const FPropertyViewContext& Context) -> bool
	{
		if (Context.bReadOnly || IsSettling()) return false;
		if ((Session.IsActive() || HasWidgetInput()) && !FinishActiveEdit(&Context, EEditEndReason::Handoff)) return false;
		if (PropertyEditor::FPropertyEditSession::CanBegin()) return true;
		ReportEditError(Context, "The edit cannot join the active transaction.");
		return false;
	}

	auto FPropertyEditController::BeginEdit(const FPropertyViewContext& Context, const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle, bool bPreview) -> bool
	{
		std::string Error;
		if (!Session.Begin(Handle, Context.bShouldTransact, bPreview, &Error))
		{
			ReportEditError(Context, std::move(Error));
			return false;
		}
		return true;
	}

	auto FPropertyEditController::SubmitPropertyValueEdit(
		const FPropertyViewContext& Context,
		const FPropertyEditTarget& Target,
		const std::function<void(FProperty*, void*, uint32)>& AssignValue,
		bool bContinuous
	) -> bool
	{
		if (!bContinuous) return ApplyPropertyValueEdit(Context, Target, AssignValue);
		if (Context.bReadOnly || IsSettling() || !AssignValue) return false;

		if (HasWidgetInput() || !Session.MatchesTarget(Target))
		{
			const auto Handle = PropertyEditor::MakePropertyHandle(Target);
			if (!PreparePropertyWrite(Context) || !BeginEdit(Context, Handle)) return false;
		}
		return ApplyContinuous(Context, AssignValue);
	}

	auto FPropertyEditController::ApplyContinuous(const FPropertyViewContext& Context, const FWidgetAssignment& AssignValue) -> bool
	{
		if (WritePropertyValue(Context, Session.ResolveTarget(), AssignValue, true, nullptr)) return true;
		FinishSession(&Context, EEditEndReason::WriteFailed);
		return false;
	}

	auto FPropertyEditController::ApplyPropertyValueEdit(const FPropertyViewContext& Context, const FPropertyEditTarget& Target,
		const FWidgetAssignment& AssignValue, bool* OutChanged) -> bool
	{
		if (!AssignValue)
		{
			ReportEditError(Context, "The reflected property assignment is unavailable.");
			return false;
		}
		const auto Handle = PropertyEditor::MakePropertyHandle(Target);
		if (!PreparePropertyWrite(Context)) return false;
		return WritePropertyValue(Context, Handle->ResolveTarget(), AssignValue, false, OutChanged);
	}

	auto FPropertyEditController::WritePropertyValue(const FPropertyViewContext& Context, const FPropertyEditTarget& Target,
		const std::function<void(FProperty*, void*, uint32)>& AssignValue, bool bContinuous, bool* OutChanged) -> bool
	{
		if (!Target.Object)
		{
			ReportEditError(Context, "The property edit target is unavailable.");
			return false;
		}
		const auto Reject = [&](std::string Error) {
			ReportEditError(Context, std::move(Error));
			return false;
		};
		FPropertyValueDraft Draft(Target);
		FPropertyValueSnapshot References;
		bool bDuplicate = false;
		auto Write = [&](const FResolvedPropertyValue& Leaf, FPropertyValueDraft& Value) {
			auto Assign = [&](const FResolvedPropertyValue& Destination) {
				AssignValue(const_cast<FProperty*>(Destination.Property), Destination.Container, Destination.ArrayIndex);
				return std::expected<void, std::string>{};
			};
			return Value.AssignLeaf(Target, Leaf, Assign, &bDuplicate);
		};
		if (auto Result = Draft.Prepare(Target, References, Write); !Result)
		{
			// A duplicate rejects this keystroke but leaves the drag open for correction.
			Reject(Result.error());
			return bContinuous && bDuplicate;
		}

		if (!bContinuous)
		{
			const auto Handle = PropertyEditor::MakePropertyHandle(Target);
			const auto Result = Handle->SetValueFromDraft(Draft, Context.bShouldTransact
				? PropertyEditor::EPropertyValueSetFlags::DefaultFlags : PropertyEditor::EPropertyValueSetFlags::NotTransactable);
			if (OutChanged) *OutChanged = Result.value_or(false);
			return Result.has_value() || Reject(Handle->GetLastError());
		}
		if (OutChanged) *OutChanged = false;
		std::string Error;
		const bool bWritten = Session.UpdateDraft(Draft, OutChanged, &Error);
		if (!bWritten || !Error.empty())
		{
			ReportEditError(Context, std::move(Error));
			return false;
		}
		return true;
	}

	auto FPropertyEditController::FinishSession(const FPropertyViewContext* Context, EEditEndReason Reason, bool* OutChanged) -> bool
	{
		std::string Error;
		using EResult = PropertyEditor::FPropertyEditSession::EFinishResult;
		const auto Result = Session.Finish(ShouldRestorePreview(Reason), &Error, OutChanged);
		if (!Error.empty())
		{
			if (Context) ReportEditError(*Context, std::move(Error));
			else DURIN_ERROR("Could not finish the property edit: {}", Error);
		}
		// A published drag can lose editability before a synchronous handoff.
		// Its final notification was skipped, but the next independent command may proceed.
		return !Session.IsActive() && (Result == EResult::Closed
			|| (Reason == EEditEndReason::Handoff && Result == EResult::NoLongerEditable));
	}
}
