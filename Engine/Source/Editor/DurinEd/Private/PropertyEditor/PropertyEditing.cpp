#include "PropertyEditor/PropertyHandleImpl.h"
#include "PropertyEditor/EditCondition.h"

#include "PropertyEditor/PropertyValueDraft.h"
#include "PropertyEditor/PropertyReference.h"
#include "Containers/InlineAllocator.h"
#include "Editor/EditorEngine.h"

#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/MathStructs.h"
#include "DObject/Object.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Property.h"
#include "DObject/TransactionObjectReference.h"
#include "Logging/LogMacros.h"
#include "Misc/AssertionMacros.h"
#include "Tools/EditorScriptCall.h"
#include "PropertyEditor/PropertyEditSession.h"
#include "Transactions/Transactor.h"

namespace Durin
{
	namespace
	{
		// Reflected doubles use bit identity (including signed zero and NaN payloads).
		// Compare the three authored components only, never vector padding.
		auto IdenticalCoordinates(const FVector3& A, const FVector3& B) -> bool
		{
			return std::bit_cast<uint64>(A.x) == std::bit_cast<uint64>(B.x)
				&& std::bit_cast<uint64>(A.y) == std::bit_cast<uint64>(B.y)
				&& std::bit_cast<uint64>(A.z) == std::bit_cast<uint64>(B.z);
		}

		auto CaptureTargetValue(const FPropertyEditTarget& Target,
			FPropertyValueSnapshotPayload& OutSnapshot) -> std::expected<void, FPropertySnapshotError>
		{
			return CapturePropertyValuePayload(Target.SnapshotProperty, Target.SnapshotContainer,
				Target.SnapshotArrayIndex, OutSnapshot);
		}

		auto RestoreTargetValue(const FPropertyEditTarget& Target,
			const FPropertyValueSnapshotPayload& Snapshot, bool bPreserveOmittedFields) -> std::expected<void, FPropertySnapshotError>
		{
			return RestorePropertyValuePayload(Target.SnapshotProperty, Target.SnapshotContainer,
				Target.SnapshotArrayIndex, Snapshot, bPreserveOmittedFields);
		}

		thread_local std::vector<const FPropertyEditTarget*> GActiveGenericMutations;

		constexpr auto NestedMutationError = "A reflected property hook cannot start a nested edit of the same target.";
		class FGenericMutationScope
		{
		public:
			static auto IsActiveFor(const FPropertyEditTarget& Target) -> bool
			{
				return std::ranges::any_of(GActiveGenericMutations,
					[&](const auto* Active) { return Active->IsSameMutationTarget(Target); });
			}
			explicit FGenericMutationScope(const FPropertyEditTarget& Target)
				{ GActiveGenericMutations.push_back(&Target); }
			~FGenericMutationScope() { GActiveGenericMutations.pop_back(); }
		};

		auto RejectPath(const FPropertyEditTarget& Target, EPropertyEditPathError Code,
			uint64 Index = 0, uint64 Actual = 0, uint64 Expected = 0,
			std::optional<EContainerOpResult> ContainerCause = {},
			std::optional<FPropertySnapshotError> SnapshotCause = {}) -> std::expected<void, FPropertyEditPathError>
		{
			FPropertyEditPathError Error{.Code = Code, .Owner = FObjectKey(Target.Object),
				.Member = Target.MemberProperty ? Target.MemberProperty->NamePrivate.ToString() : std::string{},
				.Leaf = Target.LeafProperty ? Target.LeafProperty->NamePrivate.ToString() : std::string{},
				.Snapshot = Target.SnapshotProperty ? Target.SnapshotProperty->NamePrivate.ToString() : std::string{},
				.HasSnapshotContainer = Target.SnapshotContainer != nullptr, .SnapshotArrayIndex = Target.SnapshotArrayIndex,
				.PathIndex = Index, .Actual = Actual, .Expected = Expected,
				.ContainerCause = ContainerCause, .SnapshotCause = std::move(SnapshotCause)};
			for (const auto& Segment : Target.Path)
				Error.Path.push_back({Segment.Property ? Segment.Property->NamePrivate.ToString() : std::string{},
					Segment.Selector, Segment.Index, Segment.MapKeyData, Segment.MapKey});
			return std::unexpected(std::move(Error));
		}

		auto ValidateTarget(const FPropertyEditTarget& Target) -> std::expected<void, FPropertyEditPathError>
		{
			if (!Target.Object) return RejectPath(Target, EPropertyEditPathError::MissingOwner);
			if (!Target.MemberProperty || !Target.LeafProperty || !Target.SnapshotProperty || !Target.SnapshotContainer)
				return RejectPath(Target, EPropertyEditPathError::IncompleteTarget);
			if (Target.SnapshotArrayIndex >= Target.SnapshotProperty->GetArrayDim())
				return RejectPath(Target, EPropertyEditPathError::SnapshotIndex, 0,
					Target.SnapshotArrayIndex, Target.SnapshotProperty->GetArrayDim());
			if (Target.Path.empty() || Target.Path.front().Property != Target.MemberProperty || Target.Path.back().Property != Target.LeafProperty)
				return RejectPath(Target, EPropertyEditPathError::Endpoints);
			for (size_t Index = 0; Index < Target.Path.size(); ++Index)
			{
				const auto& Segment = Target.Path[Index];
				if (!Segment.Property) return RejectPath(Target, EPropertyEditPathError::EmptySegment, Index);
				// An unindexed fixed array describes a group, never an implicit write to slot zero.
				if (Segment.Property->GetArrayDim() > 1 && (Segment.Selector != EPropertyPathSelector::StaticArrayIndex
					|| Segment.Index >= Segment.Property->GetArrayDim() || (Index == 0 && Segment.Index != Target.SnapshotArrayIndex)))
					return RejectPath(Target, EPropertyEditPathError::StaticArrayIndex, Index, Segment.Index, Segment.Property->GetArrayDim());
				if (Segment.Selector != EPropertyPathSelector::MapKey && !Segment.MapKeyData.empty())
					return RejectPath(Target, EPropertyEditPathError::UnexpectedKeyData, Index, Segment.MapKeyData.size());
			}
			return {};
		}
	}

	static auto NotifyMutation(
		const FPropertyEditTarget& Target,
		PropertyEditor::EPropertyValueSetFlags::Type Flags
	) -> void
	{
		const TStrongObjectPtr<DObject> Owner(Target.Object);
		TInlineArray<FPropertyPathSegment, 2> Path;
		for (const auto& Segment : Target.Path)
			Path.Push({Segment.Property, Segment.Selector, Segment.Index, Segment.MapKeyData});
		auto ChangeType = Target.ChangeType;
		if (Flags & PropertyEditor::EPropertyValueSetFlags::InteractiveChange)
			ChangeType = ChangeType == EPropertyChangeType::ValueSet
				? EPropertyChangeType::Interactive : ChangeType | EPropertyChangeType::Interactive;
		const FPropertyChangedEvent Event{Target.MemberProperty, Target.LeafProperty, Path.View(), ChangeType};
		Owner->PostEditChangeProperty(Event);
	}

	auto PropertyEditor::FPropertyHandleBase::NotifyValueSet(const FPropertyEditTarget& Target, EPropertyValueSetFlags::Type Flags, bool bChanged) -> void
	{
		const bool bInteractive = (Flags & EPropertyValueSetFlags::InteractiveChange) != 0;
		if (!bChanged && (bInteractive || !bInteractiveChangeInProgress)) return;
		bInteractiveChangeInProgress = bInteractive;
		FPropertyReadScope::Invalidate();
		NotifyMutation(Target, Flags);
		// Follow this handle's rename and final gesture notification, never a second structural edit.
		if (EditedKey && Target.BoundRevision && IsMapKeyTarget(Target))
		{
			auto Container = Target.ContainerNode.lock();
			if (Container && Container->GetRevision() == *Target.BoundRevision + 1)
				EditedKey->Target.BoundRevision = Container->GetRevision();
		}
	}

	auto FormatPropertyValueDraftError(const FPropertyValueDraftError& Error) -> std::string
	{
		if (Error.SnapshotCause) return ToString(*Error.SnapshotCause);
		if (Error.ValueCause) return ToString(*Error.ValueCause);
		if (Error.PathCause) return FormatPropertyEditPathError(*Error.PathCause);
		switch (Error.Code)
		{
		case EPropertyValueDraftError::None: return {};
		case EPropertyValueDraftError::MissingRoot: return "The reflected property draft root is unavailable.";
		case EPropertyValueDraftError::Accessors: return "Properties with custom value accessors cannot be used as draft roots.";
		case EPropertyValueDraftError::Lifecycle: return "The reflected property lacks generated draft-value lifecycle metadata.";
		case EPropertyValueDraftError::RootMismatch: return "The edit target does not match its reflected property draft root.";
		default: return "The reflected property draft operation failed.";
		}
	}

	auto FPropertyEditTarget::Validate() const -> std::expected<void, FPropertyEditPathError> { return ValidateTarget(*this); }

	auto FPropertyEditTarget::GetEditState() const -> EPropertyEditState
	{
		using State = EPropertyEditState;
		if (!Object || !MemberProperty || Path.empty()) return State::ReadOnly;
		bool ReadOnly = false;
		for (size_t Index = 0; Index < Path.size(); ++Index)
		{
			const auto* Field = Path[Index].Property;
			if (!Field) return State::ReadOnly;
			ReadOnly |= Field->HasAnyPropertyFlags(EPropertyFlags::ReadOnly);
			static const FName EditCondition("EditCondition");
			const std::string_view Condition = Field->GetMetaData(EditCondition);
			if (Condition.empty()) continue;
			const DStructBase* Type = Index == 0 ? static_cast<const DStructBase*>(Object->GetClass())
				: Cast<DStruct>(Field->GetOwnerVariant().ToDObject());
			if (!Type) return State::ReadOnly;
			const void* Container = Object;
			if (Index == 0 && Object->GetClass()->FindPropertyByName(Field->NamePrivate) != Field) return State::ReadOnly;
			if (Index != 0)
			{
				auto Parent = *this;
				Parent.Path.resize(Index + 1);
				Parent.LeafProperty = Field;
				FResolvedPropertyValue Value;
				if (!ResolveReflectedPropertyValue(Parent, Value)) return State::ReadOnly;
				Container = Value.Container;
			}
			const auto Enabled = PropertyEditor::EvaluateEditCondition(Condition, *Type, Container, *Field);
			if (!Enabled) return State::ReadOnly;
			if (!*Enabled)
				return Field->GetMetaData("EditConditionHides") == "true" ? State::Hidden : State::ConditionDisabled;
		}
		return !ReadOnly && Object->CanEditChange(MemberProperty) ? State::Editable : State::ReadOnly;
	}

	auto FormatPropertyEditPathError(const FPropertyEditPathError& Error) -> std::string
	{
		if (Error.SnapshotCause) return ToString(*Error.SnapshotCause);
		switch (Error.Code)
		{
		case EPropertyEditPathError::None: return {};
		case EPropertyEditPathError::MissingOwner: return "The edit target has no owning object.";
		case EPropertyEditPathError::IncompleteTarget: return "The edit target is incomplete.";
		case EPropertyEditPathError::SnapshotIndex: return "The snapshot property array index is out of range.";
		case EPropertyEditPathError::StaticArrayIndex: return "Select a valid fixed array element.";
		case EPropertyEditPathError::Endpoints: return "The property path must run from the member property to the leaf property.";
		case EPropertyEditPathError::EmptySegment: return "The property path contains an empty segment.";
		case EPropertyEditPathError::UnexpectedKeyData: return "Only map-key path segments may contain serialized key data.";
		case EPropertyEditPathError::SnapshotRoot: return "The property path does not begin at the snapshot root.";
		case EPropertyEditPathError::ArrayProperty: return "The reflected array path property is not an array.";
		case EPropertyEditPathError::ArrayCount: return "The reflected array path count is unavailable.";
		case EPropertyEditPathError::ArrayIndex: return "The reflected array path index is unavailable.";
		case EPropertyEditPathError::ArrayAccess: return "The reflected array path requires mutable random access.";
		case EPropertyEditPathError::MapSnapshot: return "The reflected map path lacks a stable key snapshot.";
		case EPropertyEditPathError::MapLookup: return "The reflected map path requires mutable lookup.";
		case EPropertyEditPathError::MapRestore: return "The reflected map key snapshot could not be restored.";
		case EPropertyEditPathError::MapMissing: return "The reflected map key is unavailable.";
		case EPropertyEditPathError::MapSelection: return "The reflected map path does not select its key or value property.";
		case EPropertyEditPathError::Selector: return "The reflected property path selector is unsupported.";
		case EPropertyEditPathError::Unresolved: return "The reflected property path could not be resolved.";
		case EPropertyEditPathError::Empty: return "The reflected property path is empty.";
		}
		return "Unknown reflected property path failure.";
	}

	auto ResolveReflectedPropertyValue(
		const FPropertyEditTarget& Target,
		FResolvedPropertyValue& OutValue
	) -> std::expected<void, FPropertyEditPathError>
	{
		if (const auto Valid = ValidateTarget(Target); !Valid) return Valid;
		if (Target.Path.front().Property != Target.SnapshotProperty)
			return RejectPath(Target, EPropertyEditPathError::SnapshotRoot);

		void* Container = Target.SnapshotContainer;
		uint32 CurrentArrayIndex = Target.SnapshotArrayIndex;
		for (size_t PathIndex = 0; PathIndex < Target.Path.size(); ++PathIndex)
		{
			const FPropertyEditPathSegment& Segment = Target.Path[PathIndex];
			auto* CurrentProperty = const_cast<FProperty*>(Segment.Property);
			if (PathIndex + 1 == Target.Path.size())
			{
				OutValue = {CurrentProperty, Container, CurrentArrayIndex};
				return {};
			}

			FProperty* NextProperty = const_cast<FProperty*>(Target.Path[PathIndex + 1].Property);
			switch (Segment.Selector)
			{
			case EPropertyPathSelector::None:
			case EPropertyPathSelector::StaticArrayIndex:
				Container = CurrentProperty->GetValuePtr(Container, CurrentArrayIndex);
				CurrentArrayIndex = Target.Path[PathIndex + 1].Selector == EPropertyPathSelector::StaticArrayIndex
					? static_cast<uint32>(Target.Path[PathIndex + 1].Index) : 0;
				break;
			case EPropertyPathSelector::ArrayIndex:
			{
				auto* ArrayProperty = CurrentProperty->GetKind() == DurinCodeGen::EPropertyGenFlags::Array
					? static_cast<FArrayProperty*>(CurrentProperty) : nullptr;
				if (!ArrayProperty) return RejectPath(Target, EPropertyEditPathError::ArrayProperty, PathIndex,
					static_cast<uint64>(CurrentProperty->GetKind()), static_cast<uint64>(DurinCodeGen::EPropertyGenFlags::Array));
				uint64 Num = 0;
				const auto Counted = ArrayProperty->GetNum(Container, Num, CurrentArrayIndex);
				if (Counted != EContainerOpResult::Success)
					return RejectPath(Target, EPropertyEditPathError::ArrayCount, PathIndex, 0, 0, Counted);
				if (Segment.Index >= Num)
					return RejectPath(Target, EPropertyEditPathError::ArrayIndex, PathIndex, Segment.Index, Num);
				void* Element = nullptr;
				const auto Accessed = ArrayProperty->GetMutableElement(Container, Segment.Index, &Element, CurrentArrayIndex);
				if (Accessed != EContainerOpResult::Success)
					return RejectPath(Target, EPropertyEditPathError::ArrayAccess, PathIndex, Segment.Index, Num, Accessed);
				Container = Element;
				CurrentArrayIndex = 0;
				break;
			}
			case EPropertyPathSelector::MapKey:
			{
				auto* MapProperty = CurrentProperty->GetKind() == DurinCodeGen::EPropertyGenFlags::Map
					? static_cast<FMapProperty*>(CurrentProperty) : nullptr;
				if (!MapProperty || !Segment.MapKey.IsValid())
					return RejectPath(Target, EPropertyEditPathError::MapSnapshot, PathIndex,
						static_cast<uint64>(CurrentProperty->GetKind()), static_cast<uint64>(DurinCodeGen::EPropertyGenFlags::Map));
				// Look up one restored key. Scanning the map for every visible row makes refresh quadratic.
				FReflectedValueStorage LookupKey;
				const auto* Key = MapProperty->GetKeyProp();
				if (!LookupKey.DefaultConstruct(Key, 0)) return RejectPath(Target, EPropertyEditPathError::MapRestore, PathIndex);
				if (auto Result = RestorePropertyValuePayload(Key, LookupKey.GetContainer(), 0, Segment.MapKey); !Result)
					return RejectPath(Target, EPropertyEditPathError::MapRestore, PathIndex, 0, 0, {}, Result.error());
				FMutableMapEntry Entry;
				const auto Result = MapProperty->FindMutableEntry(Container, LookupKey.GetValue(), Entry, CurrentArrayIndex);
				if (Result == EContainerOpResult::NotFound) return RejectPath(Target, EPropertyEditPathError::MapMissing, PathIndex);
				if (Result != EContainerOpResult::Success)
					return RejectPath(Target, EPropertyEditPathError::MapLookup, PathIndex, 0, 0, Result);
				if (NextProperty == MapProperty->GetKeyProp())
					Container = const_cast<void*>(Entry.Key);
				else if (NextProperty == MapProperty->GetValueProp())
					Container = Entry.Value;
				else
					return RejectPath(Target, EPropertyEditPathError::MapSelection, PathIndex);
				CurrentArrayIndex = 0;
				break;
			}
			default:
				return RejectPath(Target, EPropertyEditPathError::Selector, PathIndex);
			}
			if (!Container || !NextProperty) return RejectPath(Target, EPropertyEditPathError::Unresolved, PathIndex);
		}
		return RejectPath(Target, EPropertyEditPathError::Empty);
	}

	auto FPropertyEditTarget::ForMember(DObject* Object, const FProperty* Property, uint32 ArrayIndex) -> FPropertyEditTarget
	{
		FPropertyEditTarget Target;
		Target.Object = Object;
		Target.MemberProperty = Property;
		Target.LeafProperty = Property;
		Target.SnapshotProperty = Property;
		Target.SnapshotContainer = Object;
		Target.SnapshotArrayIndex = ArrayIndex;
		Target.Path.push_back({
			Property,
			Property && Property->GetArrayDim() > 1 ? EPropertyPathSelector::StaticArrayIndex : EPropertyPathSelector::None,
			ArrayIndex
		});
		return Target;
	}

	auto FPropertyEditTarget::ForStructMember(const FProperty* Property, uint32 ArrayIndex) const -> FPropertyEditTarget
	{
		FPropertyEditTarget Target = *this;
		Target.LeafProperty = Property;
		Target.Path.push_back({
			Property,
			Property && Property->GetArrayDim() > 1 ? EPropertyPathSelector::StaticArrayIndex : EPropertyPathSelector::None,
			ArrayIndex
		});
		Target.ChangeType = EPropertyChangeType::ValueSet;
		return Target;
	}

	auto FPropertyEditTarget::ForArrayElement(const FProperty* ElementProperty, uint64 ElementIndex) const -> FPropertyEditTarget
	{
		FPropertyEditTarget Target = *this;
		Target.LeafProperty = ElementProperty;
		if (!Target.Path.empty())
		{
			Target.Path.back().Selector = EPropertyPathSelector::ArrayIndex;
			Target.Path.back().Index = ElementIndex;
		}
		Target.Path.push_back({ElementProperty});
		Target.ChangeType = EPropertyChangeType::ValueSet;
		return Target;
	}

	auto FPropertyEditTarget::ResolveContainerRow() -> bool
	{
		if (BoundRevision)
		{
			auto Parent = ContainerNode.lock();
			if (!Parent || !Parent->GetNumElements() || Parent->GetRevision() != *BoundRevision) return false;
		}
		if (!MatchesRow) return true;
		if (!Object || !MemberProperty || Path.size() < 2 || Path.front().Selector != EPropertyPathSelector::ArrayIndex
			|| MemberProperty->GetKind() != DurinCodeGen::EPropertyGenFlags::Array) return false;
		const auto* Array = static_cast<const FArrayProperty*>(MemberProperty);
		const auto* Inner = Array->GetInner();
		if (!Inner || Inner->GetKind() != DurinCodeGen::EPropertyGenFlags::Struct || Path[1].Property != Inner) return false;
		const auto* Type = static_cast<const FStructProperty*>(Inner)->GetStruct();
		const uint64 Count = Array->Num(Object, SnapshotArrayIndex);
		for (uint64 Index = 0; Index < Count; ++Index)
		{
			const auto* Row = Array->GetMutableElementPtr(Object, Index, SnapshotArrayIndex);
			if (!Row || !MatchesRow(Type, Row)) continue;
			Path.front().Index = Index;
			return true;
		}
		return false;
	}

	auto FPropertyEditTarget::ForMapEntry(const FProperty* EntryProperty, FByteBuffer SerializedKey) const -> FPropertyEditTarget
	{
		return ForMapEntry(EntryProperty, FPropertyValueSnapshotPayload{}, std::move(SerializedKey));
	}

	auto FPropertyEditTarget::ForMapEntry(const FProperty* EntryProperty,
		FPropertyValueSnapshotPayload KeySnapshot, FByteBuffer SerializedKey) const -> FPropertyEditTarget
	{
		FPropertyEditTarget Target = *this;
		Target.LeafProperty = EntryProperty;
		if (!Target.Path.empty())
		{
			Target.Path.back().Selector = EPropertyPathSelector::MapKey;
			Target.Path.back().MapKeyData = std::move(SerializedKey);
			Target.Path.back().MapKey = std::move(KeySnapshot);
		}
		Target.Path.push_back({EntryProperty});
		Target.ChangeType = EPropertyChangeType::ValueSet;
		return Target;
	}

	auto FPropertyEditTarget::ForMapEntry(
		const FProperty* EntryProperty,
		const FPropertyValueSnapshot& KeySnapshot,
		FByteBuffer SerializedKey) const -> FPropertyEditTarget
	{
		return ForMapEntry(
			EntryProperty, KeySnapshot.GetPayload(), std::move(SerializedKey));
	}

	auto FPropertyEditTarget::IsSameMutationTarget(const FPropertyEditTarget& Other) const -> bool
	{
		return SnapshotContainer == Other.SnapshotContainer && IsSameStableTarget(Other);
	}

	auto FPropertyEditTarget::IsSameStableTarget(const FPropertyEditTarget& Other) const -> bool
	{
		if (Object != Other.Object || MemberProperty != Other.MemberProperty
			|| LeafProperty != Other.LeafProperty || SnapshotProperty != Other.SnapshotProperty
			|| SnapshotArrayIndex != Other.SnapshotArrayIndex
			|| LogicalIdentity != Other.LogicalIdentity || Path.size() != Other.Path.size()) return false;
		for (size_t Index = 0; Index < Path.size(); ++Index)
		{
			const FPropertyEditPathSegment& Left = Path[Index];
			const FPropertyEditPathSegment& Right = Other.Path[Index];
			if (Left.Property != Right.Property || Left.Selector != Right.Selector || Left.Index != Right.Index
				|| Left.MapKeyData != Right.MapKeyData || Left.MapKey != Right.MapKey) return false;
		}
		return true;
	}

	auto SerializeMapPathKey(const FPropertyValueSnapshot& Snapshot) -> FByteBuffer
	{
		FByteBuffer Result = Snapshot.GetBytes();
		// Snapshot object tokens are local indices. Pointer identities keep distinct
		// object keys from collapsing to the same synchronous event path.
		for (DObject* Reference : Snapshot.GetReferencedObjects())
		{
			const uintptr_t Identity = reinterpret_cast<uintptr_t>(Reference);
			const size_t Offset = Result.size();
			Result.resize(Offset + sizeof(Identity));
			std::memcpy(Result.data() + Offset, &Identity, sizeof(Identity));
		}
		return Result;
	}

	auto IsMapKeyTarget(const FPropertyEditTarget& Target) -> bool
	{
		if (Target.Path.size() < 2) return false;
		const auto& Parent = Target.Path[Target.Path.size() - 2];
		return Parent.Selector == EPropertyPathSelector::MapKey && Parent.Property
			&& Parent.Property->GetKind() == DurinCodeGen::EPropertyGenFlags::Map
			&& static_cast<const FMapProperty*>(Parent.Property)->GetKeyProp() == Target.LeafProperty;
	}

	auto FPropertyValueDraft::AssignLeaf(const FPropertyEditTarget& Target, const FResolvedPropertyValue& Leaf,
		const FAssignment& Assign, bool* Duplicate) -> std::expected<void, std::string>
	{
		if (!IsMapKeyTarget(Target)) return Assign(Leaf);

		// Never assign through the const key in the hash table, even when cancelling a preview.
		auto Parent = Target;
		Parent.Path.pop_back();
		Parent.LeafProperty = Parent.Path.back().Property;
		FResolvedPropertyValue Map;
		if (auto Result = Resolve(Parent, Map.Property, Map.Container, Map.ArrayIndex); !Result)
			return std::unexpected(FormatPropertyValueDraftError(Result.error()));

		const auto* MapProperty = static_cast<const FMapProperty*>(Map.Property);
		auto* Key = MapProperty->GetKeyProp();
		FReflectedValueStorage Proposed;
		if (auto Result = Proposed.DefaultConstruct(Key, 0); !Result) return std::unexpected(ToString(Result.error()));
		if (auto Result = Assign({Key, Proposed.GetContainer(), 0}); !Result) return Result;
		if (auto Valid = ValidatePropertyEditValue(Key, Proposed.GetContainer(), 0); !Valid)
			return std::unexpected(ToString(Valid.error()));
		FPropertyValueSnapshot Snapshot;
		if (auto Result = CapturePropertyValue(Key, Proposed.GetValue(), 0, Snapshot); !Result)
			return std::unexpected(ToString(Result.error()));
		if (Snapshot.GetPayload() == Parent.Path.back().MapKey) return {};

		const auto Result = MapProperty->RenameKeyChecked(Map.Container, Leaf.Container, Proposed.GetValue(), Map.ArrayIndex);
		if (Result == EContainerOpResult::DuplicateKey)
		{
			if (Duplicate) *Duplicate = true;
			return std::unexpected(std::string("Map keys must be unique."));
		}
		if (Result != EContainerOpResult::Success)
			return std::unexpected(std::format("Reflected map key rename failed (result {}).", static_cast<uint32>(Result)));
		RenamedKey = std::move(Snapshot);
		return {};
	}

	auto FPropertyEditTarget::MatchesContinuousEdit(const FPropertyEditTarget& Other) const -> bool
	{
		return ChangeType == Other.ChangeType && IsSameMutationTarget(Other);
	}

	auto FPropertyValueDraft::SupportsCoordinateDraft(const FPropertyEditTarget& Target) -> bool
	{
		const auto* Property = Target.SnapshotProperty;
		return Target.Object && Property && Property == Target.MemberProperty && Target.SnapshotContainer == Target.Object
			&& Target.Path.size() == 2 && !Property->HasValueAccessors()
			&& Target.Path.front().Selector == EPropertyPathSelector::None
			&& Target.Path.back().Selector == EPropertyPathSelector::None
			&& Property->GetKind() == DurinCodeGen::EPropertyGenFlags::Struct
			&& static_cast<const FStructProperty*>(Property)->GetStruct() == Z_Construct_DStruct_FVector3()
			&& Target.LeafProperty && Target.LeafProperty->GetOwnerVariant().ToDObject() == Z_Construct_DStruct_FVector3();
	}

	FPropertyValueDraft::FPropertyValueDraft(const FPropertyEditTarget& Target, const FVector3& Coordinates)
		: Property(Target.SnapshotProperty), ArrayIndex(Target.SnapshotArrayIndex)
	{
		if (!SupportsCoordinateDraft(Target))
		{
			InitializationError = Reject(EPropertyValueDraftError::RootMismatch).error();
			return;
		}
		if (const auto Result = Storage.CopyConstruct(Property, &Coordinates, ArrayIndex); !Result)
		{
			InitializationError = Reject(EPropertyValueDraftError::Storage).error();
			InitializationError.ValueCause = Result.error();
			return;
		}
		Memory = Storage.GetContainer();
		bCoordinates = true;
	}

	auto PropertyEditor::FPropertyHandleBase::WriteDraft(const FPropertyEditTarget& WriteTarget, FPropertyValueDraft& Draft, EPropertyValueSetFlags::Type Flags,
		FPropertyValueSnapshotPayload& LiveValue) -> std::expected<bool, std::string>
	{
		if (FGenericMutationScope::IsActiveFor(WriteTarget)) return std::unexpected(NestedMutationError);
		FGenericMutationScope Scope(WriteTarget);

		if (!Draft.IsValid()) return std::unexpected(FormatPropertyValueDraftError(Draft.GetError()));

		FResolvedPropertyValue DraftLeaf;
		const auto LeafResult = Draft.Resolve(WriteTarget, DraftLeaf.Property, DraftLeaf.Container, DraftLeaf.ArrayIndex);
		const bool bResolvedLeaf = static_cast<bool>(LeafResult);
		if (!bResolvedLeaf && !IsMapKeyTarget(WriteTarget)
			&& !(WriteTarget.ChangeType == EPropertyChangeType::ArrayRemove && !WriteTarget.Path.empty()
				&& WriteTarget.Path.back().Selector == EPropertyPathSelector::MapKey))
			return std::unexpected(FormatPropertyValueDraftError(LeafResult.error()));

		if (bResolvedLeaf && DraftLeaf.Property->GetKind() == DurinCodeGen::EPropertyGenFlags::Object)
		{
			const auto* Field = static_cast<const FObjectProperty*>(DraftLeaf.Property);
			if (!AcceptsObjectReference(*Field, Field->GetObjectPropertyValue(DraftLeaf.Container, DraftLeaf.ArrayIndex)))
				return std::unexpected("Choose a PostProcess material or an instance of one.");
		}
		// Recheck catalog type at submission without loading or rewriting the authored path.
		if (bResolvedLeaf && DraftLeaf.Property->GetKind() == DurinCodeGen::EPropertyGenFlags::SoftObject)
		{
			const auto* Field = static_cast<const FSoftObjectProperty*>(DraftLeaf.Property);
			const auto* Reference = Field->GetSoftObjectPtr(DraftLeaf.Container, DraftLeaf.ArrayIndex);
			if (!Reference) return std::unexpected("The soft reference is unavailable.");
			const auto State = InspectSoftObject(*Reference, Field->GetExpectedClass());
			if (State.State == ESoftObjectViewState::TypeMismatch)
				return std::unexpected("The selected asset does not match the soft reference class.");
		}

		FPropertyEditProposal Proposal{
			WriteTarget.MemberProperty,
			WriteTarget.LeafProperty,
			Flags,
			Draft.GetRootProperty(),
			Draft.GetRootContainer(),
			Draft.GetRootArrayIndex(),
			bResolvedLeaf ? DraftLeaf.Container : nullptr,
			bResolvedLeaf ? DraftLeaf.ArrayIndex : 0
		};
		const TWeakObjectPtr<DObject> TargetObject(WriteTarget.Object);
		constexpr auto Unavailable = "The property edit target is unavailable.";
		DObject* Object = TargetObject.Get();
		if (!Object) return std::unexpected(Unavailable);
		if (const auto Validation = Object->PreEditChangeProperty(Proposal); !Validation)
			return std::unexpected(ToString(Validation.error()));

		// The owner can normalize a struct or replace draft storage. Resolve the
		// resulting leaf again before enforcing nested metadata on the actual proposal.
		if (bResolvedLeaf && DraftLeaf.Property != WriteTarget.SnapshotProperty)
		{
			if (auto Path = Draft.Resolve(WriteTarget, DraftLeaf.Property, DraftLeaf.Container, DraftLeaf.ArrayIndex); !Path)
				return std::unexpected(FormatPropertyValueDraftError(Path.error()));
			if (auto Valid = ValidatePropertyEditValue(DraftLeaf.Property, DraftLeaf.Container, DraftLeaf.ArrayIndex); !Valid)
				return std::unexpected(ToString(Valid.error()));
		}
		// An intrinsic axis can belong to a constrained vector inside a larger snapshot.
		if (bResolvedLeaf && DraftLeaf.Property->HasValueAccessors() && WriteTarget.Path.size() > 2)
		{
			const auto* Parent = WriteTarget.Path[WriteTarget.Path.size() - 2].Property;
			const auto& Meta = Parent->GetTypedMetadata();
			if (Meta.ClampMin.Kind != EPropertyMetadataNumericKind::None || Meta.ClampMax.Kind != EPropertyMetadataNumericKind::None)
			{
				auto Enclosing = WriteTarget;
				Enclosing.Path.pop_back();
				Enclosing.LeafProperty = Parent;
				FResolvedPropertyValue Vector;
				if (auto Result = Draft.Resolve(Enclosing, Vector.Property, Vector.Container, Vector.ArrayIndex); !Result)
					return std::unexpected(FormatPropertyValueDraftError(Result.error()));
				if (auto Valid = ValidatePropertyEditValue(Parent, Vector.Container, Vector.ArrayIndex); !Valid)
					return std::unexpected(ToString(Valid.error()));
			}
		}

		FPropertyValueSnapshotPayload Normalized;
		if (!Draft.IsCoordinateDraft())
		{
			if (const auto Result = Draft.Capture(Normalized); !Result)
				return std::unexpected(FormatPropertyValueDraftError(Result.error()));
		}
		Object = TargetObject.Get();
		if (!Object) return std::unexpected(Unavailable);
		// Proposal hooks can retire a document, target or endpoint. Check live authority
		// at the publication boundary, after all synchronous normalization callbacks.
		if (auto* Script = FScopedEditorScriptCall::Current(); Script
			&& Script->ResolveEditAccess(*Object) != EEditorScriptTargetAccess::Writable)
		{
			Script->Reject("Property target is no longer writable.");
			return std::unexpected("Script property publication lost target admission.");
		}
		if (WriteTarget.GetEditState() != EPropertyEditState::Editable)
		{
			constexpr auto ReadOnly = "The property is no longer editable.";
			if (auto* Script = FScopedEditorScriptCall::Current()) Script->Reject(ReadOnly);
			return std::unexpected(ReadOnly);
		}
		const auto* Root = WriteTarget.SnapshotProperty;
		const auto Index = WriteTarget.SnapshotArrayIndex;
		if (Draft.IsCoordinateDraft())
		{
			if (IdenticalCoordinates(*Root->ContainerPtrToValuePtr<FVector3>(Object, Index),
				*Root->ContainerPtrToValuePtr<FVector3>(Draft.GetRootContainer(), Index))) return false;
		}
		else if (Normalized == LiveValue) return false;
		if (Pending)
		{
			Pending->Before = std::move(LiveValue);
			Pending->Normalized = std::move(Normalized);
			Pending->PreserveOmitted = Proposal.bPreserveOmittedFields;
			Pending->RenamedKey = Draft.GetRenamedKey();
			Pending->Changed = true;
			return true;
		}
		constexpr auto Stale = "The property transaction is no longer active.";
		if (!PropertyEditor::FPropertyEditSession::CanPublish()) return std::unexpected(Stale);
		if (WriteTarget.SnapshotProperty->HasAnyPropertyFlags(EPropertyFlags::NonTransactional))
			Object->MarkPackageDirty();
		else
			(void)Object->Modify();
		if (!PropertyEditor::FPropertyEditSession::CanPublish()) return std::unexpected(Stale);
		if (!TargetObject.IsValid()) return std::unexpected(Unavailable);
		// A direct FVector3 member has no setter or omitted fields. Assignment
		// publishes exactly the normalized value already compared above.
		if (Draft.IsCoordinateDraft())
		{
			*Root->ContainerPtrToValuePtr<FVector3>(Object, Index) =
				*Root->ContainerPtrToValuePtr<FVector3>(Draft.GetRootContainer(), Index);
			return true;
		}
		auto Changed = ApplyNormalized(WriteTarget, Normalized, Proposal.bPreserveOmittedFields, LiveValue);
		if (Changed.value_or(false) && Draft.GetRenamedKey()) FollowRename(*Draft.GetRenamedKey());
		return Changed;
	}

	auto PropertyEditor::FPropertyHandleBase::FollowRename(const FPropertyValueSnapshot& Key) -> void
	{
		auto Node = GetPropertyNode();
		if (!Node || !IsMapKeyTarget(Node->Target)) return;
		if (!EditedKey)
		{
			EditedKey = std::make_shared<FItemPropertyNode>(Node->GetParentNodeSharedPtr(), Node->GetObjectRoot(),
				FPropertyNodeInitParams{Node->Target});
			PropertyValue.Binding.Node = EditedKey;
		}
		auto& Segment = EditedKey->Target.Path[EditedKey->Target.Path.size() - 2];
		Segment.MapKey = Key.GetPayload();
		Segment.MapKeyData = SerializeMapPathKey(Key);
	}

	auto PropertyEditor::FPropertyHandleBase::ApplyNormalized(const FPropertyEditTarget& WriteTarget,
		const FPropertyValueSnapshotPayload& Normalized, bool PreserveOmitted, FPropertyValueSnapshotPayload& LiveValue)
		-> std::expected<bool, std::string>
	{
		// A hook may have changed a keyed container after the draft was resolved.
		// Publishing that draft would overwrite the new rows or resurrect a removed one.
		if (WriteTarget.MatchesRow || WriteTarget.BoundRevision
			|| std::ranges::any_of(WriteTarget.Path, [](const auto& Step) { return Step.Selector == EPropertyPathSelector::MapKey; })
			|| WriteTarget.LeafProperty->GetKind() == DurinCodeGen::EPropertyGenFlags::Array)
		{
			FPropertyValueSnapshotPayload Current;
			if (auto Result = CaptureTargetValue(WriteTarget, Current); !Result)
				return std::unexpected(ToString(Result.error()));
			if (Current != LiveValue) return std::unexpected("The property container changed during the edit.");
		}
		FPropertyValueSnapshotPayload Applied;
		if (const auto Publication = RestoreTargetValue(WriteTarget, Normalized, PreserveOmitted); !Publication)
		{
			LiveValue = {};
			return std::unexpected(ToString(Publication.error()));
		}
		if (const auto Capture = CaptureTargetValue(WriteTarget, Applied); !Capture)
		{
			LiveValue = {};
			return std::unexpected(ToString(Capture.error()));
		}
		const bool bChanged = Applied != LiveValue;
		LiveValue = std::move(Applied);
		return bChanged;
	}

	// Validate and normalize every draft before publishing any of them. Notifications
	// run only after the entire selection is coherent, including during a preview.
	auto PropertyEditor::FPropertyHandleBase::WriteSelection(EPropertyValueSetFlags::Type Flags,
		const std::function<std::expected<bool, std::string>(IPropertyHandle&)>& Prepare) -> std::expected<bool, std::string>
	{
		LastError.clear();
		auto Fail = [&](std::string Message) -> std::expected<bool, std::string> {
			LastError = std::move(Message);
			return std::unexpected(LastError);
		};
		if (!IsEditable() || !FPropertyEditSession::CanPublish() || !CanApplyEditorEdit())
			return Fail("The selection is no longer editable.");
		const auto Target = ResolveTarget();
		FScopedTransaction Scope("ReflectedProperty", std::format("Edit {}", Target.MemberProperty->NamePrivate),
			Target.Object, !(Flags & EPropertyValueSetFlags::NotTransactable)
				&& !Target.SnapshotProperty->HasAnyPropertyFlags(EPropertyFlags::NonTransactional));
		std::vector<FPendingWrite> Writes(PerObject.size());
		std::vector<TStrongObjectPtr<DObject>> Owners;
		Owners.reserve(PerObject.size());
		for (size_t I = 0; I < PerObject.size(); ++I)
		{
			auto& H = static_cast<FPropertyHandleBase&>(*PerObject[I]);
			Owners.emplace_back(H.ResolveTarget().Object);
			if (!Owners.back() || H.Pending) return Fail("The selected property is unavailable.");
			const TGuardValue Guard(H.Pending, &Writes[I]);
			if (auto Result = Prepare(H); !Result) return Fail(Result.error());
		}
		if (!IsEditable() || !FPropertyEditSession::CanPublish()) return Fail("The selection changed during validation.");
		bool Changed = false;
		for (size_t I = 0; I < Writes.size(); ++I)
		{
			auto& Write = Writes[I];
			if (!Write.Changed) continue;
			const auto Field = PerObject[I]->ResolveTarget();
			FPropertyValueSnapshotPayload Current;
			if (!Field.Object || !CaptureTargetValue(Field, Current) || Current != Write.Before)
				return Fail("A selected property changed during validation.");
			if (Field.SnapshotProperty->HasAnyPropertyFlags(EPropertyFlags::NonTransactional))
				Field.Object->MarkPackageDirty();
			else (void)Field.Object->Modify();
		}
		if (!IsEditable() || !FPropertyEditSession::CanPublish()) return Fail("The selection changed during recording.");
		// Modify can run package listeners. Never overwrite sibling edits made by a listener.
		for (size_t I = 0; I < Writes.size(); ++I)
		{
			if (!Writes[I].Changed) continue;
			FPropertyValueSnapshotPayload Current;
			if (!CaptureTargetValue(PerObject[I]->ResolveTarget(), Current) || Current != Writes[I].Before)
				return Fail("A selected property changed during recording.");
		}
		for (size_t I = 0; I < Writes.size(); ++I)
		{
			auto& Write = Writes[I];
			if (!Write.Changed) continue;
			auto Live = Write.Before;
			const auto Field = PerObject[I]->ResolveTarget();
			FGenericMutationScope Mutation(Field);
			const auto Result = ApplyNormalized(Field, Write.Normalized, Write.PreserveOmitted, Live);
			if (!Result)
			{
				bool Restored = true;
				for (size_t J = 0; J <= I; ++J)
					if (Writes[J].Changed && !RestoreTargetValue(PerObject[J]->ResolveTarget(), Writes[J].Before, false))
						Restored = false;
				return Fail(Restored ? Result.error() : "Failed to restore the previous selection values.");
			}
			Write.Changed = *Result;
			Changed |= *Result;
		}
		for (size_t I = 0; I < Writes.size(); ++I)
		{
			auto& H = static_cast<FPropertyHandleBase&>(*PerObject[I]);
			const auto Field = H.ResolveTarget();
			if (!Field.Object) continue;
			if (Writes[I].Changed && Writes[I].RenamedKey) H.FollowRename(*Writes[I].RenamedKey);
			H.NotifyValueSet(Field, Flags, Writes[I].Changed);
		}
		return Changed;
	}
}
