#include "PropertyEditor/ComponentNumberEdit.h"
#include "PropertyNumberMetadata.h"

#include "Components/CameraComponent.h"
#include "Components/SceneComponent.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/PropertyChange.h"
#include "PropertyEditor/PropertyValueDraft.h"

namespace Durin::PropertyEditor
{
	auto FComponentNumberRefresh::Add(DObject& Owner, const std::shared_ptr<FComponentNumberEdit>& Binding,
		double Initial, FPublish Publish) -> void
	{
		ByOwner.emplace(&Owner, FRow{Binding, std::move(Publish), Initial});
	}

	auto FComponentNumberRefresh::Clear() -> void
	{
		Pending.clear();
		ByOwner.clear();
		bAll = false;
	}

	auto FComponentNumberRefresh::Invalidate(DObject& Owner, const FPropertyChangedEvent& Event) -> void
	{
		if (bAll) return;
		const auto [First, Last] = ByOwner.equal_range(&Owner);
		if (First == Last) return;
		// Only plain member and member.leaf writes identify a safe subset.
		const auto Path = Event.Path;
		const bool bMember = Event.MemberProperty == Event.LeafProperty;
		if (Event.Origin != EPropertyChangeOrigin::Edit || !Event.MemberProperty || !Event.LeafProperty
			|| (Event.ChangeType != EPropertyChangeType::ValueSet && Event.ChangeType != EPropertyChangeType::Interactive)
			|| Path.size() != (bMember ? 1u : 2u) || Path.front().Property != Event.MemberProperty
			|| Path.back().Property != Event.LeafProperty || Path.front().Selector != EPropertyPathSelector::None
			|| Path.back().Selector != EPropertyPathSelector::None)
			return InvalidateAll();

		bool bMatched = false;
		for (auto It = First; It != Last; ++It)
		{
			auto& Row = It->second;
			if (Row.Binding->GetMemberProperty() != Event.MemberProperty
				|| (!bMember && Row.Binding->GetLeaf() != Event.LeafProperty)) continue;
			bMatched = true;
			if (!std::exchange(Row.bDirty, true)) Pending.push_back(&Row);
		}
		if (!bMatched) InvalidateAll();
	}

	auto FComponentNumberRefresh::Refresh(const DSceneComponent* LiveOwner) -> bool
	{
		auto Update = [](FRow& Row) {
			Row.bDirty = false;
			const auto Value = Row.Binding->Read();
			if (!Value) return false;
			Row.LastValue = *Value;
			Row.Publish(Row.LastValue);
			return true;
		};
		bool bValid = true;
		if (std::exchange(bAll, false))
		{
			for (auto& [Owner, Row] : ByOwner) bValid &= Update(Row);
		}
		else
		{
			// Direct component setters (including gizmos) can bypass property notifications.
			if (LiveOwner)
			{
				const auto [First, Last] = ByOwner.equal_range(LiveOwner);
				for (auto It = First; It != Last; ++It)
				{
					auto& Row = It->second;
					if (!Row.bDirty && !Row.Binding->MatchesValue(*LiveOwner, Row.LastValue))
						bValid &= Update(Row);
				}
			}
			for (auto* Row : Pending) bValid &= Update(*Row);
		}
		Pending.clear();
		return bValid;
	}

	auto BuildComponentNumberRows(DSceneComponent& Component) -> std::vector<FComponentNumberRow>
	{
		std::vector<FComponentNumberRow> Rows;
		Rows.reserve(4);
		auto Add = [&](EComponentNumber Field, std::string_view Group, std::string_view Label) {
			auto& Row = Rows.emplace_back(Group, Label, std::make_shared<FComponentNumberEdit>(Component, Field));
			if (const auto* Leaf = Row.Binding->GetLeaf())
			{
				const auto& Meta = Leaf->GetTypedMetadata();
				Row.Minimum = PropertyNumberValue(Meta.ClampMin);
				Row.Maximum = PropertyNumberValue(Meta.ClampMax);
				Row.Step = PropertyDragSpeed(Meta, Row.Step);
				if (Meta.Precision >= 0) Row.Precision = Meta.Precision;
				Row.Units = PropertyUnitLabel(Meta.Units);
			}
		};
		constexpr std::string_view Location = "Transform   /   Relative location";
		Add(EComponentNumber::X, Location, "X");
		Add(EComponentNumber::Y, Location, "Y");
		Add(EComponentNumber::Z, Location, "Z");
		if (Cast<DCameraComponent>(&Component))
			Add(EComponentNumber::FieldOfView, "Camera   /   Projection", "Field of view");
		return Rows;
	}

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
