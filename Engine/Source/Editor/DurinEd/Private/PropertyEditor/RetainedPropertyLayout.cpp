#include "PropertyEditor/RetainedPropertyLayout.h"

#include "Asset/AssetPicker.h"
#include "PropertyEditor/PropertyReference.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/Property.h"
#include "DObject/PropertyChange.h"
#include "PropertyEditor/PropertyHandleImpl.h"
#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/ComponentNumberEdit.h"
#include "Components/SceneComponent.h"

namespace Durin::PropertyEditor
{
	auto FObjectPropertyEdit::Read() const -> std::optional<FReferenceDisplay>
	{
		using DurinCodeGen::EPropertyGenFlags;
		if (Member->GetKind() == EPropertyGenFlags::Object)
		{
			FObjectKey Key;
			if (Handle->GetValue(Key) != FPropertyAccess::Success) return {};
			auto* Object = Key.ResolveObjectPtr();
			return FReferenceDisplay{Key, Object ? AssetPicker::GetAssetPathOrNone(Object, Object->GetName())
				: Key.IsNull() ? "None" : "Unavailable", false, !Key.IsNull()};
		}
		if (Member->GetKind() == EPropertyGenFlags::SoftObject)
		{
			FSoftObjectPath Path;
			if (Handle->GetValue(Path) != FPropertyAccess::Success) return {};
			const auto State = InspectSoftObject(FSoftObjectPtr(Path), Member->GetReferencedClass());
			return FReferenceDisplay{State.Path, State.Path.IsValid()
				? std::format("{} ({})", State.Path.ToString(), GetSoftObjectStateLabel(State.State)) : "None",
				State.CanLoad(), State.Path.IsValid()};
		}
		FWeakObjectPtr Reference;
		if (Handle->GetValue(Reference) != FPropertyAccess::Success) return {};
		const auto State = InspectWeakObject(Reference);
		return FReferenceDisplay{Reference, State.Object ? State.Object->GetName() : std::string(GetWeakObjectStateLabel(State.State)),
			false, !Reference.GetKey().IsNull()};
	}

	auto FObjectPropertyEdit::Submit(const FReferenceValue& Value, std::string& Error) -> bool
	{
		if (std::visit([&](const auto& Proposal) { return Handle->SetValue(Proposal); }, Value) == FPropertyAccess::Success)
			return true;
		Error = Handle->GetLastError();
		return false;
	}

	auto FObjectPropertyEdit::Load(std::string& Error) const -> bool
	{
		const auto Current = Read();
		if (!Current || !Current->bCanLoad)
		{
			Error = "The soft reference is no longer loadable.";
			return false;
		}
		DObject* Object = nullptr;
		const auto Result = LoadSoftObjectPath(std::get<FSoftObjectPath>(Current->Value), Member->GetReferencedClass(), Object);
		if (Result) return true;
		Error = FormatPropertySoftLoadResult(Result);
		return false;
	}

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
		: Label(InLabel), Binding(std::move(InBinding))
	{
		if (!InGroup.empty()) Groups.push_back({std::string(InGroup), std::string(InGroup)});
		if (const auto* Leaf = std::visit([](const auto& Edit) { return Edit->GetLeaf(); }, Binding))
			ToolTip = Leaf->GetTypedMetadata().ToolTip;
	}

	auto FRetainedPropertyRow::GroupPath() const -> std::string
	{
		std::string Path;
		for (const auto& Group : Groups)
		{
			if (!Path.empty()) Path += '|';
			Path += Group.Label;
		}
		return Path;
	}

	namespace
	{
		auto BindScalar(DObject& Owner, FProperty* Property) -> std::optional<FRetainedPropertyRow::FBinding>
		{
			if (Property->GetArrayDim() != 1 || Property->HasValueAccessors()
				|| !FDetailLayoutBuilder::IsDefaultProperty(*Property, false)) return {};
			auto Handle = std::make_shared<FPropertyHandleBase>(Owner, Property->NamePrivate, 0);
			if (Handle->GetLayoutProperty().Property != Property) return {};
			FRetainedPropertyRow::FBinding Binding;
			using DurinCodeGen::EPropertyGenFlags;
			if ((Property->GetKind() == EPropertyGenFlags::Object || Property->GetKind() == EPropertyGenFlags::SoftObject
				|| Property->GetKind() == EPropertyGenFlags::WeakObject) && Property->GetReferencedClass())
				Binding = std::make_shared<FObjectPropertyEdit>(Handle, *Property);
			else if (Property->GetKind() == EPropertyGenFlags::Enum)
			{
				const auto* Enum = static_cast<const FEnumProperty*>(Property)->GetEnum();
				if (!Enum || Enum->GetValues().empty()) return {};
				Binding = std::make_shared<FEnumPropertyEdit>(Handle, *Property);
			}
			else if (Property->GetKind() == EPropertyGenFlags::Bool)
				Binding = std::make_shared<FBoolPropertyEdit>(Handle, *Property);
			else if (auto Numeric = FNumericPropertyEdit::BindScalar(Handle))
				Binding = std::move(Numeric);
			else return {};

			return Binding;
		}
	}

	auto BuildVisiblePropertyRows(const FDetailLayoutBuilder& Layout) -> std::vector<FRetainedPropertyRow>
	{
		std::vector<FRetainedPropertyRow> Rows;
		Layout.VisitVisibleProperties([&](const FDetailLayoutBuilder::FVisibleProperty& Field) {
			auto& Owner = Field.Owner;
			if (Field.Property.GetArrayDim() != 1) return;
			if (auto* Scene = Cast<DSceneComponent>(&Owner); Scene && Field.Property.GetKind() == DurinCodeGen::EPropertyGenFlags::Struct)
			{
				for (auto& Row : BuildCustomComponentRows(*Scene, &Field.Property))
				{
					Row.Owner = &Owner;
					Row.Groups.assign(Field.Groups.begin(), Field.Groups.end());
					Row.Groups.push_back({"Member:" + Field.Property.NamePrivate.ToString(), Field.Options.Label});
					Rows.push_back(std::move(Row));
				}
			}
			else if (auto Binding = BindScalar(Owner, &Field.Property))
			{
				Rows.emplace_back("", Field.Options.Label, std::move(*Binding));
				Rows.back().Groups.assign(Field.Groups.begin(), Field.Groups.end());
				Rows.back().Owner = &Owner;
			}
		});
		return Rows;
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
			if (std::ranges::any_of(Custom, [&](const auto& Row) { return Row.GetMemberProperty() == Property; })) return;
			auto Binding = BindScalar(Owner, Property);
			if (!Binding) return;
			const auto& Meta = Property->GetTypedMetadata();
			const std::string_view Path = Meta.Category.empty() ? std::string_view("General") : Meta.Category;
			auto Group = std::ranges::find(Groups, Path, &FGroup::Path);
			if (Group == Groups.end())
			{
				Groups.push_back({std::string(Path), {}});
				Group = std::prev(Groups.end());
			}
			Group->Rows.emplace_back(Path, Meta.DisplayName.empty() ? Property->NamePrivate.ToString() : Meta.DisplayName,
				std::move(*Binding));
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
		const auto [First, Last] = ByOwner.equal_range(FObjectKey(&Owner));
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

	auto FRetainedPropertyRefresh::RefreshVisibleOwners() -> bool
	{
		const bool Force = std::exchange(bAll, false);
		Pending.clear();
		bool Valid = true;
		for (auto& [Key, Row] : ByOwner)
		{
			auto* Owner = Key.ResolveObjectPtr();
			if (!Owner) return false;
			Valid &= Row.Update(Owner, std::exchange(Row.bDirty, false) || Force);
		}
		return Valid;
	}

	auto FRetainedPropertyRefresh::Refresh(const DObject* LiveOwner) -> bool
	{
		bool bValid = true;
		if (std::exchange(bAll, false))
		{
			for (auto& [Owner, Row] : ByOwner)
			{
				Row.bDirty = false;
				bValid &= Row.Update(Owner.ResolveObjectPtr() == LiveOwner ? LiveOwner : nullptr, true);
			}
		}
		else
		{
			// Direct component setters (including gizmos) can bypass property notifications.
			if (LiveOwner)
			{
				const auto [First, Last] = ByOwner.equal_range(FObjectKey(LiveOwner));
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
