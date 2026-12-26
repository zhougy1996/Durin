#include "PropertyEditor/PropertyHandleImpl.h"
#include "PropertyEditor/FixedArrayProperty.h"

#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/TransactionObjectEvent.h"
#include "DObject/WeakObjectPtr.h"
#include "PropertyEditor/PropertyValueDraft.h"

namespace Durin::PropertyEditor
{
	// Static slots keep their identity across value writes and history replay.
	class FFixedArrayHandle final : public IPropertyHandleCollection
	{
	public:
		FFixedArrayHandle(const FPropertyEditTarget& Target, std::vector<std::shared_ptr<IPropertyHandle>> InParents)
			: Parent(MakePropertyHandle(Target)), Parents(std::move(InParents))
		{
			ForEachLayoutIndex(*Target.LeafProperty, {}, [&](uint32 Index) { Slots.push_back(Index); });
		}

		auto GetRevision() const -> uint64 override { return 0; }
		auto GetSize() const -> std::optional<FCollectionSize> override
		{
			if (!Parent->ResolveTarget().Object) return {};
			for (const auto& H : Parents) if (!H->ResolveTarget().Object) return {};
			return FCollectionSize{Slots.size(), Slots.size()};
		}

		auto GetElement(uint64 Index) -> std::shared_ptr<IPropertyHandle> override
		{
			if (Index >= Slots.size()) return {};
			if (!Parents.empty())
			{
				std::vector<std::shared_ptr<IPropertyHandle>> Elements;
				for (const auto& H : Parents)
				{
					auto Array = H->AsFixedArray();
					if (!Array) return {};
					Elements.push_back(Array->GetElement(Index));
				}
				return FPropertyHandleBase::Combine(std::move(Elements));
			}
			auto Target = Parent->ResolveTarget();
			if (!Target.Object) return {};
			auto& Slot = Target.Path.back();
			Slot.Selector = EPropertyPathSelector::StaticArrayIndex;
			Slot.Index = Slots[Index];
			if (Target.Path.size() == 1) Target.SnapshotArrayIndex = Slots[Index];
			return MakePropertyHandle(std::move(Target));
		}

	private:
		std::shared_ptr<IPropertyHandle> Parent;
		std::vector<std::shared_ptr<IPropertyHandle>> Parents;
		std::vector<uint32> Slots;
	};

	auto IPropertyHandle::AsFixedArray() const -> std::shared_ptr<IPropertyHandleCollection>
	{
		const auto Target = ResolveTarget();
		if (!Target.Object || !Target.LeafProperty || Target.LeafProperty->GetArrayDim() <= 1
			|| Target.Path.empty() || Target.Path.back().Selector != EPropertyPathSelector::None) return {};
		return std::make_shared<FFixedArrayHandle>(Target, PerObject);
	}

	auto IPropertyHandle::GetIndexInArray() const -> std::optional<uint64>
	{
		const auto Target = ResolveTarget();
		if (!Target.Object || Target.Path.empty()) return {};
		if (Target.Path.back().Selector == EPropertyPathSelector::StaticArrayIndex) return Target.Path.back().Index;
		if (Target.Path.size() > 1 && Target.Path[Target.Path.size() - 2].Selector == EPropertyPathSelector::ArrayIndex)
			return Target.Path[Target.Path.size() - 2].Index;
		return {};
	}

	template<typename Interface, typename TField>
	class FPropertyHandleContainer : public Interface, public std::enable_shared_from_this<FPropertyHandleContainer<Interface, TField>>
	{
	public:
		explicit FPropertyHandleContainer(const FPropertyEditTarget& Target, std::vector<std::shared_ptr<IPropertyHandle>> InParents = {})
			: Parents(std::move(InParents)), Field(static_cast<const TField*>(Target.LeafProperty))
		{
			// A move changes identity even if the count and the storage address stay the same.
			if (Parents.empty()) Parents.push_back(MakePropertyHandle(Target));
			for (const auto& H : Parents) Owners.try_emplace(FObjectKey(H->ResolveTarget().Object), 0);
			Changed = OnObjectPropertyChanged().AddLambda([this, Member = Target.MemberProperty](DObject& Object, const FPropertyChangedEvent& Event) {
				if (Event.MemberProperty != Member) return;
				bool KeyChanged = false;
				if constexpr (std::is_same_v<TField, FMapProperty>) KeyChanged = Event.LeafProperty == Field->GetKeyProp();
				if (KeyChanged || Event.LeafProperty == Field || Event.LeafProperty == Member
					|| (Event.ChangeType & (EPropertyChangeType::ArrayAdd | EPropertyChangeType::ArrayRemove
						| EPropertyChangeType::ArrayMove | EPropertyChangeType::ArrayClear)))
					Invalidate(Object);
			});
			Replayed = OnObjectTransacted().AddLambda([this, Name = Target.MemberProperty->NamePrivate](
				DObject& Object, const FTransactionObjectEvent& Event) {
				if (Event.Type != ETransactionObjectEventType::UndoRedo) return;
				const auto& Fields = Event.Change.ChangedProperties;
				if (Fields.empty() || std::ranges::find(Fields, Name) != Fields.end()) Invalidate(Object);
			});
		}

		~FPropertyHandleContainer() override
		{
			OnObjectPropertyChanged().Remove(Changed);
			OnObjectTransacted().Remove(Replayed);
		}

		auto GetRevision() const -> uint64 override { return Revision; }

		auto GetSize() const -> std::optional<FCollectionSize> override
		{
			FCollectionSize Size{std::numeric_limits<uint64>::max(), 0};
			for (size_t I = 0; I < Parents.size(); ++I)
			{
				auto Count = CountAt(I);
				if (!Count) return {};
				Size.Minimum = std::min(Size.Minimum, *Count);
				Size.Maximum = std::max(Size.Maximum, *Count);
			}
			return Size;
		}

	protected:
		auto Resolve(size_t I = 0) const -> FPropertyEditTarget { return Parents[I]->ResolveTarget(); }

		auto CountAt(size_t I) const -> std::optional<uint64>
		{
			const auto Target = Resolve(I);
			FResolvedPropertyValue Leaf;
			if (!Target.Object || !ResolveReflectedPropertyValue(Target, Leaf) || Leaf.Property != Field) return {};
			uint64 Count;
			if (Field->GetNum(Leaf.Container, Count, Leaf.ArrayIndex) != EContainerOpResult::Success) return {};
			return Count;
		}

		auto Bind(FPropertyEditTarget Target, uint64 Count, size_t OwnerIndex = 0) -> std::shared_ptr<IPropertyHandle>
		{
			// A rename follows its own owner's notification even when peers notify in the same batch.
			const FObjectKey Owner(Target.Object);
			Target.BoundRevision = Owners.at(Owner);
			Target.CurrentRevision = [Self = this->shared_from_this(), Count, OwnerIndex, Owner]() -> std::optional<uint64> {
				if (Self->CountAt(OwnerIndex) != Count) return {};
				return Self->Owners.at(Owner);
			};
			return MakePropertyHandle(std::move(Target));
		}

		auto IsEditable() const -> bool
		{
			return std::ranges::all_of(Parents, [](const auto& H) { return H->IsEditable(); });
		}

		auto Publish(EPropertyChangeType::Type Change, typename Interface::FFlags Flags, auto&& Mutate,
			const FPropertyValueSnapshot* Key = nullptr) -> typename Interface::FResult
		{
			std::vector<std::shared_ptr<IPropertyHandle>> Targets;
			Targets.reserve(Parents.size());
			for (const auto& Parent : Parents)
			{
				auto Target = Parent->ResolveTarget();
				Target.ChangeType = Change;
				if (Key)
				{
					auto& Segment = Target.Path.back();
					Segment.Selector = EPropertyPathSelector::MapKey;
					Segment.MapKey = Key->GetPayload();
					Segment.MapKeyData = SerializeMapPathKey(*Key);
				}
				Targets.push_back(MakePropertyHandle(std::move(Target)));
			}
			auto Handle = FPropertyHandleBase::Combine(std::move(Targets));
			if (!Handle) return std::unexpected("The collection selection is unavailable.");
			auto Prepare = [&](IPropertyHandle& H) -> typename Interface::FResult {
				auto Target = H.ResolveTarget();
				FPropertyValueDraft Draft(Target);
				FPropertyValueSnapshot References;
				if (auto Result = Draft.Prepare(Target, References, Mutate); !Result) return std::unexpected(Result.error());
				auto Result = H.SetValueFromDraft(Draft, Flags);
				if (!Result) return std::unexpected(H.GetLastError());
				return *Result;
			};
			if (Handle->GetNumPerObjectValues() == 1) return Prepare(*Handle);
			return static_cast<FPropertyHandleBase&>(*Handle).WriteSelection(Flags, Prepare);
		}

		std::vector<std::shared_ptr<IPropertyHandle>> Parents;
		const TField* Field;

		auto Invalidate(DObject& Object) const -> void
		{
			if (auto It = Owners.find(FObjectKey(&Object)); It != Owners.end())
			{
				++It->second;
				++Revision;
			}
		}

	private:
		mutable std::unordered_map<FObjectKey, uint64, FObjectKeyHash> Owners;
		mutable uint64 Revision = 0;
		FDelegateHandle Changed, Replayed;
	};

	class FPropertyHandleArray final : public FPropertyHandleContainer<IPropertyHandleArray, FArrayProperty>
	{
	public:
		using FPropertyHandleContainer::FPropertyHandleContainer;
		auto GetElement(uint64 Index) -> std::shared_ptr<IPropertyHandle> override
		{
			const auto Count = GetNumElements();
			if (!Count || Index >= *Count) return {};
			std::vector<std::shared_ptr<IPropertyHandle>> Elements;
			Elements.reserve(Parents.size());
			for (size_t I = 0; I < Parents.size(); ++I)
				Elements.push_back(Bind(Resolve(I).ForArrayElement(Field->GetInner(), Index), *Count, I));
			return FPropertyHandleBase::Combine(std::move(Elements));
		}

		auto AddItem(FFlags Flags) -> FResult override { return Edit(EPropertyChangeType::ArrayAdd, {}, 0, Flags); }
		auto EmptyArray(FFlags Flags) -> FResult override { return Edit(EPropertyChangeType::ArrayClear, {}, 0, Flags); }
		auto Insert(uint64 Index, FFlags Flags) -> FResult override
		{
			return Edit(EPropertyChangeType::ArrayAdd, Index, Index, Flags);
		}
		auto DeleteItem(uint64 Index, FFlags Flags) -> FResult override
		{
			return Edit(EPropertyChangeType::ArrayRemove, Index, Index, Flags);
		}
		auto MoveElementTo(uint64 From, uint64 To, FFlags Flags) -> FResult override
		{
			return Edit(EPropertyChangeType::ArrayMove, From, To, Flags);
		}

	private:
		auto Edit(EPropertyChangeType::Type Change, std::optional<uint64> Index, uint64 Destination, FFlags Flags) -> FResult
		{
			const auto Size = GetSize();
			if (!Size || !IsEditable()) return std::unexpected("The array is unavailable or read-only.");
			if (Index && Size->IsMixed()) return std::unexpected("Indexed edits require equal array lengths.");
			const bool Add = Change == EPropertyChangeType::ArrayAdd;
			const bool Remove = Change == EPropertyChangeType::ArrayRemove;
			const bool Clear = Change == EPropertyChangeType::ArrayClear;
			if (Index && (Add ? *Index > Size->Minimum : *Index >= Size->Minimum || Destination >= Size->Minimum))
				return std::unexpected("The array index is out of range.");
			if (Add && Size->Maximum == std::numeric_limits<uint64>::max()) return std::unexpected("The array is full.");

			if ((Clear && Size->Maximum == 0) || (Change == EPropertyChangeType::ArrayMove && Index == Destination))
			{
				return false;
			}
			const auto Revision = GetRevision();
			return Publish(Change, Flags, [&](const FResolvedPropertyValue& Leaf, FPropertyValueDraft&) -> std::expected<void, std::string> {
				uint64 Count;
				if (GetRevision() != Revision || Field->GetNum(Leaf.Container, Count, Leaf.ArrayIndex) != EContainerOpResult::Success
					|| (Index && Count != Size->Minimum))
					return std::unexpected("The array changed during the edit.");
				auto Resize = [&](uint64 Length) -> std::expected<void, std::string> {
					if (auto Result = Field->Resize(Leaf.Container, Length, Leaf.ArrayIndex); !Result)
						return std::unexpected(ToString(Result.error()));
					return {};
				};
				if (Clear) return Resize(0);
				// Insert by growing a default tail. Each owner appends at its own length.
				const uint64 From = Add ? Count : *Index;
				const uint64 To = Remove ? Count - 1 : Index ? Destination : Count;
				if (Add)
				{
					if (auto Result = Resize(Count + 1); !Result) return Result;
				}
				if (From != To && Field->MoveElement(Leaf.Container, From, To, Leaf.ArrayIndex) != EContainerOpResult::Success)
					return std::unexpected("The array cannot move this element.");
				if (Remove) return Resize(Count - 1);
				return {};
			});
		}
	};

	class FPropertyHandleMap final : public FPropertyHandleContainer<IPropertyHandleMap, FMapProperty>
	{
	public:
		using FPropertyHandleContainer::FPropertyHandleContainer;

		auto GetElement(uint64 Index) -> std::shared_ptr<IPropertyHandle> override
		{
			const auto* Key = KeyAt(Index);
			if (!Key) return {};
			std::vector<std::shared_ptr<IPropertyHandle>> Values;
			const auto Data = SerializeMapPathKey(*Key);
			for (size_t I = 0; I < Parents.size(); ++I)
				Values.push_back(Bind(Resolve(I).ForMapEntry(Field->GetValueProp(), *Key, Data), Counts[I], I));
			return FPropertyHandleBase::Combine(std::move(Values));
		}

		auto DeleteItem(uint64 Index, FFlags Flags) -> FResult override
		{
			const auto* Key = KeyAt(Index);
			if (!Key) return std::unexpected("The map entry is unavailable.");
			return DeleteEntry(*Key, Flags);
		}

		auto DeleteEntry(const FPropertyValueSnapshot& Key, FFlags Flags) -> FResult override
		{
			return Edit(Key, EPropertyChangeType::ArrayRemove, Flags);
		}

		auto AddItem(const FPropertyValueSnapshot& Key, const FPropertyValueSnapshot& Value, FFlags Flags) -> FResult override
		{
			return Edit(Key, EPropertyChangeType::ArrayAdd, Flags, &Value);
		}

		auto AddItem(FFlags Flags) -> FResult override
		{
			FReflectedValueStorage Storage;
			auto* Key = Field->GetKeyProp();
			if (auto Result = Storage.DefaultConstruct(Key, 0); !Result) return std::unexpected(ToString(Result.error()));
			if (Key->GetKind() == DurinCodeGen::EPropertyGenFlags::Enum)
			{
				auto* Enum = static_cast<FEnumProperty*>(Key);
				auto Maps = ResolveMaps();
				if (!Enum->GetEnum() || Maps.empty())
					return std::unexpected("The enum key is unavailable.");
				bool Found = false;
				for (const auto& Entry : Enum->GetEnum()->GetValues())
				{
					Enum->SetValueFromUInt64(Storage.GetContainer(), Entry.Value, 0);
					if (std::ranges::any_of(Maps, [&](const auto& Map) {
						return Field->Contains(Map.Container, Storage.GetValue(), Map.ArrayIndex);
					})) continue;
					Found = true;
					break;
				}
				if (!Found) return std::unexpected("Every enum key is already in use.");
			}
			FPropertyValueSnapshot Snapshot;
			if (auto Result = CapturePropertyValue(Key, Storage.GetContainer(), 0, Snapshot); !Result)
				return std::unexpected(ToString(Result.error()));
			return Edit(Snapshot, EPropertyChangeType::ArrayAdd, Flags);
		}

		// Map indices enumerate the intersection, even when the underlying sizes differ.
		auto GetSize() const -> std::optional<FCollectionSize> override
		{
			if (KeyRevision != GetRevision() || Counts.size() != Parents.size() || !CountsMatch())
			{
				if (!RefreshKeys()) return {};
			}
			return FCollectionSize{Keys.size(), Keys.size()};
		}

	private:
		auto ResolveMaps() const -> std::vector<FResolvedPropertyValue>
		{
			std::vector<FResolvedPropertyValue> Maps(Parents.size());
			for (size_t I = 0; I < Parents.size(); ++I)
				if (!ResolveReflectedPropertyValue(Resolve(I), Maps[I]) || Maps[I].Property != Field) return {};
			return Maps;
		}

		auto CountsMatch() const -> bool
		{
			for (size_t I = 0; I < Counts.size(); ++I)
			{
				if (CountAt(I) == Counts[I]) continue;
				// Direct changes can replace a common key without changing the intersection size.
				if (auto* Object = Resolve(I).Object) Invalidate(*Object);
				return false;
			}
			return true;
		}

		// Freeze display indices to keys. A mapped value write can reorder unordered storage.
		auto RefreshKeys() const -> bool
		{
			const auto Maps = ResolveMaps();
			if (Maps.empty()) return false;
			std::vector<uint64> Sizes(Maps.size());
			for (size_t I = 0; I < Maps.size(); ++I)
				if (Field->GetNum(Maps[I].Container, Sizes[I], Maps[I].ArrayIndex) != EContainerOpResult::Success) return false;
			std::vector<FPropertyValueSnapshot> Common;
			auto Collect = [&](const void* Key) {
				for (size_t I = 1; I < Maps.size(); ++I)
					if (!Field->Contains(Maps[I].Container, Key, Maps[I].ArrayIndex)) return true;
				FPropertyValueSnapshot Snapshot;
				if (!CapturePropertyValue(Field->GetKeyProp(), Key, 0, Snapshot)) return false;
				Common.push_back(std::move(Snapshot));
				return true;
			};
			auto Visit = [](void* Context, const void* Key, void*) {
				return (*static_cast<decltype(Collect)*>(Context))(Key);
			};
			if (Field->VisitMutableEntries(Maps.front().Container, Visit, &Collect, Maps.front().ArrayIndex)
				!= EContainerOpResult::Success) return false;
			Keys = std::move(Common);
			Counts = std::move(Sizes);
			KeyRevision = GetRevision();
			return true;
		}

		auto KeyAt(uint64 Index) const -> const FPropertyValueSnapshot*
		{
			return GetSize() && Index < Keys.size() ? &Keys[Index] : nullptr;
		}

		auto Edit(const FPropertyValueSnapshot& Key, EPropertyChangeType::Type Change, FFlags Flags,
			const FPropertyValueSnapshot* Value = nullptr) -> FResult
		{
			if (!IsEditable()) return std::unexpected("The map is unavailable or read-only.");
			const bool Add = Change == EPropertyChangeType::ArrayAdd;
			FReflectedValueStorage KeyStorage, ValueStorage;
			auto Restore = [](FReflectedValueStorage& Storage, const FProperty* Property, const FPropertyValueSnapshot* Snapshot)
				-> std::expected<void, std::string> {
				if (auto Result = Storage.DefaultConstruct(Property, 0); !Result) return std::unexpected(ToString(Result.error()));
				if (Snapshot)
				{
					if (auto Result = RestorePropertyValue(Property, Storage.GetContainer(), 0, *Snapshot); !Result)
						return std::unexpected(ToString(Result.error()));
				}
				return {};
			};
			if (auto Result = Restore(KeyStorage, Field->GetKeyProp(), &Key); !Result) return std::unexpected(Result.error());
			if (Add)
			{
				if (auto Result = Restore(ValueStorage, Field->GetValueProp(), Value); !Result) return std::unexpected(Result.error());
			}
			return Publish(Change, Flags, [&](const FResolvedPropertyValue& Map, FPropertyValueDraft&)
				-> std::expected<void, std::string> {
				const auto Result = Add
					? Field->InsertChecked(Map.Container, KeyStorage.GetValue(), ValueStorage.GetValue(), Map.ArrayIndex)
					: Field->RemoveChecked(Map.Container, KeyStorage.GetValue(), Map.ArrayIndex);
				if (Result == EContainerOpResult::DuplicateKey) return std::unexpected("Map keys must be unique.");
				if (Result != EContainerOpResult::Success) return std::unexpected("The map entry cannot be added or removed.");
				return {};
			}, &Key);
		}

		mutable std::vector<FPropertyValueSnapshot> Keys;
		mutable std::vector<uint64> Counts;
		mutable uint64 KeyRevision = 0;
	};

	auto SupportsMap(const FMapProperty& Map) -> bool
	{
		return Map.GetKeyProp() && Map.GetValueProp() && Map.HasMapOps()
			&& Map.HasCapability(EMapOpsFlags::Count | EMapOpsFlags::MutableMappedTraversal | EMapOpsFlags::MutableLookup);
	}

	auto IPropertyHandle::AsMap() const -> std::shared_ptr<IPropertyHandleMap>
	{
		const auto Target = ResolveTarget();
		if (!Target.Object || !Target.LeafProperty || Target.LeafProperty->GetKind() != DurinCodeGen::EPropertyGenFlags::Map)
			return {};
		const auto* Field = static_cast<const FMapProperty*>(Target.LeafProperty);
		if (!SupportsMap(*Field) || (!PerObject.empty() && !Field->HasCapability(EMapOpsFlags::Lookup))) return {};
		return std::make_shared<FPropertyHandleMap>(Target, PerObject);
	}

	auto IPropertyHandle::IsMapKey() const -> bool { return IsMapKeyTarget(ResolveTarget()); }

	auto IPropertyHandle::GetKeyHandle() const -> std::shared_ptr<IPropertyHandle>
	{
		if (!PerObject.empty())
		{
			std::vector<std::shared_ptr<IPropertyHandle>> Keys;
			for (const auto& H : PerObject) Keys.push_back(H->GetKeyHandle());
			return FPropertyHandleBase::Combine(std::move(Keys));
		}
		auto Target = ResolveTarget();
		if (!Target.Object || Target.Path.size() < 2) return {};
		const auto& Parent = Target.Path[Target.Path.size() - 2];
		if (Parent.Selector != EPropertyPathSelector::MapKey || !Parent.Property
			|| Parent.Property->GetKind() != DurinCodeGen::EPropertyGenFlags::Map) return {};
		const auto* Map = static_cast<const FMapProperty*>(Parent.Property);
		if (Target.LeafProperty != Map->GetValueProp()) return {};
		Target.Path.back().Property = Target.LeafProperty = Map->GetKeyProp();
		return MakePropertyHandle(std::move(Target));
	}

	auto IPropertyHandle::AsArray() const -> std::shared_ptr<IPropertyHandleArray>
	{
		const auto Target = ResolveTarget();
		if (!Target.Object || !Target.LeafProperty || Target.LeafProperty->GetKind() != DurinCodeGen::EPropertyGenFlags::Array)
			return {};
		const auto* Field = static_cast<const FArrayProperty*>(Target.LeafProperty);
		if (!Field->GetInner() || !Field->HasArrayOps()
			|| !Field->HasCapability(EArrayOpsFlags::Count | EArrayOpsFlags::RandomAccess)) return {};
		return std::make_shared<FPropertyHandleArray>(Target, PerObject);
	}
}
