#include "DObject/TransactionSerialization.h"
#include "Threading/RunnableThread.h"
#include "CoreGlobals.h"
#include "TransactionDiffPrivate.h"
#include "DObject/DefaultObjectGraph.h"

#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/NativeEnum.h"
#include "DObject/Package.h"
#include "DObject/Property.h"
#include "DObject/WeakObjectPtr.h"

namespace Durin
{
	namespace
	{
		auto AppendType(FArchive& Ar, const FArchiveLogicalTypeDescriptor& Type, uint32 Depth = 0) -> void
		{
			if (Depth > 64) { Ar.SetError("Transaction field type exceeds the schema depth limit."); return; }
			auto Kind = Type.Kind;
			auto Signed = Type.bSigned;
			auto Floating = Type.bFloating;
			auto Width = Type.BitWidth;
			auto Name = Type.QualifiedType;
			auto Version = Type.NativeFieldVersion;
			auto Dimension = Type.FixedArrayDimension;
			Ar << Kind << Signed << Floating << Width << Name << Version << Dimension;
			for (const auto& Child : {Type.ElementType, Type.KeyType, Type.ValueType})
			{
				bool Present = Child != nullptr;
				Ar << Present;
				if (Child) AppendType(Ar, *Child, Depth + 1);
			}
		}

		auto AppendProperty(FArchive& Ar, const FProperty& Property,
			std::unordered_set<const DStruct*>& Active, uint32 Depth = 0) -> void
		{
			if (Depth > 64) { Ar.SetError("Transaction property schema exceeds the depth limit."); return; }
			auto Name = Property.NamePrivate;
			auto Kind = Property.GetKind();
			auto Dimension = Property.GetArrayDim();
			auto Size = static_cast<uint64>(Property.GetElementSize());
			auto Flags = Property.GetPropertyFlags();
			Ar << Name << Kind << Dimension << Size << Flags;
			if (const auto* Referenced = Property.GetReferencedClass())
			{
				auto TypeName = Referenced->GetQualifiedName(); Ar << TypeName;
			}
			switch (Kind)
			{
			case DurinCodeGen::EPropertyGenFlags::Enum:
			{
				const auto& Enum = static_cast<const FEnumProperty&>(Property);
				auto TypeName = Enum.GetEnum() ? Enum.GetEnum()->GetQualifiedName() : FName();
				auto Underlying = Enum.GetUnderlyingType();
				Ar << TypeName << Underlying;
				break;
			}
			case DurinCodeGen::EPropertyGenFlags::Struct:
			{
				const auto* Struct = static_cast<const FStructProperty&>(Property).GetStruct();
				if (!Struct) { Ar.SetError("Transaction struct metadata is unavailable."); return; }
				auto TypeName = Struct->GetQualifiedName(); Ar << TypeName;
				bool Repeated = Active.contains(Struct); Ar << Repeated;
				if (!Repeated)
				{
					Active.insert(Struct);
					Struct->ForEachProperty([&](FProperty* Field) {
						if (Field && !Field->HasAnyPropertyFlags(EPropertyFlags::NonTransactional | EPropertyFlags::Deprecated))
							AppendProperty(Ar, *Field, Active, Depth + 1);
					}, EPropertyScope::DeclaredOnly);
					Active.erase(Struct);
				}
				break;
			}
			case DurinCodeGen::EPropertyGenFlags::Array:
			{
				const auto& Array = static_cast<const FArrayProperty&>(Property);
				if (!Array.HasCapability(EArrayOpsFlags::Count | EArrayOpsFlags::ConstTraversal
					| EArrayOpsFlags::DetachedStorage | EArrayOpsFlags::TransactionalCommit
					| EArrayOpsFlags::RandomAccess | EArrayOpsFlags::DefaultGrow | EArrayOpsFlags::CopyAssign))
				{ Ar.SetError("Transaction array requires reversible operations and parent baseline copying."); return; }
				if (auto* Inner = Array.GetInner()) AppendProperty(Ar, *Inner, Active, Depth + 1);
				else Ar.SetError("Transaction array element metadata is unavailable.");
				break;
			}
			case DurinCodeGen::EPropertyGenFlags::Map:
			{
				const auto& Map = static_cast<const FMapProperty&>(Property);
				if (!Map.HasCapability(EMapOpsFlags::Count | EMapOpsFlags::ConstTraversal
					| EMapOpsFlags::DetachedStorage | EMapOpsFlags::TransactionalCommit
					| EMapOpsFlags::Insert | EMapOpsFlags::Lookup))
				{ Ar.SetError("Transaction map requires reversible operations and parent baseline lookup."); return; }
				if (!Map.GetKeyProp() || !Map.GetValueProp()) Ar.SetError("Transaction map metadata is unavailable.");
				else { AppendProperty(Ar, *Map.GetKeyProp(), Active, Depth + 1); AppendProperty(Ar, *Map.GetValueProp(), Active, Depth + 1); }
				break;
			}
			default: break;
			}
		}

		// Shared field-selection and manifest bookkeeping for both archive directions.
		class FTransactionArchive : public FObjectArchive
		{
		public:
			FTransactionArchive(DObject& InObject, bool Loading, std::vector<FName>& InExcluded,
				FArchiveVersionContext Versions = {}, std::span<const FName> Properties = {})
				: FObjectArchive({Loading ? EArchiveDirection::Load : EArchiveDirection::Save,
					EArchivePurpose::Transaction, EArchiveCapability::RawBytes | EArchiveCapability::Position
					| EArchiveCapability::RemainingPayload | EArchiveCapability::CanonicalMapOrder
					| EArchiveCapability::ObjectReferences | EArchiveCapability::CustomVersions}, std::move(Versions))
				, Object(InObject), Excluded(InExcluded), SchemaWriter(Schema, EArchivePurpose::Transaction)
			{
				std::unordered_set<const DStruct*> Active;
				Object.GetClass()->ForEachProperty([&](FProperty* Property) {
					if (Property && (Properties.empty() || std::ranges::contains(Properties, Property->NamePrivate))
						&& !Property->HasAnyPropertyFlags(EPropertyFlags::NonTransactional | EPropertyFlags::Deprecated))
						AppendProperty(SchemaWriter, *Property, Active);
				});
				if (SchemaWriter.IsError()) SetError(SchemaWriter.GetError());
			}
			auto IsCurrentFieldAvailable() const -> bool override
			{ return Available.empty() || Available.back(); }
			auto GetStructBaseline() -> EArchiveStructBaseline override { return EArchiveStructBaseline::Parent; }
			FByteBuffer Schema;
			std::vector<FSerializedTaggedData> Fields;
		protected:
			auto OnEnterField(const FArchiveFieldView& Field) -> void override
			{
				if (Available.empty()) bOmittedRoot = std::ranges::contains(Excluded, Field.Name);
				auto Flags = Field.Property ? Field.Property->GetPropertyFlags() : Field.Native->PropertyFlags;
				const bool Include = IsCurrentFieldAvailable()
					&& !bOmittedRoot && !EnumHasAnyFlags(Flags, EPropertyFlags::NonTransactional | EPropertyFlags::Deprecated);
				if (Available.empty() && !bOmittedRoot)
				{
					auto Declaring = Field.DeclaringType;
					auto Name = Field.Name;
					const auto Descriptor = Field.MakeDescriptor();
					auto Dimension = Descriptor.ArrayDimension;
					SchemaWriter << Declaring << Name << Dimension << Flags;
					AppendType(SchemaWriter, Descriptor.LogicalType);
					Fields.push_back({Declaring, Name, Tell(), Tell(), false});
				}
				Available.push_back(Include);
			}
			auto OnLeaveValue(EPropertyVisitorSegmentKind Kind) -> void override
			{
				if (Kind != EPropertyVisitorSegmentKind::Field) return;
				if (Available.size() == 1 && !bOmittedRoot && !Fields.empty()) Fields.back().End = Tell();
				if (!Available.empty()) Available.pop_back();
			}
			auto OnReflectedPropertyValue(FProperty& Property, const void*, uint32) -> void override
			{
				if (Available.size() == 1 && !Fields.empty() && Fields.back().Name == Property.NamePrivate
					&& Object.GetClass()->FindPropertyByName(Property.NamePrivate) == &Property) Fields.back().bReflected = true;
			}
			auto OnResolvePropertySaveValue(FProperty& Property, const void* Container, uint32 Index,
				FArchivePropertySaveValue& Out) -> EArchivePropertySaveDisposition override
			{
				Out = {Container, Index};
				return Container == &Object && std::ranges::contains(Excluded, Property.NamePrivate)
					? EArchivePropertySaveDisposition::Omit : EArchivePropertySaveDisposition::LiveValue;
			}
			DObject& Object;
			std::vector<FName>& Excluded;
		private:
			FObjectMemoryWriter SchemaWriter;
			std::vector<bool> Available;
			bool bOmittedRoot = false;
		};
	}

	class FSerializedObjectDataWriter final : public FTransactionArchive
	{
	public:
		FSerializedObjectDataWriter(DObject& Object, FSerializedObject& InData, FByteBuffer& InBytes, FTransactionSerializationContext& Context, bool FrozenPolicy,
			const FDefaultObjectGraphMap* InGraph, std::span<const FName> Properties)
			: FTransactionArchive(Object, false, Context.ExcludedMembers, {}, Properties), Data(InData), Bytes(InBytes),
			References(Context.ReferenceOffsets), bFrozenPolicy(FrozenPolicy), Graph(InGraph), SelectedProperties(Properties) {}

		auto Tell() const -> uint64 override { return Bytes.size(); }
		auto SerializeRawBytes(FMutableByteView Value) -> void override
		{
			if (!IsError() && IsCurrentFieldAvailable()) Bytes.insert(Bytes.end(), Value.begin(), Value.end());
		}
		auto SerializeWeakObjectReference(FWeakObjectPtr& Value) -> void override
		{
			auto* Target = GDObjectArray.Resolve(Value.GetKey());
			SerializeObjectReference(Target);
		}
		auto SerializeObjectReference(DObject*& Value) -> void override
		{
			if (!IsCurrentFieldAvailable()) return;
			References.push_back(Tell());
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
		auto OnResolvePropertySaveValue(FProperty& Property, const void* Container, uint32 Index,
			FArchivePropertySaveValue& Out) -> EArchivePropertySaveDisposition override
		{
			if (Container == &Object && !SelectedProperties.empty() && !std::ranges::contains(SelectedProperties, Property.NamePrivate))
				return EArchivePropertySaveDisposition::Omit;
			const auto Policy = FTransactionArchive::OnResolvePropertySaveValue(Property, Container, Index, Out);
			if (Policy == EArchivePropertySaveDisposition::Omit || Container != &Object) return Policy;
			if (Property.GetKind() == DurinCodeGen::EPropertyGenFlags::Object)
				for (uint32 Element = 0; Element < Property.GetArrayDim(); ++Element)
					if (auto* Reference = static_cast<const FObjectProperty&>(Property).GetObjectPropertyValue(Container, Element);
						Reference && Reference->GetConstructionPurpose() == EObjectConstructionPurpose::Generated)
					{
						if (bFrozenPolicy) SetError("A captured transaction field acquired a construction-owned generated reference.");
						else Excluded.push_back(Property.NamePrivate);
						return EArchivePropertySaveDisposition::Omit;
					}

			return Policy;
		}
	private:
		FSerializedObject& Data;
		FByteBuffer& Bytes;
		std::vector<uint64>& References;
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
		FSerializedObjectDataReader(DObject& Object, const FDiffableObject& InState, std::vector<FName>& Excluded)
			: FTransactionArchive(Object, true, Excluded, InState.SerializationContext->Versions), State(InState) {}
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
			if (IsError() || !IsCurrentFieldAvailable()) return;
			if (Bytes.size() > GetRemainingPayloadBytes()) { SetError("Truncated transaction object state."); return; }
			if (!Bytes.empty()) std::memcpy(Bytes.data(), State.SerializedObject->SerializedData->data() + Offset, Bytes.size());
			Offset += Bytes.size();
		}
		auto SerializeObjectReference(DObject*& Value) -> void override
		{
			if (!IsCurrentFieldAvailable()) return;
			auto* Target = ReadReference(true);
			if (!IsError()) Value = Target;
		}
		auto SerializeWeakObjectReference(FWeakObjectPtr& Value) -> void override
		{
			if (!IsCurrentFieldAvailable()) return;
			auto* Target = ReadReference(false);
			if (!IsError()) Value = Target;
		}
	private:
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
					if (SnapshotProperties)
					{
						FStructuredArchive Structured(Writer.GetFormatter());
						auto Record = Structured.Open().EnterRecord();
						SerializeDObjectProperties(Record, Object);
					}
					else Writer.SerializeObject(Object);
				}
			}
			if (Writer.IsError()) return std::unexpected(std::string(Writer.GetError()));
			Context->Schema = std::move(Writer.Schema);
			Context->Versions = Writer.GetVersionContext();
			State.SerializationContext = std::move(Context);
			State.SerializedTaggedData = std::move(Writer.Fields);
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
		auto Excluded = Capture.SerializationContext->ExcludedMembers;
		FSerializedObjectDataReader Reader(Object, Capture, Excluded);
		Reader.RestoreMetadata();
		{ auto Scope = Reader.EnterObject(Object); if (!Reader.IsError()) Reader.SerializeObject(Object); }
		if (!Reader.IsError() && (Reader.GetRemainingPayloadBytes() != 0 || Reader.Schema != Capture.SerializationContext->Schema))
			Reader.SetError("Transaction object state did not consume its complete matching schema.");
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
		return Schema == Other.Schema && Versions.CustomVersions == Other.Versions.CustomVersions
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
			if (!Add(Data->SerializedData->capacity(), 1) || !Add(Context->Schema.capacity(), 1)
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
