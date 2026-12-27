#include "PropertyEditor/RetainedPropertyLayout.h"
#include "PropertyEditor/DetailTreeTraversal.h"
#include "PropertyEditor/PropertyHandleImpl.h"
#include "PropertyEditor/ObjectPropertyNode.h"

#include "Engine/Actor.h"
#include "PropertyEditor/PropertyReference.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/Property.h"
#include "DObject/PropertyChange.h"
#include "PropertyEditor/StructPropertyChildren.h"
#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/PropertyValueDraft.h"

namespace Durin::PropertyEditor
{
	auto FCollectionPropertyEdit::Submit(EAction Action, std::string& Error) -> bool
	{
		auto Apply = [&]() -> IPropertyHandleCollection::FResult {
			auto* Resizable = EditableCollection();
			if (!Resizable) return std::unexpected("The collection layout has changed or is read-only.");
			if (!Index && Action == EAction::Add) return Resizable->AddItem();
			if (!Index && Action == EAction::Clear)
				if (auto* Array = dynamic_cast<IPropertyHandleArray*>(Resizable)) return Array->EmptyArray();
			if (Index && !Size.IsMixed() && *Index < Size.Minimum)
			{
				if (Action == EAction::Remove) return Resizable->DeleteItem(*Index);
				auto* Array = dynamic_cast<IPropertyHandleArray*>(Collection.get());
				if (!Array) return std::unexpected("Map entries cannot be reordered.");
				if (Action == EAction::Insert) return Array->Insert(*Index);
				if (Action == EAction::Up && *Index > 0) return Array->MoveElementTo(*Index, *Index - 1);
				if (Action == EAction::Down && *Index + 1 < Size.Minimum) return Array->MoveElementTo(*Index, *Index + 1);
			}
			return std::unexpected("Invalid collection action.");
		};
		const auto Result = Apply();
		if (!Result) Error = Result.error();
		return Result.has_value();
	}

	auto FReferenceDisplay::operator==(const FReferenceDisplay& Other) const -> bool
	{
		if (Label != Other.Label || bCanLoad != Other.bCanLoad || bCanClear != Other.bCanClear || Value != Other.Value)
			return false;
		const auto* Path = std::get_if<FSoftObjectPath>(&Value);
		if (!Path) return true;
		// Copy Reference must retain authored spelling even when the short label and folded identity match.
		const auto& Right = std::get<FSoftObjectPath>(Other.Value);
		const auto Parts = Path->GetSubobjectNames();
		const auto OtherParts = Right.GetSubobjectNames();
		return Path->GetPackagePath().GetView() == Right.GetPackagePath().GetView()
			&& Path->GetAssetPath().GetAssetName() == Right.GetAssetPath().GetAssetName()
			&& std::equal(Parts.begin(), Parts.end(), OtherParts.begin(), OtherParts.end());
	}

	static auto GetReferenceName(DObject& Object) -> std::string
	{
		if (const auto* Actor = Cast<AActor>(&Object)) return Actor->GetActorLabel();
		return Object.GetName();
	}

	auto FObjectPropertyEdit::Read() const -> std::optional<FReferenceDisplay>
	{
		using DurinCodeGen::EPropertyGenFlags;
		if (Leaf->GetKind() == EPropertyGenFlags::Object)
		{
			FObjectKey Key;
			const auto Access = Handle->GetValue(Key);
			if (Access == FPropertyAccess::MultipleValues) return FReferenceDisplay{Key, "Multiple Values", false, true};
			if (Access != FPropertyAccess::Success) return {};
			auto* Object = Key.ResolveObjectPtr();
			return FReferenceDisplay{Key, Object ? GetReferenceName(*Object)
				: Key.IsNull() ? "None" : "Unavailable", false, !Key.IsNull()};
		}
		if (Leaf->GetKind() == EPropertyGenFlags::SoftObject)
		{
			FSoftObjectPath Path;
			const auto Access = Handle->GetValue(Path);
			if (Access == FPropertyAccess::MultipleValues) return FReferenceDisplay{Path, "Multiple Values", false, true};
			if (Access != FPropertyAccess::Success) return {};
			const auto State = InspectSoftObject(FSoftObjectPtr(Path), Leaf->GetReferencedClass());
			if (!Path.IsValid()) return FReferenceDisplay{Path, "None"};
			if (State.LoadedObject) return FReferenceDisplay{Path, GetReferenceName(*State.LoadedObject), false, true};
			const auto Parts = Path.GetSubobjectNames();
			auto Name = Parts.empty() ? Path.GetAssetPath().GetAssetName() : Parts[Parts.size() - 1];
			if (Name.empty()) Name = Path.GetPackagePath().GetPackageName();
			return FReferenceDisplay{Path, std::format("{} ({})", Name, GetSoftObjectStateLabel(State.State)), State.CanLoad(), true};
		}
		FWeakObjectPtr Reference;
		const auto Access = Handle->GetValue(Reference);
		if (Access == FPropertyAccess::MultipleValues) return FReferenceDisplay{Reference, "Multiple Values", false, true};
		if (Access != FPropertyAccess::Success) return {};
		const auto State = InspectWeakObject(Reference);
		return FReferenceDisplay{Reference, State.Object ? GetReferenceName(*State.Object) : std::string(GetWeakObjectStateLabel(State.State)),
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
			if (!Property) return {};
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
			else if (Property->GetKind() == EPropertyGenFlags::String)
				Binding = std::make_shared<FStringPropertyEdit>(Handle, *Property);
			else if (Property->GetKind() == EPropertyGenFlags::Name)
				Binding = std::make_shared<FNamePropertyEdit>(Handle, *Property);
			else if (auto Numeric = FNumericPropertyEdit::BindScalar(Handle))
				Binding = std::move(Numeric);
			else return {};

			return Binding;
		}

		auto AppendPropertyRows(std::vector<FRetainedPropertyRow>& Rows, DObject& Owner, const FProperty& Property,
			const std::shared_ptr<IPropertyHandle>& Root, std::string_view Label, std::span<const FDetailGroup> Groups, std::string_view Filter = {},
			std::optional<uint32> LayoutIndex = {}) -> void
		{
			// The layout already selected this row. Explicit customizations can expose non-default fields.
			if (Property.HasValueAccessors()) return;
			if (!Root || Root->GetProperty() != &Property) return;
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
				if (!Field) return;
				if (Field->GetArrayDim() > 1 && !Handle->GetIndexInArray())
				{
					const bool Placed = Depth == 0 && LayoutIndex.has_value();
					Path.push_back({"Fixed:" + Field->NamePrivate.ToString(), MakeMemberLabel(*Field),
						Field->GetMetaData("DefaultCollapsed") == "true"});
					// The shared layout already selected and ordered root slots. Keep its custom
					// labels and suppression, with a single count for each contiguous group.
					const bool Continuing = Placed && !Rows.empty() && Rows.back().Owner.Get() == &Owner
						&& Rows.back().GetMemberProperty() == Field
						&& std::ranges::starts_with(Rows.back().Groups, Path, {}, &FDetailGroup::Id, &FDetailGroup::Id);
					const auto Start = Rows.size();
					const auto Fixed = Continuing ? nullptr : Handle->AsFixedArray();
					if (Fixed)
					{
						const auto Size = Fixed->GetSize();
						if (!Size)
						{
							Path.pop_back();
							return;
						}
						Append("Elements", std::make_shared<FCollectionPropertyEdit>(Handle, Fixed, *Size));
						if (!Placed)
						{
							for (uint64 Child = 0; Child < Size->Minimum; ++Child)
							{
								auto Element = Fixed->GetElement(Child);
								if (!Element) continue;
								const auto Slot = static_cast<uint32>(Element->GetIndexInArray().value());
								const auto Query = MatchesFixedSlot(*Field, Slot, Remaining) ? std::string_view{} : Remaining;
								Recurse(Recurse, Element, MakePropertyLabel(*Field, Slot), Query, Depth + 1);
							}
						}
					}
					if (Placed)
						Recurse(Recurse, static_cast<FPropertyHandleBase&>(*Root).GetStaticArrayElement(*LayoutIndex), Name, Remaining, Depth + 1);
					if (Fixed && Rows.size() == Start + 1) Rows.pop_back();
					Path.pop_back();
					return;
				}
				if (!MatchesChildSearch(*Field, Remaining, Depth)) return;
				using Kind = DurinCodeGen::EPropertyGenFlags;
				const bool IsMap = Field->GetKind() == Kind::Map;
				if (IsMap || Field->GetKind() == Kind::Array)
				{
					std::shared_ptr<IPropertyHandleCollection> Collection;
					if (IsMap) Collection = Handle->AsMap();
					else Collection = Handle->AsArray();
					if (!Collection) return;
					const auto Size = Collection->GetSize();
					if (!Size) return;
					Path.push_back({(IsMap ? "Map:" : "Array:") + Field->NamePrivate.ToString(), std::string(Name),
						Field->GetMetaData("DefaultCollapsed") == "true"});
					Append(IsMap && Handle->GetNumPerObjectValues() > 1 ? "Common keys" : "Elements",
						std::make_shared<FCollectionPropertyEdit>(Handle, Collection, *Size));
					const uint64 CommonCount = Size->IsMixed() ? 0 : Size->Minimum;
					for (uint64 Index = 0; Index < CommonCount; ++Index)
					{
						const auto Element = Collection->GetElement(Index);
						if (!Element) continue;
						const auto Item = std::format("[{}]", Index);
						Append(Item, std::make_shared<FCollectionPropertyEdit>(Handle, Collection, *Size, Index));
						if (IsMap)
							Recurse(Recurse, Element->GetKeyHandle(), Item + " Key", {}, Depth + 1);
						Recurse(Recurse, Element, IsMap ? Item + " Value" : Item, Remaining, Depth + 1);
					}
					Path.pop_back();
				}
				else if (const auto* Type = GetChildStruct(*Field))
				{
					Path.push_back({"Member:" + Field->NamePrivate.ToString() + ":" + std::string(Name),
						std::string(Name), Field->GetMetaData("DefaultCollapsed") == "true",
						IsVectorStruct(Type) || Type == FPropertyRotation::StaticStruct()});
					const auto FirstChannel = Rows.size();
					VisitStructChildren(*Field, Remaining, [&](const FProperty& Child, std::string_view Query) {
						Recurse(Recurse, Handle->GetChildHandle(Child.NamePrivate), MakeMemberLabel(Child), Query, Depth + 1);
						return false;
					});
					if (Path.back().bInlineComponents)
					{
						for (auto I = FirstChannel; I < Rows.size(); ++I) Rows[I].StructHandle = Handle;
					}
					else if (Type == Z_Construct_DStruct_FLinearColor() && FirstChannel < Rows.size())
						Rows[FirstChannel].StructHandle = Handle;
					Path.pop_back();
				}
				else if (auto Binding = BindScalar(Handle)) Append(Name, std::move(*Binding));
			};
			Walk(Walk, Root, Label, Filter, 0);
		}
	}

	auto BuildVisibleDetailRows(const IDetailLayoutBuilder& Layout) -> std::vector<FRetainedDetailRow>
	{
		const IDetailLayoutBuilder* Layouts[]{&Layout};
		return BuildCommonDetailRows(Layouts);
	}

	template<typename FieldVisitor, typename CustomVisitor>
	static auto VisitDetailRows(const IDetailLayoutBuilder& Layout, FieldVisitor Visit, CustomVisitor VisitCustom) -> void
	{
		std::vector<FDetailGroup> Path;
		WalkDetailTree(Layout.GetRootTreeNodes(), [&](const IDetailTreeNode& Node, auto VisitChildren) {
			auto Group = Node.GetGroup();
			const bool bGrouped = !Group.Id.empty();
			if (bGrouped) Path.push_back(std::move(Group));
			if (Node.GetNodeType() != EDetailNodeType::Item) VisitChildren();
			else if (auto* Owner = Node.GetObject(); IsValid(Owner))
			{
				if (const auto* Row = Node.GetRow())
					Visit(*Owner, *Row, Path, Node.GetChildFilter());
				else if (const auto* Widget = Node.GetWidgetRow(); Widget && Widget->HasContent())
					VisitCustom(*Owner, *Widget, Path, Node.GetChildFilter());
			}
			if (bGrouped) Path.pop_back();
		});
	}

	static auto ProjectDetailRows(std::span<const IDetailLayoutBuilder* const> Layouts, bool bStandalone) -> std::vector<FRetainedDetailRow>
	{
		if (Layouts.empty() || std::ranges::find(Layouts, nullptr) != Layouts.end()) return {};
		const bool Multiple = Layouts.size() > 1;
		using FKey = std::tuple<const FProperty*, uint32, std::string_view, bool, std::vector<std::string>>;
		auto Key = [](const IDetailLayoutBuilder& Layout, DObject& Owner, std::span<const FDetailGroup> Groups,
			const FProperty* Property, uint32 Index, std::string_view Id) {
			std::vector<std::string> Path;
			for (const auto& Group : Groups) Path.push_back(Group.Id);
			return FKey{Property, Index, Id, Layout.GetObject() == &Owner, std::move(Path)};
		};
		// Each placement must have exactly one counterpart in every layout.
		std::map<FKey, std::vector<std::shared_ptr<IPropertyHandle>>> Properties;
		std::map<FKey, std::vector<const FDetailWidgetRow*>> Drawers;
		for (size_t I = 0; Multiple && I < Layouts.size(); ++I)
		{
			const auto& Layout = *Layouts[I];
			auto Record = [I](auto& Matches, auto Value) {
				if (Matches.size() == I) Matches.push_back(Value);
				else if (Matches.size() > I) Matches[I] = nullptr;
			};
			VisitDetailRows(Layout, [&](DObject& Owner, const IDetailPropertyRow& Row, std::span<const FDetailGroup> Groups, std::string_view) {
				auto Handle = Row.GetPropertyHandle();
				Record(Properties[Key(Layout, Owner, Groups, Handle->GetProperty(), Row.GetArrayIndex(), {})], Handle);
			}, [&](DObject& Owner, const FDetailWidgetRow& Row, std::span<const FDetailGroup> Groups, std::string_view) {
				if (auto Id = Row.GetMultiObjectId(); !Id.empty())
					Record(Drawers[Key(Layout, Owner, Groups, nullptr, 0, Id)], &Row);
			});
		}

		std::vector<FRetainedDetailRow> Rows;
		std::vector<FRetainedPropertyRow> Pending;
		auto Flush = [&] {
			for (auto& Row : Pending) Rows.emplace_back(std::move(Row));
			Pending.clear();
		};
		const auto& First = *Layouts.front();
		VisitDetailRows(First, [&](DObject& Owner, const IDetailPropertyRow& Row, std::span<const FDetailGroup> Groups, std::string_view Filter) {
			auto Handle = Row.GetPropertyHandle();
			const auto* Property = Handle->GetProperty();
			if (!Property) return;
			if (bStandalone) Handle = static_cast<FPropertyHandleBase&>(*Handle).MakeStandalone();
			if (Multiple)
			{
				const auto& Handles = Properties.at(Key(First, Owner, Groups, Property, Row.GetArrayIndex(), {}));
				if (Handles.size() != Layouts.size()) return;
				Handle = FPropertyHandleBase::Combine(Handles);
			}
			AppendPropertyRows(Pending, Owner, *Property, Handle, Row.GetOptions().Label, Groups, Filter, Row.GetArrayIndex());
		}, [&](DObject& Owner, const FDetailWidgetRow& Row, std::span<const FDetailGroup> Groups, std::string_view Filter) {
			auto Content = Row;
			if (Multiple)
			{
				const auto Id = Row.GetMultiObjectId();
				if (Id.empty()) return;
				const auto& Matches = Drawers.at(Key(First, Owner, Groups, nullptr, 0, Id));
				if (Matches.size() != Layouts.size()) return;
				Content = FDetailWidgetRow::Combine(Matches);
				if (!Content.HasContent()) return;
			}
			Content.SetChildFilter(Filter);
			Flush();
			Rows.emplace_back(FRetainedCustomRow{&Owner, {Groups.begin(), Groups.end()}, std::move(Content)});
		});
		Flush();
		return Rows;
	}

	auto BuildCommonDetailRows(std::span<const IDetailLayoutBuilder* const> Layouts) -> std::vector<FRetainedDetailRow>
	{
		return ProjectDetailRows(Layouts, false);
	}

	auto BuildVisiblePropertyRows(const IDetailLayoutBuilder& Layout) -> std::vector<FRetainedPropertyRow>
	{
		std::vector<FRetainedPropertyRow> Rows;
		const IDetailLayoutBuilder* Layouts[]{&Layout};
		for (auto& Row : ProjectDetailRows(Layouts, true))
			if (auto* Property = std::get_if<FRetainedPropertyRow>(&Row)) Rows.push_back(std::move(*Property));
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
		auto Root = std::make_shared<FObjectPropertyNode>(&Owner);
		Owner.GetClass()->ForEachProperty([&](FProperty* Property) {
			if (!IDetailLayoutBuilder::IsDefaultProperty(*Property, false)) return;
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
			auto Handle = std::make_shared<FPropertyHandleBase>(FPropertyNodeBinding{Root->FindPropertyNode(Property->NamePrivate, {}), Root});
			AppendPropertyRows(Group->Rows, Owner, *Property, Handle, MakeMemberLabel(*Property), {&Category, 1});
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
		InvalidateSamples();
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
		FPropertyReadScope Scope;
		return RefreshValidatedOwners();
	}

	auto FRetainedPropertyRefresh::RefreshValidatedOwners() -> bool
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
		FPropertyReadScope Scope;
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
