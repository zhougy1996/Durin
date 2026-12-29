#include "PropertyEditor/RetainedPropertyLayout.h"
#include "PropertyEditor/PropertyHandleImpl.h"

#include "Engine/Actor.h"
#include "PropertyEditor/PropertyReference.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/Property.h"
#include "DObject/ObjectDelegates.h"
#include "Components/SceneComponent.h"
#include "PropertyEditor/DetailRowBindings.h"
#include "Widgets/MWidget.h"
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

	auto FObjectPropertyEdit::ReadState() const -> TPropertyRead<FReferenceDisplay>
	{
		using DurinCodeGen::EPropertyGenFlags;
		if (Leaf->GetKind() == EPropertyGenFlags::Object)
		{
			const auto [Access, Key] = Handle->Read<FObjectKey>();
			if (Access == FPropertyAccess::MultipleValues) return {Access, {Key, "Multiple Values", false, true}};
			if (Access != FPropertyAccess::Success) return {};
			auto* Object = Key.ResolveObjectPtr();
			return {Access, {Key, Object ? GetReferenceName(*Object)
				: Key.IsNull() ? "None" : "Unavailable", false, !Key.IsNull()}};
		}
		if (Leaf->GetKind() == EPropertyGenFlags::SoftObject)
		{
			const auto [Access, Path] = Handle->Read<FSoftObjectPath>();
			if (Access == FPropertyAccess::MultipleValues) return {Access, {Path, "Multiple Values", false, true}};
			if (Access != FPropertyAccess::Success) return {};
			const auto State = InspectSoftObject(FSoftObjectPtr(Path), Leaf->GetReferencedClass());
			if (!Path.IsValid()) return {Access, {Path, "None"}};
			if (State.LoadedObject) return {Access, {Path, GetReferenceName(*State.LoadedObject), false, true}};
			const auto Parts = Path.GetSubobjectNames();
			auto Name = Parts.empty() ? Path.GetAssetPath().GetAssetName() : Parts[Parts.size() - 1];
			if (Name.empty()) Name = Path.GetPackagePath().GetPackageName();
			return {Access, {Path, std::format("{} ({})", Name, GetSoftObjectStateLabel(State.State)), State.CanLoad(), true}};
		}
		const auto [Access, Reference] = Handle->Read<FWeakObjectPtr>();
		if (Access == FPropertyAccess::MultipleValues) return {Access, {Reference, "Multiple Values", false, true}};
		if (Access != FPropertyAccess::Success) return {};
		const auto State = InspectWeakObject(Reference);
		return {Access, {Reference, State.Object ? GetReferenceName(*State.Object) : std::string(GetWeakObjectStateLabel(State.State)),
			false, !Reference.GetKey().IsNull()}};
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

	FRetainedPropertyRow::FRetainedPropertyRow(DObject& InOwner, std::string_view InLabel, FBinding InBinding)
		: Label(InLabel), Binding(std::move(InBinding)), Owner(&InOwner)
	{
		if (const auto* Leaf = std::visit([](const auto& Edit) { return Edit->GetLeaf(); }, Binding))
			ToolTip = Leaf->GetTypedMetadata().ToolTip;
	}

	auto FDetailRowBindings::Clear() -> void
	{
		Observed.clear();
		Pending.clear();
		LiveRows.clear();
		ByOwner.clear();
		ActiveWatches.reset();
		EditStateEpoch = GetPropertyEditStateEpoch();
	}

	auto FDetailBindingSet::Bind(const std::shared_ptr<IPropertyHandle>& Handle, std::function<bool(bool)> Update, bool Live) -> void
	{
		if (!Handle) return;
		Rows.emplace_back(FRow{Handle, Handle->GetMemberProperty(), Handle->GetEditState(), std::move(Update), *this, Live});
	}

	auto FDetailRowBindings::Include(FDetailBindingSet& Set) -> void
	{
		if (std::exchange(Set.Indexed, true)) return;
		for (auto& Row : Set.Rows)
		{
			Observed.push_back(&Row);
			if (!Row.Publish) continue;
			bool Live = Row.Live;
			// A mixed row depends on every selected owner, including child component layouts.
			for (const auto& Binding : static_cast<const FPropertyHandleBase&>(*Row.Handle).GetNodeBindings())
			{
				const auto Node = Binding.Pin();
				auto* Owner = Node ? Node->GetObject() : nullptr;
				if (!Owner) continue;
				ByOwner.emplace(FObjectKey(Owner), &Row);
				// Gizmos write transforms directly. Reference labels and availability can
				// change without a write to the property holding the reference.
				const auto* Member = Node->GetPath().MemberProperty;
				if (Member && Cast<DSceneComponent>(Owner) && DSceneComponent::IsRelativeTransformProperty(Member->NamePrivate))
					Live = true;
			}
			if (Live) LiveRows.push_back(&Row);
		}
	}

	auto FDetailRowBindings::FinishRefresh() -> void
	{
		// Retired instances are still alive here. Keep existing subscriptions (including
		// pending invalidations) and replace only watches derived from this filter pass.
		if (ActiveWatches) ActiveWatches->Current = false;
		auto Retired = [](const FRow* Row) { return !Row->Owner.Current; };
		std::erase_if(Observed, Retired);
		std::erase_if(Pending, Retired);
		std::erase_if(LiveRows, Retired);
		std::erase_if(ByOwner, [&](const auto& Entry) { return Retired(Entry.second); });
		ActiveWatches = std::exchange(NextWatches, std::make_unique<FDetailBindingSet>());
		Include(*ActiveWatches);
	}

	auto FDetailRowBindings::Invalidate(DObject& Owner, const FProperty* Member) -> void
	{
		const auto [First, Last] = ByOwner.equal_range(FObjectKey(&Owner));
		for (auto It = First; It != Last; ++It)
		{
			auto* Row = It->second;
			if (Member && Row->Member != Member) continue;
			if (!std::exchange(Row->Dirty, true)) Pending.push_back(Row);
		}
	}

	auto FDetailRowBindings::Update() -> bool
	{
		// Conditions may depend on another object. A permission change alters the
		// projected controls, but leaves the property maps intact.
		bool Current = true;
		auto Retire = [&](FRow* Row) {
			Row->Owner.bRebuild = true;
			Current = false;
		};
		const auto Epoch = GetPropertyEditStateEpoch();
		if (std::exchange(EditStateEpoch, Epoch) != Epoch)
			for (auto* Row : Observed)
				if (Row->State != Row->Handle->GetEditState()) Retire(Row);

		// Drain all owners even if one branch needs different controls.
		for (auto* Row : LiveRows)
			if (!Row->Dirty && !Row->Owner.bRebuild && !Row->Publish(false)) Retire(Row);
		for (auto* Row : std::exchange(Pending, {}))
		{
			Row->Dirty = false;
			if (!Row->Owner.bRebuild && !Row->Publish(true)) Retire(Row);
		}
		return Current;
	}
}
