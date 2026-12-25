#include "PropertyEditor/PropertyHandle.h"

#include "DObject/DurinPropertyTypes.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/TransactionObjectEvent.h"
#include "DObject/WeakObjectPtr.h"
#include "PropertyEditor/PropertyValueDraft.h"

namespace Durin::PropertyEditor
{
	class FPropertyHandleArray final : public IPropertyHandleArray, public std::enable_shared_from_this<FPropertyHandleArray>
	{
	public:
		explicit FPropertyHandleArray(const FPropertyEditTarget& Target)
			: Parent(MakePropertyHandle(Target)), Field(static_cast<const FArrayProperty*>(Target.LeafProperty))
		{
			// A move changes identity even if the count and the storage address stay the same.
			const TWeakObjectPtr<DObject> Owner(Target.Object);
			Changed = OnObjectPropertyChanged().AddLambda([this, Owner, Member = Target.MemberProperty](DObject& Object, const FPropertyChangedEvent& Event) {
				if (Owner.Get() != &Object || Event.MemberProperty != Member) return;
				if (Event.LeafProperty == Field || Event.LeafProperty == Member
					|| (Event.ChangeType & (EPropertyChangeType::ArrayAdd | EPropertyChangeType::ArrayRemove | EPropertyChangeType::ArrayMove)))
					++Revision;
			});
			Replayed = OnObjectTransacted().AddLambda([this, Owner, Name = Target.MemberProperty->NamePrivate](
				DObject& Object, const FTransactionObjectEvent& Event) {
				if (Event.Type != ETransactionObjectEventType::UndoRedo || Owner.Get() != &Object) return;
				const auto& Fields = Event.Change.ChangedProperties;
				if (Fields.empty() || std::ranges::find(Fields, Name) != Fields.end()) ++Revision;
			});
		}

		~FPropertyHandleArray() override
		{
			OnObjectPropertyChanged().Remove(Changed);
			OnObjectTransacted().Remove(Replayed);
		}

		auto GetRevision() const -> uint64 override { return Revision; }

		auto GetNumElements() const -> std::optional<uint64> override
		{
			const auto Target = Parent->ResolveTarget();
			FResolvedPropertyValue Leaf;
			if (!Target.Object || !ResolveReflectedPropertyValue(Target, Leaf) || Leaf.Property != Field) return {};
			uint64 Count;
			if (Field->GetNum(Leaf.Container, Count, Leaf.ArrayIndex) != EContainerOpResult::Success) return {};
			return Count;
		}

		auto GetElement(uint64 Index) -> std::shared_ptr<IPropertyHandle> override
		{
			const auto Count = GetNumElements();
			if (!Count || Index >= *Count) return {};
			auto Target = Parent->ResolveTarget().ForArrayElement(Field->GetInner(), Index);
			Target.IsArrayCurrent = [Self = shared_from_this(), Count, Version = Revision] {
				return Self->Revision == Version && Self->GetNumElements() == Count;
			};
			return MakePropertyHandle(std::move(Target));
		}

		auto AddItem(FFlags Flags) -> FResult override
		{
			const auto Count = GetNumElements();
			if (!Count) return std::unexpected("The array is unavailable.");
			return Insert(*Count, Flags);
		}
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
		auto Edit(EPropertyChangeType::Type Change, uint64 From, uint64 To, FFlags Flags) -> FResult
		{
			if (!Parent->IsEditable()) return std::unexpected("The array is unavailable or read-only.");
			const auto Count = GetNumElements();
			const bool Add = Change == EPropertyChangeType::ArrayAdd;
			const bool Remove = Change == EPropertyChangeType::ArrayRemove;
			if (!Count || (Add ? From > *Count : From >= *Count || To >= *Count))
				return std::unexpected("The array index is out of range.");
			if (Add && *Count == std::numeric_limits<uint64>::max()) return std::unexpected("The array is full.");
			if (Add) From = *Count;
			if (Remove) To = *Count - 1;
			if (!Add && !Remove && From == To) return false;

			auto Target = Parent->ResolveTarget();
			Target.ChangeType = Change;
			FPropertyValueDraft Draft(Target);
			// Insert by growing a default tail and moving it into position. Removal
			// first moves the selected item to the tail. Only the draft is mutated.
			auto Mutate = [&](const FResolvedPropertyValue& Leaf, FPropertyValueDraft&) -> std::expected<void, std::string> {
				if (Add)
				{
					if (auto Result = Field->Resize(Leaf.Container, *Count + 1, Leaf.ArrayIndex); !Result)
						return std::unexpected(ToString(Result.error()));
				}
				if (From != To && Field->MoveElement(Leaf.Container, From, To, Leaf.ArrayIndex) != EContainerOpResult::Success)
					return std::unexpected("The array cannot move this element.");
				if (Remove)
				{
					if (auto Result = Field->Resize(Leaf.Container, *Count - 1, Leaf.ArrayIndex); !Result)
						return std::unexpected(ToString(Result.error()));
				}
				return {};
			};
			FPropertyValueSnapshot References;
			if (auto Result = Draft.Prepare(Target, References, Mutate); !Result) return std::unexpected(Result.error());
			auto Handle = MakePropertyHandle(std::move(Target));
			const auto Result = Handle->SetValueFromDraft(Draft, Flags);
			if (!Result) return std::unexpected(Handle->GetLastError());
			return *Result;
		}

		std::shared_ptr<IPropertyHandle> Parent;
		const FArrayProperty* Field;
		uint64 Revision = 0;
		FDelegateHandle Changed, Replayed;
	};

	auto IPropertyHandle::AsArray() const -> std::shared_ptr<IPropertyHandleArray>
	{
		const auto Target = ResolveTarget();
		if (!Target.Object || !Target.LeafProperty || Target.LeafProperty->GetKind() != DurinCodeGen::EPropertyGenFlags::Array)
			return {};
		const auto* Field = static_cast<const FArrayProperty*>(Target.LeafProperty);
		if (!Field->GetInner() || !Field->HasArrayOps()
			|| !Field->HasCapability(EArrayOpsFlags::Count | EArrayOpsFlags::RandomAccess)) return {};
		return std::make_shared<FPropertyHandleArray>(Target);
	}
}
