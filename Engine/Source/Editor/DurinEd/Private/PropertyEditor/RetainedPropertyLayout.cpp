#include "PropertyEditor/RetainedPropertyLayout.h"

#include "Asset/AssetPicker.h"
#include "PropertyEditor/PropertyReference.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/Property.h"
#include "DObject/PropertyChange.h"
#include "PropertyEditor/StructPropertyChildren.h"
#include "PropertyEditor/DetailLayoutBuilder.h"

namespace Durin::PropertyEditor
{
	auto FArrayPropertyEdit::Submit(EAction Action, std::string& Error) -> bool
	{
		auto Apply = [&]() -> IPropertyHandleArray::FResult {
			if (!IsEditable()) return std::unexpected("The array layout has changed or is read-only.");
			if (!Index && Action == EAction::Add) return Array->AddItem();
			if (Index && *Index < Count)
			{
				if (Action == EAction::Insert) return Array->Insert(*Index);
				if (Action == EAction::Remove) return Array->DeleteItem(*Index);
				if (Action == EAction::Up && *Index > 0) return Array->MoveElementTo(*Index, *Index - 1);
				if (Action == EAction::Down && *Index + 1 < Count) return Array->MoveElementTo(*Index, *Index + 1);
			}
			return std::unexpected("Invalid array action.");
		};
		const auto Result = Apply();
		if (!Result) Error = Result.error();
		return Result.has_value();
	}

	auto FObjectPropertyEdit::Read() const -> std::optional<FReferenceDisplay>
	{
		using DurinCodeGen::EPropertyGenFlags;
		if (Leaf->GetKind() == EPropertyGenFlags::Object)
		{
			FObjectKey Key;
			if (Handle->GetValue(Key) != FPropertyAccess::Success) return {};
			auto* Object = Key.ResolveObjectPtr();
			return FReferenceDisplay{Key, Object ? AssetPicker::GetAssetPathOrNone(Object, Object->GetName())
				: Key.IsNull() ? "None" : "Unavailable", false, !Key.IsNull()};
		}
		if (Leaf->GetKind() == EPropertyGenFlags::SoftObject)
		{
			FSoftObjectPath Path;
			if (Handle->GetValue(Path) != FPropertyAccess::Success) return {};
			const auto State = InspectSoftObject(FSoftObjectPtr(Path), Leaf->GetReferencedClass());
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
		const auto Result = LoadSoftObjectPath(std::get<FSoftObjectPath>(Current->Value), Leaf->GetReferencedClass(), Object);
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
		auto BindScalar(const std::shared_ptr<IPropertyHandle>& Handle) -> std::optional<FRetainedPropertyRow::FBinding>
		{
			const auto* Property = Handle->GetProperty();
			if (!Property || Property->GetArrayDim() != 1) return {};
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
			else if (Property->GetKind() == EPropertyGenFlags::Name)
				Binding = std::make_shared<FNamePropertyEdit>(Handle, *Property);
			else if (auto Numeric = FNumericPropertyEdit::BindScalar(Handle))
				Binding = std::move(Numeric);
			else return {};

			return Binding;
		}

		auto AppendPropertyRows(std::vector<FRetainedPropertyRow>& Rows, DObject& Owner, const FProperty& Property,
			std::string_view Label, std::span<const FDetailGroup> Groups, std::string_view Filter = {}) -> void
		{
			if (Property.GetArrayDim() != 1 || Property.HasValueAccessors()
				|| !FDetailLayoutBuilder::IsDefaultProperty(Property, false)) return;
			const auto Root = MakePropertyHandle(Owner, Property.NamePrivate);
			if (Root->GetProperty() != &Property) return;
			std::vector<FDetailGroup> Path(Groups.begin(), Groups.end());
			auto Append = [&](std::string_view Name, FRetainedPropertyRow::FBinding Binding) {
				Rows.emplace_back("", Name, std::move(Binding));
				Rows.back().Owner = &Owner;
				Rows.back().Groups = Path;
			};
			auto Walk = [&](const auto& Recurse, const std::shared_ptr<IPropertyHandle>& Handle,
				std::string_view Name, std::string_view Remaining, size_t Depth) -> void {
				if (!Handle || Depth >= PropertyIdentityMaxDepth) return;
				const auto* Field = Handle->GetProperty();
				if (!Field || !MatchesChildSearch(*Field, Remaining, Depth)) return;
				if (Field->GetKind() == DurinCodeGen::EPropertyGenFlags::Array)
				{
					const auto Array = Handle->AsArray();
					if (!Array) return;
					const auto Count = Array->GetNumElements();
					if (!Count) return;
					Path.push_back({"Array:" + Field->NamePrivate.ToString(), std::string(Name),
						Field->GetMetaData("DefaultCollapsed") == "true"});
					Append("Elements", std::make_shared<FArrayPropertyEdit>(Handle, Array, *Count));
					for (uint64 Index = 0; Index < *Count; ++Index)
					{
						const auto Element = Array->GetElement(Index);
						if (!Element) continue;
						const auto Item = std::format("[{}]", Index);
						Append(Item, std::make_shared<FArrayPropertyEdit>(Handle, Array, *Count, Index));
						Recurse(Recurse, Element, Item, Remaining, Depth + 1);
					}
					Path.pop_back();
				}
				else if (GetChildStruct(*Field))
				{
					Path.push_back({"Member:" + Field->NamePrivate.ToString() + ":" + std::string(Name),
						std::string(Name), Field->GetMetaData("DefaultCollapsed") == "true"});
					VisitStructChildren(*Field, Remaining, [&](const FProperty& Child, std::string_view Query) {
						Recurse(Recurse, Handle->GetChildHandle(Child.NamePrivate), MakePropertyLabel(Child), Query, Depth + 1);
						return false;
					});
					Path.pop_back();
				}
				else if (auto Binding = BindScalar(Handle)) Append(Name, std::move(*Binding));
			};
			Walk(Walk, Root, Label, Filter, 0);
		}
	}

	auto BuildVisiblePropertyRows(const FDetailLayoutBuilder& Layout) -> std::vector<FRetainedPropertyRow>
	{
		std::vector<FRetainedPropertyRow> Rows;
		Layout.VisitVisibleProperties([&](const FDetailLayoutBuilder::FVisibleProperty& Field) {
			AppendPropertyRows(Rows, Field.Owner, Field.Property, Field.Options.Label, Field.Groups, Field.ChildFilter);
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
			const auto& Meta = Property->GetTypedMetadata();
			const std::string_view Path = Meta.Category.empty() ? std::string_view("General") : Meta.Category;
			auto Group = std::ranges::find(Groups, Path, &FGroup::Path);
			if (Group == Groups.end())
			{
				Groups.push_back({std::string(Path), {}});
				Group = std::prev(Groups.end());
			}
			const FDetailGroup Category{Group->Path, Group->Path};
			AppendPropertyRows(Group->Rows, Owner, *Property, MakePropertyLabel(*Property), {&Category, 1});
			// Unsupported members must not reserve an earlier category position.
			if (Group->Rows.empty()) Groups.pop_back();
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
			if (!Key.ResolveObjectPtr()) return false;
			Valid &= Row.Update(std::exchange(Row.bDirty, false) || Force);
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
				bValid &= Row.Update(true);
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
					bValid &= Row.Update(std::exchange(Row.bDirty, false));
				}
			}
			for (auto* Row : Pending)
				if (std::exchange(Row->bDirty, false)) bValid &= Row->Update(true);
		}
		Pending.clear();
		return bValid;
	}
}
