#include "PropertyEditor/ComponentNumberEdit.h"
#include "PropertyEditor/DetailLayoutBuilder.h"

#include "Components/CameraComponent.h"
#include "Components/SceneComponent.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "PropertyEditor/PropertyValueDraft.h"

namespace Durin::PropertyEditor
{
	auto BuildComponentPropertyRows(DSceneComponent& Component) -> std::vector<FRetainedPropertyRow>
	{
		FDetailLayoutBuilder Layout;
		Layout.ApplyRegisteredCustomizations(&Component);
		Layout.AddDefaultProperties(&Component, false);
		return BuildVisiblePropertyRows(Layout);
	}

	auto BuildCustomComponentRows(DSceneComponent& Component, const FProperty* Member) -> std::vector<FRetainedPropertyRow>
	{
		std::vector<FRetainedPropertyRow> Rows;
		auto Add = [&](EComponentNumber Field, std::string_view Group, std::string_view Label) {
			Rows.emplace_back(Group, Label, std::make_shared<FComponentNumberEdit>(Component, Field));
		};
		constexpr std::string_view Location = "Transform   /   Relative location";
		if (!Member || Member == Component.GetClass()->FindPropertyByName("RelativeLocation"))
		{
			Add(EComponentNumber::X, Location, "X");
			Add(EComponentNumber::Y, Location, "Y");
			Add(EComponentNumber::Z, Location, "Z");
		}
		if (Cast<DCameraComponent>(&Component) && (!Member || Member == Component.GetClass()->FindPropertyByName("ProjectionSettings")))
			Add(EComponentNumber::FieldOfView, "Camera   /   Projection", "Field of view");
		return Rows;
	}

	FComponentNumberEdit::FComponentNumberEdit(DSceneComponent& Component, EComponentNumber InField)
		: Field(InField)
	{
		DefaultStep = 0.1;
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

	auto FComponentNumberEdit::ReadLive(const DObject& Owner, double Previous) const -> std::optional<double>
	{
		if (Field == EComponentNumber::FieldOfView)
		{
			const auto* Camera = Cast<DCameraComponent>(&Owner);
			if (Camera && Camera->GetFieldOfViewDegrees() == Previous) return Previous;
		}
		else if (const auto* Scene = Cast<DSceneComponent>(&Owner);
			Scene && Scene->GetRelativeLocation()[static_cast<int>(Field)] == Previous) return Previous;
		return Read();
	}

	auto FComponentNumberEdit::IsEditable(const DObject* LiveOwner) const -> bool
	{
		return LiveOwner ? FNumericPropertyEdit::IsEditable(LiveOwner) : Handle && Member->IsEditable();
	}

	auto FComponentNumberEdit::Read() const -> std::optional<double>
	{
		if (!Handle) return {};
		if (Field == EComponentNumber::FieldOfView) return FNumericPropertyEdit::Read();
		FVector3 Value;
		if (Member->GetValue(Value) != FPropertyAccess::Success) return {};
		return Value[static_cast<int>(Field)];
	}

	auto FComponentNumberEdit::Write(double Proposal, std::string& Error) -> bool
	{
		if (Field == EComponentNumber::FieldOfView)
			return Read() && FNumericPropertyEdit::Write(Proposal, Error);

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
}
