#include "PropertyEditor/PropertyHandleImpl.h"
#include "PropertyEditor/ObjectPropertyNode.h"
#include "PropertyEditor/StructPropertyChildren.h"

#include "CoreGlobals.h"
#include "Components/ActorComponent.h"
#include "Engine/Actor.h"
#include "DObject/DefaultObjectGraph.h"
#include "Editor/EditorEngine.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/MathStructs.h"
#include "DObject/Object.h"
#include "DObject/Property.h"
#include "DObject/PropertyKindTraits.h"
#include "DObject/SoftObjectPtr.h"
#include "DObject/TransactionObjectReference.h"
#include "Math/Color.h"
#include "Math/Operations.h"
#include "Math/Vector.h"
#include "PropertyEditor/PropertyValueDraft.h"
#include "Transactions/Transactor.h"
#include "PropertyEditor/PropertyEditSession.h"

namespace Durin::PropertyEditor
{
	namespace
	{
		auto Reject(std::string* OutError, std::string_view Message) -> bool
		{
			if (OutError) *OutError = Message;
			return false;
		}

		struct FStructValue
		{
			const DStruct* Type;
			const void* Data;
		};

		template<typename TValue>
		auto MatchesValueType(const FProperty* Property) -> bool
		{
			using DurinCodeGen::EPropertyGenFlags;
			if (!Property || (Property->HasValueAccessors() && !IsVectorAxis(*Property))) return false;
			if constexpr (std::is_same_v<TValue, int8>) return Property->GetKind() == EPropertyGenFlags::Int8;
			if constexpr (std::is_same_v<TValue, int16>) return Property->GetKind() == EPropertyGenFlags::Int16;
			if constexpr (std::is_same_v<TValue, int32>) return Property->GetKind() == EPropertyGenFlags::Int32;
			if constexpr (std::is_same_v<TValue, int64>) return Property->GetKind() == EPropertyGenFlags::Int64;
			if constexpr (std::is_same_v<TValue, uint8>) return Property->GetKind() == EPropertyGenFlags::UInt8;
			if constexpr (std::is_same_v<TValue, uint16>) return Property->GetKind() == EPropertyGenFlags::UInt16;
			if constexpr (std::is_same_v<TValue, uint32>) return Property->GetKind() == EPropertyGenFlags::UInt32;
			if constexpr (std::is_same_v<TValue, uint64>) return Property->GetKind() == EPropertyGenFlags::UInt64;
			if constexpr (std::is_same_v<TValue, float>) return Property->GetKind() == EPropertyGenFlags::Float;
			if constexpr (std::is_same_v<TValue, double>) return Property->GetKind() == EPropertyGenFlags::Double;
			if constexpr (std::is_same_v<TValue, bool>) return Property->GetKind() == EPropertyGenFlags::Bool;
			if constexpr (std::is_same_v<TValue, std::string>) return Property->GetKind() == EPropertyGenFlags::String;
			if constexpr (std::is_same_v<TValue, FName>) return Property->GetKind() == EPropertyGenFlags::Name;
			if constexpr (std::is_same_v<TValue, FObjectKey>)
				return Property->GetKind() == EPropertyGenFlags::Object && Property->GetReferencedClass();
			if constexpr (std::is_same_v<TValue, FSoftObjectPath>)
				return Property->GetKind() == EPropertyGenFlags::SoftObject && Property->GetReferencedClass()
					&& static_cast<const FSoftObjectProperty*>(Property)->HasSoftValueAccessors();
			if constexpr (std::is_same_v<TValue, FWeakObjectPtr>)
				return Property->GetKind() == EPropertyGenFlags::WeakObject && Property->GetReferencedClass()
					&& static_cast<const FWeakObjectProperty*>(Property)->HasWeakValueAccessors();
			if constexpr (std::is_same_v<TValue, FPropertyEnumValue>)
				return Property->GetKind() == EPropertyGenFlags::Enum && static_cast<const FEnumProperty*>(Property)->GetEnum();
			if (Property->GetKind() != EPropertyGenFlags::Struct) return false;
			const auto* Type = static_cast<const FStructProperty*>(Property)->GetStruct();
			if constexpr (std::is_same_v<TValue, FVector2>) return Type == Z_Construct_DStruct_FVector2();
			if constexpr (std::is_same_v<TValue, FVector3>) return Type == Z_Construct_DStruct_FVector3();
			if constexpr (std::is_same_v<TValue, FVector4>) return Type == Z_Construct_DStruct_FVector4();
			if constexpr (std::is_same_v<TValue, FLinearColor>) return Type == Z_Construct_DStruct_FLinearColor();
			if constexpr (std::is_same_v<TValue, FQuat>) return Type == Z_Construct_DStruct_FQuat();
			return std::is_same_v<TValue, FStructValue>;
		}

		auto IsEditablePath(const FPropertyEditTarget& Target) -> bool
		{
			return Target.GetEditState() == EPropertyEditState::Editable;
		}

		auto IsSupportedMember(const FProperty* Property) -> bool
		{
			if (Property && Property->GetKind() == DurinCodeGen::EPropertyGenFlags::Array)
			{
				const auto* Array = static_cast<const FArrayProperty*>(Property);
				return Array->GetInner() && Array->HasArrayOps()
					&& Array->HasCapability(EArrayOpsFlags::Count | EArrayOpsFlags::RandomAccess);
			}
			if (Property && Property->GetKind() == DurinCodeGen::EPropertyGenFlags::Map)
				return SupportsMap(*static_cast<const FMapProperty*>(Property));
			if (MatchesValueType<FObjectKey>(Property))
				return static_cast<const FObjectProperty*>(Property)->HasObjectValueWriter();
			return (Property && DurinCodeGen::IsNumericKind(Property->GetKind()) && (!Property->HasValueAccessors() || IsVectorAxis(*Property)))
				|| MatchesValueType<bool>(Property) || MatchesValueType<FName>(Property) || MatchesValueType<std::string>(Property) || MatchesValueType<FPropertyEnumValue>(Property)
				|| MatchesValueType<FSoftObjectPath>(Property) || MatchesValueType<FWeakObjectPtr>(Property)
				|| MatchesValueType<FStructValue>(Property);
		}

		auto ResolveBoundPath(DObject* Owner, const FPropertyEditTarget& Target, FResolvedPropertyValue& OutValue) -> bool
		{
			return Owner && Target.SnapshotContainer == Owner && ResolveReflectedPropertyValue(Target, OutValue).has_value();
		}

		struct FDefaultLeaf
		{
			const void* Container = nullptr;
			uint32 Index = 0;
			FObjectKey Reference;
		};

		// A native component's constructor defaults belong to its owning actor's template graph.
		auto FindChangedDefault(const FPropertyEditTarget& Target, bool RequireEditable = true) -> std::optional<FDefaultLeaf>
		{
			using Kind = DurinCodeGen::EPropertyGenFlags;
			if (!Target.Object || Target.Object->IsTemplateObject() || !Target.Validate()
				|| Target.SnapshotProperty != Target.MemberProperty || Target.SnapshotContainer != Target.Object
				|| Target.Object->GetClass()->FindPropertyByName(Target.MemberProperty->NamePrivate) != Target.MemberProperty
				|| (RequireEditable && Target.GetEditState() != EPropertyEditState::Editable)) return {};
			const auto* Field = Target.LeafProperty;
			if (!IsSupportedMember(Field) || Field->GetKind() == Kind::Array || Field->GetKind() == Kind::Map
				|| (Field->GetKind() == Kind::Struct && !MatchesValueType<FQuat>(Field) && !IsVectorStruct(GetChildStruct(*Field)))) return {};
			const DObject* Root = Target.Object;
			if (const auto* Component = Cast<DActorComponent>(Root); Component && Component->GetOwner()
				&& Component->GetCreationMethod() == EComponentCreationMethod::Native)
				Root = Component->GetOwner();
			FDefaultObjectGraphMap Graph;
			if (!Graph.Build(Root->GetClass()->GetDefaultObject(), Root)) return {};
			FDefaultLeaf Default{Graph.FindTemplate(Target.Object)};
			if (!Default.Container) return {};
			for (const auto& Segment : Target.Path)
			{
				if (Segment.Selector != EPropertyPathSelector::None && Segment.Selector != EPropertyPathSelector::StaticArrayIndex)
					return {};
				if (Segment.Index >= Segment.Property->GetArrayDim()) return {};
				Default.Index = static_cast<uint32>(Segment.Index);
				if (&Segment == &Target.Path.back()) break;
				if (Segment.Property->GetKind() != Kind::Struct) return {};
				Default.Container = Segment.Property->GetValuePtr(Default.Container, Default.Index);
				if (!Default.Container) return {};
			}
			FResolvedPropertyValue Live;
			if (!ResolveBoundPath(Target.Object, Target, Live)) return {};
			if (Field->GetKind() == Kind::Object || Field->GetKind() == Kind::WeakObject)
			{
				const DObject* Reference = nullptr;
				if (Field->GetKind() == Kind::Object)
					Reference = static_cast<const FObjectProperty*>(Field)->GetObjectPropertyValue(Default.Container, Default.Index);
				else
				{
					const auto* Weak = static_cast<const FWeakObjectProperty*>(Field)->GetWeakObjectPtr(Default.Container, Default.Index);
					if (!Weak) return {};
					Reference = Weak->Get();
				}
				if (Reference && Reference->IsTemplateObject())
				{
					Reference = Graph.FindInstance(Reference);
					if (!Reference) return {};
				}
				Default.Reference = FObjectKey(Reference);
			}
			if (ComparePropertyValuesWithDefaultGraph(Field, Live.Container, Live.ArrayIndex,
				Default.Container, Default.Index, Graph) != EPropertyIdentityResult::Different) return {};
			return Default;
		}
	}

	// All three handles share the authored Euler branch until the stored orientation changes.
	struct FRotationSample
	{
		FQuat Rotation = FQuatConstants::Identity;
		FPropertyRotation Degrees;

		static auto FromQuaternion(const FQuat& Unit) -> FPropertyRotation
		{
			const auto Angles = Math::QuaternionToEulerDegrees(Unit);
			FPropertyRotation Result;
			Result.Roll = Angles.x;
			Result.Pitch = Angles.y;
			Result.Yaw = Angles.z;
			return Result;
		}

		auto Matches(const FQuat& Unit) const -> bool
		{
			return Math::LengthSquared(Math::Dot(Unit, Rotation) < 0 ? Unit + Rotation : Unit - Rotation) < 1.e-28;
		}
	};

	struct FRotationCache
	{
		FRotationSample Committed;
		std::optional<FRotationSample> Preview;
		uint64 SamplePass = 0;
		std::optional<FPropertyRotation> Sample;

		auto Resolve(const FQuat& Unit) -> const FPropertyRotation&
		{
			// Cancellation restores the stored quaternion, including its previous Euler branch.
			if (Preview && Preview->Matches(Unit)) return Preview->Degrees;
			Preview.reset();
			if (!Committed.Matches(Unit)) Committed = {Unit, FRotationSample::FromQuaternion(Unit)};
			return Committed.Degrees;
		}
	};

	auto FPropertyValueImpl::ReadRotation(const FItemPropertyNode& Node) const -> std::optional<double>
	{
		auto Parent = std::static_pointer_cast<FItemPropertyNode>(Node.GetParentNodeSharedPtr());
		if (!Parent || !Parent->RotationCache) return {};
		auto& Cache = *Parent->RotationCache;
		const auto Pass = FPropertyReadScope::Pass;
		if (Cache.SamplePass != Pass)
		{
			FQuat Live, Unit;
			Cache.Sample.reset();
			if (GetValueData(Live) == FPropertyAccess::Success && Math::TryNormalize(Live, Unit))
				Cache.Sample = Cache.Resolve(Unit);
			Cache.SamplePass = Pass;
		}
		if (!Cache.Sample) return {};
		return *Node.GetProjection()->ContainerPtrToValuePtr<double>(&*Cache.Sample);
	}

	class FRotationChannelHandle final : public FPropertyHandleBase
	{
	public:
		FRotationChannelHandle(FPropertyNodeBinding InBinding, const FProperty* InChannel, std::shared_ptr<FRotationCache> InCache)
			: FPropertyHandleBase(std::move(InBinding)), Channel(InChannel), Cache(std::move(InCache)) {}

		auto GetProperty() const -> const FProperty* override { return Channel; }
		auto GetChildHandle(FName) const -> std::shared_ptr<IPropertyHandle> override { return {}; }
		using FPropertyHandleBase::GetValue;
		using FPropertyHandleBase::SetValue;

		auto GetValue(FQuat&) const -> FPropertyAccess::Result override { return FPropertyAccess::Fail; }
		auto SetValue(const FQuat&, EPropertyValueSetFlags::Type) -> FPropertyAccess::Result override
		{
			LastError = "Use the parent handle to assign a quaternion.";
			return FPropertyAccess::Fail;
		}

		auto GetValue(double& Out) const -> FPropertyAccess::Result override
		{
			const auto* Degrees = ReadRotation();
			if (!Degrees) return FPropertyAccess::Fail;
			Out = *Channel->ContainerPtrToValuePtr<double>(Degrees);
			return FPropertyAccess::Success;
		}

		auto SetValue(const double& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result override
		{
			const auto* Degrees = ReadRotation();
			if (!std::isfinite(Value) || !IsEditable() || !Degrees)
			{
				LastError = "Invalid or unavailable rotation channel.";
				return FPropertyAccess::Fail;
			}
			LastError.clear();
			auto Next = *Degrees;
			auto& Angle = *Channel->ContainerPtrToValuePtr<double>(&Next);
			if (std::remainder(Value - Angle, 360.) == 0) return FPropertyAccess::Success;
			Angle = Value;
			const auto Unit = Math::Normalize(Math::MakeQuaternionFromEulerDegrees({
				std::remainder(Next.Roll, 360.), std::remainder(Next.Pitch, 360.), std::remainder(Next.Yaw, 360.)}));
			const auto Result = FPropertyHandleBase::SetValue(Unit, Flags);
			if (Result == FPropertyAccess::Success)
			{
				Cache->Preview.reset();
				if (!(Flags & EPropertyValueSetFlags::InteractiveChange)) Cache->Committed = {Unit, Next};
				else if (!Cache->Committed.Matches(Unit)) Cache->Preview = FRotationSample{Unit, Next};
			}
			return Result;
		}

		auto CanResetToDefault() const -> bool override { return ChangedDefault().has_value(); }
		auto ResetToDefault() -> std::expected<bool, std::string> override
		{
			if (!IsEditable()) return std::unexpected("The rotation is no longer editable.");
			const auto Default = ChangedDefault();
			if (!Default) return false;
			if (SetValue(*Default, EPropertyValueSetFlags::DefaultFlags) != FPropertyAccess::Success)
				return std::unexpected(LastError);
			return true;
		}

	private:
		auto ReadRotation() const -> const FPropertyRotation*
		{
			FQuat Live, Unit;
			if (FPropertyHandleBase::GetValue(Live) != FPropertyAccess::Success || !Math::TryNormalize(Live, Unit))
				return nullptr;
			return &Cache->Resolve(Unit);
		}

		auto FinishInteractiveChange() -> void override
		{
			if (Cache->Preview)
			{
				Cache->Committed = *Cache->Preview;
				Cache->Preview.reset();
			}
			FPropertyHandleBase::FinishInteractiveChange();
		}

		auto ChangedDefault() const -> std::optional<double>
		{
			const auto Target = ResolveTarget();
			const auto Default = FindChangedDefault(Target);
			double Current;
			if (!Default || GetValue(Current) != FPropertyAccess::Success) return {};
			const auto* Value = Target.LeafProperty->ContainerPtrToValuePtr<FQuat>(Default->Container, Default->Index);
			FQuat Unit;
			if (!Math::TryNormalize(*Value, Unit)) return {};
			auto Degrees = FRotationSample::FromQuaternion(Unit);
			const double Angle = *Channel->ContainerPtrToValuePtr<double>(&Degrees);
			if (std::abs(std::remainder(Current - Angle, 360.)) < 1.e-10) return {};
			return Angle;
		}
		const FProperty* Channel;
		std::shared_ptr<FRotationCache> Cache;
	};

	auto FPropertyHandleBase::GetChildHandle(FName Name) const -> std::shared_ptr<IPropertyHandle>
	{
		if (!PerObject.empty())
		{
			std::vector<std::shared_ptr<IPropertyHandle>> Children;
			for (const auto& Handle : PerObject) Children.push_back(Handle->GetChildHandle(Name));
			return Combine(std::move(Children));
		}
		auto Parent = GetPropertyNode();
		auto Child = Parent ? Parent->FindChildPropertyNode(Name) : nullptr;
		if (!Child) return {};
		FPropertyNodeBinding ChildBinding{Child, PropertyValue.Binding.StandaloneRoot, PropertyValue.Binding.View};
		if (auto* Field = Child->GetProjection())
		{
			if (!Parent->RotationCache) Parent->RotationCache = std::make_shared<FRotationCache>();
			return std::make_shared<FRotationChannelHandle>(std::move(ChildBinding), Field, Parent->RotationCache);
		}
		return std::make_shared<FPropertyHandleBase>(std::move(ChildBinding));
	}

	auto FPropertyHandleBase::MakeStandalone() const -> std::shared_ptr<IPropertyHandle>
	{
		auto Node = GetPropertyNode();
		if (!Node) return {};
		return std::make_shared<FPropertyHandleBase>(FPropertyNodeBinding{Node, Node->GetObjectRoot()});
	}

	auto FPropertyHandleBase::GetNodeBindings() const -> std::vector<FPropertyNodeBinding>
	{
		if (PerObject.empty()) return {PropertyValue.Binding};
		std::vector<FPropertyNodeBinding> Nodes;
		for (const auto& Handle : PerObject)
			Nodes.push_back(static_cast<const FPropertyHandleBase&>(*Handle).PropertyValue.Binding);
		return Nodes;
	}

	auto FPropertyHandleBase::BindChild(FPropertyEditTarget Target) const -> std::shared_ptr<IPropertyHandle>
	{
		auto Parent = GetPropertyNode();
		if (!Parent || !Parent->GetObject()) return {};
		auto Child = Parent->GetChildNode({std::move(Target)});
		return std::make_shared<FPropertyHandleBase>(FPropertyNodeBinding{Child, PropertyValue.Binding.StandaloneRoot, PropertyValue.Binding.View});
	}

	// Filtering is a comparison, including for read-only or condition-disabled rows.
	auto FPropertyHandleBase::DiffersFromDefault() const -> bool
	{
		if (PerObject.empty()) return FindChangedDefault(ResolveTarget(), false).has_value();
		return std::ranges::any_of(PerObject, [](const auto& Child) {
			return FindChangedDefault(Child->ResolveTarget(), false).has_value();
		});
	}

	auto IPropertyHandle::CanResetToDefault() const -> bool
	{
		if (!PerObject.empty()) return IsEditable() && std::ranges::any_of(PerObject, [](const auto& H) { return H->CanResetToDefault(); });
		return FindChangedDefault(ResolveTarget()).has_value();
	}

	auto FPropertyHandleBase::ResetToDefault() -> std::expected<bool, std::string>
	{
		if (PerObject.empty()) return IPropertyHandle::ResetToDefault();
		return WriteSelection(0, [](IPropertyHandle& Handle) { return Handle.ResetToDefault(); });
	}

	auto IPropertyHandle::ResetToDefault() -> std::expected<bool, std::string>
	{
		const auto Target = ResolveTarget();
		if (!IsEditablePath(Target)) return std::unexpected("The property is no longer editable.");
		const auto Default = FindChangedDefault(Target);
		if (!Default) return false;
		const auto* Field = Target.LeafProperty;
		using Kind = DurinCodeGen::EPropertyGenFlags;
		if (Field->GetKind() == Kind::Object || Field->GetKind() == Kind::WeakObject)
		{
			const auto Result = Field->GetKind() == Kind::Object ? SetValue(Default->Reference)
				: SetValue(FWeakObjectPtr(Default->Reference));
			if (Result != FPropertyAccess::Success) return std::unexpected(GetLastError());
			return true;
		}
		// Start from the live root, so a reset never replaces sibling values.
		FPropertyValueSnapshotPayload Payload;
		if (auto Result = CapturePropertyValuePayload(Field, Default->Container, Default->Index, Payload); !Result)
			return std::unexpected(ToString(Result.error()));
		FPropertyValueDraft Draft(Target);
		FResolvedPropertyValue Leaf;
		if (auto Result = Draft.Resolve(Target, Leaf.Property, Leaf.Container, Leaf.ArrayIndex); !Result)
			return std::unexpected(FormatPropertyValueDraftError(Result.error()));
		if (auto Result = RestorePropertyValuePayload(Field, Leaf.Container, Leaf.ArrayIndex, Payload); !Result)
			return std::unexpected(ToString(Result.error()));
		const auto Result = SetValueFromDraft(Draft, EPropertyValueSetFlags::DefaultFlags);
		if (!Result) return std::unexpected(GetLastError());
		return *Result;
	}

	template<typename TValue>
	static auto AssignTypedValue(const FResolvedPropertyValue& Leaf, const TValue& Value, std::string* OutError) -> bool
	{
		if constexpr (std::is_same_v<TValue, FStructValue>)
		{
			if (static_cast<const FStructProperty*>(Leaf.Property)->GetStruct() != Value.Type
				|| !Leaf.Property->CopyAssignValue(Leaf.Property->GetValuePtr(Leaf.Container, Leaf.ArrayIndex), Value.Data))
				return Reject(OutError, "Incompatible reflected structure.");
		}
		else if constexpr (std::is_same_v<TValue, FPropertyEnumValue>)
		{
			const auto* Field = static_cast<const FEnumProperty*>(Leaf.Property);
			if (Field->GetEnum() != Value.Type || !Value.Type->FindValueRecordByValue(Value.Value))
				return Reject(OutError, "Invalid enum choice.");
			Field->SetValueFromUInt64(Leaf.Container, Value.Value, Leaf.ArrayIndex);
		}
		else if constexpr (std::is_same_v<TValue, FSoftObjectPath>)
		{
			auto* Reference = static_cast<const FSoftObjectProperty*>(Leaf.Property)->GetSoftObjectPtr(Leaf.Container, Leaf.ArrayIndex);
			if (!Reference) return Reject(OutError, "The soft reference is unavailable.");
			*Reference = Value;
		}
		else if constexpr (std::is_same_v<TValue, FWeakObjectPtr>)
		{
			auto* Reference = static_cast<const FWeakObjectProperty*>(Leaf.Property)->GetWeakObjectPtr(Leaf.Container, Leaf.ArrayIndex);
			if (!Reference) return Reject(OutError, "The weak reference is unavailable.");
			auto* Object = Value.Get();
			if (!Value.GetKey().IsNull() && (!Object || !Object->IsA(Leaf.Property->GetReferencedClass())))
				return Reject(OutError, "The weak target is no longer available or has an incompatible class.");
			*Reference = Value;
		}
		else if constexpr (std::is_same_v<TValue, FObjectKey>)
		{
			const auto* Field = static_cast<const FObjectProperty*>(Leaf.Property);
			auto* Object = Value.ResolveObjectPtr();
			if (!Value.IsNull() && (!Object || !Object->IsA(Field->GetReferencedClass())))
				return Reject(OutError, "The selected object is no longer available or has an incompatible class.");
			if (!Field->HasObjectValueWriter()) return Reject(OutError, "The reference cannot be assigned.");
			Field->SetObjectPropertyValue(Leaf.Container, Object, Leaf.ArrayIndex);
		}
		else *Leaf.Property->ContainerPtrToValuePtr<TValue>(Leaf.Container, Leaf.ArrayIndex) = Value;
		return true;
	}

	template<typename TValue>
	static auto PrepareTypedValue(const FPropertyEditTarget& Target, const TValue& Value,
		FPropertyValueDraft& Draft, FPropertyValueSnapshotPayload& Proposed, std::string* OutError) -> bool
	{
		if (!IsEditablePath(Target) || !MatchesValueType<TValue>(Target.LeafProperty))
			return Reject(OutError, "The property edit cannot write this value.");
		if (!Draft.IsValid()) return Reject(OutError, FormatPropertyValueDraftError(Draft.GetError()));

		FResolvedPropertyValue Leaf;
		if (const auto Resolved = Draft.Resolve(Target, Leaf.Property, Leaf.Container, Leaf.ArrayIndex); !Resolved)
			return Reject(OutError, FormatPropertyValueDraftError(Resolved.error()));
		auto Assign = [&](const FResolvedPropertyValue& Destination) -> std::expected<void, std::string> {
			std::string Error;
			if (!AssignTypedValue(Destination, Value, &Error)) return std::unexpected(std::move(Error));
			return {};
		};
		if (auto Result = Draft.AssignLeaf(Target, Leaf, Assign); !Result) return Reject(OutError, Result.error());
		if (const auto Validated = ValidatePropertyEditValue(
			Draft.GetRootProperty(), Draft.GetRootContainer(), Draft.GetRootArrayIndex()); !Validated)
			return Reject(OutError, ToString(Validated.error()));

		if (Draft.IsCoordinateDraft()) return true;
		if (const auto Captured = Draft.Capture(Proposed); !Captured)
			return Reject(OutError, FormatPropertyValueDraftError(Captured.error()));
		return true;
	}

	auto FPropertyValueImpl::GetEditState() const -> EPropertyEditState
	{
		const auto Node = Binding.Pin();
		return Node ? Node->GetEditState() : EPropertyEditState::ReadOnly;
	}

	auto FPropertyHandleBase::GetEditState() const -> EPropertyEditState
	{
		if (PerObject.empty()) return PropertyValue.GetEditState();
		auto State = EPropertyEditState::Editable;
		for (const auto& Handle : PerObject) State = std::max(State, Handle->GetEditState());
		return State;
	}

	auto FPropertyHandleBase::Combine(std::vector<std::shared_ptr<IPropertyHandle>> Handles) -> std::shared_ptr<IPropertyHandle>
	{
		if (Handles.empty() || !Handles.front()) return {};
		const auto* Property = Handles.front()->GetProperty();
		if (!Property) return {};
		if (Handles.size() == 1) return Handles.front();
		for (const auto& H : Handles)
			if (!H || H->GetProperty() != Property) return {};
		auto Result = std::make_shared<FPropertyHandleBase>(FPropertyNodeBinding{});
		Result->PerObject = std::move(Handles);
		return Result;
	}

	auto MakePropertyHandle(std::span<DObject* const> Objects, FName Member, std::optional<uint32> ArrayIndex)
		-> std::shared_ptr<IPropertyHandle>
	{
		std::vector<std::shared_ptr<IPropertyHandle>> Handles;
		std::unordered_set<DObject*> Seen;
		for (auto* Object : Objects)
		{
			if (!IsValid(Object)) return {};
			if (Seen.insert(Object).second) Handles.push_back(MakePropertyHandle(*Object, Member, ArrayIndex));
		}
		return FPropertyHandleBase::Combine(std::move(Handles));
	}

	auto MakePropertyHandle(FPropertyEditTarget Target) -> std::shared_ptr<IPropertyHandle>
	{
		auto Root = std::make_shared<FObjectPropertyNode>(Target.Object);
		return std::make_shared<FPropertyHandleBase>(FPropertyNodeBinding{Root->GetChildNode({std::move(Target)}), Root});
	}

	auto MakePropertyHandle(DObject& Object, FName Member, std::optional<uint32> ArrayIndex) -> std::shared_ptr<IPropertyHandle>
	{
		auto Root = std::make_shared<FObjectPropertyNode>(&Object);
		return std::make_shared<FPropertyHandleBase>(FPropertyNodeBinding{Root->FindPropertyNode(Member, ArrayIndex), Root});
	}

	auto FPropertyHandleBase::GetValue(int8& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(int16& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(int32& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(int64& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(uint8& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(uint16& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(uint32& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(uint64& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(float& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(double& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(FName& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(std::string& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(bool& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(FPropertyEnumValue& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(FObjectKey& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(FSoftObjectPath& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(FWeakObjectPtr& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(FVector2& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(FVector3& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(FVector4& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(FQuat& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}

	auto FPropertyHandleBase::GetValue(FLinearColor& OutValue) const -> FPropertyAccess::Result
	{
		return ReadValue(OutValue);
	}


	template<typename TValue>
	auto FPropertyHandleBase::ReadValue(TValue& OutValue) const -> FPropertyAccess::Result
	{
		if (!PerObject.empty())
		{
			TValue First{};
			bool Mixed = false;
			for (const auto& Handle : PerObject)
			{
				TValue Value{};
				if (Handle->GetValue(Value) != FPropertyAccess::Success) return FPropertyAccess::Fail;
				if (Handle == PerObject.front()) First = Value;
				else if (Value != First) Mixed = true;
			}
			if (Mixed) return FPropertyAccess::MultipleValues;
			OutValue = First;
			return FPropertyAccess::Success;
		}
		return PropertyValue.GetValueData(OutValue);
	}

	template<typename TValue>
	auto FPropertyValueImpl::GetValueData(TValue& OutValue) const -> FPropertyAccess::Result
	{
		auto Node = Binding.Pin();
		if (!Node) return FPropertyAccess::Fail;
		const auto Address = Node->GetReadAddress();
		if (!Address || !MatchesValueType<TValue>(Address->Property)) return FPropertyAccess::Fail;
		const auto& Resolved = *Address;
		if constexpr (std::is_same_v<TValue, FPropertyEnumValue>)
		{
			const auto* Field = static_cast<const FEnumProperty*>(Resolved.Property);
			OutValue = {Field->GetEnum(), Field->GetValueAsUInt64(Resolved.Container, Resolved.ArrayIndex)};
		}
		else if constexpr (std::is_same_v<TValue, FSoftObjectPath>)
		{
			const auto* Reference = static_cast<const FSoftObjectProperty*>(Resolved.Property)
				->GetSoftObjectPtr(Resolved.Container, Resolved.ArrayIndex);
			if (!Reference) return FPropertyAccess::Fail;
			OutValue = Reference->ToSoftObjectPath();
		}
		else if constexpr (std::is_same_v<TValue, FWeakObjectPtr>)
		{
			const auto* Reference = static_cast<const FWeakObjectProperty*>(Resolved.Property)
				->GetWeakObjectPtr(Resolved.Container, Resolved.ArrayIndex);
			if (!Reference) return FPropertyAccess::Fail;
			OutValue = *Reference;
		}
		else if constexpr (std::is_same_v<TValue, FObjectKey>)
			OutValue = FObjectKey(static_cast<const FObjectProperty*>(Resolved.Property)->GetObjectPropertyValue(
				Resolved.Container, Resolved.ArrayIndex));
		else OutValue = *Resolved.Property->ContainerPtrToValuePtr<TValue>(Resolved.Container, Resolved.ArrayIndex);
		return FPropertyAccess::Success;
	}

	auto FPropertyHandleBase::IsEditable() const -> bool
	{
		if (!PerObject.empty()) return std::ranges::all_of(PerObject, [](const auto& H) { return H->IsEditable(); });
		const auto Target = ResolveTarget();
		FResolvedPropertyValue Leaf;
		return ResolveBoundPath(Target.Object, Target, Leaf) && IsEditablePath(Target) && IsSupportedMember(Target.LeafProperty);
	}

	auto FPropertyHandleBase::ResolveTarget() const -> FPropertyEditTarget
	{
		if (!PerObject.empty()) return PerObject.front()->ResolveTarget();
		auto Node = GetPropertyNode();
		return Node ? Node->ResolveTarget() : FPropertyEditTarget{};
	}

	auto FPropertyHandleBase::GetLayoutProperty() const -> FLayoutProperty
	{
		const auto Target = ResolveTarget();
		if (!Target.Object || Target.Path.size() != 1 || Target.SnapshotContainer != Target.Object
			|| Target.SnapshotProperty != Target.MemberProperty || !Target.MemberProperty) return {};
		auto* Property = Target.Object->GetClass()->FindPropertyByName(Target.MemberProperty->NamePrivate);
		if (Property != Target.MemberProperty || Target.SnapshotArrayIndex >= Property->GetArrayDim()) return {};
		const bool Whole = Target.Path.front().Selector == EPropertyPathSelector::None;
		if ((!Whole || Property->GetArrayDim() == 1) && !Target.Validate()) return {};
		return {Target.Object, Property, Whole ? std::nullopt : std::optional(Target.SnapshotArrayIndex)};
	}

	auto FPropertyHandleBase::SetValue(const int8& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const int16& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const int32& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const int64& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const uint8& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const uint16& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const uint32& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const uint64& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const float& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const double& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const FName& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const std::string& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const bool& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const FPropertyEnumValue& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const FObjectKey& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const FSoftObjectPath& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const FWeakObjectPtr& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const FVector2& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const FVector3& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const FVector4& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const FQuat& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetValue(const FLinearColor& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(Value, Flags);
	}

	auto FPropertyHandleBase::SetStructValue(const DStruct* Type, const void* Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		return SetValueWithFlags(FStructValue{Type, Value}, Flags);
	}

	static auto PreparePropertyWrite(const FPropertyEditTarget& Target, DObject* Owner,
		EPropertyValueSetFlags::Type Flags, std::optional<FScopedTransaction>& Scope) -> bool
	{
		if (!CanApplyEditorEdit() || !FPropertyEditSession::CanPublish()) return false;
		const bool bTransactional = !Target.SnapshotProperty->HasAnyPropertyFlags(EPropertyFlags::NonTransactional);
		Scope.emplace("ReflectedProperty", std::format("Edit {}", Target.MemberProperty->NamePrivate),
			Owner, bTransactional && !(Flags & EPropertyValueSetFlags::NotTransactable));
		if (!CanApplyEditorEdit() || !IsValid(Owner)) return false;
		const auto Recording = ResolveEditorTransactor(false);
		if (!Recording) return false;
		if (!bTransactional || !*Recording) return true;
		if (!Owner->IsTemplateObject()) Owner->SetFlags(EObjectFlags::Transactional);
		return CanTransactObject(*Owner) && Owner->HasAnyObjectFlags(EObjectFlags::Transactional);
	}

	auto FPropertyHandleBase::FinishInteractiveChange() -> void
	{
		if (!PerObject.empty())
		{
			for (const auto& H : PerObject) H->FinishInteractiveChange();
			return;
		}
		if (const auto Target = ResolveTarget(); Target.Object) NotifyValueSet(Target, EPropertyValueSetFlags::DefaultFlags, false);
	}

	auto FPropertyHandleBase::SetValueFromSnapshot(const FPropertyValueSnapshot& Value, EPropertyValueSetFlags::Type Flags)
		-> std::expected<bool, EPropertyWriteFailure>
	{
		return PublishValue(Flags, [&](const FPropertyEditTarget& Target, FPropertyValueSnapshotPayload& Before) -> std::expected<bool, std::string> {
			if (Value.GetPayload() == Before) return false;
			FPropertyValueDraft Draft(Target, &Value.GetPayload());
			return WriteDraft(Target, Draft, Flags, Before);
		});
	}

	auto FPropertyHandleBase::SetValueFromDraft(FPropertyValueDraft& Draft, EPropertyValueSetFlags::Type Flags)
		-> std::expected<bool, EPropertyWriteFailure>
	{
		return PublishValue(Flags, [&](const FPropertyEditTarget& Target, FPropertyValueSnapshotPayload& Before) {
			return WriteDraft(Target, Draft, Flags, Before);
		}, !Draft.IsCoordinateDraft());
	}

	template<typename TWrite>
	auto FPropertyHandleBase::PublishValue(EPropertyValueSetFlags::Type Flags, TWrite&& Write, bool bCaptureSnapshot)
		-> std::expected<bool, EPropertyWriteFailure>
	{
		LastError.clear();
		auto Fail = [&](EPropertyWriteFailure Kind, std::string Message) {
			LastError = std::move(Message);
			return std::unexpected(Kind);
		};
		if (!PerObject.empty()) return Fail(EPropertyWriteFailure::Access, "A shared draft cannot represent multiple property roots.");
		const auto Target = ResolveTarget();
		const TStrongObjectPtr<DObject> Owner(Target.Object);
		if (!Owner) return Fail(EPropertyWriteFailure::Access, "The reflected-property edit target is no longer live.");
		if (auto Valid = Target.Validate(); !Valid)
			return Fail(EPropertyWriteFailure::Access, FormatPropertyEditPathError(Valid.error()));
		if (GEditor && GEditor->IsShutdownRequested())
			return Fail(EPropertyWriteFailure::Access, "The editor is shutting down.");
		if (!IsEditablePath(Target)) return Fail(EPropertyWriteFailure::Access, "The property is no longer editable.");

		std::optional<FScopedTransaction> Scope;
		if (!PreparePropertyWrite(Target, Owner.Get(), Flags, Scope))
			return Fail(EPropertyWriteFailure::Access, "The property edit is unavailable.");
		if (!IsEditablePath(Target))
			return Fail(EPropertyWriteFailure::Access, "The property is no longer editable.");
		FPropertyValueSnapshotPayload Before;
		if (bCaptureSnapshot)
		{
			if (auto Capture = CapturePropertyValuePayload(Target.SnapshotProperty, Target.SnapshotContainer,
				Target.SnapshotArrayIndex, Before); !Capture)
				return Fail(EPropertyWriteFailure::Value, ToString(Capture.error()));
		}
		auto Result = Write(Target, Before);
		if (!Result) return Fail(EPropertyWriteFailure::Value, std::move(Result.error()));
		if (!Pending) NotifyValueSet(Target, Flags, *Result);
		return *Result;
	}

	template<typename TValue>
	auto FPropertyHandleBase::SetValueWithFlags(const TValue& Value, EPropertyValueSetFlags::Type Flags) -> FPropertyAccess::Result
	{
		if (!IsEditable())
		{
			LastError = "The property is unavailable or read-only.";
			return FPropertyAccess::Fail;
		}
		if (!PerObject.empty())
		{
			const auto Result = WriteSelection(Flags, [&](IPropertyHandle& H) -> std::expected<bool, std::string> {
				FPropertyAccess::Result Access;
				if constexpr (std::is_same_v<TValue, FStructValue>)
					Access = H.SetStructValue(Value.Type, Value.Data, Flags);
				else Access = H.SetValue(Value, Flags);
				if (Access != FPropertyAccess::Success) return std::unexpected(H.GetLastError());
				return true;
			});
			return Result ? FPropertyAccess::Success : FPropertyAccess::Fail;
		}
		const auto Node = GetPropertyNode();
		const bool Coordinates = !Pending && std::is_same_v<TValue, double> && Node && Node->GetObject()
			&& FPropertyValueDraft::SupportsCoordinateDraft(Node->GetPath());
		auto Result = PublishValue(Flags, [&](const FPropertyEditTarget& Target, FPropertyValueSnapshotPayload& Before)
			-> std::expected<bool, std::string> {
			// Copy the live root on every preview to preserve edits to sibling fields.
			std::optional<FPropertyValueDraft> Draft;
			if (Coordinates) Draft.emplace(Target, *Target.SnapshotProperty->ContainerPtrToValuePtr<FVector3>(Target.Object));
			else Draft.emplace(Target, &Before);
			std::string Error;
			FPropertyValueSnapshotPayload Proposed;
			if (!PrepareTypedValue(Target, Value, *Draft, Proposed, &Error)) return std::unexpected(std::move(Error));
			if (!Coordinates && Proposed == Before)
			{
				// A nested editor field can be omitted from snapshots. Its owner still needs
				// the proposal to translate a changed leaf into the authored representation.
				if (Target.Path.size() == 1) return false;
				FResolvedPropertyValue Live, Candidate;
				if (!ResolveBoundPath(Target.Object, Target, Live)
					|| !Draft->Resolve(Target, Candidate.Property, Candidate.Container, Candidate.ArrayIndex))
					return std::unexpected("The property edit target is unavailable.");
				if (ArePropertyValuesIdentical(Live.Property, Live.Container, Live.ArrayIndex,
					Candidate.Container, Candidate.ArrayIndex)) return false;
			}
			return WriteDraft(Target, *Draft, Flags, Before);
		}, !Coordinates);
		return Result ? FPropertyAccess::Success : FPropertyAccess::Fail;
	}
}
