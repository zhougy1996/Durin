#include "DObject/PackageCapture.h"
#include "DObject/DefaultDeltaPlan.h"
#include "DObject/PackageBulkStorage.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/Package.h"
#include "DObject/WeakObjectPtr.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"

namespace Durin::PackagePrivate
{
	// The full traversal and the export sequence share storage until the first
	// omission. IDs are one-based in both archive passes, before linker remapping.
	class FCaptureGraph
	{
	public:
		explicit FCaptureGraph(DPackage& InPackage) : Package(InPackage)
		{
			Visit([&](DObject* Object) {
				Objects.push_back(Object);
				return true;
			});
			ObjectIds.reserve(Objects.size());
			for (auto* Object : Objects) ObjectIds.emplace(Object, ObjectIds.size() + 1);
		}

		auto IsUnchanged() -> bool
		{
			const FRevision Current;
			if (Revision == Current) return true;
			// Other packages and lazy CDO creation can also advance the array.
			const auto& Original = Frozen.empty() ? Objects : Frozen;
			size_t Index = 0;
			if (!Visit([&](DObject* Object) {
				return Index < Original.size() && Original[Index++] == Object;
			}) || Index != Original.size()) return false;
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
					if (Frozen.empty()) Frozen = Objects;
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
		std::vector<DObject*> Frozen;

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

		enum class ENodeKind : uint8 { Field, Fixed, Array, MapKey, MapValue };
		enum class ECapturedReference : uint8 { Null, Export, Import, ExistingImport };

		struct FCapturedNode
		{
			ENodeKind Kind = ENodeKind::Field;
			uint64 Index = 0;
			FArchiveFieldDescriptor Field;
			FProperty* ReflectedProperty = nullptr;
			FByteBuffer Raw;
			std::vector<FCapturedNode> Children;
			FByteBuffer BulkBytes;
			uint64 BulkElementSize = 1;
			uint32 BulkAlignment = 1;
			ObjectPackage::EBulkStorageKind BulkStorage = ObjectPackage::EBulkStorageKind::Unset;
		};

		struct FCapturedObject
		{
			EObjectFlags ObjectFlags = EObjectFlags::NoFlags;
			uint64 Id = 0;
			uint64 OuterId = 0;
			size_t ReferenceEnd = 0;
			std::string ClassName;
			std::string ObjectName;
			std::vector<FCapturedNode> Fields;
		};

		// Owns every value and dependency needed after live package capture ends.
		struct FCapturedPackage
		{
			std::vector<FCustomVersion> CustomVersions;
			std::vector<FCapturedObject> Objects;
			std::vector<FPackagePath> Dependencies;
			std::vector<FSoftObjectPath> HardReferenceTargets;
			std::vector<FPackageBulkStorageDescriptor> BulkFields;
			std::vector<uint64> InternalReferences;
		};

		auto FindNativeFieldProperty(DObject* Object, const FArchiveFieldView& Field) -> FProperty*
		{
			if (Field.Name.IsNone()) return nullptr;
			if (Object && Object->GetClass())
				return Object->GetClass()->FindPropertyByName(Field.Name, EPropertyScope::IncludeInherited);
			auto* Struct = FindStructByQualifiedName(Field.DeclaringType);
			return Struct ? Struct->FindPropertyByName(Field.Name, EPropertyScope::DeclaredOnly) : nullptr;
		}

		auto EqualType(const FArchiveLogicalTypeDescriptor& A,
			const FArchiveLogicalTypeDescriptor& B) -> bool
		{
			auto EqualPtr = [](const auto& Left, const auto& Right) {
				return (!Left && !Right) || (Left && Right && EqualType(*Left, *Right));
			};
			return A.Kind == B.Kind && A.bSigned == B.bSigned && A.bFloating == B.bFloating
				&& A.BitWidth == B.BitWidth && A.QualifiedType == B.QualifiedType
				&& A.NativeFieldVersion == B.NativeFieldVersion
				&& A.FixedArrayDimension == B.FixedArrayDimension
				&& EqualPtr(A.ElementType, B.ElementType) && EqualPtr(A.KeyType, B.KeyType)
				&& EqualPtr(A.ValueType, B.ValueType);
		}

		auto EqualNode(const FCapturedNode& A, const FCapturedNode& B) -> bool
		{
			if (A.Kind != B.Kind || A.Index != B.Index || A.Children.size() != B.Children.size()) return false;
			if (A.Kind == ENodeKind::Field
				&& (A.Field.DeclaringType != B.Field.DeclaringType || A.Field.Name != B.Field.Name
					|| A.Field.ArrayDimension != B.Field.ArrayDimension
					|| A.Field.PropertyFlags != B.Field.PropertyFlags
					|| !EqualType(A.Field.LogicalType, B.Field.LogicalType))) return false;
			for (size_t Index = 0; Index < A.Children.size(); ++Index)
				if (!EqualNode(A.Children[Index], B.Children[Index])) return false;
			return true;
		}

		auto EqualManifest(const FCapturedPackage& A, const FCapturedPackage& B) -> bool
		{
			if (A.CustomVersions != B.CustomVersions || A.Dependencies != B.Dependencies
				|| A.HardReferenceTargets != B.HardReferenceTargets
				|| A.InternalReferences != B.InternalReferences
				|| A.Objects.size() != B.Objects.size()
				|| A.BulkFields != B.BulkFields) return false;
			for (size_t ObjectIndex = 0; ObjectIndex < A.Objects.size(); ++ObjectIndex)
			{
				const auto& Left = A.Objects[ObjectIndex];
				const auto& Right = B.Objects[ObjectIndex];
				if (Left.Id != Right.Id || Left.OuterId != Right.OuterId || Left.ReferenceEnd != Right.ReferenceEnd
					|| Left.ClassName != Right.ClassName || Left.ObjectName != Right.ObjectName
					|| Left.Fields.size() != Right.Fields.size()) return false;
				for (size_t FieldIndex = 0; FieldIndex < Left.Fields.size(); ++FieldIndex)
					if (!EqualNode(Left.Fields[FieldIndex], Right.Fields[FieldIndex])) return false;
			}
			return true;
		}

		class FAuthoredCaptureArchive final : public FObjectArchive
		{
		public:
			FAuthoredCaptureArchive(
				const FCaptureGraph& InGraph,
				const FPackageCaptureOptions& InOptions,
				bool bInCapturePayload)
				: FObjectArchive(MakeArchiveState(InOptions, bInCapturePayload), FArchiveVersionContext{
						std::vector<FArchiveFormatVersion>{FArchiveFormatVersion{FName("DAST"), ObjectPackage::DastFormatVersion}}, {}})
				, Graph(InGraph), Options(InOptions), bCapturePayload(bInCapturePayload)
			{
				Package.Objects.reserve(Graph.Objects.size());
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
				Fail(Code, ToString(CaptureFailure));
			}

			auto TakePackage() -> FCapturedPackage
			{
				Package.Dependencies.assign(Dependencies.begin(), Dependencies.end());
				std::ranges::sort(Package.Dependencies, {}, [](const FPackagePath& Path) {
					return Path.GetView();
				});
				Package.HardReferenceTargets.assign(
					HardReferenceTargets.begin(), HardReferenceTargets.end());
				std::ranges::sort(Package.HardReferenceTargets);
				return std::move(Package);
			}

			auto SerializeRawBytes(FMutableByteView Bytes) -> void override
			{
				if (NodeStack.empty() || !NodeStack.back())
				{
					if (SuppressedDepth == 0)
						FailCapture(EPackageCaptureReason::RawOutsideField, EArchiveFailureCode::MalformedSerializer);
					return;
				}
				if (!bCapturePayload) return;
				NodeStack.back()->Raw.insert(
					NodeStack.back()->Raw.end(), Bytes.begin(), Bytes.end());
			}

			auto SerializeBulkData(
				FArchiveBulkDataValue& Value,
				const FArchiveBulkDataParameters& Parameters) -> void override
			{
				if (IsError() || SuppressedDepth != 0) return;
				const bool bCooked = IsCooking();
				const uint64 FieldIndex = Package.BulkFields.size() + 1;
				if (bCooked && !Value.PayloadId.IsValid())
					Value.PayloadId = {0x434f4f4bu, static_cast<uint32>(FieldIndex >> 32),
						static_cast<uint32>(FieldIndex), 0x4649454cu};
				if (bCooked && Value.ContentHash.IsZero()
					&& Value.Buffer.GetSize() == Value.LogicalSize)
					Value.ContentHash = FXxHash128::HashBuffer(Value.Buffer.GetBytes());
				if (!Value.PayloadId.IsValid() || Value.LogicalSize != Value.StoredSize
					|| (bCapturePayload && (Value.Buffer.GetSize() != Value.LogicalSize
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
				Package.BulkFields.push_back({
					.PayloadId = Value.PayloadId,
					.LogicalByteCount = Value.LogicalSize,
					.StoredByteCount = Value.StoredSize,
					.ContentHash = Value.ContentHash,
					.StorageKind = bExternal ? EPackageBulkStorageKind::External
						: EPackageBulkStorageKind::Inline,
					.SegmentOffset = SegmentOffset,
					.Alignment = Alignment});
				if (NodeStack.empty() || !NodeStack.back())
				{
					FailCapture(EPackageCaptureReason::BulkOutsideValue, EArchiveFailureCode::MalformedSerializer);
					return;
				}
				FCapturedNode& Node = *NodeStack.back();
				if (bCapturePayload)
					Node.BulkBytes.assign(Value.Buffer.GetBytes().begin(), Value.Buffer.GetBytes().end());
				Node.BulkElementSize = Parameters.ElementSize;
				Node.BulkAlignment = Alignment;
				Node.BulkStorage = bExternal ? ObjectPackage::EBulkStorageKind::External : ObjectPackage::EBulkStorageKind::Inline;
			}

			auto SerializeWeakObjectReference(FWeakObjectPtr& Reference) -> void override
			{
				if (IsError() || SuppressedDepth != 0) return;
				auto* Value = Reference.Get();
				if (Options.bCooking || !Value) return SerializeObjectReference(Value);
				if (const auto It = Graph.ObjectIds.find(Value); It != Graph.ObjectIds.end())
					return SerializeExport(It->second);

				const auto* Owner = Value->GetPackage();
				if (!CurrentDObject || !Owner || Owner == &Graph.Package || IsTransientObjectGraph(Value))
					return Append(ECapturedReference::Null);
				if (const auto& Roots = Options.ExternalPackageRoots)
				{
					const auto* Root = LogicalRoot(CurrentDObject, *Roots);
					if (Root && Root == LogicalRoot(Value, *Roots))
						return SerializeObjectReference(Value);
				}

				// Ordinary weak references can reuse an import harvested by a later
				// field, but never create one. Resolve against the final object table.
				if (!bCapturePayload) return;
				Append(ECapturedReference::ExistingImport);
				AppendString(Value->GetObjectPath());
			}

			auto SerializeExport(uint64 Id) -> void
			{
				if (!CurrentObject)
					return FailCapture(EPackageCaptureReason::ReferenceOutsideObject, EArchiveFailureCode::MalformedSerializer);
				Package.InternalReferences.push_back(Id);
				Append(ECapturedReference::Export);
				Append(Id);
			}

			auto SerializeObjectReference(DObject*& Value) -> void override
			{
				if (IsError() || SuppressedDepth != 0) return;
				if (!Value) return Append(ECapturedReference::Null);
				// Selected exports already passed the inherited save and cook policy.
				if (const auto It = Graph.ObjectIds.find(Value); It != Graph.ObjectIds.end())
					return SerializeExport(It->second);

				if (Options.bCooking && !IsObjectIncludedForCook(Value, Options.TargetPlatform))
					return Append(ECapturedReference::Null);
				if (Options.ObjectFilter && !Options.ObjectFilter(Value))
				{
					if (std::ranges::any_of(NodeStack, [](const FCapturedNode* Node) {
						return Node && Node->ReflectedProperty && Node->ReflectedProperty->HasAnyPropertyFlags(EPropertyFlags::EditorOnly);
					})) return Append(ECapturedReference::Null);
					CaptureFailure.ObjectPath = Value->GetObjectPath();
					for (const auto* Node : NodeStack) if (Node && Node->Kind == ENodeKind::Field)
						CaptureFailure.Route.push_back(Node->Field.Name.ToString());
					if (!CaptureFailure.Route.empty()) CaptureFailure.FieldName = CaptureFailure.Route.front();
					return FailCapture(EPackageCaptureReason::InvalidHardReference, EArchiveFailureCode::InvalidObjectReference);
				}
				if (!Options.bCooking && IsTransientObjectGraph(Value)) return Append(ECapturedReference::Null);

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
				Dependencies.insert(TargetPath.GetPackagePath());
				HardReferenceTargets.insert(TargetPath);
				Append(ECapturedReference::Import);
				if (bCapturePayload) AppendString(TargetPath.ToString());
			}

			auto SerializeSoftObjectValue(FSoftObjectPath& Value) -> void override
			{
				if (IsError() || SuppressedDepth != 0) return;
				const uint8 Kind = Value.IsValid() ? 1 : 0;
				Append(Kind);
				if (Kind == 0) return;
				const std::string Path = Value.ToString();
				if (Path.empty() || Path.size() > MaximumPackageStringBytes)
				{
					CaptureFailure.ObjectPath = Path;
					CaptureFailure.Actual = Path.size();
					CaptureFailure.Expected = MaximumPackageStringBytes;
					FailCapture(EPackageCaptureReason::SoftPathLimit, EArchiveFailureCode::InvalidPath);
					return;
				}
				AppendString(Path);
			}

		protected:
			auto OnResolvePropertySaveValue(
				FProperty& Property,
				const void* Container,
				uint32 ArrayIndex,
				FArchivePropertySaveValue& OutValue) -> EArchivePropertySaveDisposition override
			{
				OutValue = {Container, ArrayIndex};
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

			auto OnEnterObject(DObject& Object) -> void override
			{
				CurrentDObject = &Object;
				CurrentOverride = Options.SaveOverrides ? Options.SaveOverrides->FindObject(Object) : nullptr;
				if (Package.Objects.size() >= Graph.Objects.size() || Graph.Objects[Package.Objects.size()] != &Object)
				{
					FailCapture(EPackageCaptureReason::ObjectOutsideGraph, EArchiveFailureCode::InvalidObjectReference);
					return;
				}
				FCapturedObject& Record = Package.Objects.emplace_back();
				Record.Id = Package.Objects.size();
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
				CurrentObject = &Record;
			}

			auto OnLeaveObject() -> void override
			{
				if (CurrentObject) CurrentObject->ReferenceEnd = Package.InternalReferences.size();
				CurrentObject = nullptr;
				CurrentOverride = nullptr;
				ReplacementValues.clear();
				NodeStack.clear();
			}

			auto OnEnterField(const FArchiveFieldView& Field) -> void override
			{
				const bool bTopLevel = NodeStack.empty();
				FProperty* Property = Field.Property ? Field.Property
					: FindNativeFieldProperty(bTopLevel ? CurrentDObject : nullptr, Field);
				const bool bSuppress = SuppressedDepth != 0 || (bTopLevel && Property
					&& Options.PropertyFilter && !Options.PropertyFilter(CurrentDObject, Property));
				if (bSuppress)
				{
					++SuppressedDepth;
					NodeStack.push_back(nullptr);
					return;
				}
				if (!CurrentObject)
				{
					FailCapture(EPackageCaptureReason::FieldOutsideObject, EArchiveFailureCode::MalformedSerializer);
					NodeStack.push_back(nullptr);
					return;
				}
				auto& Children = NodeStack.empty() ? CurrentObject->Fields : NodeStack.back()->Children;
				FCapturedNode& Node = Children.emplace_back();
				Node.Kind = ENodeKind::Field;
				Node.Field = Field.MakeDescriptor();
				Node.ReflectedProperty = Property;
				NodeStack.push_back(&Node);
			}

			auto OnLeaveField() -> void override
			{
				if (NodeStack.empty()) return;
				if (!NodeStack.back() && SuppressedDepth != 0) --SuppressedDepth;
				NodeStack.pop_back();
			}

			auto OnEnterFixedArrayElement(uint64 Index) -> void override { PushPath(ENodeKind::Fixed, Index); }
			auto OnEnterArrayElement(uint64 Index) -> void override { PushPath(ENodeKind::Array, Index); }
			auto OnEnterMapKey(uint64 Index) -> void override { PushPath(ENodeKind::MapKey, Index); }
			auto OnEnterMapValue(uint64 Index) -> void override { PushPath(ENodeKind::MapValue, Index); }
			auto OnLeavePath() -> void override
			{
				if (!NodeStack.empty()) NodeStack.pop_back();
			}

		private:
			static auto MakeArchiveState(
				const FPackageCaptureOptions& InOptions,
				bool bInCapturePayload) -> FArchiveState
			{
				const bool bCooked = InOptions.bCooking;
				return {
					.Direction = EArchiveDirection::Save,
					.Purpose = bCooked ? EArchivePurpose::CookedPackage
						: (bInCapturePayload ? EArchivePurpose::AuthoredPackage
							: EArchivePurpose::Discovery),
					.Capabilities = EArchiveCapability::None,
					.bPersistent = bCooked,
					.bCooking = bCooked,
					.bFilterEditorOnly = bCooked && !InOptions.bRetainEditorOnlyData,
					.Target = InOptions.Target};
			}

			template<typename T> auto Append(const T& Value) -> void
			{
				if (!bCapturePayload || SuppressedDepth != 0) return;
				if (NodeStack.empty() || !NodeStack.back())
				{
					FailCapture(EPackageCaptureReason::ValueOutsideField, EArchiveFailureCode::MalformedSerializer);
					return;
				}
				const auto Bytes = std::as_bytes(std::span{&Value, 1});
				NodeStack.back()->Raw.insert(
					NodeStack.back()->Raw.end(), Bytes.begin(), Bytes.end());
			}

			auto AppendString(std::string_view Value) -> void
			{
				Append(uint64(Value.size()));
				if (!bCapturePayload || SuppressedDepth != 0 || NodeStack.empty() || !NodeStack.back()) return;
				const auto Bytes = std::as_bytes(std::span(Value));
				NodeStack.back()->Raw.insert(
					NodeStack.back()->Raw.end(), Bytes.begin(), Bytes.end());
			}

			auto PushPath(ENodeKind Kind, uint64 Index) -> void
			{
				if (NodeStack.empty() || !NodeStack.back())
				{
					NodeStack.push_back(nullptr);
					return;
				}
				FCapturedNode& Node = NodeStack.back()->Children.emplace_back();
				Node.Kind = Kind;
				Node.Index = Index;
				NodeStack.push_back(&Node);
			}

			const FCaptureGraph& Graph;
			const FPackageCaptureOptions& Options;
			bool bCapturePayload = false;
			FCapturedPackage Package;
			FCapturedObject* CurrentObject = nullptr;
			DObject* CurrentDObject = nullptr;
			std::vector<FCapturedNode*> NodeStack;
			uint32 SuppressedDepth = 0;
			std::unordered_set<FPackagePath> Dependencies;
			std::unordered_set<FSoftObjectPath> HardReferenceTargets;
			const FObjectSaveOverride* CurrentOverride = nullptr;
			std::unordered_map<const FProperty*, FReflectedValueStorage> ReplacementValues;
			uint64 NextExternalOffset = 0;
		};

		auto TranslateArchiveFailure(const FAuthoredCaptureArchive& Archive, const DObject& Object) -> std::expected<void, FPackageCaptureError>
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

		auto PruneUnreachableCookedObjects(const FCapturedPackage& Discovery, FCaptureGraph& Graph)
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

		auto CapturePackage(
			const FCaptureGraph& Graph,
			const FPackageCaptureOptions& Options,
			bool bCapturePayload,
			FCapturedPackage& OutPackage) -> std::expected<void, FPackageCaptureError>
		{
			FAuthoredCaptureArchive Archive(Graph, Options, bCapturePayload);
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
			OutPackage = Archive.TakePackage();
			OutPackage.CustomVersions = Archive.GetVersionContext().CustomVersions;
			std::ranges::sort(OutPackage.CustomVersions);
			return {};
		}

		auto AdaptLinkerType(const FArchiveLogicalTypeDescriptor& Input,
			ObjectPackage::FPropertyTypeName& OutType, FPackageCaptureError& OutError) -> bool
		{
			using K = FArchiveLogicalTypeDescriptor::EKind;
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

		template<typename T>
		auto ReadCaptured(FByteView Bytes, size_t& Offset, T& Out) -> bool
		{
			if (sizeof(T) > Bytes.size() - Offset) return false;
			std::memcpy(&Out, Bytes.data() + Offset, sizeof(T)); Offset += sizeof(T); return true;
		}

		auto ReadCapturedString(FByteView Bytes, size_t& Offset, std::string& Out) -> bool
		{
			uint64 Size = 0;
			if (!ReadCaptured(Bytes, Offset, Size) || Size > Bytes.size() - Offset) return false;
			Out.assign(reinterpret_cast<const char*>(Bytes.data() + Offset), size_t(Size)); Offset += size_t(Size); return true;
		}

		auto FindDeltaField(const std::vector<FDefaultDeltaFieldPlan>* Fields,
			const FArchiveFieldDescriptor& Descriptor) -> const FDefaultDeltaFieldPlan*
		{
			if (!Fields) return nullptr;
			const auto It = std::ranges::find_if(*Fields, [&](const FDefaultDeltaFieldPlan& Candidate) {
				return Candidate.Descriptor.DeclaringType == Descriptor.DeclaringType
					&& Candidate.Descriptor.Name == Descriptor.Name;
			});
			return It == Fields->end() ? nullptr : &*It;
		}

		auto MaterializeProperty(FCapturedNode& Field, const FDefaultDeltaFieldPlan* Delta,
			const FCapturedPackage& Package, std::span<const uint64> InternalReferenceIds,
			ObjectPackage::FLinkerTables& Linker, std::vector<ObjectPackage::FPropertyTag>& Properties,
			FPackageCaptureError& OutError) -> bool;

		auto MaterializeLinkerValue(FCapturedNode& Node, const FArchiveLogicalTypeDescriptor& Type,
			const FCapturedPackage& Package, std::span<const uint64> InternalReferenceIds,
			ObjectPackage::FLinkerTables& Linker, ObjectPackage::FSerializedValue& Out,
			FPackageCaptureError& OutError, const FDefaultDeltaNode* DeltaNode = nullptr) -> bool
		{
			using K = FArchiveLogicalTypeDescriptor::EKind;
			auto Invalid = [&]() {
				OutError = {.Reason = EPackageCaptureReason::ValueManifest, .SchemaName = Type.QualifiedType.ToString(), .FieldName = Node.Field.Name.ToString(), .Actual = Node.Raw.size()}; return false;
			};
			if (Type.Kind == K::FixedArray || Type.Kind == K::Array || Type.Kind == K::Map)
			{
				uint64 Count = Type.Kind == K::FixedArray ? Type.FixedArrayDimension : 0;
				if (Type.Kind != K::FixedArray)
				{
					size_t Offset = 0; if (!ReadCaptured(std::span(Node.Raw), Offset, Count) || Offset != Node.Raw.size()) return Invalid();
				}
				const uint64 ExpectedChildren = Type.Kind == K::Map ? Count * 2 : Count;
				if (Node.Children.size() != ExpectedChildren)
				{
					Invalid(); OutError.Actual = Node.Children.size(); OutError.Expected = ExpectedChildren; return false;
				}
				for (size_t Index = 0; Index < Node.Children.size(); ++Index)
				{
					const auto* ChildType = Type.Kind == K::Map ? (Index % 2 == 0 ? Type.KeyType.get() : Type.ValueType.get()) : Type.ElementType.get();
					if (!ChildType) return Invalid();
					ObjectPackage::FSerializedValue Child;
					const FDefaultDeltaNode* ChildDelta = DeltaNode && Index < DeltaNode->Elements.size() ? DeltaNode->Elements[Index].get() : nullptr;
					if (!MaterializeLinkerValue(Node.Children[Index], *ChildType, Package, InternalReferenceIds,
						Linker, Child, OutError, ChildDelta))
					{
						OutError.Route.insert(OutError.Route.begin(), std::to_string(Index)); return false;
					}
					Out.Elements.push_back(std::move(Child));
				}
				return true;
			}
			if (Type.Kind == K::Struct)
			{
				if (!Node.Raw.empty()) return Invalid();
				Out.Baseline = !DeltaNode || DeltaNode->Baseline == EDefaultDeltaBaselineKind::None
					? EArchiveStructBaseline::Complete
					: DeltaNode->Baseline == EDefaultDeltaBaselineKind::StructTypeDefault
						? EArchiveStructBaseline::TypeDefault : EArchiveStructBaseline::Parent;
				for (FCapturedNode& ChildNode : Node.Children)
				{
					const FDefaultDeltaFieldPlan* DeltaField = FindDeltaField(DeltaNode ? &DeltaNode->Fields : nullptr, ChildNode.Field);
					if (DeltaNode && !DeltaField) return Invalid();
					if (!MaterializeProperty(ChildNode, DeltaField, Package, InternalReferenceIds,
						Linker, Out.Properties, OutError)) return false;
				}
				return true;
			}

			size_t Offset = 0;
			switch (Type.Kind)
			{
			case K::Enum:
			case K::Scalar:
			{
				if (Type.Kind == K::Scalar && Node.Kind == ENodeKind::Field && Node.ReflectedProperty
					&& Node.ReflectedProperty->GetKind() == DurinCodeGen::EPropertyGenFlags::Bool)
				{
					uint8 Encoded = 0; if (!ReadCaptured(std::span(Node.Raw), Offset, Encoded) || Encoded > 1) return Invalid();
					Out.Bool = Encoded != 0; break;
				}
				if (Type.bFloating)
				{
					if (Type.BitWidth == 32) { uint32 Bits = 0; if (!ReadCaptured(std::span(Node.Raw), Offset, Bits)) return Invalid(); Out.FloatingBits = Bits; }
					else if (!ReadCaptured(std::span(Node.Raw), Offset, Out.FloatingBits)) return Invalid();
				}
				else if (Type.BitWidth == 8) { uint8 Bits = 0; if (!ReadCaptured(std::span(Node.Raw), Offset, Bits)) return Invalid(); if (Type.bSigned) Out.Signed = int8(Bits); else Out.Unsigned = Bits; }
				else if (Type.BitWidth == 16) { uint16 Bits = 0; if (!ReadCaptured(std::span(Node.Raw), Offset, Bits)) return Invalid(); if (Type.bSigned) Out.Signed = int16(Bits); else Out.Unsigned = Bits; }
				else if (Type.BitWidth == 32) { uint32 Bits = 0; if (!ReadCaptured(std::span(Node.Raw), Offset, Bits)) return Invalid(); if (Type.bSigned) Out.Signed = int32(Bits); else Out.Unsigned = Bits; }
				else { uint64 Bits = 0; if (!ReadCaptured(std::span(Node.Raw), Offset, Bits)) return Invalid(); if (Type.bSigned) Out.Signed = int64(Bits); else Out.Unsigned = Bits; }
				break;
			}
			case K::String: case K::Name:
				if (!ReadCapturedString(Node.Raw, Offset, Out.Text)) return Invalid();
				break;
			case K::Guid:
				if (!ReadCaptured(std::span(Node.Raw), Offset, Out.Guid.A) || !ReadCaptured(std::span(Node.Raw), Offset, Out.Guid.B)
					|| !ReadCaptured(std::span(Node.Raw), Offset, Out.Guid.C) || !ReadCaptured(std::span(Node.Raw), Offset, Out.Guid.D)) return Invalid();
				break;
			case K::Bytes:
				Out.Bytes = Node.Raw; Offset = Node.Raw.size(); break;
			case K::BulkData:
				if (Node.BulkStorage == ObjectPackage::EBulkStorageKind::Unset
					|| Node.BulkElementSize == 0 || Node.BulkAlignment == 0) return Invalid();
				Out.Bytes = std::move(Node.BulkBytes);
				Out.BulkElementSize = static_cast<uint32>(Node.BulkElementSize);
				Out.BulkAlignment = Node.BulkAlignment;
				Out.BulkStorage = Node.BulkStorage;
				break;
			case K::Object:
			case K::WeakObject:
			{
				ECapturedReference ReferenceTag;
				if (!ReadCaptured(std::span(Node.Raw), Offset, ReferenceTag) || ReferenceTag > ECapturedReference::ExistingImport
					|| (ReferenceTag == ECapturedReference::ExistingImport && Type.Kind != K::WeakObject)) return Invalid();
				if (ReferenceTag == ECapturedReference::Export)
				{
					uint64 CapturedId = 0;
					if (!ReadCaptured(std::span(Node.Raw), Offset, CapturedId) || CapturedId == 0
						|| CapturedId > InternalReferenceIds.size()) return Invalid();
					if (!ObjectPackage::FPackageIndex::TryExport(
						InternalReferenceIds[CapturedId - 1] - 1, Out.Reference)) return Invalid();
				}
				if (ReferenceTag == ECapturedReference::Import || ReferenceTag == ECapturedReference::ExistingImport)
				{
					std::string Path; if (!ReadCapturedString(Node.Raw, Offset, Path)) return Invalid();
					const auto It = std::ranges::find_if(Package.HardReferenceTargets,
						[&](const FSoftObjectPath& Value) { return Value.ToString() == Path; });
					if (It == Package.HardReferenceTargets.end())
					{
						if (ReferenceTag == ECapturedReference::ExistingImport) break;
						return Invalid();
					}
					if (!ObjectPackage::FPackageIndex::TryImport(
						std::distance(Package.HardReferenceTargets.begin(), It), Out.Reference)) return Invalid();
				}
				break;
			}
			case K::SoftObject:
			{
				uint8 ReferenceTag = 0;
				if (!ReadCaptured(std::span(Node.Raw), Offset, ReferenceTag) || ReferenceTag > 1) return Invalid();
				if (ReferenceTag == 1)
				{
					if (!ReadCapturedString(Node.Raw, Offset, Out.Text)) return Invalid();
					FSoftObjectPath Path;
					if (const auto PathResult = FSoftObjectPath::TryCreateWithDiagnostic(Out.Text, Path); !PathResult)
					{
						Invalid(); OutError.Cause = PathResult.error(); return false;
					}
					Linker.Metadata.SoftPackageDependencies.push_back(Path.GetPackagePath());
				}
				break;
			}
			default: return Invalid();
			}
			return Offset == Node.Raw.size() || Invalid();
		}

		auto MaterializeProperty(FCapturedNode& Field, const FDefaultDeltaFieldPlan* Delta,
			const FCapturedPackage& Package, std::span<const uint64> InternalReferenceIds,
			ObjectPackage::FLinkerTables& Linker, std::vector<ObjectPackage::FPropertyTag>& Properties,
			FPackageCaptureError& OutError) -> bool
		{
			if (Delta && Delta->Disposition == EDefaultDeltaDisposition::Omitted) return true;
			ObjectPackage::FPropertyTag Tag{.DeclaringType = Field.Field.DeclaringType.ToString(),
				.FieldName = Field.Field.Name.ToString(),
				.Provenance = Delta && Delta->Provenance == EDefaultDeltaProvenance::Forced
					? ObjectPackage::EPropertyProvenance::Forced : ObjectPackage::EPropertyProvenance::Explicit};
			if (Field.ReflectedProperty && Field.ReflectedProperty->GetKind() == DurinCodeGen::EPropertyGenFlags::Bool)
				Tag.Type = ObjectPackage::FPropertyTypeName::TryIntern(ObjectPackage::EValueKind::Bool);
			else if (!AdaptLinkerType(Field.Field.LogicalType, Tag.Type, OutError))
			{
				OutError.SchemaName = Tag.DeclaringType;
				OutError.FieldName = Tag.FieldName;
				return false;
			}
			if (!MaterializeLinkerValue(Field, Field.Field.LogicalType, Package, InternalReferenceIds,
				Linker, Tag.Value, OutError, Delta ? Delta->Value.get() : nullptr))
			{
				OutError.Route.insert(OutError.Route.begin(), Tag.FieldName);
				return false;
			}
			Properties.push_back(std::move(Tag));
			return true;
		}

		auto BuildLinkerTables(FCapturedPackage& Captured, const FPackageCaptureOptions& Options,
			const FPackagePath& PackagePath,
			const FCaptureGraph& Graph, const FDefaultDeltaPlan& DeltaPlan,
			ObjectPackage::FLinkerTables& Out, FPackageCaptureError& OutError) -> bool
		{
			ObjectPackage::FLinkerTables Linker;
			Linker.Metadata.PackagePath = PackagePath;
			Linker.Metadata.HardPackageDependencies = Captured.Dependencies;
			for (const FSoftObjectPath& Target : Captured.HardReferenceTargets)
				Linker.Imports.push_back({.ObjectPath = Target});
			Linker.Metadata.CustomVersions = std::move(Captured.CustomVersions);
			std::vector<std::string> Paths(Captured.Objects.size());
			for (const auto& Object : Captured.Objects)
			{
				if (Object.Id == 0 || Object.Id > Captured.Objects.size() || Object.OuterId >= Object.Id)
				{
					OutError = {.Reason = EPackageCaptureReason::ObjectTopology, .ObjectPath = Object.ObjectName, .Actual = Object.Id, .Expected = Captured.Objects.size()}; return false;
				}
				const std::string OuterPath = Object.OuterId == 0 ? std::string{} : Paths[Object.OuterId - 1];
				const std::string Path = OuterPath.empty() ? Object.ObjectName : OuterPath + "/" + Object.ObjectName;
				Paths[Object.Id - 1] = Path;
			}
			if (Graph.Objects.size() != Captured.Objects.size() || DeltaPlan.Objects.size() != Captured.Objects.size())
			{
				OutError = {.Reason = EPackageCaptureReason::DeltaGraph, .Actual = DeltaPlan.Objects.size(), .Expected = Captured.Objects.size()}; return false;
			}
			std::vector<size_t> CanonicalOrder(Captured.Objects.size());
			for (size_t Index = 0; Index < CanonicalOrder.size(); ++Index) CanonicalOrder[Index] = Index;
			std::ranges::sort(CanonicalOrder, [&](size_t LeftIndex, size_t RightIndex) {
				const auto& Left = Captured.Objects[LeftIndex];
				const auto& Right = Captured.Objects[RightIndex];
				const std::string_view LeftOuter = Left.OuterId == 0 ? std::string_view{} : Paths[Left.OuterId - 1];
				const std::string_view RightOuter = Right.OuterId == 0 ? std::string_view{} : Paths[Right.OuterId - 1];
				if (LeftOuter.empty() != RightOuter.empty()) return LeftOuter.empty();
				if (LeftOuter != RightOuter) return LeftOuter < RightOuter;
				if (Left.ClassName != Right.ClassName) return Left.ClassName < Right.ClassName;
				return Left.ObjectName < Right.ObjectName;
			});
			std::vector<uint64> InternalReferenceIds(Captured.Objects.size());
			for (size_t CanonicalIndex = 0; CanonicalIndex < CanonicalOrder.size(); ++CanonicalIndex)
				InternalReferenceIds[CanonicalOrder[CanonicalIndex]] = CanonicalIndex + 1;
			for (size_t CanonicalIndex = 0; CanonicalIndex < CanonicalOrder.size(); ++CanonicalIndex)
			{
				const size_t SourceIndex = CanonicalOrder[CanonicalIndex];
				const auto& Object = Captured.Objects[SourceIndex];
				ObjectPackage::FPackageIndex Outer;
				if (Object.OuterId != 0 && !ObjectPackage::FPackageIndex::TryExport(
					InternalReferenceIds[Object.OuterId - 1] - 1, Outer))
				{
					OutError = {.Reason = EPackageCaptureReason::OuterTopology, .ObjectPath = Object.ObjectName, .Actual = Object.OuterId}; return false;
				}
				Linker.Exports.push_back({.ObjectName = Object.ObjectName,
					.ClassName = Object.ClassName, .Outer = Outer, .ObjectFlags = Object.ObjectFlags});
			}

			for (size_t SourceIndex = 0; SourceIndex < Graph.Objects.size(); ++SourceIndex)
			{
				if (Captured.Objects[SourceIndex].OuterId) continue;
				auto* Asset = Graph.Objects[SourceIndex];
				ObjectPackage::FPackageIndex Export;
				FTopLevelAssetPath AssetPath;
				FSoftObjectPath RedirectDestination;
				const auto PathResult = FTopLevelAssetPath::TryCreateWithDiagnostic(PackagePath, Asset->GetName(), AssetPath);
				if (!ObjectPackage::FPackageIndex::TryExport(
						InternalReferenceIds[SourceIndex] - 1, Export) || !PathResult)
				{
					OutError = {.Reason = EPackageCaptureReason::AssetIdentity, .ObjectPath = Asset->GetObjectPath()};
					if (!PathResult) OutError.Cause = PathResult.error();
					return false;
				}
				if (const auto It = Options.RedirectDestinations.find(Asset);
					It != Options.RedirectDestinations.end()) RedirectDestination = It->second;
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

			for (size_t CanonicalIndex = 0; CanonicalIndex < CanonicalOrder.size(); ++CanonicalIndex)
			{
				const size_t SourceIndex = CanonicalOrder[CanonicalIndex];
				auto& Object = Captured.Objects[SourceIndex];
				const auto& DeltaObject = DeltaPlan.Objects[SourceIndex];
				if (DeltaObject.Object != Graph.Objects[SourceIndex])
				{
					OutError = {.Reason = EPackageCaptureReason::DeltaObject, .ObjectPath = Paths[SourceIndex]};
					return false;
				}
				Linker.Exports[CanonicalIndex].bUseClassDefaults = DeltaObject.ClassDefaultObject != nullptr;
				for (auto& Field : Object.Fields)
				{
					const FDefaultDeltaFieldPlan* DeltaField = FindDeltaField(&DeltaObject.Fields, Field.Field);
					if (!DeltaField) { OutError = {.Reason = EPackageCaptureReason::MissingDeltaField, .ObjectPath = Paths[Object.Id - 1], .SchemaName = Field.Field.DeclaringType.ToString(), .FieldName = Field.Field.Name.ToString()}; return false; }
					if (!MaterializeProperty(Field, DeltaField, Captured, InternalReferenceIds,
						Linker, Linker.Exports[CanonicalIndex].Properties, OutError))
					{
						OutError.ObjectPath = Paths[Object.Id - 1];
						return false;
					}
				}
			}
			std::ranges::sort(Linker.Metadata.SoftPackageDependencies);
			Linker.Metadata.SoftPackageDependencies.erase(std::ranges::unique(
				Linker.Metadata.SoftPackageDependencies).begin(),
				Linker.Metadata.SoftPackageDependencies.end());
			Out = std::move(Linker); return true;
		}

	}

}

namespace Durin
{
	static auto FormatCaptureDeltaFailure(const FDefaultDeltaDiagnostic& DeltaDiagnostic) -> std::string
	{
		auto ReasonName = [](EDefaultDeltaFailureReason Reason) -> std::string_view {
			switch (Reason)
			{
			case EDefaultDeltaFailureReason::InvalidInput: return "InvalidInput";
			case EDefaultDeltaFailureReason::MissingClassDefault: return "MissingClassDefault";
			case EDefaultDeltaFailureReason::DefaultObjectGraphFailure: return "DefaultObjectGraphFailure";
			case EDefaultDeltaFailureReason::ArchiveFailure: return "ArchiveFailure";
			case EDefaultDeltaFailureReason::ManifestMismatch: return "ManifestMismatch";
			case EDefaultDeltaFailureReason::DuplicateField: return "DuplicateField";
			case EDefaultDeltaFailureReason::UnsupportedLogicalType: return "UnsupportedLogicalType";
			case EDefaultDeltaFailureReason::UnsupportedIdentity: return "UnsupportedIdentity";
			case EDefaultDeltaFailureReason::MissingStructDefault: return "MissingStructDefault";
			case EDefaultDeltaFailureReason::DepthLimit: return "DepthLimit";
			case EDefaultDeltaFailureReason::FieldLimit: return "FieldLimit";
			case EDefaultDeltaFailureReason::PathLimit: return "PathLimit";
			case EDefaultDeltaFailureReason::AuthoredOverrideFailure: return "AuthoredOverrideFailure";
			default: return "Unknown";
			}
		};
		std::string Message = std::format(
			"Default-relative logical planning failed: reason={}, path='{}'",
			ReasonName(DeltaDiagnostic.Reason), DeltaDiagnostic.LogicalPath);
		if (DeltaDiagnostic.ApplicableLimit != 0)
			Message += std::format(", observed={}, limit={}",
				DeltaDiagnostic.ObservedValue, DeltaDiagnostic.ApplicableLimit);
		Message += ".";
		return Message;
	}

	auto ToString(const FPackageCaptureError& Error) -> std::string
	{
		if (!std::holds_alternative<std::monostate>(Error.Cause))
			return std::visit([](const auto& Cause) -> std::string {
				using T = std::decay_t<decltype(Cause)>;
				if constexpr (std::is_same_v<T, std::monostate>) return {};
				else if constexpr (std::is_same_v<T, FDefaultDeltaDiagnostic>) return FormatCaptureDeltaFailure(Cause);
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
		case EPackageCaptureReason::DeltaGraph: return "Delta plan object graph differs from Archive discovery.";
		case EPackageCaptureReason::DeltaObject: return "Delta plan object does not match the captured export.";
		case EPackageCaptureReason::OuterTopology: return "Captured object has invalid Outer topology.";
		case EPackageCaptureReason::AssetIdentity: return "A top-level asset has invalid linker identity.";
		case EPackageCaptureReason::MissingDeltaField: return "Delta plan is missing an Archive field.";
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
		case EPackageCaptureReason::DefaultDelta: return "Default-relative logical planning failed.";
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

	auto CapturePackageLinker(DPackage* Package, EDefaultDeltaMode DeltaMode,
		const FPackageCaptureOptions& Options,
		ObjectPackage::FLinkerTables& OutLinker, FPackageExportSnapshot* OutExports) -> std::expected<void, FPackageCaptureError>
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
		if (Options.bCooking
			&& (Options.Target.Platform.empty() || Options.Target.Profile.empty()))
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
			if (Options.SaveOverrides)
				if (const auto* Override = Options.SaveOverrides->FindObject(*Object); Override && Override->OmitsObject())
					return false;
			return Options.bCooking ? IsObjectIncludedForCook(Object, Options.TargetPlatform, Object->GetOuter())
				: !Object->HasAnyObjectFlags(EObjectFlags::Transient);
		};
		std::vector<FPackagePath> BuildDependencies;
		// One notification per logical capture, before either archive pass. Hooks
		// may adjust transient save state but cannot extend the captured graph.
		// In pre-order, a skipped subtree ends at the first object whose
		// parent precedes its root. No descendants need their own policy check.
		uint64 SkippedRoot = 0;
		const bool IncludePackage = Included(Package);
		for (DObject* Object : Graph.Objects)
		{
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
			if (Options.ObjectFilter && !Options.ObjectFilter(Object)) continue;
			FObjectPreSaveContext Context{Options.TargetPlatform};
			Object->PreSave(Context);
			if (!Context.Result)
				return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::ArchiveFailure,
					.ObjectPath = Object->GetObjectPath(), .ArchiveCode = EArchiveFailureCode::InvalidData,
					.Message = std::move(Context.Result.Diagnostic)});
			if (!Options.bCooking)
			{
				FObjectCookContext Dependencies;
				Dependencies.Package = Package->GetPackagePath();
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
			if (Object->HasAnyObjectFlags(EObjectFlags::Transient)) SkippedRoot = Graph.ObjectIds.at(Object);
		}
		if (!Graph.IsUnchanged())
			return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::DiscoveryMutation});
		const auto EffectiveDeltaMode = Options.bCooking || (Options.SaveOverrides && !Options.SaveOverrides->IsEmpty())
			? EDefaultDeltaMode::NoDelta : DeltaMode;
		if (EffectiveDeltaMode == EDefaultDeltaMode::Enabled)
		{
			std::vector<DClass*> Classes;
			Classes.reserve(Graph.Objects.size());
			for (DObject* Object : Graph.Objects) Classes.push_back(Object->GetClass());
			if (!Private::CreateClassDefaultObjectsForBatch(Classes))
				return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::ClassDefaults});
		}
		if (Options.SaveOverrides)
		{
			for (const auto& [Object, Override] : Options.SaveOverrides->GetObjects())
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
		if (Options.ObjectFilter)
			Graph.Filter([&](DObject* Object, size_t) { return Options.ObjectFilter(Object); });
		PackagePrivate::FCapturedPackage Discovery;
		auto Discover = [&]() -> std::expected<void, FPackageCaptureError> {
			auto Result = PackagePrivate::CapturePackage(Graph, Options, false, Discovery);
			if (!Result) return Result;
			if (!Graph.IsUnchanged())
				return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::DiscoveryMutation});
			return {};
		};
		if (auto Result = Discover(); !Result) return Result;
		if (Options.bCooking && !Options.bRetainEditorOnlyData)
		{
			const auto Pruned = PackagePrivate::PruneUnreachableCookedObjects(Discovery, Graph);
			if (!Pruned) return std::unexpected(Pruned.error());
			// Dropped objects may have contributed imports, bulk fields or versions.
			if (*Pruned)
				if (auto Result = Discover(); !Result) return Result;
		}
		PackagePrivate::FCapturedPackage Captured;
		if (auto Result = PackagePrivate::CapturePackage(Graph, Options, true, Captured); !Result) return Result;
		if (!Graph.IsUnchanged() || !PackagePrivate::EqualManifest(Discovery, Captured))
		{
			return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::EmissionMutation});
		}

		FDefaultDeltaPlan DeltaPlan;
		FDefaultDeltaDiagnostic DeltaDiagnostic;
		FArchiveState DeltaContext;
		if (Options.bCooking)
		{
			DeltaContext.bPersistent = true;
			DeltaContext.bCooking = true;
			DeltaContext.bFilterEditorOnly = !Options.bRetainEditorOnlyData;
			DeltaContext.Target = Options.Target;
		}
		if (!BuildDefaultDeltaPlan(Graph.Objects, EffectiveDeltaMode, DeltaPlan, &DeltaDiagnostic, DeltaContext))
		{
			return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::DefaultDelta, .Cause = DeltaDiagnostic});
		}
		if (!Graph.IsUnchanged())
			return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::EmissionMutation});
		FPackageCaptureError LinkerError;
		if (!PackagePrivate::BuildLinkerTables(Captured, Options, PackagePath, Graph, DeltaPlan, OutLinker, LinkerError))
		{
			return std::unexpected(std::move(LinkerError));
		}
#if DURIN_WITH_EDITORONLY_DATA
		if (Package->HasThumbnailMap() && (!Options.bCooking || Options.bRetainEditorOnlyData))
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
		if (OutExports) *OutExports = FPackageExportSnapshot(Graph.Objects);
		return {};
	}

}
