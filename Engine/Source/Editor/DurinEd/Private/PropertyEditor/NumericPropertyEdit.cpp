#include "PropertyEditor/NumericPropertyEdit.h"

#include "DObject/Class.h"
#include "DObject/Property.h"
#include "DObject/PropertyChange.h"
#include "PropertyEditor/PropertyHandleImpl.h"
#include "PropertyNumberMetadata.h"

namespace Durin::PropertyEditor
{
	namespace
	{
		auto SupportsScalar(const FProperty& Property) -> bool
		{
			using DurinCodeGen::EPropertyGenFlags;
			return Property.GetArrayDim() == 1 && !Property.HasValueAccessors()
				&& Property.HasAnyPropertyFlags(EPropertyFlags::Edit)
				&& (Property.GetKind() == EPropertyGenFlags::Float || Property.GetKind() == EPropertyGenFlags::Int32);
		}
	}

	auto FNumericPropertyEdit::BindScalar(std::shared_ptr<IPropertyHandle> InHandle)
		-> std::shared_ptr<FNumericPropertyEdit>
	{
		const auto* Reflected = dynamic_cast<const FPropertyHandleBase*>(InHandle.get());
		if (!Reflected) return {};
		const auto* Property = Reflected->GetLayoutProperty().Property;
		using DurinCodeGen::EPropertyGenFlags;
		if (!Property || !SupportsScalar(*Property)) return {};

		auto Binding = std::shared_ptr<FNumericPropertyEdit>(new FNumericPropertyEdit);
		Binding->Handle = std::move(InHandle);
		Binding->Leaf = Binding->MemberProperty = Property;
		Binding->bInteger = Property->GetKind() == EPropertyGenFlags::Int32;
		return Binding;
	}

	auto BuildNumericPropertyRows(DObject& Owner, std::vector<FNumericPropertyRow> Custom)
		-> std::vector<FNumericPropertyRow>
	{
		struct FGroup
		{
			std::string Path;
			std::vector<FNumericPropertyRow> Rows;
		};
		std::vector<FGroup> Groups;
		Owner.GetClass()->ForEachProperty([&](FProperty* Property) {
			if (!SupportsScalar(*Property) || Property->HasAnyPropertyFlags(EPropertyFlags::Transient)
				|| std::ranges::any_of(Custom, [&](const auto& Row) {
					return Row.Binding && Row.Binding->GetMemberProperty() == Property;
				})) return;
			auto Binding = FNumericPropertyEdit::BindScalar(MakePropertyHandle(Owner, Property->NamePrivate));
			if (!Binding || Binding->GetMemberProperty() != Property) return;

			const auto& Meta = Property->GetTypedMetadata();
			const std::string_view Path = Meta.Category.empty() ? std::string_view("General") : Meta.Category;
			auto Group = std::ranges::find(Groups, Path, &FGroup::Path);
			if (Group == Groups.end())
			{
				Groups.push_back({std::string(Path), {}});
				Group = std::prev(Groups.end());
			}
			Group->Rows.emplace_back(Path, Meta.DisplayName.empty() ? Property->NamePrivate.ToString() : Meta.DisplayName,
				std::move(Binding));
		});
		for (auto& Group : Groups)
			for (auto& Row : Group.Rows) Custom.push_back(std::move(Row));
		return Custom;
	}

	FNumericPropertyRow::FNumericPropertyRow(std::string_view InGroup, std::string_view InLabel,
		std::shared_ptr<FNumericPropertyEdit> InBinding, double DefaultStep)
		: Group(InGroup), Label(InLabel), Binding(std::move(InBinding)), Step(DefaultStep)
	{
		const auto* Leaf = Binding ? Binding->GetLeaf() : nullptr;
		if (!Leaf) return;
		const auto& Meta = Leaf->GetTypedMetadata();
		ToolTip = Meta.ToolTip;
		Minimum = PropertyNumberValue(Meta.ClampMin);
		Maximum = PropertyNumberValue(Meta.ClampMax);
		Units = PropertyUnitLabel(Meta.Units);
		if (Leaf->GetKind() == DurinCodeGen::EPropertyGenFlags::Int32)
		{
			Precision = 0;
			Step = PropertyDragSpeed(Meta, 1.);
		}
		else
		{
			Step = PropertyDragSpeed(Meta, DefaultStep);
			if (Meta.Precision >= 0) Precision = Meta.Precision;
		}
	}

	auto FNumericPropertyEdit::IsEditable(const DObject* LiveOwner) const -> bool
	{
		if (LiveOwner) return MemberProperty && LiveOwner->CanEditChange(MemberProperty);
		return Handle && Handle->IsEditable();
	}

	auto FNumericPropertyEdit::Read() const -> std::optional<double>
	{
		if (!Handle) return {};
		if (bInteger)
		{
			int32 Value;
			if (Handle->GetValue(Value) == FPropertyAccess::Success) return Value;
		}
		else
		{
			float Value;
			if (Handle->GetValue(Value) == FPropertyAccess::Success && std::isfinite(Value)) return Value;
		}
		return {};
	}

	auto FNumericPropertyEdit::ReadLive(const DObject&, double) const -> std::optional<double>
	{
		return Read();
	}

	auto FNumericPropertyEdit::Preview(double Proposal, std::string& Error) -> bool
	{
		if (!IsActive() || !IsEditable() || !std::isfinite(Proposal))
		{
			Error = "Invalid numeric preview.";
			return false;
		}
		return Write(Proposal, Error) && IsActive();
	}

	auto FNumericPropertyEdit::PreviewSlider(double Proposal, std::string& Error) -> bool
	{
		// A value outside the suggested range can move back without snapping on first input.
		if (IsActive() && std::isfinite(Proposal))
		{
			const auto& Meta = Leaf->GetTypedMetadata();
			if (auto Min = PropertyNumberValue(Meta.UIMin)) Proposal = std::max(Proposal, std::min(*Min, Original));
			if (auto Max = PropertyNumberValue(Meta.UIMax)) Proposal = std::min(Proposal, std::max(*Max, Original));
		}
		return Preview(Proposal, Error);
	}

	auto FNumericPropertyEdit::Write(double Proposal, std::string& Error) -> bool
	{
		if (bInteger)
		{
			if (Proposal < std::numeric_limits<int32>::min() || Proposal > std::numeric_limits<int32>::max()
				|| std::trunc(Proposal) != Proposal)
			{
				Error = "Expected an exact 32-bit integer.";
				return false;
			}
			return Session.Update(static_cast<int32>(Proposal), &Error);
		}
		if (std::abs(Proposal) > std::numeric_limits<float>::max())
		{
			Error = "The property value is outside the float range.";
			return false;
		}
		return Session.Update(static_cast<float>(Proposal), &Error);
	}

	auto FNumericPropertyRefresh::Add(DObject& Owner, const std::shared_ptr<FNumericPropertyEdit>& Binding,
		std::optional<double> Initial, FPublish Publish) -> void
	{
		ByOwner.emplace(&Owner, FRow{Binding, std::move(Publish), Initial, Binding->IsEditable()});
	}

	auto FNumericPropertyRefresh::Clear() -> void
	{
		Pending.clear();
		ByOwner.clear();
		bAll = false;
	}

	auto FNumericPropertyRefresh::Invalidate(DObject& Owner, const FPropertyChangedEvent& Event) -> void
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

	auto FNumericPropertyRefresh::Refresh(const DObject* LiveOwner) -> bool
	{
		auto Update = [](FRow& Row, const DObject* Sample = nullptr) {
			Row.bDirty = false;
			const auto Value = Sample && Row.LastValue ? Row.Binding->ReadLive(*Sample, *Row.LastValue) : Row.Binding->Read();
			// A different control is required. The host rebuilds after this traversal.
			if (Value.has_value() != Row.LastValue.has_value()) return false;
			if (!Value) return true;
			if (Row.Binding->IsEditable(Sample) != Row.bEditable) return false;
			if (Sample && Value == Row.LastValue) return true;
			Row.LastValue = Value;
			Row.Publish(*Value);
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
					if (!Row.bDirty) bValid &= Update(Row, LiveOwner);
				}
			}
			for (auto* Row : Pending) bValid &= Update(*Row);
		}
		Pending.clear();
		return bValid;
	}

	FNumericPropertyEdit::~FNumericPropertyEdit()
	{
		if (IsActive()) Session.Cancel();
	}

	auto FNumericPropertyEdit::Begin(std::string& Error) -> bool
	{
		const auto Current = Read();
		if (!Current || !IsEditable())
		{
			Error = "The property is no longer editable.";
			return false;
		}
		if (!Session.Begin(Handle, true, true, &Error)) return false;
		Original = *Current;
		return true;
	}

	auto FNumericPropertyEdit::Finish(bool bCommit, std::string& Error) -> bool
	{
		if (!IsActive()) return true;
		const auto Current = Read();
		// Restoring a preview is a write too. Let the session report lost access and retain undo.
		const bool bRestore = IsEditable() && (!bCommit || !Current || *Current == Original);
		const auto Result = Session.Finish(bRestore, &Error);
		if (Result == FPropertyEditSession::EFinishResult::Deferred)
		{
			Error = "Wait for the current property notification to finish.";
			return false;
		}
		return Result == FPropertyEditSession::EFinishResult::Closed;
	}
}
