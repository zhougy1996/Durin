#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "PropertyEditor/PropertyEditSession.h"
#include "PropertyEditor/PropertyEditEndReason.h"
#include "PropertyEditor/PropertyEditing.h"

namespace Durin
{
	// Supplies transaction, error, and read-only policy to a property view.
	struct FPropertyViewContext
	{
		bool bShouldTransact = true;
		// Reports editor actions and host operations.
		std::function<void(std::string)> ReportError;
		// Routes property errors separately from other editor actions.
		std::function<void(std::string)> ReportPropertyError;
		bool bReadOnly = false;
	};

	// Owns synchronous command submission and continuous edit lifetime.
	class DURINED_API FPropertyEditController
	{
	public:
		// Explicit commands are synchronous. A continuous command uses the target path as its identity.
		auto SubmitPropertyValueEdit(
			const FPropertyViewContext& Context,
			const FPropertyEditTarget& Target,
			const std::function<void(FProperty*, void*, uint32)>& AssignValue,
			bool bContinuous
		) -> bool;
		auto ReportEditError(const FPropertyViewContext& Context, std::string Error) -> void;
		auto FinishActiveEdit(const FPropertyViewContext* Context, PropertyEditor::EEditEndReason Reason) -> bool;
		auto IsEditing() const -> bool { return Session.IsActive(); }
		auto IsEditingObject(const DObject* Object) const -> bool
		{ return Session.IsEditingObject(Object); }
		auto IsEditingTarget(const FPropertyEditTarget& Target) const -> bool
		{ return Session.MatchesTarget(Target); }

	private:
		auto PreparePropertyWrite(const FPropertyViewContext& Context) -> bool;
		auto WritePropertyValue(const FPropertyViewContext& Context, const FPropertyEditTarget& Target,
			const std::function<void(FProperty*, void*, uint32)>& AssignValue, bool bContinuous) -> bool;
		PropertyEditor::FPropertyEditSession Session;
	};
}
