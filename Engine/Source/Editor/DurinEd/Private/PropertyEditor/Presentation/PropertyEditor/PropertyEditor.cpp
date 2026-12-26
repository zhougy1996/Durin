#include "PropertyEditor/RetainedPropertyLayout.h"

#include "Engine/Actor.h"
#include "DObject/Property.h"
#include "DObject/PropertyKindTraits.h"
#include "PropertyEditor/PropertyHandleImpl.h"

namespace Durin::PropertyEditor
{
	auto FRetainedPropertyRefresh::InvalidateSamples() -> void { FPropertyReadScope::Invalidate(); }

	class FPropertyEditor
	{
	public:
		FPropertyEditor(const std::shared_ptr<IPropertyHandle>& InHandle, EPropertyEditState InState, std::optional<uint64> Revision)
			: Handle(InHandle), State(InState)
		{
			if (!Handle || Handle->GetNumPerObjectValues() != 1) return;
			Reflected = dynamic_cast<const FPropertyHandleBase*>(Handle.get());
			const auto Node = Reflected ? Reflected->GetPropertyNode() : nullptr;
			if (!Node) return;
			const auto& Path = Node->GetPath();
			const auto* Field = Path.LeafProperty;
			if (!Field || Path.Path.empty()) return;
			// A fixed array summary has its element's kind but no addressable slot.
			if (Field->GetArrayDim() > 1 && Path.Path.back().Selector == EPropertyPathSelector::None) return;
			using Kind = DurinCodeGen::EPropertyGenFlags;
			if (Revision && Field->GetKind() == Kind::Array)
			{
				Mode = EMode::Collection;
				Last = *Revision;
				return;
			}
			if (Node->RequiresValidation()) return;
			if (Node->GetProjection()) Mode = EMode::Rotation;
			else if (DurinCodeGen::IsFixedWidthScalarKind(Field->GetKind()))
			{
				Size = Field->GetValueSize();
				if (Size && Size <= sizeof(uint64)) Mode = EMode::Scalar;
			}
			else if (Field->GetKind() == Kind::Name) Mode = EMode::Name;
			else if (Field->GetKind() == Kind::Object || Field->GetKind() == Kind::WeakObject)
				Mode = EMode::Reference;
		}

		auto Refresh(bool Force, const std::function<bool(bool, std::optional<double>)>& Update) -> bool
		{
			const auto Node = Reflected ? Reflected->GetPropertyNode() : nullptr;
			if (Reflected && !Node) return false;
			if (Handle && (Node ? Node->GetEditState() : Handle->GetEditState()) != State) return false;
			if (State == EPropertyEditState::Hidden) return true;
			if (Mode == EMode::Collection && !Force && Node->HasValidatedCount(Last)) return true;
			if (Mode == EMode::Rotation)
				return Update(Force, Reflected->GetPropertyValue().ReadRotation(*Node));
			if (Mode != EMode::Live && Mode != EMode::Collection && !Changed(*Node) && !Force) return true;
			return Update(Force, {});
		}

	private:
		auto Changed(FItemPropertyNode& Node) -> bool
		{
			if (Mode == EMode::Reference)
			{
				FObjectKey Key;
				if (Node.GetPath().LeafProperty->GetKind() == DurinCodeGen::EPropertyGenFlags::Object)
				{
					if (Handle->GetValue(Key) != FPropertyAccess::Success) return true;
				}
				else
				{
					FWeakObjectPtr Weak;
					if (Handle->GetValue(Weak) != FPropertyAccess::Success) return true;
					Key = Weak.GetKey();
				}
				auto* Object = Key.ResolveObjectPtr();
				// An Actor's editor label can change independently of its object name.
				if (Cast<AActor>(Object))
				{
					Initialized = false;
					return true;
				}
				const bool ChangedKey = !Initialized || LastKey != Key || Available != (Object != nullptr);
				Initialized = true;
				LastKey = Key;
				Available = Object != nullptr;
				if (!Object) return ChangedKey;
				const auto Name = Object->GetFName();
				return !std::exchange(LastName, Name).Equals(Name, ENameCase::CaseSensitive) || ChangedKey;
			}
			const auto Value = Node.GetReadAddress();
			if (!Value) return true;
			const auto& [Field, Container, Index] = *Value;
			const bool First = !std::exchange(Initialized, true);
			if (Mode == EMode::Name)
			{
				const auto Name = *Field->ContainerPtrToValuePtr<FName>(Container, Index);
				return !std::exchange(LastName, Name).Equals(Name, ENameCase::CaseSensitive) || First;
			}
			uint64 Current = 0;
			std::memcpy(&Current, Field->GetValuePtr(Container, Index), Size);
			return std::exchange(Last, Current) != Current || First;
		}

		enum class EMode { Live, Collection, Scalar, Name, Rotation, Reference };
		std::shared_ptr<IPropertyHandle> Handle;
		const FPropertyHandleBase* Reflected = nullptr;
		EPropertyEditState State;
		EMode Mode = EMode::Live;
		uint32 Size = 0;
		bool Initialized = false;
		uint64 Last = 0;
		FName LastName;
		FObjectKey LastKey;
		bool Available = false;
	};

	auto FRetainedPropertyRefresh::AddRow(DObject& Owner, const std::shared_ptr<IPropertyHandle>& Handle,
		const FProperty* Member, const FProperty* Leaf, EPropertyEditState State, std::optional<uint64> Revision,
		std::function<bool(bool, std::optional<double>)> Update) -> void
	{
		ByOwner.emplace(FObjectKey(&Owner), FRow{Member, Leaf, std::make_shared<FPropertyEditor>(Handle, State, Revision), std::move(Update)});
	}

	auto FRetainedPropertyRefresh::FRow::Update(bool Force) -> bool
	{
		return Editor->Refresh(Force, ReadAndPublish);
	}
}
