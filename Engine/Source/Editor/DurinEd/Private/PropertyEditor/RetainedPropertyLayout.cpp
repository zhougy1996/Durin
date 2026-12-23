#include "PropertyEditor/RetainedPropertyLayout.h"

#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/Property.h"
#include "DObject/PropertyChange.h"
#include "PropertyEditor/PropertyHandleImpl.h"

namespace Durin::PropertyEditor
{
	FEnumPropertyEdit::FEnumPropertyEdit(std::shared_ptr<IPropertyHandle> Handle, const FProperty& Field)
		: TDiscretePropertyEdit(std::move(Handle), Field)
	{
		const auto* Enum = static_cast<const FEnumProperty&>(Field).GetEnum();
		for (const auto& Entry : Enum->GetValues())
			Options.push_back({{Enum, Entry.Value}, Entry.DisplayName.empty() ? Entry.Name.ToString() : Entry.DisplayName});
	}

	auto FEnumPropertyEdit::IndexOf(FPropertyEnumValue Value) const -> std::optional<size_t>
	{
		const auto It = std::ranges::find(Options, Value, &FOption::Value);
		if (It == Options.end()) return {};
		return size_t(It - Options.begin());
	}

	auto FEnumPropertyEdit::Display(FPropertyEnumValue Value) const -> std::string
	{
		if (auto Index = IndexOf(Value)) return Options[*Index].Label;
		using DurinCodeGen::EEnumUnderlyingType;
		switch (Value.Type->GetUnderlyingType())
		{
		case EEnumUnderlyingType::Int8:
		case EEnumUnderlyingType::Int16:
		case EEnumUnderlyingType::Int32:
		case EEnumUnderlyingType::Int64:
			return std::format("Unknown ({})", static_cast<int64>(Value.Value));
		default: return std::format("Unknown ({})", Value.Value);
		}
	}

	FRetainedPropertyRow::FRetainedPropertyRow(std::string_view InGroup, std::string_view InLabel, FBinding InBinding)
		: Group(InGroup), Label(InLabel), Binding(std::move(InBinding))
	{
		if (const auto* Leaf = std::visit([](const auto& Edit) { return Edit->GetLeaf(); }, Binding))
			ToolTip = Leaf->GetTypedMetadata().ToolTip;
	}

	auto BuildRetainedPropertyRows(DObject& Owner, std::vector<FRetainedPropertyRow> Custom)
		-> std::vector<FRetainedPropertyRow>
	{
		struct FGroup
		{
			std::string Path;
			std::vector<FRetainedPropertyRow> Rows;
		};
		std::vector<FGroup> Groups;
		Owner.GetClass()->ForEachProperty([&](FProperty* Property) {
			if (Property->GetArrayDim() != 1 || Property->HasValueAccessors()
				|| !Property->HasAnyPropertyFlags(EPropertyFlags::Edit) || Property->HasAnyPropertyFlags(EPropertyFlags::Transient)
				|| std::ranges::any_of(Custom, [&](const auto& Row) {
					return Row.GetMemberProperty() == Property;
				})) return;
			auto Handle = std::make_shared<FPropertyHandleBase>(Owner, Property->NamePrivate, 0);
			if (Handle->GetLayoutProperty().Property != Property) return;
			FRetainedPropertyRow::FBinding Binding;
			using DurinCodeGen::EPropertyGenFlags;
			if (Property->GetKind() == EPropertyGenFlags::Enum)
			{
				const auto* Enum = static_cast<const FEnumProperty*>(Property)->GetEnum();
				if (!Enum || Enum->GetValues().empty()) return;
				Binding = std::make_shared<FEnumPropertyEdit>(Handle, *Property);
			}
			else if (Property->GetKind() == EPropertyGenFlags::Bool)
				Binding = std::make_shared<FBoolPropertyEdit>(Handle, *Property);
			else if (auto Numeric = FNumericPropertyEdit::BindScalar(Handle))
				Binding = std::move(Numeric);
			else return;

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

	auto FRetainedPropertyRefresh::Clear() -> void
	{
		Pending.clear();
		ByOwner.clear();
		bAll = false;
	}

	auto FRetainedPropertyRefresh::Invalidate(DObject& Owner, const FPropertyChangedEvent& Event) -> void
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
			if (Row.Member != Event.MemberProperty
				|| (!bMember && Row.Leaf != Event.LeafProperty)) continue;
			bMatched = true;
			if (!std::exchange(Row.bDirty, true)) Pending.push_back(&Row);
		}
		if (!bMatched) InvalidateAll();
	}

	auto FRetainedPropertyRefresh::Refresh(const DObject* LiveOwner) -> bool
	{
		bool bValid = true;
		if (std::exchange(bAll, false))
		{
			for (auto& [Owner, Row] : ByOwner)
			{
				Row.bDirty = false;
				bValid &= Row.Update(Owner == LiveOwner ? LiveOwner : nullptr, true);
			}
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
					// Even a forced read can reuse the resolved owner for access checks.
					bValid &= Row.Update(LiveOwner, std::exchange(Row.bDirty, false));
				}
			}
			for (auto* Row : Pending)
				if (std::exchange(Row->bDirty, false)) bValid &= Row->Update(nullptr, true);
		}
		Pending.clear();
		return bValid;
	}
}
