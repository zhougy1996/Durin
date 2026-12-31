#include "DObject/TransactionSerialization.h"
#include "Serialization/BinaryArchiveFormatter.h"
#include "Threading/RunnableThread.h"
#include "CoreGlobals.h"
#include "TransactionDiffPrivate.h"
#include "DObject/DefaultObjectGraph.h"

#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/Property.h"
#include "DObject/WeakObjectPtr.h"

namespace Durin
{
	namespace
	{
		class FTransactionArchive : public FObjectArchive
		{
		public:
			FTransactionArchive(DObject& InObject, bool Loading, const std::vector<FName>& InExcluded,
				FArchiveVersionContext Versions = {})
				: FObjectArchive({Loading ? EArchiveDirection::Load : EArchiveDirection::Save,
					EArchivePurpose::Transaction, EArchiveCapability::RawBytes | EArchiveCapability::Position
					| EArchiveCapability::RemainingPayload | EArchiveCapability::CanonicalMapOrder | EArchiveCapability::CustomVersions}, std::move(Versions))
				, Object(InObject), Excluded(InExcluded) {}
			auto GetStructBaseline() -> EArchiveStructBaseline override { return EArchiveStructBaseline::Parent; }
		protected:
			auto OnEnterField(const FArchiveFieldView& Field) -> bool override
			{
				auto Flags = Field.Property ? Field.Property->GetPropertyFlags() : Field.Native->PropertyFlags;
				if (EnumHasAnyFlags(Flags, EPropertyFlags::NonTransactional | EPropertyFlags::Deprecated)) return false;
				if (GetSerializedPropertyChain().GetSegments().size() != 1) return true;
				if (std::ranges::contains(Excluded, Field.Name)) return false;
				const auto Descriptor = Field.MakeDescriptor();
				if (Field.Native && Descriptor.Type.IsEmpty())
				{
					SetError("Transaction native field has no type.");
					return false;
				}
				return EnterTopLevelField(Descriptor, Field.Property);
			}
			virtual auto EnterTopLevelField(const FArchiveFieldDescriptor& Descriptor, const FProperty* Property) -> bool = 0;
			auto OnResolvePropertySaveValue(FProperty& Property, const void* Container, uint32 Index,
				FArchivePropertySaveValue& Out) -> EArchivePropertySaveDisposition override
			{
				Out = {Container, Index};
				return Container == &Object && std::ranges::contains(Excluded, Property.NamePrivate)
					? EArchivePropertySaveDisposition::Omit : EArchivePropertySaveDisposition::LiveValue;
			}
			DObject& Object;
			const std::vector<FName>& Excluded;
		};
	}

	class FSerializedObjectDataWriter final : public FTransactionArchive
	{
	public:
		FSerializedObjectDataWriter(DObject& Object, FSerializedObject& InData, FByteBuffer& InBytes, FTransactionSerializationContext& InContext, bool FrozenPolicy,
			const FDefaultObjectGraphMap* InGraph, std::span<const FName> Properties)
			: FTransactionArchive(Object, false, InContext.ExcludedMembers), Data(InData), Bytes(InBytes),
			Context(InContext), bFrozenPolicy(FrozenPolicy), Graph(InGraph), SelectedProperties(Properties) {}

		std::vector<FSerializedTaggedData> TaggedData;

		auto Tell() const -> uint64 override { return Bytes.size(); }
		auto SerializeRawBytes(FMutableByteView Value) -> void override
		{
			if (!IsError()) Bytes.insert(Bytes.end(), Value.begin(), Value.end());
		}
		auto SerializeWeakObjectReference(FWeakObjectPtr& Value) -> void override
		{
			auto* Target = GDObjectArray.Resolve(Value.GetKey());
			SerializeObjectReference(Target);
		}
		auto SerializeObjectReference(DObject*& Value) -> void override
		{
			if (IsError()) return;
			Context.ReferenceOffsets.push_back(Tell());
			const auto* Instance = Graph ? Graph->FindInstance(Value) : nullptr;
			FPersistentObjectRef Reference(Instance ? const_cast<DObject*>(Instance) : Value);
			auto& Table = Data.ReferencedObjects;
			int32 Index = -1;
			if (!Reference.IsNull())
			{
				auto Found = std::ranges::find(Table, Reference.GetKey(), &FPersistentObjectRef::GetKey);
				if (Found - Table.begin() > std::numeric_limits<int32>::max()) { SetError("Transaction reference table overflow."); return; }
				Index = static_cast<int32>(Found - Table.begin());
				if (Found == Table.end()) Table.push_back(std::move(Reference));
			}
			*this << Index;
		}
	protected:
		auto EnterTopLevelField(const FArchiveFieldDescriptor& Descriptor, const FProperty* Property) -> bool override
		{
			Context.Fields.push_back(Descriptor);
			const bool bReflected = Property && Object.GetClass()->FindPropertyByName(Descriptor.Name) == Property;
			TaggedData.push_back({Descriptor.DeclaringType, Descriptor.Name, Tell(), Tell(), bReflected});
			return true;
		}
		auto OnLeaveValue(EPropertyVisitorSegmentKind Kind) -> void override
		{
			if (Kind == EPropertyVisitorSegmentKind::Field && GetSerializedPropertyChain().GetSegments().size() == 1)
				TaggedData.back().End = Tell();
		}
		auto OnResolvePropertySaveValue(FProperty& Property, const void* Container, uint32 Index,
			FArchivePropertySaveValue& Out) -> EArchivePropertySaveDisposition override
		{
			if (Container == &Object && !SelectedProperties.empty() && !std::ranges::contains(SelectedProperties, Property.NamePrivate))
				return EArchivePropertySaveDisposition::Omit;
			const auto Policy = FTransactionArchive::OnResolvePropertySaveValue(Property, Container, Index, Out);
			if (Policy == EArchivePropertySaveDisposition::Omit || Container != &Object) return Policy;
			if (const auto* ObjectField = CastField<FObjectProperty>(&Property))
				for (uint32 Element = 0; Element < Property.GetArrayDim(); ++Element)
					if (auto* Reference = ObjectField->GetObjectPropertyValue(Container, Element);
						Reference && Reference->GetConstructionPurpose() == EObjectConstructionPurpose::Generated)
					{
						if (bFrozenPolicy) SetError("A captured transaction field acquired a construction-owned generated reference.");
						else Context.ExcludedMembers.push_back(Property.NamePrivate);
						return EArchivePropertySaveDisposition::Omit;
					}

			return Policy;
		}
	private:
		FSerializedObject& Data;
		FByteBuffer& Bytes;
		FTransactionSerializationContext& Context;
		bool bFrozenPolicy;
		const FDefaultObjectGraphMap* Graph;
		std::span<const FName> SelectedProperties;
	};

	static auto ResolveTransactionOuter(const DObject& Object, const FPersistentObjectRef& Reference)
		-> std::expected<DObject*, std::string>
	{
		auto* Outer = Reference.Get();
		if (!Outer && (!Reference.IsNull() || Object.GetOuter()))
			return std::unexpected("Transaction object Outer no longer resolves.");
		if (Outer != Object.GetOuter())
			for (auto* Parent = Outer; Parent; Parent = Parent->GetOuter())
				if (Parent == &Object) return std::unexpected("Transaction object Outer would create a cycle.");
		return Outer;
	}

	class FSerializedObjectDataReader final : public FTransactionArchive
	{
	public:
		FSerializedObjectDataReader(DObject& Object, const FDiffableObject& InState)
			: FTransactionArchive(Object, true, InState.SerializationContext->ExcludedMembers, InState.SerializationContext->Versions)
			, State(InState), RemainingFields(InState.SerializationContext->Fields) {}
		auto IsComplete() const -> bool { return RemainingFields.empty() && GetRemainingPayloadBytes() == 0; }
		auto RestoreMetadata() -> void
		{
			const auto& Info = State.ObjectInfo;
			if (Info.Target.GetReferenceType() == FPersistentObjectRef::EReferenceType::SubObject || Object.IsTemplateObject())
			{
				Object.SetTransient(Info.WasTransient());
				return;
			}
			auto Outer = ResolveTransactionOuter(Object, Info.Outer);
			if (!Outer) throw std::runtime_error(Outer.error());
			Object.RestoreTransactionMetadata(Info.Identity.OriginalName, *Outer, Info.WasTransient());
		}
		auto Tell() const -> uint64 override { return Offset; }
		auto GetRemainingPayloadBytes() const -> uint64 override { return State.SerializedObject->SerializedData->size() - Offset; }
		auto SerializeRawBytes(FMutableByteView Bytes) -> void override
		{
			if (IsError()) return;
			if (Bytes.size() > GetRemainingPayloadBytes()) { SetError("Truncated transaction object state."); return; }
			if (!Bytes.empty()) std::memcpy(Bytes.data(), State.SerializedObject->SerializedData->data() + Offset, Bytes.size());
			Offset += Bytes.size();
		}
		auto SerializeObjectReference(DObject*& Value) -> void override
		{
			if (IsError()) return;
			auto* Target = ReadReference(true);
			if (!IsError()) Value = Target;
		}
		auto SerializeWeakObjectReference(FWeakObjectPtr& Value) -> void override
		{
			if (IsError()) return;
			auto* Target = ReadReference(false);
			if (!IsError()) Value = Target;
		}
	private:
		auto EnterTopLevelField(const FArchiveFieldDescriptor& Descriptor, const FProperty*) -> bool override
		{
			if (RemainingFields.empty() || RemainingFields.front() != Descriptor)
			{
				SetError("Transaction field does not match the captured descriptor.");
				return false;
			}
			RemainingFields = RemainingFields.subspan(1);
			return true;
		}
		auto ReadReference(bool bRequireLiveTarget) -> DObject*
		{
			int32 Index = -1;
			*this << Index;
			if (IsError() || Index == -1) return nullptr;
			const auto& Table = State.SerializedObject->ReferencedObjects;
			if (Index < 0 || static_cast<size_t>(Index) >= Table.size())
			{
				SetError("Invalid transaction reference index.");
				return nullptr;
			}
			auto* Target = Table[Index].Get();
			if (bRequireLiveTarget && Target != &Object && !IsValid(Target))
				SetError("A transaction hard reference no longer resolves.");
			return Target;
		}
		const FDiffableObject& State;
		std::span<const FArchiveFieldDescriptor> RemainingFields;
		uint64 Offset = 0;
	};

	static auto CaptureSerializedObjectImpl(DObject& Object, const FDiffableObject* CapturePolicy,
		const FDefaultObjectGraphMap* Graph = nullptr, std::span<const FName> ExcludedMembers = {},
		std::optional<std::span<const FName>> SnapshotProperties = {}) -> std::expected<FDiffableObject, std::string>
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (!Graph && !CanTransactObject(Object) && !(CapturePolicy && CapturePolicy->ObjectInfo.Target.Get() == &Object && Object.IsGarbage()))
			return std::unexpected("Transaction capture requires a live object or a transactional published default graph.");
		if (CapturePolicy && (!CapturePolicy->SerializedObject || !CapturePolicy->SerializationContext || CapturePolicy->ObjectInfo.Target.Get() != &Object))
			return std::unexpected("Transaction capture policy belongs to a different object.");
		// Lazily declared intrinsic classes can be pending after object construction.
		// Complete their registration before recording a generation-checked identity.
		DObjectForceRegistration(Object.GetClass());
		if (!IsValid(Object.GetClass())) return std::unexpected("Transaction class metadata is unavailable.");
		FDiffableObject State;
		auto Bytes = std::make_shared<FByteBuffer>();
		auto& Data = State.SerializedObject.emplace(Bytes);
		auto Context = std::make_shared<FTransactionSerializationContext>();
		State.ObjectInfo.Target = FPersistentObjectRef(&Object);
		State.ObjectInfo.Class = FPersistentObjectRef(Object.GetClass());
		State.ObjectInfo.Outer = FPersistentObjectRef(Object.GetOuter());
		State.ObjectInfo.Package = FPersistentObjectRef(Object.GetPackage());
		State.ObjectInfo.Identity = CaptureTransactionObjectIdentity(Object); State.ObjectInfo.OriginalFlags = Object.GetObjectFlags();
		State.ObjectInfo.bIsPendingKill = Object.IsGarbage();
		if (CapturePolicy) Context->ExcludedMembers = CapturePolicy->SerializationContext->ExcludedMembers;
		else Context->ExcludedMembers.assign(ExcludedMembers.begin(), ExcludedMembers.end());
		try
		{
			FSerializedObjectDataWriter Writer(Object, Data, *Bytes, *Context, CapturePolicy != nullptr, Graph,
				SnapshotProperties.value_or(std::span<const FName>{}));
			{
				auto Scope = Writer.EnterObject(Object);
				if (!Writer.IsError())
				{
					FBinaryArchiveFormatter Formatter(Writer);
					if (SnapshotProperties)
					{
						FStructuredArchive Structured(Formatter);
						auto Record = Structured.Open().EnterRecord();
						SerializeDObjectProperties(Record, Object);
					}
					else SerializeObject(Formatter, Object);
				}
			}
			if (Writer.IsError()) return std::unexpected(std::string(Writer.GetError()));
			Context->Versions = Writer.GetVersionContext();
			State.SerializationContext = std::move(Context);
			State.SerializedTaggedData = std::move(Writer.TaggedData);
		}
		catch (const std::exception& Error) { return std::unexpected(std::format("Transaction serialization capture threw: {}", Error.what())); }
		catch (...) { return std::unexpected("Transaction serialization capture threw an unknown exception."); }
		return State;
	}

	auto CaptureSerializedObject(DObject& Object, const FDiffableObject* CapturePolicy)
		-> std::expected<FDiffableObject, std::string>
	{ return CaptureSerializedObjectImpl(Object, CapturePolicy); }

	auto DiffUtil::CapturePropertySnapshot(DObject& Object, const FDiffableObject& Baseline, std::span<const FName> Properties)
		-> std::expected<FDiffableObject, std::string>
	{ return CaptureSerializedObjectImpl(Object, &Baseline, nullptr, {}, Properties); }

	auto DiffUtil::GetArchetypeDiffableObject(const FDiffableObject& Restored, const DObject* Object) -> std::expected<FDiffableObject, std::string>
	{
		if (!Object) return std::unexpected("Resurrection diff target is unavailable.");
		std::vector<const DObject*> Roots;
		for (auto* Root = Object; Root && !Cast<DPackage>(Root); Root = Root->GetOuter())
			Roots.push_back(Root);
		FDefaultObjectGraphMap Graph;
		const DObject* Template = Object->GetClass()->GetDefaultObject();
		for (const auto* Root : Roots | std::views::reverse)
		{
			if (const auto* Default = Root->GetClass()->GetDefaultObject(); Default && Graph.Build(Default, Root))
				if (const auto* Match = Graph.FindTemplate(Object)) { Template = Match; break; }
		}

		FDiffableObject Baseline;
		if (Template)
		{
			// The saving archive takes a mutable object even for read-only observations.
			return CaptureSerializedObjectImpl(*const_cast<DObject*>(Template), nullptr, &Graph,
				Restored.SerializationContext->ExcludedMembers);
		}
		Baseline.SerializedObject.emplace();
		return Baseline;
	}

	static auto ValidateLoadTarget(DObject& Object, const FDiffableObject& Capture) -> FTransactionCaptureResult
	{
		if (!Capture.SerializedObject || !Capture.SerializedObject->SerializedData || !Capture.SerializationContext) return std::unexpected("Transaction capture is incomplete.");
		if (Capture.ObjectInfo.Target.Get() != &Object) return std::unexpected("Transaction object identity is no longer available.");
		if (Capture.ObjectInfo.Class.Resolve() != Object.GetClass()) return std::unexpected("Transaction object class is no longer compatible.");
		if (!Object.IsGarbage() && !CanTransactObject(Object)) return std::unexpected("Transaction object is no longer admitted.");
		if (Object.IsTemplateObject() && Capture.ObjectInfo.WasTransient() != Object.HasAnyObjectFlags(EObjectFlags::Transient))
			return std::unexpected("Template transactions cannot change construction flags.");
		return {};
	}

	auto LoadSerializedObject(DObject& Object, const FDiffableObject& Capture) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (auto Result = ValidateLoadTarget(Object, Capture); !Result) throw std::runtime_error(Result.error());
		FSerializedObjectDataReader Reader(Object, Capture);
		Reader.RestoreMetadata();
		{
			auto Scope = Reader.EnterObject(Object);
			FBinaryArchiveFormatter Formatter(Reader);
			SerializeObject(Formatter, Object);
		}
		if (!Reader.IsError() && !Reader.IsComplete())
			Reader.SetError("Transaction replay left unread fields or payload bytes.");
		if (Reader.IsError()) throw std::runtime_error(std::string(Reader.GetError()));
	}

	auto FSerializedObject::operator==(const FSerializedObject& Other) const -> bool
	{
		return (SerializedData == Other.SerializedData || *SerializedData == *Other.SerializedData)
			&& std::ranges::equal(ReferencedObjects, Other.ReferencedObjects, [](const auto& A, const auto& B) {
				return A.GetKey() == B.GetKey() && A == B;
			});
	}

	auto FSerializedObject::AddReferencedObjects(FReferenceCollector& Collector) -> void
	{
		for (auto& Reference : ReferencedObjects) Reference.AddReferencedObjects(Collector);
	}

	auto FSerializedObjectInfo::AddReferencedObjects(FReferenceCollector& Collector) -> void
	{
		Target.AddReferencedObjects(Collector); Class.AddReferencedObjects(Collector);
		Outer.AddReferencedObjects(Collector); Package.AddReferencedObjects(Collector);
	}

	auto FTransactionSerializationContext::IsCompatibleWith(const FTransactionSerializationContext& Other) const -> bool
	{
		return Fields == Other.Fields && Versions.CustomVersions == Other.Versions.CustomVersions
			&& std::ranges::equal(Versions.Formats, Other.Versions.Formats, [](const auto& Left, const auto& Right) {
				return Left.Format == Right.Format && Left.Version == Right.Version;
			});
	}

	namespace
	{
		auto TryGetSerializedAllocationSize(const FSerializedObject* Data, const FSerializedObjectInfo& Info,
			const FTransactionSerializationContext* Context, size_t& OutBytes) -> bool
		{
			if (!Data || !Context) return false;
			size_t Total = 0;
			auto Add = [&](size_t Count, size_t Size) {
				if (Count > std::numeric_limits<size_t>::max() / Size) return false;
				const auto Bytes = Count * Size;
				if (Total > std::numeric_limits<size_t>::max() - Bytes) return false;
				Total += Bytes; return true;
			};
			if (!Add(Info.Identity.OriginalOuterPath.capacity(), 1)
				|| !Add(Info.Identity.OriginalClassPath.capacity(), 1)
				|| !Add(Info.Identity.OriginalPackagePath.capacity(), 1)) return false;
			if (!Add(Data->SerializedData->capacity(), 1)
				|| !Add(Context->Fields.capacity(), sizeof(FArchiveFieldDescriptor))
				|| !Add(Data->ReferencedObjects.capacity(), sizeof(FPersistentObjectRef))
				|| !Add(Context->ExcludedMembers.capacity(), sizeof(FName))
				|| !Add(Context->ReferenceOffsets.capacity(), sizeof(uint64))
				|| !Add(Context->Versions.Formats.capacity(), sizeof(FArchiveFormatVersion))
				|| !Add(Context->Versions.CustomVersions.capacity(), sizeof(FArchiveCustomVersion))) return false;
			for (const auto* Reference : {&Info.Target, &Info.Class, &Info.Outer, &Info.Package})
				if (!Add(Reference->GetAllocatedSize(), 1)) return false;
			for (const auto& Reference : Data->ReferencedObjects)
				if (!Add(Reference.GetAllocatedSize(), 1)) return false;
			OutBytes = Total; return true;
		}
	}

	auto FDiffableObject::TryGetAllocatedSize(size_t& OutBytes) const -> bool
	{
		size_t Total = 0;
		if (!TryGetSerializedAllocationSize(SerializedObject ? &*SerializedObject : nullptr, ObjectInfo, SerializationContext.get(), Total)
			|| SerializedTaggedData.capacity() > (std::numeric_limits<size_t>::max() - Total) / sizeof(FSerializedTaggedData)) return false;
		OutBytes = Total + SerializedTaggedData.capacity() * sizeof(FSerializedTaggedData);
		return true;
	}
}
