#include "DObject/PackageCapture.h"
#include "DObject/PackageContainer.h"
#include "PackageDefaults.h"
#include "PropertyIdentityPrivate.h"
#include "DObject/OverridableManager.h"
#include "DObject/DurinPropertyTypes.h"
#include "ArchiveFields.h"
#include "NumericArray.h"
#include "DObject/PackageBulkStorage.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/Package.h"
#include "DObject/WeakObjectPtr.h"
#include "CoreGlobals.h"
#include "Serialization/BinaryFormat.h"
#include "Threading/RunnableThread.h"

namespace Durin::PackagePrivate
{
	// Retain the identity of every discovered object, including filtered subtrees.
	// An unrelated package or lazy default construction can advance the array revision.
	class FCaptureGraph
	{
	public:
		explicit FCaptureGraph(DPackage& InPackage) : Package(InPackage), Path(InPackage.GetPackagePathIdentity())
		{
			Discover();
		}

		auto StillPresent(size_t Index) const -> bool
		{
			const auto& Original = Frozen[Index];
			const auto* Slot = GDObjectArray.FindSlot(Original.Key);
			return Slot && Slot->Object == Objects[Index] && !Slot->Object->IsGarbage()
				&& Slot->Object->GetOuter() == Original.Outer && Slot->Object->GetFName() == Original.Name;
		}

		auto FinishPreSave() -> bool
		{
			if (Package.GetPackagePathIdentity() != Path || !Package.IsFullyLoaded()) return false;
			if (Revision == FRevision{}) return true;
			for (size_t I = 0; I < Objects.size(); ++I)
				if (!StillPresent(I)) return false;
			// PreSave may add children or roots. Never recursively route hooks to them.
			auto Original = std::move(Objects);
			Discover();
			return std::ranges::all_of(Original, [&](auto* Object) { return ObjectIds.contains(Object); });
		}

		auto IsUnchanged() -> bool
		{
			if (Package.GetPackagePathIdentity() != Path) return false;
			const FRevision Current;
			if (Revision == Current) return true;
			size_t Index = 0;
			if (!Visit([&](DObject* Object) {
				if (Index == Frozen.size()) return false;
				const auto& Original = Frozen[Index++];
				return FObjectKey(Object) == Original.Key && Object->GetOuter() == Original.Outer
					&& Object->GetFName() == Original.Name;
			}) || Index != Frozen.size()) return false;
			Revision = Current;
			return true;
		}

		auto Filter(auto Keep) -> bool
		{
			size_t Write = 0;
			const size_t Count = Objects.size();
			for (size_t Read = 0; Read < Count; ++Read)
			{
				auto* Object = Objects[Read];
				if (!Keep(Object, Read))
				{
					ObjectIds.erase(Object);
					continue;
				}
				if (Write != Read)
				{
					Objects[Write] = Object;
					ObjectIds.at(Object) = Write + 1;
				}
				++Write;
			}
			Objects.resize(Write);
			return Write != Count;
		}

		DPackage& Package;
		std::vector<DObject*> Objects;
		std::unordered_map<const DObject*, uint64> ObjectIds;

	private:
		struct FRevision
		{
			uint64 Membership = GDObjectArray.GetRevision();
			uint64 Names = GDObjectArray.GetNameRevision();
			uint64 Reachability = GDObjectArray.ReachabilityEpoch;
			auto operator==(const FRevision&) const -> bool = default;
		} Revision;
		struct FIdentity { FObjectKey Key; DObject* Outer; FName Name; };
		std::vector<FIdentity> Frozen;
		FPackagePath Path;

		auto Discover() -> void
		{
			Revision = {};
			Objects.clear();
			Frozen.clear();
			ObjectIds.clear();
			Visit([&](DObject* Object) {
				Objects.push_back(Object);
				Frozen.push_back({FObjectKey(Object), Object->GetOuter(), Object->GetFName()});
				ObjectIds.emplace(Object, Objects.size());
				return true;
			});
		}

		// No user code runs while the traversal borrows Outer buckets. Preserve
		// pre-order and skip the entire subtree of a hidden or template object.
		auto Visit(auto Visitor) const -> bool
		{
			std::vector<std::span<DObject* const>> Stack;
			if (auto Roots = Package.GetTopLevelAssets(); !Roots.empty()) Stack.push_back(Roots);
			while (!Stack.empty())
			{
				auto& Siblings = Stack.back();
				auto* Object = Siblings.front();
				Siblings = Siblings.subspan(1);
				if (Siblings.empty()) Stack.pop_back();
				if (Object->IsTemplateObject() || Object->IsGarbage()) continue;
				if (!Visitor(Object)) return false;
				if (auto Children = GDObjectArray.ChildrenOf(Object); !Children.empty()) Stack.push_back(Children);
			}
			return true;
		}
	};

	namespace
	{
		constexpr uint64 MaximumPackageStringBytes = 1024 * 1024;
		constexpr uint64 PackageBulkDataMaximumSegmentBytes = ObjectPackage::DastMaximumBulkBytes;

		auto IsTransientObjectGraph(const DObject* Object) -> bool
		{
			for (const DObject* Outer = Object; Outer; Outer = Outer->GetOuter())
				if (Outer->HasAnyObjectFlags(EObjectFlags::Transient)) return true;
			return false;
		}

		auto LogicalRoot(const DObject* Object, const FExternalPackageRoots& Roots) -> const DObject*
		{
			const auto* Package = Object->GetPackage();
			if (!Package || Object == Package) return nullptr;
			while (Object->GetOuter() != Package) Object = Object->GetOuter();
			const auto It = Roots.find(FObjectKey(Object));
			return It == Roots.end() ? Object : It->second.ResolveObjectPtr();
		}

		struct FHarvestedObject
		{
			EObjectFlags ObjectFlags = EObjectFlags::NoFlags;
			uint64 Id = 0;
			uint64 OuterId = 0;
			size_t ReferenceEnd = 0;
			std::string ClassName;
			std::string ObjectName;
			size_t ScopeEnd = 0;
			auto operator==(const FHarvestedObject&) const -> bool = default;
		};

		using K = FArchiveLogicalTypeDescriptor::EKind;

		// A skipped reflected field advances the flat schema in constant time.
		struct FSchemaPosition
		{
			size_t Fields = 0;
			size_t Scopes = 0;
			size_t Counts = 0;
			size_t NativeKeys = 0;
			size_t Maps = 0;
		};

		struct FSubtree
		{
			bool Required = false;
			bool HardReference = false;
			bool Bulk = false;
		};

		// Reflection pins the property type for a save. Native declarations
		// belong to individual Serialize calls and still require full comparison.
		struct FFieldDeclaration
		{
			explicit FFieldDeclaration(const FArchiveFieldView& Field)
				: Descriptor(Field.MakeDescriptor()), Property(Field.Property) {}

			FArchiveFieldDescriptor Descriptor;
			const FProperty* Property;
			ObjectPackage::FPropertyTypeName LinkerType;

			auto Matches(const FArchiveFieldView& Field) const -> bool
			{
				if (Property != Field.Property) return false;
				if (!Property) return Private::DescriptorEquivalent(Descriptor, *Field.Native);
				return Descriptor.Name.Equals(Field.Name, ENameCase::CaseSensitive)
					&& Descriptor.DeclaringType.Equals(Field.DeclaringType, ENameCase::CaseSensitive)
					&& Descriptor.ArrayDimension == Property->GetArrayDim()
					&& Descriptor.PropertyFlags == Property->GetPropertyFlags();
			}
		};

		struct FHarvestedField
		{
			FFieldDeclaration& Declaration;
			size_t Parent;
			// Only composite values need a jump past children or container counts.
			size_t EndIndex = 0;
			FSubtree Subtree;
		};

		struct FNativeMapKey
		{
			size_t KeyScope;
			size_t End;
		};

		// Only named scopes, container lengths and canonical keys survive harvest.
		// In particular, scalar array elements have no individual records.
		struct FPackageHarvest
		{
			bool bDelta = false;
			std::vector<FCustomVersion> CustomVersions;
			std::vector<FHarvestedObject> Objects;
			std::vector<FPackagePath> Dependencies;
			std::vector<FSoftObjectPath> HardReferenceTargets;
			std::vector<FPackageBulkStorageDescriptor> BulkFields;
			std::vector<uint64> InternalReferences;
			std::unordered_map<const FProperty*, FFieldDeclaration> Reflected;
			std::deque<FFieldDeclaration> LocalDeclarations;
			std::deque<FHarvestedField> Fields;
			std::vector<FSchemaPosition> CompositeEnds;
			std::vector<uint32> Counts;
			std::vector<FNativeMapKey> NativeMapKeys;
			std::deque<Private::FCanonicalMapKeys> MapOrders;
			FByteBuffer NativeTokens;

			auto Declare(const FArchiveFieldView& Field) -> FFieldDeclaration&
			{
				if (Field.Property)
				{
					auto [It, Added] = Reflected.try_emplace(Field.Property, Field);
					// Ownerless properties can be serialized with different fallback owners.
					if (Added || It->second.Matches(Field)) return It->second;
				}
				return LocalDeclarations.emplace_back(Field);
			}
		};

		struct FExportWriter
		{
			ObjectPackage::FLinkerTables& Linker;
			std::span<const uint64> ExportIds;
		};

		auto ResolveFieldProperty(const FArchiveFieldView& Field) -> FProperty*
		{
			if (Field.Property || Field.Name.IsNone()) return Field.Property;
			DStructBase* Owner = FindClassByQualifiedName(Field.DeclaringType);
			if (!Owner) Owner = FindStructByQualifiedName(Field.DeclaringType);
			return Owner ? Owner->FindPropertyByName(Field.Name, EPropertyScope::DeclaredOnly) : nullptr;
		}

		auto AdaptLinkerType(const FArchiveLogicalTypeDescriptor& Input,
			ObjectPackage::FPropertyTypeName& OutType, FPackageCaptureError& OutError) -> bool
		{
			using O = ObjectPackage::EValueKind;
			O Kind{};
			std::string Name;
			uint64 Parameter = 0;
			std::array<ObjectPackage::FPropertyTypeName, 2> Children;
			size_t Count = 0;
			switch (Input.Kind)
			{
			case K::Scalar:
				if (Input.bFloating) Kind = Input.BitWidth == 32 ? O::F32 : O::F64;
				else if (Input.bSigned) Kind = Input.BitWidth == 8 ? O::I8
					: Input.BitWidth == 16 ? O::I16 : Input.BitWidth == 32 ? O::I32 : O::I64;
				else Kind = Input.BitWidth == 8 ? O::U8
					: Input.BitWidth == 16 ? O::U16 : Input.BitWidth == 32 ? O::U32 : O::U64;
				break;
			case K::Enum:
				Kind = O::Enum;
				Name = Input.QualifiedType.ToString();
				Parameter = Input.bSigned
					? static_cast<uint64>(Input.BitWidth == 8 ? O::I8
						: Input.BitWidth == 16 ? O::I16 : Input.BitWidth == 32 ? O::I32 : O::I64)
					: static_cast<uint64>(Input.BitWidth == 8 ? O::U8
					: Input.BitWidth == 16 ? O::U16 : Input.BitWidth == 32 ? O::U32 : O::U64);
				break;
			case K::String: Kind = O::String; break;
			case K::Name: Kind = O::Name; break;
			case K::Guid: Kind = O::Guid; break;
			case K::Bytes: Kind = O::Bytes; break;
			case K::BulkData: Kind = O::BulkData; break;
			case K::Object:
			case K::WeakObject:
				Kind = O::HardReference; Name = Input.QualifiedType.ToString(); break;
			case K::SoftObject:
				Kind = O::SoftReference; Name = Input.QualifiedType.ToString(); break;
			case K::Struct:
				Kind = O::Struct;
				Parameter = Input.NativeFieldVersion;
				Name = Input.QualifiedType.ToString();
				break;
			case K::Array: case K::FixedArray:
			{
				if (!Input.ElementType) { OutError = {.Reason = EPackageCaptureReason::MissingChildType}; return false; }
				if (!AdaptLinkerType(*Input.ElementType, Children[0], OutError)) return false;
				Kind = Input.Kind == K::Array ? O::Array : O::FixedArray;
				Parameter = Input.Kind == K::FixedArray ? Input.FixedArrayDimension : 0;
				Count = 1;
				break;
			}
			case K::Map:
			{
				if (!Input.KeyType || !Input.ValueType) { OutError = {.Reason = EPackageCaptureReason::MissingChildType}; return false; }
				if (!AdaptLinkerType(*Input.KeyType, Children[0], OutError)
					|| !AdaptLinkerType(*Input.ValueType, Children[1], OutError)) return false;
				Kind = O::Map;
				Count = 2;
				break;
			}
			}
			OutType = ObjectPackage::FPropertyTypeName::TryIntern(Kind, Name, Parameter, std::span(Children).first(Count));
			if (!OutType.IsEmpty()) return true;
			OutError = {.Reason = EPackageCaptureReason::InvalidFieldType};
			return false;
		}

		// Shared serializer protocol. The harvest owns the schema, the writer
		// targets detached linker values directly, including nested containers.
		class FPackageArchive final : public FObjectArchive, public Private::IContainerCapture
		{
			enum class EEmission : uint8 { Explicit, Forced, IfNonempty, VerifyOnly };

			struct FFieldSave
			{
				const void* Defaults = nullptr;
				EEmission Emission = EEmission::Explicit;
				bool RelativeElements = false;
				bool OverriddenChildren = false;
			};

			struct FScope
			{
				const FArchiveLogicalTypeDescriptor& Type;
				size_t Id;
				size_t PathLength;
				FHarvestedField* Field = nullptr;
				ObjectPackage::FSerializedValue* Output = nullptr;
				FFieldSave Save;
				ObjectPackage::FPropertyTypeName LinkerType;
				ObjectPackage::FContainerLayout Layout;
				FMutableByteView PackedTarget;
				FSubtree Subtree;
				// Position within this value (element slot, text byte or GUID word).
				size_t Cursor = 0;
				std::optional<uint64> Expected;
				bool bAssigned = false;
			};

		public:
			FPackageArchive(const FCaptureGraph& InGraph, const FPackageCaptureOptions& InOptions,
				FPackageHarvest& InHarvest, FExportWriter* InWriter)
				: FObjectArchive(MakeArchiveState(InOptions, InWriter != nullptr), FArchiveVersionContext{
					std::vector<FArchiveFormatVersion>{FArchiveFormatVersion{FName("DAST"), ObjectPackage::DastFormatVersion}}, {}})
				, Graph(InGraph), Options(InOptions), Harvest(InHarvest), Writer(InWriter)
			{
				if (Writer) SeenImports.resize(Harvest.HardReferenceTargets.size());
				else Harvest.Objects.reserve(Graph.Objects.size());
				EnableCapabilities(EArchiveCapability::StructuredFields | EArchiveCapability::RawBytes
					| EArchiveCapability::CanonicalMapOrder | EArchiveCapability::ObjectReferences
					| EArchiveCapability::SoftObjectReferences | EArchiveCapability::MultiPassDiscovery);
			}

			FPackageCaptureError CaptureFailure;
			auto FailCapture(EPackageCaptureReason Reason, EArchiveFailureCode Code) -> void
			{
				if (IsError()) return;
				CaptureFailure.Reason = Reason;
				CaptureFailure.ArchiveCode = Code;
				if (CurrentDObject && CaptureFailure.ObjectPath.empty()) CaptureFailure.ObjectPath = CurrentDObject->GetObjectPath();
				if (CaptureFailure.Route.empty())
					for (const auto& Scope : Stack)
						if (Scope.Field) CaptureFailure.Route.push_back(Scope.Field->Declaration.Descriptor.Name.ToString());
				if (CaptureFailure.FieldName.empty() && !CaptureFailure.Route.empty())
					CaptureFailure.FieldName = CaptureFailure.Route.front();
				Fail(Code, ToString(CaptureFailure));
			}

			auto Finish() -> bool
			{
				auto Versions = GetVersionContext().CustomVersions;
				std::ranges::sort(Versions);
				if (Writer)
					return Position.Fields == Harvest.Fields.size() && Position.Counts == Harvest.Counts.size()
						&& Position.Maps == Harvest.MapOrders.size()
						&& Position.NativeKeys == Harvest.NativeMapKeys.size() && ReferenceIndex == Harvest.InternalReferences.size()
						&& BulkIndex == Harvest.BulkFields.size() && Versions == Harvest.CustomVersions
						&& std::ranges::find(SeenImports, uint8(0)) == SeenImports.end();

				Harvest.CustomVersions = std::move(Versions);
				Harvest.Dependencies.assign(Dependencies.begin(), Dependencies.end());
				std::ranges::sort(Harvest.Dependencies, {}, [](const FPackagePath& Path) {
					return Path.GetView();
				});
				Harvest.HardReferenceTargets.assign(HardReferenceTargets.begin(), HardReferenceTargets.end());
				std::ranges::sort(Harvest.HardReferenceTargets);
				return true;
			}

			auto PrepareMap(const FMapProperty& Property, Private::FCanonicalMapEntries& Map)
				-> const Private::FCanonicalMapKeys* override
			{
				if (SuppressedDepth || !Assign(K::Map)) return nullptr;
				const size_t Index = Position.Maps++;
				const Private::FCanonicalMapKeys* Keys = nullptr;
				if (!Writer)
				{
					if (!Private::BuildUniqueMapKeys(*this, Map)) return nullptr;
					Keys = &Harvest.MapOrders.emplace_back(std::move(Map.Keys));
				}
				else
				{
					if (Index < Harvest.MapOrders.size()) Keys = Map.MatchKeys(Harvest.MapOrders[Index]);
					if (!Keys && !Map.Error) Mutation();
				}
				const auto& Key = *Property.GetKeyProp();
				const auto& Value = *Property.GetValueProp();
				if (!Keys || Keys->Order.empty() || std::endian::native != std::endian::little
					|| !Private::HasDirectNumericLayout(Key) || !Private::HasDirectNumericLayout(Value))
					return Keys;

				auto& Scope = Stack.back();
				const auto* KeyType = Scope.Type.KeyType.get();
				const auto* ValueType = Scope.Type.ValueType.get();
				const size_t KeySize = Key.GetElementSize();
				const size_t ValueSize = Value.GetElementSize();
				if (!KeyType || !ValueType || KeyType->Kind != K::Scalar || ValueType->Kind != K::Scalar
					|| KeyType->BitWidth != KeySize * 8 || ValueType->BitWidth != ValueSize * 8
					|| Scope.Expected != Keys->Order.size() * 2)
				{
					InvalidValue();
					return nullptr;
				}

				if (auto* Out = BeginNumericPayload(Scope, Keys->Order.size() * (KeySize + ValueSize)))
				{
					for (const auto& Row : Keys->Order)
					{
						const auto& Entry = Map.Entries[Row.Index];
						std::memcpy(Out, Entry.Key, KeySize);
						std::memcpy(Out + KeySize, Entry.Value, ValueSize);
						Out += KeySize + ValueSize;
					}
				}
				return nullptr;
			}

			auto WriteNumericArray(FByteView Bytes) -> void override
			{
				if (SuppressedDepth) return;
				if (Stack.empty()) return InvalidValue();
				auto& Scope = Stack.back();
				const auto* Inner = Scope.Type.ElementType.get();
				if (Scope.Type.Kind != K::Array || !Inner || Inner->Kind != K::Scalar || !Scope.Expected
					|| Bytes.size() * 8 != *Scope.Expected * Inner->BitWidth)
					return InvalidValue();
				if (auto* Out = BeginNumericPayload(Scope, Bytes.size())) std::memcpy(Out, Bytes.data(), Bytes.size());
			}

			auto SerializeRawBytes(FMutableByteView Bytes) -> void override
			{
				if (IsError() || SuppressedDepth) return;
				if (Stack.empty())
					return FailCapture(EPackageCaptureReason::RawOutsideField, EArchiveFailureCode::MalformedSerializer);
				// FArchive emits canonical little-endian words. Only the active
				// scope needs a cursor, even for strings and composite GUIDs.
				auto& Scope = Stack.back();
				switch (Scope.Type.Kind)
				{
				case K::Bytes:
					if (Scope.Output) Scope.Output->Bytes.insert(Scope.Output->Bytes.end(), Bytes.begin(), Bytes.end());
					break;
				case K::Array: case K::Map: case K::String: case K::Name:
				{
					if (Scope.Expected)
					{
						if (Scope.Type.Kind != K::String && Scope.Type.Kind != K::Name) return InvalidValue();
						if (Bytes.size() > *Scope.Expected - Scope.Cursor) return InvalidValue();
						if (Scope.Output && !Bytes.empty()) Scope.Output->Text.append(reinterpret_cast<const char*>(Bytes.data()), Bytes.size());
						Scope.Cursor += Bytes.size();
						return;
					}
					uint64 Count;
					if (Bytes.size() != sizeof(Count) || !ReadLittleEndianAt(Bytes, 0, Count)) return InvalidValue();
					if (Scope.Type.Kind == K::String || Scope.Type.Kind == K::Name)
					{
						Scope.Expected = Count;
						return;
					}
					const uint64 Width = Scope.Type.Kind == K::Map ? 2 : 1;
					if (Count > ArchiveMaxFields / Width) return Limit(Count, ArchiveMaxFields / Width);
					Observe(Harvest.Counts, Position.Counts, static_cast<uint32>(Count));
					if (IsError()) return;
					Scope.Expected = Count * Width;
					ReserveElements(Scope);
					break;
				}
				case K::Guid:
				{
					uint32 Word;
					if (Bytes.size() != sizeof(Word) || Scope.Cursor >= 4 || !ReadLittleEndianAt(Bytes, 0, Word))
						return InvalidValue();
					if (Scope.Output)
					{
						auto& Guid = Scope.Output->Guid;
						uint32* Words[]{&Guid.A, &Guid.B, &Guid.C, &Guid.D};
						*Words[Scope.Cursor] = Word;
					}
					++Scope.Cursor;
					break;
				}
				case K::Enum: case K::Scalar:
					if (!Assign(Scope.Type.Kind)) return;
					if (Bytes.size() > sizeof(uint64) || Scope.Type.BitWidth != Bytes.size() * 8) return InvalidValue();
					if (!Scope.PackedTarget.empty())
					{
						if (Bytes.size() != Scope.PackedTarget.size()) return InvalidValue();
						std::memcpy(Scope.PackedTarget.data(), Bytes.data(), Bytes.size());
					}
					else if (Scope.Output && !WriteNumber(Scope, Bytes)) return InvalidValue();
					break;
				default: InvalidValue();
				}
			}

			auto SerializeBulkData(
				FArchiveBulkDataValue& Value,
				const FArchiveBulkDataParameters& Parameters) -> void override
			{
				if (IsError() || SuppressedDepth != 0) return;
				const bool bCooked = IsCooking();
				const uint64 PayloadIndex = BulkIndex + 1;
				if (bCooked && !Value.PayloadId.IsValid())
					Value.PayloadId = {0x434f4f4bu, static_cast<uint32>(PayloadIndex >> 32),
						static_cast<uint32>(PayloadIndex), 0x4649454cu};
				if (bCooked && Value.ContentHash.IsZero()
					&& Value.Buffer.GetSize() == Value.LogicalSize)
					Value.ContentHash = FXxHash128::HashBuffer(Value.Buffer.GetBytes());
				if (!Value.PayloadId.IsValid() || Value.LogicalSize != Value.StoredSize
					|| (Writer && (Value.Buffer.GetSize() != Value.LogicalSize
						|| FXxHash128::HashBuffer(Value.Buffer.GetBytes()) != Value.ContentHash)))
				{
					CaptureFailure.Actual = Value.Buffer.GetSize();
					CaptureFailure.Expected = Value.LogicalSize;
					FailCapture(EPackageCaptureReason::BulkMetadata, EArchiveFailureCode::InvalidData);
					return;
				}
				const bool bExternal = Value.LogicalSize > EditorBulkDataExternalThreshold
					&& Parameters.StoragePolicy != EArchiveBulkDataStoragePolicy::ForceInline;
				const uint32 RequestedAlignment = bCooked
					? Parameters.Alignment : EditorBulkDataExternalAlignment;
				const uint32 Alignment = bExternal ? RequestedAlignment : 1;
				if (bExternal && (Alignment == 0 || Alignment > 4096
					|| (Alignment & (Alignment - 1)) != 0))
				{
					CaptureFailure.Actual = Alignment;
					CaptureFailure.Expected = 4096;
					FailCapture(EPackageCaptureReason::BulkAlignment, EArchiveFailureCode::InvalidAlignment);
					return;
				}
				const uint64 SegmentOffset = bExternal
					? (NextExternalOffset + Alignment - 1) & ~static_cast<uint64>(Alignment - 1)
					: 0;
				if (bExternal)
				{
					if (SegmentOffset > PackageBulkDataMaximumSegmentBytes
						|| Value.StoredSize > PackageBulkDataMaximumSegmentBytes - SegmentOffset)
					{
						CaptureFailure.Actual = Value.StoredSize;
						CaptureFailure.Expected = PackageBulkDataMaximumSegmentBytes;
						FailCapture(EPackageCaptureReason::BulkLimit, EArchiveFailureCode::LimitExceeded);
						return;
					}
					NextExternalOffset = SegmentOffset + Value.StoredSize;
				}
				Value.StorageKind = bExternal
					? EArchiveBulkDataStorageKind::External
					: EArchiveBulkDataStorageKind::Inline;
				Observe(Harvest.BulkFields, BulkIndex, {
					.PayloadId = Value.PayloadId,
					.LogicalByteCount = Value.LogicalSize,
					.StoredByteCount = Value.StoredSize,
					.ContentHash = Value.ContentHash,
					.StorageKind = bExternal ? EPackageBulkStorageKind::External
						: EPackageBulkStorageKind::Inline,
					.SegmentOffset = SegmentOffset,
					.Alignment = Alignment});
				if (Stack.empty())
					return FailCapture(EPackageCaptureReason::BulkOutsideValue, EArchiveFailureCode::MalformedSerializer);
				if (!Parameters.ElementSize || Parameters.ElementSize > std::numeric_limits<uint32>::max()) return InvalidValue();
				if (!Assign(K::BulkData)) return;
				if (auto* Out = Stack.back().Output)
				{
					Out->Bytes.assign(Value.Buffer.GetBytes().begin(), Value.Buffer.GetBytes().end());
					Out->BulkElementSize = static_cast<uint32>(Parameters.ElementSize);
					Out->BulkAlignment = Alignment;
					Out->BulkStorage = bExternal ? ObjectPackage::EBulkStorageKind::External : ObjectPackage::EBulkStorageKind::Inline;
				}
			}

			auto SerializeWeakObjectReference(FWeakObjectPtr& Reference) -> void override
			{
				if (IsError() || SuppressedDepth || !Assign(K::WeakObject)) return;
				ReferenceValue(Reference.Get(), true);
			}

			auto SerializeObjectReference(DObject*& Value) -> void override
			{
				if (IsError() || SuppressedDepth || !Assign(K::Object)) return;
				ReferenceValue(Value, false);
			}

			auto ReferenceValue(DObject* Value, bool Weak) -> void
			{
				if (!Value) return;
				auto* Out = Stack.back().Output;
				if (const auto It = Graph.ObjectIds.find(Value); It != Graph.ObjectIds.end())
				{
					Observe(Harvest.InternalReferences, ReferenceIndex, It->second);
					if (Out && !ObjectPackage::FPackageIndex::TryExport(Writer->ExportIds[It->second - 1] - 1, Out->Reference))
						InvalidValue();
					return;
				}
				// Ordinary authored weak references can reuse a later hard import.
				if (Weak && !IsCooking())
				{
					if (!Value->GetPackage() || Value->GetPackage() == &Graph.Package || IsTransientObjectGraph(Value)) return;
					const auto& Roots = Options.ExternalPackageRoots;
					const auto* Root = Roots ? LogicalRoot(CurrentDObject, *Roots) : nullptr;
					if (!Root || Root != LogicalRoot(Value, *Roots))
					{
						FSoftObjectPath Path;
						if (Out && FSoftObjectPath::TryCreateWithDiagnostic(Value->GetObjectPath(), Path))
							WriteImport(Path, Out, true);
						return;
					}
				}
				if (Options.bCooking && !IsObjectIncludedForCook(Value, Options.TargetPlatform))
					return;
				if (Options.ObjectFilter && !Options.ObjectFilter(Value))
				{
					if (std::ranges::any_of(Stack, [](const FScope& Node) {
						return Node.Field && Node.Field->Declaration.Property && Node.Field->Declaration.Property->HasAnyPropertyFlags(EPropertyFlags::EditorOnly);
					})) return;
					CaptureFailure.ObjectPath = Value->GetObjectPath();
					return FailCapture(EPackageCaptureReason::InvalidHardReference, EArchiveFailureCode::InvalidObjectReference);
				}
				if (!Options.bCooking && IsTransientObjectGraph(Value)) return;

				// An omitted local export cannot become an import of its own package.
				const auto* Owner = Value->GetPackage();
				const auto Path = Value->GetObjectPath();
				FSoftObjectPath TargetPath;
				const auto PathResult = FSoftObjectPath::TryCreateWithDiagnostic(Path, TargetPath);
				if (!Owner || Owner == &Graph.Package || !PathResult)
				{
					CaptureFailure.ObjectPath = Path;
					if (!PathResult) CaptureFailure.Cause = PathResult.error();
					return FailCapture(EPackageCaptureReason::InvalidHardReference, EArchiveFailureCode::InvalidObjectReference);
				}
				if (Writer) WriteImport(TargetPath, Out, false);
				else if (HardReferenceTargets.insert(TargetPath).second)
					Dependencies.insert(TargetPath.GetPackagePath());
			}

			auto WriteImport(const FSoftObjectPath& Path, ObjectPackage::FSerializedValue* Out, bool Optional) -> void
			{
				const auto& Imports = Harvest.HardReferenceTargets;
				auto It = std::ranges::lower_bound(Imports, Path);
				if (It == Imports.end() || *It != Path)
				{
					if (!Optional) Mutation();
					return;
				}
				const size_t Index = It - Imports.begin();
				if (!Optional) SeenImports[Index] = 1;
				if (Out && !ObjectPackage::FPackageIndex::TryImport(Index, Out->Reference)) InvalidValue();
			}

			auto SerializeSoftObjectValue(FSoftObjectPath& Value) -> void override
			{
				if (IsError() || SuppressedDepth || !Assign(K::SoftObject) || !Value.IsValid()) return;
				const std::string Path = Value.ToString();
				if (Path.empty() || Path.size() > MaximumPackageStringBytes)
				{
					CaptureFailure.ObjectPath = Path;
					CaptureFailure.Actual = Path.size();
					CaptureFailure.Expected = MaximumPackageStringBytes;
					FailCapture(EPackageCaptureReason::SoftPathLimit, EArchiveFailureCode::InvalidPath);
					return;
				}
				if (auto* Out = Stack.back().Output)
				{
					Out->Text = Path;
					Writer->Linker.Metadata.SoftPackageDependencies.push_back(Value.GetPackagePath());
				}
			}

		protected:
			auto OnResolvePropertySaveValue(
				FProperty& Property,
				const void* Container,
				uint32 ArrayIndex,
				FArchivePropertySaveValue& OutValue) -> EArchivePropertySaveDisposition override
			{
				OutValue = {Container, ArrayIndex};
				if (SuppressedDepth) return EArchivePropertySaveDisposition::Omit;
				if (!ArrayIndex && Stack.empty() && Options.PropertyFilter && !Options.PropertyFilter(CurrentDObject, &Property))
					return EArchivePropertySaveDisposition::Omit;
				const auto Disposition = ResolveOverride(Property, ArrayIndex, OutValue);
				if (Disposition == EArchivePropertySaveDisposition::Omit) return Disposition;
				if (!ArrayIndex && Writer && (Defaults.GetObject() || Overrides) && !SelectField(Property, OutValue.Container))
					return EArchivePropertySaveDisposition::Omit;
				return Disposition;
			}

			auto ResolveOverride(FProperty& Property, uint32 ArrayIndex, FArchivePropertySaveValue& OutValue)
				-> EArchivePropertySaveDisposition
			{
				if (!CurrentOverride) return EArchivePropertySaveDisposition::LiveValue;
				const auto It = CurrentOverride->Properties.find(&Property);
				if (It == CurrentOverride->Properties.end())
					return EArchivePropertySaveDisposition::LiveValue;
				if (!It->second) return EArchivePropertySaveDisposition::Omit;

				auto [StorageIt, Added] = ReplacementValues.try_emplace(&Property);
				auto& Storage = StorageIt->second;
				if (Added)
				{
					const auto ValueResult = Storage.DefaultConstruct(&Property, ArrayIndex);
					if (!ValueResult)
					{
						CaptureFailure.Cause = ValueResult.error();
						FailCapture(EPackageCaptureReason::ReplacementValue, EArchiveFailureCode::InvalidData);
						return EArchivePropertySaveDisposition::Omit;
					}
					const auto SnapshotResult = RestorePropertyValue(&Property, Storage.GetContainer(), ArrayIndex, *It->second);
					if (!SnapshotResult)
					{
						CaptureFailure.Cause = SnapshotResult.error();
						FailCapture(EPackageCaptureReason::ReplacementValue, EArchiveFailureCode::InvalidData);
						return EArchivePropertySaveDisposition::Omit;
					}
				}
				OutValue = {Storage.GetContainer(), Storage.GetArrayIndex()};
				return EArchivePropertySaveDisposition::ReplacementValue;
			}

			auto OnReflectedPropertyValue(FProperty& Property, const void*, uint32) -> void override
			{
				if (IsError() || SuppressedDepth || Property.GetKind() != DurinCodeGen::EPropertyGenFlags::Struct) return;
				const auto* Struct = static_cast<FStructProperty&>(Property).GetStruct();
				if (!Struct || !Struct->HasCompleteAuthoredFields() || Struct->HasSerializer())
					return FailCapture(EPackageCaptureReason::InvalidFieldType, EArchiveFailureCode::UnsupportedOperation);
				if (Stack.empty()) return;
				auto& Scope = Stack.back();
				if (!Scope.Field && Scope.Output && Scope.Save.RelativeElements)
				{
					Scope.Save.Defaults = Struct->GetDefaultValue();
					if (!Scope.Save.Defaults)
					{
						CaptureFailure.SchemaName = Struct->GetQualifiedName().ToString();
						return FailCapture(EPackageCaptureReason::MissingStructDefault, EArchiveFailureCode::InvalidData);
					}
					Scope.Output->Baseline = EArchiveStructBaseline::TypeDefault;
				}
			}

			auto OnEnterObject(DObject& Object) -> void override
			{
				CurrentDObject = &Object;
				CurrentOverride = Options.SaveOverrides ? Options.SaveOverrides->FindObject(Object) : nullptr;
				if (ObjectIndex >= Graph.Objects.size() || Graph.Objects[ObjectIndex] != &Object)
				{
					FailCapture(EPackageCaptureReason::ObjectOutsideGraph, EArchiveFailureCode::InvalidObjectReference);
					return;
				}
				FHarvestedObject& Record = CurrentObject;
				Record.Id = ObjectIndex + 1;
				Record.ClassName = Object.GetClass()->GetQualifiedName().ToString();
				Record.ObjectName = Object.GetName();
				Record.ObjectFlags = Object.GetObjectFlags() & ObjectPackage::PackageLoadFlags;
				if (Object.GetOuter() != &Graph.Package)
				{
					auto OuterIt = Graph.ObjectIds.find(Object.GetOuter());
					if (OuterIt == Graph.ObjectIds.end())
					{
						FailCapture(EPackageCaptureReason::OuterOutsideGraph, EArchiveFailureCode::InvalidObjectReference);
						return;
					}
					Record.OuterId = OuterIt->second;
				}
				ObjectFields = 0;
				if (!Writer) return;
				ReplayValidatedFieldSchema();
				const size_t Index = Record.Id - 1;
				Export = &Writer->Linker.Exports[Writer->ExportIds[Index] - 1];
				if (Harvest.bDelta)
				{
					FDefaultObjectGraphDiagnostic Diagnostic;
					if (!Defaults.Enter(&Object, Diagnostic))
					{
						CaptureFailure.Cause = std::move(Diagnostic);
						return FailCapture(EPackageCaptureReason::DefaultObjectGraphFailure, EArchiveFailureCode::InvalidData);
					}
					Export->bUseClassDefaults = Defaults.GetObject() != nullptr;
				}
				if (!IsCooking()) Overrides = FOverridableManager::GetOverriddenProperties(Object);
			}

			auto OnLeaveObject() -> void override
			{
				CurrentObject.ReferenceEnd = ReferenceIndex;
				CurrentObject.ScopeEnd = Position.Scopes;
				if (!IsError()) Observe(Harvest.Objects, ObjectIndex, std::move(CurrentObject));
				CurrentObject = {};
				CurrentDObject = nullptr;
				CurrentOverride = nullptr;
				ReplacementValues.clear();
			}

			auto OnEnterField(const FArchiveFieldView& Field) -> void override
			{
				if (IsError()) return;
				if (!CurrentDObject)
					return FailCapture(EPackageCaptureReason::FieldOutsideObject, EArchiveFailureCode::MalformedSerializer);
				const auto* Property = !Field.Property && !SuppressedDepth && Stack.empty() && Options.PropertyFilter
					? ResolveFieldProperty(Field) : nullptr;
				if (SuppressedDepth || (Property && !Options.PropertyFilter(CurrentDObject, Property)))
				{
					++SuppressedDepth;
					return;
				}
				auto* Parent = Stack.empty() ? nullptr : &Stack.back();
				if (Parent && Parent->Type.Kind != K::Struct) return InvalidValue();
				if (++ObjectFields > ArchiveMaxFields) return Limit(ObjectFields, ArchiveMaxFields);
				const size_t Length = (Parent ? Parent->PathLength : CurrentObject.ObjectName.size())
					+ 1 + (Field.Name.HasNumber() ? Field.Name.ToString().size() : Field.Name.GetPlainNameView().size());
				if (Length > ArchiveMaxPathLength) return Limit(Length, ArchiveMaxPathLength);

				const size_t Owner = Parent ? Parent->Id : 0;
				if (!Writer)
					Harvest.Fields.push_back({Harvest.Declare(Field), Owner});
				else
				{
					if (Position.Fields >= Harvest.Fields.size()) return Mutation();
					const auto& Expected = Harvest.Fields[Position.Fields];
					if (Expected.Parent != Owner || !Expected.Declaration.Matches(Field)) return Mutation();
				}
				auto& Schema = Harvest.Fields[Position.Fields++];
				FScope Scope{Schema.Declaration.Descriptor.LogicalType, ++Position.Scopes, Length, &Schema};
				if (Writer)
				{
					Scope.Save = std::exchange(Pending, {});
					if (Scope.Save.Emission != EEmission::VerifyOnly && (!Parent || Parent->Output))
						OpenTag(Scope, Parent);
				}
				else if (Harvest.bDelta) Scope.Subtree.Required = EnumHasAnyFlags(Schema.Declaration.Descriptor.PropertyFlags, EPropertyFlags::AlwaysSerialize);
				Push(Scope);
			}

			auto OnLeaveField() -> void override { Close(); }
			auto OnEnterFixedArrayElement(uint64 Index) -> void override { Element(K::FixedArray, Index); }
			auto OnEnterArrayElement(uint64 Index) -> void override { Element(K::Array, Index); }
			auto OnEnterMapKey(uint64 Index) -> void override { Element(K::Map, Index); }
			auto OnEnterMapValue(uint64 Index) -> void override { Element(K::Map, Index, true); }
			auto OnLeavePath() -> void override { Close(); }

			auto OnCanonicalMapKey(uint64 Index, FByteView Token) -> void override
			{
				if (IsError() || SuppressedDepth) return;
				if (Stack.empty() || Stack.back().Type.Kind != K::Map || Index >= ArchiveMaxFields / 2
					|| Stack.back().Cursor != Index * 2 || Token.empty()) return InvalidValue();
				// The next scope is this key. Its ordinal includes the enclosing
				// map and every preceding element, including nested containers.
				if (!Writer)
				{
					Harvest.NativeTokens.insert(Harvest.NativeTokens.end(), Token.begin(), Token.end());
					Harvest.NativeMapKeys.push_back({Position.Scopes + 1, Harvest.NativeTokens.size()});
				}
				else
				{
					if (Position.NativeKeys >= Harvest.NativeMapKeys.size()) return Mutation();
					const auto& Key = Harvest.NativeMapKeys[Position.NativeKeys];
					const size_t Begin = Position.NativeKeys ? Harvest.NativeMapKeys[Position.NativeKeys - 1].End : 0;
					if (Key.KeyScope != Position.Scopes + 1 ||
						!std::ranges::equal(Token, FByteView(Harvest.NativeTokens).subspan(Begin, Key.End - Begin))) return Mutation();
				}
				++Position.NativeKeys;
			}

		private:
			static auto MakeArchiveState(
				const FPackageCaptureOptions& InOptions,
				bool bWriting) -> FArchiveState
			{
				const bool bCooked = InOptions.bCooking;
				return {
					.Direction = EArchiveDirection::Save,
					.Purpose = bCooked ? EArchivePurpose::CookedPackage
						: (bWriting ? EArchivePurpose::AuthoredPackage
							: EArchivePurpose::Discovery),
					.Capabilities = EArchiveCapability::None,
					.bPersistent = bCooked,
					.bCooking = bCooked,
					.bFilterEditorOnly = bCooked && !InOptions.bRetainEditorOnlyData,
					.Target = InOptions.Target};
			}

			auto Mutation() -> void
			{
				FailCapture(EPackageCaptureReason::EmissionMutation, EArchiveFailureCode::MalformedSerializer);
			}

			auto Limit(uint64 Actual, uint64 Expected) -> void
			{
				CaptureFailure.Actual = Actual;
				CaptureFailure.Expected = Expected;
				FailCapture(EPackageCaptureReason::ValueManifest, EArchiveFailureCode::LimitExceeded);
			}

			auto InvalidValue() -> void
			{
				FailCapture(EPackageCaptureReason::ValueManifest, EArchiveFailureCode::MalformedSerializer);
			}

			template<typename T>
			auto Observe(std::vector<T>& Values, size_t& Index, T Value) -> void
			{
				if (!Writer) Values.push_back(std::move(Value));
				else if (Index >= Values.size() || Values[Index] != Value) return Mutation();
				++Index;
			}

			auto Assign(K Kind) -> bool
			{
				if (Stack.empty())
				{
					FailCapture(CurrentDObject ? EPackageCaptureReason::ValueOutsideField : EPackageCaptureReason::ReferenceOutsideObject, EArchiveFailureCode::MalformedSerializer);
					return false;
				}
				auto& Scope = Stack.back();
				if (Scope.Type.Kind != Kind || Scope.bAssigned)
				{
					InvalidValue();
					return false;
				}
				Scope.bAssigned = true;
				return true;
			}

			// Called by SerializeReflectedFields before opening the tag. Native
			// EnterField calls have no reflected default-copy contract.
			auto SelectField(FProperty& Property, const void* Container) -> bool
			{
				const auto* Parent = Stack.empty() ? nullptr : &Stack.back();
				if (Parent && !Parent->Output) return true;
				if (Position.Fields >= Harvest.Fields.size() || Harvest.Fields[Position.Fields].Declaration.Property != &Property
					|| Harvest.Fields[Position.Fields].Parent != (Parent ? Parent->Id : 0))
				{
					Mutation();
					return false;
				}
				const auto& Field = Harvest.Fields[Position.Fields];
				const auto& Descriptor = Field.Declaration.Descriptor;
				if (Overrides && (!Parent || Parent->Save.OverriddenChildren))
				{
					auto Path = GetSerializedPropertyChain().GetVisitorPath().ToDurablePath();
					if (Path)
					{
						Path->push_back(FAuthoredOverridePathToken::Field(Descriptor.DeclaringType, Descriptor.Name));
						const auto Intent = Overrides->GetOverriddenPropertyOperation(*Path);
						if (Intent.Operation == EOverriddenPropertyOperation::Replace && !Intent.bInherited)
							Pending.Emission = EEmission::Forced;
						Pending.OverriddenChildren = Intent.bHasOverriddenDescendants;
					}
				}
				const void* Baseline = Parent ? Parent->Save.Defaults : Defaults.GetObject();
				if (!Baseline || Pending.Emission == EEmission::Forced || Property.HasAnyPropertyFlags(EPropertyFlags::AlwaysSerialize))
					return true;
				// The entire reference-bearing field is complete at this boundary.
				if (Parent && Parent->Output->Baseline == EArchiveStructBaseline::TypeDefault
					&& Field.Subtree.HardReference) return true;
				Pending.RelativeElements = true;
				const bool Required = Field.Subtree.Required || Pending.OverriddenChildren;
				if (Descriptor.LogicalType.Kind == K::Struct)
				{
					Pending.Defaults = Property.GetValuePtr(Baseline, 0);
					const auto* Struct = static_cast<FStructProperty&>(Property).GetStruct();
					if (!Struct->HasIdentical())
					{
						// Ordinary structs compare their fields once. An empty
						// parent patch disappears when the last child closes.
						if (!Required) Pending.Emission = EEmission::IfNonempty;
						return true;
					}
				}
				if (Required) return true;

				FPropertyIdentityDiagnostic Diagnostic;
				switch (Private::ComparePersistentProperty(Property, Container, Baseline, Defaults.GetGraph(), Diagnostic))
				{
				case EPropertyIdentityResult::Different: return true;
				case EPropertyIdentityResult::Unsupported:
					CaptureFailure.Cause = std::move(Diagnostic);
					FailCapture(EPackageCaptureReason::UnsupportedIdentity, EArchiveFailureCode::InvalidData);
					return false;
				case EPropertyIdentityResult::Identical:
					Pending = {};
					// Even omitted references and bulk must verify the harvested
					// import set, graph edges and physical descriptors.
					if (Field.Subtree.HardReference || Field.Subtree.Bulk)
					{
						Pending.Emission = EEmission::VerifyOnly;
						return true;
					}
					if (Field.EndIndex) Position = Harvest.CompositeEnds[Field.EndIndex - 1];
					else
					{
						++Position.Fields;
						++Position.Scopes;
					}
					return false;
				}
				return false;
			}

			auto OpenTag(FScope& Scope, FScope* Parent) -> void
			{
				auto& Field = Scope.Field->Declaration;
				const auto& Descriptor = Field.Descriptor;
				auto& Properties = Parent ? Parent->Output->Properties : Export->Properties;
				auto& Tag = Properties.emplace_back();
				Tag.bNative = !Field.Property;
				Tag.DeclaringType = Descriptor.DeclaringType.ToString();
				Tag.FieldName = Descriptor.Name.ToString();
				Tag.Provenance = Scope.Save.Emission == EEmission::Forced
					? ObjectPackage::EPropertyProvenance::Forced : ObjectPackage::EPropertyProvenance::Explicit;
				if (Field.LinkerType.IsEmpty())
				{
					if (Field.Property && Field.Property->GetKind() == DurinCodeGen::EPropertyGenFlags::Bool)
						Field.LinkerType = ObjectPackage::FPropertyTypeName::TryIntern(ObjectPackage::EValueKind::Bool);
					else if (!AdaptLinkerType(Scope.Type, Field.LinkerType, CaptureFailure))
					{
						CaptureFailure.SchemaName = Tag.DeclaringType;
						CaptureFailure.FieldName = Tag.FieldName;
						return FailCapture(CaptureFailure.Reason, EArchiveFailureCode::InvalidData);
					}
				}
				Tag.Type = Field.LinkerType;
				Scope.LinkerType = Tag.Type;
				Scope.Output = &Tag.Value;
			}

			// Both passes advance the same logical slots. Only export needs the packed bytes.
			auto BeginNumericPayload(FScope& Scope, size_t Size) -> std::byte*
			{
				if (Stack.size() >= ArchiveMaxDepth)
				{
					Limit(Stack.size() + 1, ArchiveMaxDepth);
					return nullptr;
				}
				if (Scope.Cursor || (Scope.Output && Scope.Output->Bytes.size() != Size))
				{
					InvalidValue();
					return nullptr;
				}
				Scope.Cursor = *Scope.Expected;
				Position.Scopes += Scope.Cursor;
				return Scope.Output ? Scope.Output->Bytes.data() : nullptr;
			}

			static auto ReserveElements(FScope& Scope) -> void
			{
				if (!Scope.Output) return;
				Scope.Layout = ObjectPackage::FContainerLayout(Scope.LinkerType);
				if (Scope.Layout.IsPacked())
				{
					const size_t Count = *Scope.Expected / (Scope.Type.Kind == K::Map ? 2 : 1);
					Scope.Output->Bytes.resize(Count * Scope.Layout.GetStride());
				}
				else Scope.Output->Elements.reserve(*Scope.Expected);
			}

			auto Push(FScope Scope) -> void
			{
				if (Stack.size() >= ArchiveMaxDepth) return Limit(Stack.size() + 1, ArchiveMaxDepth);
				if (Scope.Type.Kind == K::FixedArray)
				{
					Scope.Expected = Scope.Type.FixedArrayDimension;
					if (*Scope.Expected > ArchiveMaxFields) return Limit(*Scope.Expected, ArchiveMaxFields);
					ReserveElements(Scope);
				}
				if (Scope.Output && Scope.Type.Kind == K::Struct && Scope.Save.Defaults)
					Scope.Output->Baseline = EArchiveStructBaseline::Parent;
				if (!Writer && Harvest.bDelta)
				{
					Scope.Subtree.HardReference = Scope.Type.Kind == K::Object || Scope.Type.Kind == K::WeakObject;
					Scope.Subtree.Bulk = Scope.Type.Kind == K::BulkData;
				}
				Stack.push_back(Scope);
			}

			auto Element(K Kind, uint64 Index, bool MapValue = false) -> void
			{
				if (IsError()) return;
				if (SuppressedDepth) { ++SuppressedDepth; return; }
				if (Stack.empty()) return InvalidValue();
				auto& Parent = Stack.back();
				const bool Map = Kind == K::Map;
				if (Parent.Type.Kind != Kind || !Parent.Expected || Parent.Cursor >= *Parent.Expected
					|| Index != Parent.Cursor / (Map ? 2 : 1) || (Map && MapValue != bool(Parent.Cursor % 2)))
					return InvalidValue();
				// Reject a missing token before a later omitted subtree can skip over it.
				if (Map && !MapValue && Writer && Position.NativeKeys < Harvest.NativeMapKeys.size()
					&& Harvest.NativeMapKeys[Position.NativeKeys].KeyScope == Position.Scopes + 1) return Mutation();
				++Parent.Cursor;
				const auto* Type = !Map ? Parent.Type.ElementType.get()
					: MapValue ? Parent.Type.ValueType.get() : Parent.Type.KeyType.get();
				if (!Type) return InvalidValue();
				FScope Scope{*Type, ++Position.Scopes, Parent.PathLength};
				if (Parent.Output)
				{
					if (Parent.Layout.IsPacked())
					{
						Scope.PackedTarget = Parent.Layout.Slot(Parent.Output->Bytes, Index, MapValue);
					}
					else
					{
						Scope.Output = &Parent.Output->Elements.emplace_back();
						if (Type->Kind == K::Array || Type->Kind == K::FixedArray || Type->Kind == K::Map)
							Scope.LinkerType = Parent.LinkerType.GetParameter(MapValue);
					}
				}
				Scope.Save.RelativeElements = Parent.Save.RelativeElements && (!Map || MapValue);
				Push(Scope);
			}

			auto Close() -> void
			{
				if (IsError()) return;
				if (SuppressedDepth) { --SuppressedDepth; return; }
				if (Stack.empty()) return InvalidValue();
				const auto& Scope = Stack.back();
				switch (Scope.Type.Kind)
				{
				case K::String: case K::Name: case K::FixedArray: case K::Array: case K::Map:
					if (Scope.Expected != Scope.Cursor) return InvalidValue();
					break;
				case K::Guid:
					if (Scope.Cursor != 4) return InvalidValue();
					break;
				case K::Enum: case K::Scalar:
				case K::Object: case K::WeakObject: case K::SoftObject: case K::BulkData:
					if (!Scope.bAssigned) return InvalidValue();
					break;
				case K::Bytes: case K::Struct: break;
				}
				auto* Parent = Stack.size() > 1 ? &Stack[Stack.size() - 2] : nullptr;
				if (!Writer && Harvest.bDelta)
				{
					if (Scope.Field)
					{
						Scope.Field->Subtree = Scope.Subtree;
						if (Scope.Field->Declaration.Property && !Scope.Subtree.Required && !Scope.Subtree.HardReference
							&& !Scope.Subtree.Bulk && (Scope.Id != Position.Scopes
								|| Scope.Type.Kind == K::Array || Scope.Type.Kind == K::Map))
						{
							Harvest.CompositeEnds.push_back(Position);
							Scope.Field->EndIndex = Harvest.CompositeEnds.size();
						}
					}
					if (Parent)
					{
						Parent->Subtree.Required |= Scope.Subtree.Required;
						Parent->Subtree.HardReference |= Scope.Subtree.HardReference;
						Parent->Subtree.Bulk |= Scope.Subtree.Bulk;
					}
				}
				else if (Scope.Save.Emission == EEmission::IfNonempty && Scope.Output && Scope.Output->Properties.empty())
				{
					auto& Properties = Parent ? Parent->Output->Properties : Export->Properties;
					Properties.pop_back();
				}
				Stack.pop_back();
			}

			static auto WriteNumber(const FScope& Scope, FByteView Bytes) -> bool
			{
				auto& Out = *Scope.Output;
				if (Scope.Field && Scope.Field->Declaration.Property
					&& Scope.Field->Declaration.Property->GetKind() == DurinCodeGen::EPropertyGenFlags::Bool)
				{
					if (Bytes.size() != 1 || Bytes.front() > std::byte{1}) return false;
					Out.Bool = Bytes.front() != std::byte{0};
					return true;
				}
				auto Decode = [&](auto Bits) {
					if (!ReadLittleEndianAt(Bytes, 0, Bits)) return false;
					if (Scope.Type.bFloating) Out.FloatingBits = Bits;
					else if (Scope.Type.bSigned) Out.Signed = static_cast<std::make_signed_t<decltype(Bits)>>(Bits);
					else Out.Unsigned = Bits;
					return true;
				};
				switch (Scope.Type.BitWidth)
				{
				case 8: return !Scope.Type.bFloating && Decode(uint8{});
				case 16: return !Scope.Type.bFloating && Decode(uint16{});
				case 32: return Decode(uint32{});
				case 64: return Decode(uint64{});
				default: return false;
				}
			}

			const FCaptureGraph& Graph;
			const FPackageCaptureOptions& Options;
			FPackageHarvest& Harvest;
			FExportWriter* Writer;
			ObjectPackage::FPackageExport* Export = nullptr;
			Private::FPackageDefaults Defaults;
			FFieldSave Pending;
			FSchemaPosition Position;
			std::shared_ptr<const FOverriddenPropertySet> Overrides;
			FHarvestedObject CurrentObject;
			std::vector<uint8> SeenImports;
			size_t ObjectIndex = 0;
			size_t ReferenceIndex = 0;
			size_t BulkIndex = 0;
			DObject* CurrentDObject = nullptr;
			std::vector<FScope> Stack;
			size_t ObjectFields = 0;
			uint32 SuppressedDepth = 0;
			std::unordered_set<FPackagePath> Dependencies;
			std::unordered_set<FSoftObjectPath> HardReferenceTargets;
			const FObjectSaveOverride* CurrentOverride = nullptr;
			std::unordered_map<const FProperty*, FReflectedValueStorage> ReplacementValues;
			uint64 NextExternalOffset = 0;
		};

		auto TranslateArchiveFailure(const FPackageArchive& Archive, const DObject& Object) -> std::expected<void, FPackageCaptureError>
		{
			const FArchiveFailure* Failure = Archive.GetFailure();
			if (!Failure) return {};
			FPackageCaptureError Error = Archive.CaptureFailure;
			if (Error.ObjectPath.empty()) Error.ObjectPath = Object.GetObjectPath();
			if (Error.Reason == EPackageCaptureReason::None) Error.Reason = EPackageCaptureReason::ArchiveFailure;
			Error.ArchiveCode = Failure->Code;
			Error.ArchivePath = Failure->Path;
			if (std::holds_alternative<std::monostate>(Error.Cause))
				std::visit([&](const auto& Cause) { Error.Cause = Cause; }, Archive.GetValueFailureCause());
			if (Error.Message.empty() && std::holds_alternative<std::monostate>(Error.Cause)) Error.Message = Failure->Message;
			return std::unexpected(std::move(Error));
		}

		auto PruneUnreachableCookedObjects(const FPackageHarvest& Discovery, FCaptureGraph& Graph)
			-> std::expected<bool, FPackageCaptureError>
		{
			const auto& Records = Discovery.Objects;
			if (Records.empty() || Records.size() != Graph.Objects.size())
				return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::CookGraph});

			// Each source owns a contiguous run of references. Queue each target
			// and its Outer chain once, including independently rooted assets.
			std::vector<uint8> Reachable(Records.size());
			std::vector<size_t> Pending;
			for (size_t Index = 0; Index < Records.size(); ++Index)
				if (!Records[Index].OuterId)
				{
					Reachable[Index] = 1;
					Pending.push_back(Index);
				}
			while (!Pending.empty())
			{
				const size_t Source = Pending.back();
				Pending.pop_back();
				const size_t Begin = Source ? Records[Source - 1].ReferenceEnd : 0;
				for (size_t Edge = Begin; Edge < Records[Source].ReferenceEnd; ++Edge)
				{
					uint64 Id = Discovery.InternalReferences[Edge];
					while (Id && !Reachable[Id - 1])
					{
						Reachable[Id - 1] = 1;
						Pending.push_back(Id - 1);
						Id = Records[Id - 1].OuterId;
					}
				}
			}
			return Graph.Filter([&](DObject*, size_t Index) { return Reachable[Index]; });
		}

		auto SerializeExports(FCaptureGraph& Graph, const FPackageCaptureOptions& Options,
			FPackageHarvest& Harvest, FExportWriter* Writer) -> std::expected<void, FPackageCaptureError>
		{
			FPackageArchive Archive(Graph, Options, Harvest, Writer);
			for (DObject* Object : Graph.Objects)
			{
				{
					auto Scope = Archive.EnterObject(*Object);
					if (Options.bCooking)
						Object->SerializeCooked(Archive);
					else Object->Serialize(Archive);
				}
				if (Archive.IsError()) return TranslateArchiveFailure(Archive, *Object);
			}
			if (!Graph.IsUnchanged())
				return std::unexpected(FPackageCaptureError{.Reason = Writer
					? EPackageCaptureReason::EmissionMutation : EPackageCaptureReason::DiscoveryMutation});
			if (!Archive.Finish())
				return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::EmissionMutation});
			return {};
		}

		auto HarvestPackage(FCaptureGraph& Graph, const FPackageCaptureOptions& Options, FPackageHarvest& Harvest)
			-> std::expected<void, FPackageCaptureError>
		{
			auto Result = SerializeExports(Graph, Options, Harvest, nullptr);
			if (!Result || !Options.bCooking || Options.bRetainEditorOnlyData) return Result;
			const auto Pruned = PruneUnreachableCookedObjects(Harvest, Graph);
			if (!Pruned) return std::unexpected(Pruned.error());
			if (!*Pruned) return {};
			// Dropped objects may have contributed imports, bulk fields or versions.
			Harvest = {};
			return SerializeExports(Graph, Options, Harvest, nullptr);
		}

		auto WriteExports(FPackageHarvest& Harvest, const FPackageCaptureOptions& Options,
			const FPackagePath& PackagePath,
			FCaptureGraph& Graph)
			-> std::expected<ObjectPackage::FLinkerTables, FPackageCaptureError>
		{
			ObjectPackage::FLinkerTables Linker;
			Linker.Metadata.PackagePath = PackagePath;
			Linker.Metadata.HardPackageDependencies = std::move(Harvest.Dependencies);
			Linker.Imports.reserve(Harvest.HardReferenceTargets.size());
			Linker.Exports.reserve(Harvest.Objects.size());
			for (const FSoftObjectPath& Target : Harvest.HardReferenceTargets)
				Linker.Imports.push_back({.ObjectPath = Target});
			std::vector<std::string> Paths(Harvest.Objects.size());
			for (const auto& Object : Harvest.Objects)
			{
				if (Object.Id == 0 || Object.Id > Harvest.Objects.size() || Object.OuterId >= Object.Id)
				{
					return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::ObjectTopology, .ObjectPath = Object.ObjectName, .Actual = Object.Id, .Expected = Harvest.Objects.size()});
				}
				Paths[Object.Id - 1] = Object.OuterId == 0 ? Object.ObjectName
					: Paths[Object.OuterId - 1] + "/" + Object.ObjectName;
			}
			std::vector<size_t> CanonicalOrder(Harvest.Objects.size());
			for (size_t Index = 0; Index < CanonicalOrder.size(); ++Index) CanonicalOrder[Index] = Index;
			std::ranges::sort(CanonicalOrder, [&](size_t LeftIndex, size_t RightIndex) {
				const auto& Left = Harvest.Objects[LeftIndex];
				const auto& Right = Harvest.Objects[RightIndex];
				const std::string_view LeftOuter = Left.OuterId == 0 ? std::string_view{} : Paths[Left.OuterId - 1];
				const std::string_view RightOuter = Right.OuterId == 0 ? std::string_view{} : Paths[Right.OuterId - 1];
				if (LeftOuter.empty() != RightOuter.empty()) return LeftOuter.empty();
				if (LeftOuter != RightOuter) return LeftOuter < RightOuter;
				if (Left.ClassName != Right.ClassName) return Left.ClassName < Right.ClassName;
				return Left.ObjectName < Right.ObjectName;
			});
			std::vector<uint64> InternalReferenceIds(Harvest.Objects.size());
			for (size_t CanonicalIndex = 0; CanonicalIndex < CanonicalOrder.size(); ++CanonicalIndex)
				InternalReferenceIds[CanonicalOrder[CanonicalIndex]] = CanonicalIndex + 1;
			for (size_t CanonicalIndex = 0; CanonicalIndex < CanonicalOrder.size(); ++CanonicalIndex)
			{
				const size_t SourceIndex = CanonicalOrder[CanonicalIndex];
				const auto& Object = Harvest.Objects[SourceIndex];
				ObjectPackage::FPackageIndex Outer;
				if (Object.OuterId != 0 && !ObjectPackage::FPackageIndex::TryExport(
					InternalReferenceIds[Object.OuterId - 1] - 1, Outer))
				{
					return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::OuterTopology, .ObjectPath = Object.ObjectName, .Actual = Object.OuterId});
				}
				Linker.Exports.push_back({.ObjectName = Object.ObjectName,
					.ClassName = Object.ClassName, .Outer = Outer, .ObjectFlags = Object.ObjectFlags});
			}

			for (size_t SourceIndex = 0; SourceIndex < Graph.Objects.size(); ++SourceIndex)
			{
				if (Harvest.Objects[SourceIndex].OuterId) continue;
				auto* Asset = Graph.Objects[SourceIndex];
				ObjectPackage::FPackageIndex Export;
				FTopLevelAssetPath AssetPath;
				FSoftObjectPath RedirectDestination;
				const auto PathResult = FTopLevelAssetPath::TryCreateWithDiagnostic(PackagePath, Asset->GetName(), AssetPath);
				if (!ObjectPackage::FPackageIndex::TryExport(
						InternalReferenceIds[SourceIndex] - 1, Export) || !PathResult)
				{
					FPackageCaptureError Error{.Reason = EPackageCaptureReason::AssetIdentity, .ObjectPath = Asset->GetObjectPath()};
					if (!PathResult) Error.Cause = PathResult.error();
					return std::unexpected(std::move(Error));
				}
				if (Options.ResolveRedirect)
				{
					auto Path = Options.ResolveRedirect(Asset);
					if (!Path) return std::unexpected(std::move(Path.error()));
					RedirectDestination = std::move(*Path);
				}
				if (Asset->IsMapAsset()) Linker.Metadata.Summary.PackageFlags |= EPackageFlags::ContainsMap;
				Linker.Metadata.TopLevelAssets.push_back({.Export = Export,
					.AssetPath = std::move(AssetPath),
					.AssetClassName = Asset->GetClass()->GetQualifiedName().ToString(),
					.RedirectDestination = std::move(RedirectDestination),
					.PrimaryAssetId = Asset->GetPrimaryAssetId(),
					.AssetBundleData = Asset->GetAssetBundleData()});
				if (!Options.bCooking)
					Asset->GetAssetRegistryTags(FAssetRegistryTagsContext(Linker.Metadata.TopLevelAssets.back().TagsAndValues));
			}
			std::ranges::sort(Linker.Metadata.TopLevelAssets,
				[](const auto& Left, const auto& Right) { return Left.AssetPath < Right.AssetPath; });

			FExportWriter Writer{Linker, InternalReferenceIds};
			if (auto Result = SerializeExports(Graph, Options, Harvest, &Writer); !Result)
				return std::unexpected(std::move(Result.error()));
			Linker.Metadata.CustomVersions = std::move(Harvest.CustomVersions);
			std::ranges::sort(Linker.Metadata.SoftPackageDependencies);
			Linker.Metadata.SoftPackageDependencies.erase(std::ranges::unique(
				Linker.Metadata.SoftPackageDependencies).begin(),
				Linker.Metadata.SoftPackageDependencies.end());
			return Linker;
		}

	}

}

namespace Durin
{
	auto ToString(const FPackageCaptureError& Error) -> std::string
	{
		if (!std::holds_alternative<std::monostate>(Error.Cause))
			return std::visit([](const auto& Cause) -> std::string {
				using T = std::decay_t<decltype(Cause)>;
				if constexpr (std::is_same_v<T, std::monostate>) return {};
				else if constexpr (std::is_same_v<T, FDefaultObjectGraphDiagnostic>)
					return std::format("Default object graph mismatch at {} (reason {}).", Cause.LogicalPath, static_cast<uint32>(Cause.Reason));
				else if constexpr (std::is_same_v<T, FPropertyIdentityDiagnostic>)
					return std::format("Unsupported property comparison at {} (reason {}).", Cause.PropertyPath, static_cast<uint32>(Cause.Reason));
				else return ToString(Cause);
			}, Error.Cause);
		if (!Error.Message.empty()) return Error.Message;
		switch (Error.Reason)
		{
		case EPackageCaptureReason::None: return {};
		case EPackageCaptureReason::RawOutsideField: return "Authored raw bytes require an active named field.";
		case EPackageCaptureReason::BulkMetadata: return "Package bulk capture requires valid metadata and verified resident bytes.";
		case EPackageCaptureReason::BulkAlignment: return "Package bulk field alignment is invalid.";
		case EPackageCaptureReason::BulkLimit: return "Package bulk segment exceeds the 1 GiB limit.";
		case EPackageCaptureReason::BulkOutsideValue: return "Package bulk capture requires an active value node.";
		case EPackageCaptureReason::ReferenceOutsideObject: return "An internal reference was serialized outside an object scope.";
		case EPackageCaptureReason::InvalidHardReference: return "Cross-package hard references must target an exact persistent object.";
		case EPackageCaptureReason::SoftPathLimit: return "Soft object path exceeds the authored package bound.";
		case EPackageCaptureReason::ObjectOutsideGraph: return "The serializer entered an object outside the frozen package graph.";
		case EPackageCaptureReason::OuterOutsideGraph: return "Package inner object has an outer outside the frozen graph.";
		case EPackageCaptureReason::FieldOutsideObject: return "An authored field was entered outside an object scope.";
		case EPackageCaptureReason::ValueOutsideField: return "Authored values require an active named field.";
		case EPackageCaptureReason::ValueManifest: return "Captured Archive events do not match their frozen logical type.";
		case EPackageCaptureReason::ObjectTopology: return "Captured object ids are not topological.";
		case EPackageCaptureReason::OuterTopology: return "Captured object has invalid Outer topology.";
		case EPackageCaptureReason::AssetIdentity: return "A top-level asset has invalid linker identity.";
		case EPackageCaptureReason::PackageType: return "Only asset packages can be serialized.";
		case EPackageCaptureReason::MissingAssets: return "Package has no top-level assets.";
		case EPackageCaptureReason::CookTarget: return "Cooked package serialization requires an explicit target platform and profile.";
		case EPackageCaptureReason::PackagePath: return "Package has an invalid asset path.";
		case EPackageCaptureReason::ClassDefaults: return "Class default construction failed before delta capture.";
		case EPackageCaptureReason::OverrideOutsideGraph: return "A save override targets an object outside the frozen package graph.";
		case EPackageCaptureReason::OmittedAsset: return "A top-level asset cannot be omitted from its own package save.";
		case EPackageCaptureReason::DiscoveryMutation: return "Archive discovery mutated the frozen package object graph.";
		case EPackageCaptureReason::CookGraph: return "Cooked object reachability discovery produced an invalid graph.";
		case EPackageCaptureReason::EmissionMutation: return "Archive emission changed the frozen object, field, type, dependency, or version manifest.";
		case EPackageCaptureReason::InvalidFieldType: return "A captured field has an invalid or oversized type.";
		case EPackageCaptureReason::MissingChildType: return "An Archive container type has no child descriptor.";
		case EPackageCaptureReason::ReplacementValue:
			return "The save override replacement could not be materialized.";
		case EPackageCaptureReason::ArchiveFailure:
			return std::format("Package Archive failed at '{}', code={}." , Error.ArchivePath, static_cast<uint32>(Error.ArchiveCode.value_or(EArchiveFailureCode::InvalidData)));
		case EPackageCaptureReason::DefaultObjectGraphFailure: return "Default object graph mismatch.";
		case EPackageCaptureReason::MissingStructDefault: return std::format("Missing struct default for {}.", Error.SchemaName);
		case EPackageCaptureReason::UnsupportedIdentity: return "Unsupported property comparison.";
		}
		return {};
	}

	auto ToError(const FPackageCaptureError& Capture) -> UnifiedError::FError
	{
		std::string_view Code = "UnsupportedProperty";
		switch (Capture.Reason)
		{
		case EPackageCaptureReason::PackageType: Code = "InvalidPackageType"; break;
		case EPackageCaptureReason::PackagePath: case EPackageCaptureReason::SoftPathLimit: Code = "InvalidPath"; break;
		case EPackageCaptureReason::MissingAssets: case EPackageCaptureReason::ClassDefaults:
		case EPackageCaptureReason::OverrideOutsideGraph: case EPackageCaptureReason::OmittedAsset:
		case EPackageCaptureReason::DefaultObjectGraphFailure:
		case EPackageCaptureReason::CookGraph: Code = "InvalidObjectGraph"; break;
		default:
			if (Capture.ArchiveCode == EArchiveFailureCode::UnsupportedVersion) Code = "UnsupportedVersion";
			else if (Capture.ArchiveCode == EArchiveFailureCode::InvalidObjectReference) Code = "InvalidObjectGraph";
			else if (Capture.ArchiveCode == EArchiveFailureCode::InvalidPath) Code = "InvalidPath";
			break;
		}
		auto Error = UnifiedError::FError{{"PackageCapture", Code}, ToString(Capture)};
		Error.PushContext("capture reason", std::to_string(static_cast<uint32>(Capture.Reason)))
			.PushContext("object", Capture.ObjectPath).PushContext("schema", Capture.SchemaName)
			.PushContext("field", Capture.FieldName).PushContext("archive path", Capture.ArchivePath)
			.PushContext("actual", std::to_string(Capture.Actual)).PushContext("expected", std::to_string(Capture.Expected));
		for (const auto& Part : Capture.Route) Error.PushContext("route", Part);
		if (Capture.ArchiveCode) Error.PushContext("archive code", std::to_string(static_cast<uint32>(*Capture.ArchiveCode)));
		return Error;
	}

	static auto RoutePreSave(PackagePrivate::FCaptureGraph& Graph, const FPackageCaptureOptions& Policy,
		const auto& Included) -> std::expected<void, FPackageCaptureError>
	{
		auto* Package = &Graph.Package;
		// In pre-order, a skipped subtree ends at the first object whose
		// parent precedes its root. No descendants need their own policy check.
		uint64 SkippedRoot = 0;
		const bool IncludePackage = Included(Package);
		for (size_t I = 0; I < Graph.Objects.size(); ++I)
		{
			if (!Graph.StillPresent(I))
				return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::DiscoveryMutation});
			auto* Object = Graph.Objects[I];
			if (!IncludePackage) break;
			if (SkippedRoot)
			{
				const auto Parent = Graph.ObjectIds.find(Object->GetOuter());
				if (Parent != Graph.ObjectIds.end() && Parent->second >= SkippedRoot) continue;
				SkippedRoot = 0;
			}
			if (!Included(Object))
			{
				SkippedRoot = Graph.ObjectIds.at(Object);
				continue;
			}
			if (Policy.ObjectFilter && !Policy.ObjectFilter(Object)) continue;
			FObjectPreSaveContext Context{Policy.TargetPlatform};
			Object->PreSave(Context);
			if (!Graph.StillPresent(I))
				return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::DiscoveryMutation});
			if (!Context.Result)
				return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::ArchiveFailure,
					.ObjectPath = Object->GetObjectPath(), .ArchiveCode = EArchiveFailureCode::InvalidData,
					.Message = std::move(Context.Result.Diagnostic)});
			if (Object->HasAnyObjectFlags(EObjectFlags::Transient)) SkippedRoot = Graph.ObjectIds.at(Object);
		}
		if (!Graph.FinishPreSave())
			return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::DiscoveryMutation,
				.Message = "PreSave removed, renamed or moved an existing export."});
		return {};
	}

	static auto GatherBuildDependencies(PackagePrivate::FCaptureGraph& Graph, std::vector<FPackagePath>& BuildDependencies)
		-> std::expected<void, FPackageCaptureError>
	{
		for (auto* Object : Graph.Objects)
		{
			FObjectCookContext Dependencies;
			Dependencies.Package = Graph.Package.GetPackagePath();
			Object->OnCookEvent(ECookEvent::PlatformCookDependencies, Dependencies);
			if (!Dependencies.Result || Dependencies.Dependencies.size() > 65536)
				return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::ArchiveFailure,
					.ObjectPath = Object->GetObjectPath(), .ArchiveCode = EArchiveFailureCode::InvalidData,
					.Message = Dependencies.Result.Diagnostic});
			for (const auto& Declaration : Dependencies.Dependencies)
				if (Declaration.Kind == ECookBuildDependencyKind::DirectPackage || Declaration.Kind == ECookBuildDependencyKind::TransitivePackage)
				{
					FPackagePath Path;
					if (!FPackagePath::TryCreate(Declaration.LogicalName, Path) || !Declaration.FilePath.empty()
						|| !Declaration.Value.empty() || BuildDependencies.size() >= 65536)
						return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::ArchiveFailure,
							.ObjectPath = Object->GetObjectPath(), .ArchiveCode = EArchiveFailureCode::InvalidData,
							.Message = "Invalid or excessive authored build dependency declarations."});
					BuildDependencies.push_back(std::move(Path));
				}
		}
		return {};
	}

	auto CapturePackage(DPackage* Package, ObjectPackage::FLinkerTables& OutLinker,
		EPackageSaveMode Mode, const FPackageCaptureOptions& Policy, FPackageExportSnapshot* OutExports) -> std::expected<void, FPackageCaptureError>
	{
		check(IsInGameThread());
		if (Package && !Package->IsAssetPackage())
		{
			return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::PackageType});
		}
		if (!Package || !Package->IsFullyLoaded() || Package->GetTopLevelAssets().empty())
		{
			return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::MissingAssets});
		}
		if (Policy.bCooking
			&& (Policy.Target.Platform.empty() || Policy.Target.Profile.empty()))
		{
			return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::CookTarget});
		}
		FPackagePath PackagePath;
		if (const auto PathResult = FPackagePath::TryCreateWithDiagnostic(Package->GetPackagePath(), PackagePath); !PathResult)
		{
			return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::PackagePath, .ObjectPath = Package->GetPackagePath(), .Cause = PathResult.error()});
		}

		PackagePrivate::FCaptureGraph Graph(*Package);
		const auto Included = [&](const DObject* Object) {
			if (Policy.SaveOverrides)
				if (const auto* Override = Policy.SaveOverrides->FindObject(*Object); Override && Override->OmitsObject())
					return false;
			return Policy.bCooking ? IsObjectIncludedForCook(Object, Policy.TargetPlatform, Object->GetOuter())
				: !Object->HasAnyObjectFlags(EObjectFlags::Transient);
		};
		if (auto Result = RoutePreSave(Graph, Policy, Included); !Result) return Result;
		const auto CapturedRevision = Package->GetModificationRevision();
		if (Policy.SaveOverrides)
		{
			for (const auto& [Object, Override] : Policy.SaveOverrides->GetObjects())
			{
				if (!Graph.ObjectIds.contains(Object))
				{
					return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::OverrideOutsideGraph, .ObjectPath = Object->GetObjectPath()});
				}
				if (Override.OmitsObject() && Object->GetOuter() == Package)
					return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::OmittedAsset, .ObjectPath = Object->GetObjectPath()});
			}
		}
		// PreSave may change the transient state used for selection.
		const bool KeepPackage = Included(Package);
		Graph.Filter([&](DObject* Object, size_t) {
			auto* Outer = Object->GetOuter();
			return (Outer == Package ? KeepPackage : Graph.ObjectIds.contains(Outer)) && Included(Object);
		});
		if (Policy.ObjectFilter)
			Graph.Filter([&](DObject* Object, size_t) { return Policy.ObjectFilter(Object); });
		if (Graph.Objects.size() > ArchiveMaxFields)
			return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::ObjectTopology,
				.Actual = Graph.Objects.size(), .Expected = ArchiveMaxFields});
		std::vector<FPackagePath> BuildDependencies;
		if (!Policy.bCooking)
			if (auto Result = GatherBuildDependencies(Graph, BuildDependencies); !Result) return Result;
		if (Policy.PrepareExports)
			if (auto Result = Policy.PrepareExports(Graph.Objects); !Result) return Result;
		if (!Graph.IsUnchanged())
			return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::DiscoveryMutation});
		const bool bDelta = Mode == EPackageSaveMode::Delta && !Policy.bCooking
			&& (!Policy.SaveOverrides || Policy.SaveOverrides->IsEmpty());
		if (bDelta)
		{
			std::vector<DClass*> Classes;
			Classes.reserve(Graph.Objects.size());
			for (DObject* Object : Graph.Objects) Classes.push_back(Object->GetClass());
			if (!Private::CreateClassDefaultObjectsForBatch(Classes))
				return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::ClassDefaults});
		}
		PackagePrivate::FPackageHarvest Harvest{.bDelta = bDelta};
		if (auto Result = PackagePrivate::HarvestPackage(Graph, Policy, Harvest); !Result) return Result;

		auto Written = PackagePrivate::WriteExports(Harvest, Policy, PackagePath, Graph);
		if (!Written) return std::unexpected(std::move(Written.error()));
		OutLinker = std::move(*Written);
		OutLinker.Metadata.Summary.bCooked = Policy.bCooking;
#if DURIN_WITH_EDITORONLY_DATA
		if (Package->HasThumbnailMap() && (!Policy.bCooking || Policy.bRetainEditorOnlyData))
		{
			const auto& Map = Package->GetThumbnailMap();
			for (uint32 Index = 0; Index < OutLinker.Exports.size(); ++Index)
			{
				ObjectPackage::FPackageIndex Export;
				std::string Name;
				if (ObjectPackage::FPackageIndex::TryExport(Index, Export) && OutLinker.TryResolvePath(Export, Name))
					if (auto It = Map.find(Name); It != Map.end()) OutLinker.Thumbnails.insert(*It);
			}
		}
#endif
		std::ranges::sort(BuildDependencies);
		BuildDependencies.erase(std::unique(BuildDependencies.begin(), BuildDependencies.end()), BuildDependencies.end());
		OutLinker.Metadata.Summary.PackageFlags |= Package->GetPackageFlags() & EPackageFlags::CookGenerated;
		OutLinker.Metadata.BuildPackageDependencies = std::move(BuildDependencies);
		if (OutExports)
		{
			*OutExports = FPackageExportSnapshot(Graph.Objects);
			OutExports->ModificationRevision = CapturedRevision;
		}
		return {};
	}
}
