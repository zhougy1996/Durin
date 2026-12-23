#include "PropertyEditor/ComponentNumberEdit.h"

#include "Components/CameraComponent.h"
#include "Components/SceneComponent.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "PropertyEditor/PropertyValueDraft.h"

namespace Durin::PropertyEditor
{
	FComponentNumberEdit::FComponentNumberEdit(DSceneComponent& Component, EComponentNumber InField)
		: Field(InField)
	{
		const bool bCamera = Field == EComponentNumber::FieldOfView;
		if (bCamera && !Cast<DCameraComponent>(&Component)) return;
		auto* Property = static_cast<FStructProperty*>(Component.GetClass()->FindPropertyByName(
			FName(bCamera ? "ProjectionSettings" : "RelativeLocation")));
		if (!Property) return;
		static constexpr const char* Names[] = {"x", "y", "z", "FieldOfViewDegrees"};
		Leaf = Property->GetStruct()->FindPropertyByName(FName(Names[static_cast<int>(Field)]));
		if (!Leaf) return;
		MemberProperty = Property;
		const auto Target = FPropertyEditTarget::ForMember(&Component, Property);
		Member = MakePropertyHandle(Target);
		Handle = MakePropertyHandle(Target.ForStructMember(Leaf));
	}

	FComponentNumberEdit::~FComponentNumberEdit()
	{
		if (IsActive()) Session.Cancel();
	}

	auto FComponentNumberEdit::MatchesValue(const DSceneComponent& Owner, double Value) const -> bool
	{
		if (Field == EComponentNumber::FieldOfView)
		{
			const auto* Camera = Cast<DCameraComponent>(&Owner);
			return Camera && Camera->GetFieldOfViewDegrees() == Value;
		}
		return Owner.GetRelativeLocation()[static_cast<int>(Field)] == Value;
	}

	auto FComponentNumberEdit::Read() const -> std::optional<double>
	{
		if (!Handle || !Member->IsEditable()) return {};
		if (Field == EComponentNumber::FieldOfView)
		{
			float Value;
			if (Handle->IsEditable() && Handle->GetValue(Value) == FPropertyAccess::Success) return Value;
			return {};
		}
		FVector3 Value;
		if (Member->GetValue(Value) != FPropertyAccess::Success) return {};
		return Value[static_cast<int>(Field)];
	}

	auto FComponentNumberEdit::Begin(std::string& Error) -> bool
	{
		const auto Current = Read();
		if (!Current)
		{
			Error = "The selected component property is no longer editable.";
			return false;
		}
		if (!Session.Begin(Handle, true, true, &Error)) return false;
		Original = *Current;
		return true;
	}

	auto FComponentNumberEdit::Preview(double Proposal, std::string& Error) -> bool
	{
		if (!IsActive() || !std::isfinite(Proposal) || (Field == EComponentNumber::FieldOfView && !Read()))
		{
			Error = "Invalid component property preview.";
			return false;
		}
		if (Field == EComponentNumber::FieldOfView)
		{
			if (std::abs(Proposal) > std::numeric_limits<float>::max())
			{
				Error = "The field of view is outside the numeric range.";
				return false;
			}
			return Session.Update(static_cast<float>(Proposal), &Error) && IsActive();
		}

		// Vector coordinates have accessors. Publish a fresh detached root draft
		// through the axis handle so cancellation restores only the edited leaf.
		FVector3 Coordinates;
		if (!Member->IsEditable() || Member->GetValue(Coordinates) != FPropertyAccess::Success)
		{
			Error = "The selected component property is no longer editable.";
			return false;
		}
		Coordinates[static_cast<int>(Field)] = Proposal;
		FPropertyValueDraft Draft(Session.ResolveTarget(), Coordinates);
		if (!Draft.IsValid())
		{
			Error = FormatPropertyValueDraftError(Draft.GetError());
			return false;
		}
		return Session.UpdateDraft(Draft, nullptr, &Error) && IsActive();
	}

	auto FComponentNumberEdit::Finish(bool bCommit, std::string& Error) -> bool
	{
		if (!IsActive()) return true;
		const auto Current = Read();
		const bool bRestore = !bCommit || !Current || *Current == Original;
		const auto Result = Session.Finish(bRestore, &Error);
		if (Result == FPropertyEditSession::EFinishResult::Deferred)
		{
			Error = "Wait for the current property notification to finish.";
			return false;
		}
		return Result == FPropertyEditSession::EFinishResult::Closed;
	}
}
