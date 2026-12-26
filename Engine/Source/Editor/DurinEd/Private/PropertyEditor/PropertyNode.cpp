#include "PropertyEditor/PropertyNode.h"

#include "DObject/Class.h"
#include "DObject/MathStructs.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/ObjectGraphReplacement.h"
#include "DObject/TransactionObjectEvent.h"
#include "DObject/Property.h"
#include "PropertyEditor/ItemPropertyNode.h"
#include "PropertyEditor/ObjectPropertyNode.h"
#include "PropertyEditor/PropertyValueDraft.h"
#include "PropertyEditor/StructPropertyChildren.h"

namespace Durin::PropertyEditor
{
	using EValidation = EPropertyDataValidationResult;

	auto FPropertyNode::ClearCachedReadAddresses(bool bRecursive) -> void
	{
		CachedReadAddresses.reset();
		if (bRecursive)
			for (const auto& Child : ChildNodes) Child->ClearCachedReadAddresses();
	}

	FObjectPropertyNode::FObjectPropertyNode(DObject* InObject)
		: Object(InObject), ObjectClass(Object.Get() ? InObject->GetClass() : nullptr)
	{
		Reinstanced = OnObjectsReinstanced().AddLambda([this](const FObjectReplacementMap& Mapping) {
			if (auto* Owner = Object.Get(); Owner && Mapping.Find(Owner))
			{
				bReplaced = true;
				ClearCachedReadAddresses();
			}
		});
		Replayed = OnObjectTransacted().AddLambda([this](DObject& Owner, const FTransactionObjectEvent& Event) {
			if (Event.Type == ETransactionObjectEventType::UndoRedo && Object.Get() == &Owner)
				ClearCachedReadAddresses();
		});
	}

	FObjectPropertyNode::~FObjectPropertyNode()
	{
		OnObjectsReinstanced().Remove(Reinstanced);
		OnObjectTransacted().Remove(Replayed);
	}

	auto FObjectPropertyNode::GetObject() const -> DObject*
	{
		auto* Owner = Object.Get();
		return Owner && !bReplaced && Owner->GetClass() == ObjectClass ? Owner : nullptr;
	}

	auto FObjectPropertyNode::GetReadAddressUncached(const FPropertyEditTarget& Target) const -> FReadAddressList
	{
		if (!Target.Object || Target.SnapshotContainer != Target.Object || GetObject() != Target.Object) return {};
		FResolvedPropertyValue Value;
		if (!ResolveReflectedPropertyValue(Target, Value)) return {};
		return Value;
	}

	auto FItemPropertyNode::GetReadAddress() -> FReadAddressList
	{
		if (CachedReadAddresses)
		{
			auto* Owner = GetObject();
			if (Owner && CachedReadAddresses->Object.ResolveObjectPtr() == Owner)
				return CachedReadAddresses->Value;
			ClearCachedReadAddresses();
			return {};
		}
		auto Owner = Root.lock();
		if (!Owner) return {};
		auto Value = Owner->GetReadAddressUncached(ResolveTarget());
		if (Value && !RequiresValidation()) CachedReadAddresses = FAddressPair{FObjectKey(Target.Object), *Value};
		return Value;
	}

	auto FObjectPropertyNode::RegisterContainer(const std::shared_ptr<FItemPropertyNode>& Node) -> void
	{
		Containers.emplace_back(Node);
	}

	auto FObjectPropertyNode::EnsureDataIsValid() -> EValidation
	{
		if (!GetObject())
		{
			ClearCachedReadAddresses();
			return Object.Get() ? EValidation::PropertiesChanged : EValidation::ObjectInvalid;
		}

		// Only container branches need structural polling. Do not mutate the tree while walking it.
		EValidation Result = EValidation::DataValid;
		std::vector<std::shared_ptr<FItemPropertyNode>> Pending;
		std::erase_if(Containers, [](const auto& Weak) { return Weak.expired(); });
		for (const auto& Weak : Containers)
		{
			if (auto Node = Weak.lock())
			{
				const auto State = Node->EnsureDataIsValid();
				if (State == EValidation::ArraySizeChanged) Pending.push_back(Node);
				Result = std::max(Result, State);
			}
		}
		for (const auto& Node : Pending) Node->RebuildChildren(false);
		return Result;
	}

	auto FRootPropertyNodeList::EnsureDataIsValid() -> EValidation
	{
		EValidation Result = EValidation::DataValid;
		for (const auto& Root : Roots) Result = std::max(Result, Root->EnsureDataIsValid());
		return Result;
	}

	auto FPropertyNode::InitNode(FPropertyNodeInitParams Params) -> std::shared_ptr<FItemPropertyNode>
	{
		return std::make_shared<FItemPropertyNode>(shared_from_this(), GetObjectRoot(), std::move(Params));
	}

	auto FPropertyNode::GetChildNode(FPropertyNodeInitParams Params) -> std::shared_ptr<FItemPropertyNode>
	{
		for (const auto& Child : ChildNodes)
			if (Child->GetProjection() == Params.Projection && Child->GetPath().IsSameMutationTarget(Params.Target))
				return Child;
		return ChildNodes.emplace_back(InitNode(std::move(Params)));
	}

	// One set of subscriptions per container node, shared by all array/map adapters.
	struct FItemPropertyNode::FContainerData
	{
		using FElementKey = std::pair<uint64, FByteBuffer>;
		std::map<FElementKey, std::shared_ptr<FItemPropertyNode>> Children;
		std::optional<uint64> Count;
		uint64 ValidatedPass = 0;
		uint64 Revision = 0;
		bool bChildrenRebuilt = false;
		FDelegateHandle Changed, Replayed;

		~FContainerData()
		{
			OnObjectPropertyChanged().Remove(Changed);
			OnObjectTransacted().Remove(Replayed);
		}
	};

	FItemPropertyNode::~FItemPropertyNode() = default;

	auto FItemPropertyNode::TrackContainer() -> void
	{
		if (Container) return;
		Container = std::make_unique<FContainerData>();
		const auto Self = std::static_pointer_cast<FItemPropertyNode>(shared_from_this());
		if (auto Owner = Root.lock()) Owner->RegisterContainer(Self);
		const auto Weak = std::weak_ptr(Self);
		Container->Changed = OnObjectPropertyChanged().AddLambda([Weak](DObject& Object, const FPropertyChangedEvent& Event) {
			auto Node = Weak.lock();
			if (!Node || Node->GetObject() != &Object || Event.MemberProperty != Node->Target.MemberProperty) return;
			const auto* Field = Node->Target.LeafProperty;
			const bool KeyChanged = Field->GetKind() == DurinCodeGen::EPropertyGenFlags::Map
				&& Event.LeafProperty == static_cast<const FMapProperty*>(Field)->GetKeyProp();
			if (KeyChanged || Event.LeafProperty == Field || Event.LeafProperty == Event.MemberProperty
				|| (Event.ChangeType & (EPropertyChangeType::ArrayAdd | EPropertyChangeType::ArrayRemove
					| EPropertyChangeType::ArrayMove | EPropertyChangeType::ArrayClear)))
				Node->RebuildChildren();
		});
		Container->Replayed = OnObjectTransacted().AddLambda([Weak](DObject& Object, const FTransactionObjectEvent& Event) {
			if (Event.Type != ETransactionObjectEventType::UndoRedo) return;
			auto Node = Weak.lock();
			if (!Node || Node->GetObject() != &Object) return;
			const auto& Fields = Event.Change.ChangedProperties;
			if (Fields.empty() || std::ranges::find(Fields, Node->Target.MemberProperty->NamePrivate) != Fields.end())
				Node->RebuildChildren();
		});
	}

	auto FItemPropertyNode::GetRevision() const -> uint64 { return Container->Revision; }

	auto FItemPropertyNode::RebuildChildren(bool bNotifyView) -> void
	{
		ClearCachedReadAddresses();
		++Container->Revision;
		Container->bChildrenRebuilt = bNotifyView;
		Container->Count.reset();
		Container->Children.clear();
	}

	auto FItemPropertyNode::ReadCount() const -> std::optional<uint64>
	{
		// Only elements need a fresh selector. A summary can validate its stored path
		// without copying it, but always reads the live size.
		if (!Target.Object || GetObject() != Target.Object) return {};
		FResolvedPropertyValue Leaf;
		if (IsContainerRow())
		{
			const auto Live = ResolveTarget();
			if (!Live.Object || !ResolveReflectedPropertyValue(Live, Leaf)) return {};
		}
		else if (!ResolveReflectedPropertyValue(Target, Leaf)) return {};
		if (Leaf.Property != Target.LeafProperty) return {};
		uint64 Count;
		const auto Result = Leaf.Property->GetKind() == DurinCodeGen::EPropertyGenFlags::Array
			? static_cast<const FArrayProperty*>(Leaf.Property)->GetNum(Leaf.Container, Count, Leaf.ArrayIndex)
			: static_cast<const FMapProperty*>(Leaf.Property)->GetNum(Leaf.Container, Count, Leaf.ArrayIndex);
		if (Result != EContainerOpResult::Success) return {};
		return Count;
	}

	auto FItemPropertyNode::EnsureDataIsValid() -> EValidation
	{
		if (!Container) return EValidation::DataValid;
		const bool Rebuilt = std::exchange(Container->bChildrenRebuilt, false);
		if (Container->Count)
		{
			const auto Pass = FPropertyReadScope::Pass;
			const auto Count = ReadCount();
			if (!Count) return EValidation::PropertiesChanged;
			if (Count != Container->Count) return EValidation::ArraySizeChanged;
			Container->ValidatedPass = Pass;
		}
		return Rebuilt ? EValidation::ChildrenRebuilt : EValidation::DataValid;
	}

	// Only the passive display may reuse a count. Selectors and writes still read live storage.
	auto FItemPropertyNode::HasValidatedCount(uint64 Revision) const -> bool
	{
		return Container && Container->Count && Container->Revision == Revision
			&& Container->ValidatedPass == FPropertyReadScope::Pass;
	}

	auto FItemPropertyNode::GetNumElements() -> std::optional<uint64>
	{
		const auto Count = ReadCount();
		if (!Count) return {};
		if (Container->Count && Container->Count != Count) RebuildChildren();
		Container->Count = Count;
		return Count;
	}

	auto FItemPropertyNode::GetElementNode(FPropertyEditTarget Element) -> std::shared_ptr<FItemPropertyNode>
	{
		const auto& Selector = Element.Path[Element.Path.size() - 2];
		auto& Entry = Container->Children[{Selector.Index, Selector.MapKeyData}];
		if (Entry && Entry->GetPath().IsSameMutationTarget(Element)) return Entry;
		Element.ContainerNode = std::static_pointer_cast<FItemPropertyNode>(shared_from_this());
		Element.BoundRevision = GetRevision();
		Entry = InitNode({std::move(Element)});
		return Entry;
	}

	auto FRootPropertyNodeList::FindOrAdd(DObject& Owner) -> FObjectPropertyNode&
	{
		const auto Found = std::ranges::find(Roots, &Owner, &FObjectPropertyNode::GetObject);
		if (Found != Roots.end()) return **Found;
		return *Roots.emplace_back(std::make_shared<FObjectPropertyNode>(&Owner));
	}

	auto FObjectPropertyNode::FindPropertyNode(FName Member, std::optional<uint32> Index) -> std::shared_ptr<FItemPropertyNode>
	{
		auto* Owner = GetObject();
		auto* Property = Owner ? Owner->GetClass()->FindPropertyByName(Member) : nullptr;
		if (!Property || Index.value_or(0) >= Property->GetArrayDim()) return {};
		auto Target = FPropertyEditTarget::ForMember(Owner, Property);
		if (Property->GetArrayDim() > 1) Target.Path.front().Selector = EPropertyPathSelector::None;
		auto Node = GetChildNode({std::move(Target)});
		if (Index && Property->GetArrayDim() > 1)
			return Node->GetChildNode({FPropertyEditTarget::ForMember(Owner, Property, *Index)});
		return Node;
	}

	FItemPropertyNode::FItemPropertyNode(const std::shared_ptr<FPropertyNode>& Parent,
		const std::shared_ptr<FComplexPropertyNode>& InRoot, FPropertyNodeInitParams Params)
		: Root(InRoot), Target(std::move(Params.Target)), Projection(Params.Projection)
	{
		ParentNode = Parent;
		// A detached target may start midway through a path and have no item ancestors.
		// Check the whole path as well as the parent's policy before retaining an address.
		if ((Parent && Parent->RequiresValidation()) || IsContainerRow()
			|| !Target.Object || Target.SnapshotContainer != Target.Object || !Target.MemberProperty
			|| !GetObject() || Target.Object->GetClass()->FindPropertyByName(Target.MemberProperty->NamePrivate) != Target.MemberProperty
			|| std::ranges::any_of(Target.Path, [](const FPropertyEditPathSegment& Step) {
				if (!Step.Property || (Step.Selector != EPropertyPathSelector::None
					&& Step.Selector != EPropertyPathSelector::StaticArrayIndex)) return true;
				using Kind = DurinCodeGen::EPropertyGenFlags;
				return Step.Property->GetKind() == Kind::Array || Step.Property->GetKind() == Kind::Map
					|| (Step.Property->HasValueAccessors() && !IsVectorAxis(*Step.Property));
			}))
			Flags = EPropertyNodeFlags::RequiresValidation;
	}

	auto FItemPropertyNode::GetObject() const -> DObject*
	{
		auto Owner = Root.lock();
		return Owner ? Owner->GetObject() : nullptr;
	}

	auto FItemPropertyNode::GetEditState() -> EPropertyEditState
	{
		// Resizing a top-level collection changes element addresses, but its own permission
		// still depends only on the reflected member and the owner's edit-state epoch.
		const bool DirectCollection = Container && Target.Path.size() == 1 && !IsContainerRow()
			&& Target.SnapshotContainer == Target.Object && Target.MemberProperty == Target.LeafProperty;
		if (RequiresValidation() && !DirectCollection) return ResolveTarget().GetEditState();
		if (!Target.Object || GetObject() != Target.Object) return EPropertyEditState::ReadOnly;

		const uint64 Epoch = GetPropertyEditStateEpoch();
		if (UpdateEditConstStateEpoch != Epoch)
		{
			const auto State = Target.GetEditState();
			// A hook can change policy or replace the owner while evaluating permissions.
			if (GetObject() != Target.Object || GetPropertyEditStateEpoch() != Epoch)
				return EPropertyEditState::ReadOnly;
			CachedEditState = State;
			UpdateEditConstStateEpoch = Epoch;
		}
		return CachedEditState;
	}

	auto FItemPropertyNode::ResolveTarget() const -> FPropertyEditTarget
	{
		auto Result = Target;
		Result.Object = GetObject();
		if (Result.Object && !Result.ResolveContainerRow()) Result.Object = nullptr;
		return Result;
	}

	auto FItemPropertyNode::FindChildPropertyNode(FName Name) -> std::shared_ptr<FItemPropertyNode>
	{
		auto Parent = ResolveTarget();
		FResolvedPropertyValue Value;
		if (!Parent.Object || Parent.SnapshotContainer != Parent.Object || IsMapKeyTarget(Parent)
			|| !ResolveReflectedPropertyValue(Parent, Value)) return {};
		auto* Type = GetChildStruct(*Value.Property);
		const auto* Field = Type ? Type->FindPropertyByName(Name) : nullptr;
		if (!Field) return {};
		if (static_cast<const FStructProperty*>(Value.Property)->GetStruct() == Z_Construct_DStruct_FQuat())
			return GetChildNode({std::move(Parent), Field});
		auto Child = Parent.ForStructMember(Field);
		if (Field->GetArrayDim() > 1) Child.Path.back().Selector = EPropertyPathSelector::None;
		return GetChildNode({std::move(Child)});
	}
}
