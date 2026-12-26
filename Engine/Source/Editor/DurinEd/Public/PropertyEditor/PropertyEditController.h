#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "DObject/AssetPath.h"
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
		// Overrides the default non-modal property edit feedback.
		std::function<void(std::string)> ReportPropertyError;
		std::function<bool(const FTopLevelAssetPath&, std::string&)> RevealAsset;
		std::function<bool(const FPackagePath&, std::string&)> OpenAsset;
		bool bReadOnly = false;
	};

	// Owns command submission and transaction lifetime. Widget observations stay in the adapter.
	class DURINED_API FPropertyEditController
	{
	public:
		virtual ~FPropertyEditController() = default;
		// Explicit commands are synchronous. A continuous command uses the target path as its identity.
		auto SubmitPropertyValueEdit(
			const FPropertyViewContext& Context,
			const FPropertyEditTarget& Target,
			const std::function<void(FProperty*, void*, uint32)>& AssignValue,
			bool bContinuous
		) -> bool;
		virtual auto ReportEditError(const FPropertyViewContext& Context, std::string Error) -> void;
		virtual auto FinishActiveEdit(const FPropertyViewContext* Context, PropertyEditor::EEditEndReason Reason) -> bool;
		auto IsEditing() const -> bool { return Session.IsActive(); }
		auto IsEditingObject(const DObject* Object) const -> bool
		{ return Session.IsEditingObject(Object); }
		auto IsEditingTarget(const FPropertyEditTarget& Target) const -> bool
		{ return Session.MatchesTarget(Target); }

	protected:
		using FWidgetAssignment = std::function<void(FProperty*, void*, uint32)>;
		virtual auto HasWidgetInput() const -> bool { return false; }
		virtual auto IsSettling() const -> bool { return false; }
		virtual auto ApplyContinuous(const FPropertyViewContext& Context, const FWidgetAssignment& AssignValue) -> bool;
		auto FinishSession(const FPropertyViewContext* Context, PropertyEditor::EEditEndReason Reason, bool* OutChanged = nullptr) -> bool;
		auto PreparePropertyWrite(const FPropertyViewContext& Context) -> bool;
		auto BeginEdit(const FPropertyViewContext& Context, const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle, bool bPreview = false) -> bool;
		auto WritePropertyValue(const FPropertyViewContext& Context, const FPropertyEditTarget& Target,
			const std::function<void(FProperty*, void*, uint32)>& AssignValue, bool bContinuous, bool* OutChanged) -> bool;
		auto ApplyPropertyValueEdit(const FPropertyViewContext& Context, const FPropertyEditTarget& Target,
			const FWidgetAssignment& AssignValue, bool* OutChanged = nullptr) -> bool;
		PropertyEditor::FPropertyEditSession Session;
	};
}
