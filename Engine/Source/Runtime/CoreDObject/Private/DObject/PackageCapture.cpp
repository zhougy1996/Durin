#include "DObject/PackageCapture.h"
#include <exception>
#include "Serialization/StructuredArchiveFormatter.h"
#include "Containers/InlineAllocator.h"
#include "DObject/PackageContainer.h"
#include "DObject/PackageTypeSignature.h"
#include "PackageDefaults.h"
#include "PackageFormatInternal.h"
#include "PropertyIdentityPrivate.h"
#include "DObject/OverridableManager.h"
#include "DObject/DurinPropertyTypes.h"
#include "ArchiveFields.h"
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
	auto MakePackageType(const FArchiveLogicalTypeDescriptor& Type)
		-> std::expected<ObjectPackage::FPropertyTypeName, EPackageCaptureReason>
	{
		using K = FArchiveLogicalTypeDescriptor::EKind;
		using V = ObjectPackage::EValueKind;
		using T = ObjectPackage::FPropertyTypeName;
		const auto Invalid = std::unexpected(EPackageCaptureReason::InvalidFieldType);
		V Kind;
		std::string Name;
		uint64 Parameter = 0;
		std::array<T, 2> Children;
		size_t Count = 0;
		switch (Type.Kind)
		{
		case K::Bool: Kind = V::Bool; break;
		case K::Byte: Kind = V::Byte; break;
		case K::Scalar:
		case K::Enum:
			if (Type.bFloating)
			{
				if (Type.Kind == K::Enum || (Type.BitWidth != 32 && Type.BitWidth != 64)) return Invalid;
				Kind = Type.BitWidth == 32 ? V::F32 : V::F64;
			}
			else
			{
				switch (Type.BitWidth)
				{
				case 8: Kind = Type.bSigned ? V::I8 : V::U8; break;
				case 16: Kind = Type.bSigned ? V::I16 : V::U16; break;
				case 32: Kind = Type.bSigned ? V::I32 : V::U32; break;
				case 64: Kind = Type.bSigned ? V::I64 : V::U64; break;
				default: return Invalid;
				}
				if (Type.Kind == K::Enum)
				{
					Parameter = static_cast<uint64>(Kind);
					Kind = V::Enum;
					Name = Type.QualifiedType.ToString();
				}
			}
			break;
		case K::String: Kind = V::String; break;
		case K::Name: Kind = V::Name; break;
		case K::Guid: Kind = V::Guid; break;
		case K::Bytes: Kind = V::Bytes; break;
		case K::BulkData: Kind = V::BulkData; break;
		case K::Object: case K::WeakObject: case K::SoftObject:
			Kind = Type.Kind == K::SoftObject ? V::SoftReference : V::HardReference;
			Name = Type.QualifiedType.ToString();
			break;
		case K::Struct:
			Kind = V::Struct;
			Parameter = Type.NativeFieldVersion;
			Name = Type.QualifiedType.ToString();
			break;
		case K::Array: case K::FixedArray: case K::Map:
		{
			const bool Map = Type.Kind == K::Map;
			Kind = Map ? V::Map : Type.Kind == K::Array ? V::Array : V::FixedArray;
			if (Kind == V::FixedArray) Parameter = Type.FixedArrayDimension;
			const FArchiveLogicalTypeDescriptor* Parts[] = {
				Map ? Type.KeyType.get() : Type.ElementType.get(), Type.ValueType.get()};
			Count = Map ? 2 : 1;
			for (size_t I = 0; I < Count; ++I)
			{
				if (!Parts[I]) return std::unexpected(EPackageCaptureReason::MissingChildType);
				const auto Child = MakePackageType(*Parts[I]);
				if (!Child) return std::unexpected(Child.error());
				Children[I] = *Child;
			}
			break;
		}
		default: return Invalid;
		}
		const auto Result = T::TryIntern(Kind, Name, Parameter, std::span(Children).first(Count));
		if (Result.IsEmpty()) return Invalid;
		return Result;
	}

	auto MakePackageType(FProperty& Property) -> ObjectPackage::FPropertyTypeName
	{
		using G = DurinCodeGen::EPropertyGenFlags;
		const auto CanBind = [](this auto&& Self, FProperty* Field) -> bool {
			if (!Field) return false;
			switch (Field->GetKind())
			{
			case G::Object: return Field->IsObjectPtrWrapper();
			case G::Array: return Self(static_cast<FArrayProperty*>(Field)->GetInner());
			case G::Map:
			{
				auto* Map = static_cast<FMapProperty*>(Field);
				return Self(Map->GetKeyProp()) && Self(Map->GetValueProp());
			}
			case G::None: return false;
			default: return true;
			}
		};
		if (!CanBind(&Property)) return {};
		const FArchiveFieldView Field{.Property = &Property};
		return MakePackageType(Field.MakeDescriptor().LogicalType).value_or(ObjectPackage::FPropertyTypeName{});
	}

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
			if (Package.GetPackagePathIdentity() != Path || !Package.IsFullyLoaded()) return false;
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

		auto Filter(auto Keep) -> void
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

		using K = FArchiveLogicalTypeDescriptor::EKind;

		// These facts describe reflected types, independent of object order or
		// container length. A recursive or incomplete type requires a local visit.
		struct FDeltaTraits
		{
			bool Reference = false;
			bool Bulk = false;
			bool Required = false;

			auto Include(FDeltaTraits Other) -> void
			{
				Reference |= Other.Reference;
				Bulk |= Other.Bulk;
				Required |= Other.Required;
			}
		};

		struct FPackageHarvester
		{
			explicit FPackageHarvester(const FCaptureGraph& InGraph) : Graph(InGraph), Candidates(Graph.Objects.size())
			{
				Objects.reserve(Candidates.size());
			}

			static constexpr auto SelectionFlags = ObjectPackage::PackageLoadFlags | EObjectFlags::Transient;

			struct FCandidate
			{
				size_t Outer = 0;
				EObjectFlags Flags{};
				ObjectPackage::FPackageIndex Index;
				bool bScheduled = false;
				bool bUseClassDefaults = false;
			};

			const FCaptureGraph& Graph;
			std::vector<FCandidate> Candidates;
			std::vector<DObject*> Objects;
			ObjectPackage::FLinkerTables Linker;
			ObjectPackage::Private::FLinkerSave* Save = nullptr;

			// Freeze local membership before calling any serializer. In a stripped
			// Cook only roots are initially scheduled. References extend the queue.
			auto Select(bool bReachableOnly) -> bool
			{
				for (size_t I = 0; I < Candidates.size(); ++I)
				{
					auto* Object = Graph.Objects[I];
					auto& Entry = Candidates[I];
					Entry.Flags = Object->GetObjectFlags() & SelectionFlags;
					if (Object->GetOuter() != &Graph.Package)
					{
						auto It = Graph.ObjectIds.find(Object->GetOuter());
						if (It == Graph.ObjectIds.end() || It->second > I) return false;
						Entry.Outer = It->second;
					}
					if (bReachableOnly && Entry.Outer) continue;
					Entry.bScheduled = true;
					if (!Save && !ObjectPackage::FPackageIndex::TryExport(Objects.size(), Entry.Index)) return false;
					Objects.push_back(Object);
				}
				return true;
			}

			auto Schedule(size_t Id, ObjectPackage::FPackageIndex& Out) -> bool
			{
				const auto& Index = Candidates[Id - 1].Index;
				if (Candidates[Id - 1].bScheduled)
				{
					Out = Index;
					return true;
				}
				if (Save && Save->Main) return false;
				// Record the missing chain in the queue itself, then put Outers first.
				const size_t Start = Objects.size();
				while (Id && !Candidates[Id - 1].bScheduled)
				{
					Objects.push_back(Graph.Objects[Id - 1]);
					Id = Candidates[Id - 1].Outer;
				}
				std::ranges::reverse(std::span(Objects).subspan(Start));
				for (size_t I = Start; I < Objects.size(); ++I)
				{
					auto& Entry = Candidates[Graph.ObjectIds.at(Objects[I]) - 1];
					Entry.bScheduled = true;
					if (!Save && !ObjectPackage::FPackageIndex::TryExport(I, Entry.Index)) return false;
				}
				Out = Index;
				return true;
			}

			auto AddExport(DObject& Object, const FCandidate& Entry) -> ObjectPackage::FPackageExport&
			{
				auto& Export = Linker.Exports.emplace_back();
				Export.ObjectName = Object.GetName();
				Export.ClassName = Object.GetClass()->GetQualifiedName().ToString();
				Export.ObjectFlags = Entry.Flags & ObjectPackage::PackageLoadFlags;
				Export.bUseClassDefaults = Entry.bUseClassDefaults;
				if (Entry.Outer) Export.Outer = Candidates[Entry.Outer - 1].Index;
				return Export;
			}

			// Live references have no wire index during harvest. Publish slots once,
			// after reachability is closed and before registry or value emission.
			auto FreezeTables() -> bool
			{
				using namespace ObjectPackage;
				std::ranges::sort(Linker.Imports, ObjectPackage::Private::BytewiseLess,
					[](const FPackageImport& Import) { return Import.ObjectPath.ToString(); });
				for (size_t I = 0; I < Linker.Imports.size(); ++I)
					if (!FPackageIndex::TryImport(I, ImportIds.at(Linker.Imports[I].ObjectPath))) return false;

				std::vector<std::string> Paths(Candidates.size());
				for (size_t I = 0; I < Candidates.size(); ++I)
				{
					const auto& Entry = Candidates[I];
					if (!Entry.bScheduled) continue;
					if (Entry.Outer) Paths[I] = Paths[Entry.Outer - 1] + "/";
					Paths[I] += Graph.Objects[I]->GetName();
				}
				auto Slot = [&](DObject* Object) { return Graph.ObjectIds.at(Object) - 1; };
				std::ranges::sort(Objects, ObjectPackage::Private::BytewiseLess,
					[&](DObject* Object) -> const std::string& { return Paths[Slot(Object)]; });
				Save->ExportPaths.reserve(Objects.size());
				for (DObject* Object : Objects)
				{
					const auto Id = Slot(Object);
					auto& Entry = Candidates[Id];
					if (!FPackageIndex::TryExport(Linker.Exports.size(), Entry.Index)) return false;
					Save->ExportPaths.push_back(std::move(Paths[Id]));
					AddExport(*Object, Entry);
				}
				return true;
			}

			auto IsSelectionValid() const -> bool
			{
				for (size_t I = 0; I < Candidates.size(); ++I)
					if ((Graph.Objects[I]->GetObjectFlags() & SelectionFlags)
						!= Candidates[I].Flags) return false;
				return true;
			}

			// A weak use may intern a path, but only a required import gets a local index.
			std::unordered_map<FSoftObjectPath, ObjectPackage::FPackageIndex> ImportIds;

			auto Import(const FSoftObjectPath& Path, ObjectPackage::FSerializedValue* Out) -> bool
			{
				if (Save && Save->Main)
				{
					const auto It = ImportIds.find(Path);
					if (It == ImportIds.end()) return false;
					if (Out) Out->Reference = It->second;
					return true;
				}
				auto [It, Added] = ImportIds.try_emplace(Path);
				auto& Index = It->second;
				if (Save ? Added : Index.IsNull())
				{
					if (!Save && !ObjectPackage::FPackageIndex::TryImport(Linker.Imports.size(), Index)) return false;
					Linker.Imports.push_back({.ObjectPath = Path});
					Linker.Metadata.HardPackageDependencies.push_back(Path.GetPackagePath());
				}
				if (Out) Out->Reference = Index;
				return true;
			}
		};

		auto ResolveFieldProperty(const FArchiveFieldView& Field) -> FProperty*
		{
			if (Field.Property || Field.Name.IsNone()) return Field.Property;
			DStructBase* Owner = FindClassByQualifiedName(Field.DeclaringType);
			if (!Owner) Owner = FindStructByQualifiedName(Field.DeclaringType);
			return Owner ? Owner->FindPropertyByName(Field.Name, EPropertyScope::DeclaredOnly) : nullptr;
		}

		using EProvenance = ObjectPackage::EPropertyProvenance;

		enum class EFieldAction : uint8 { Emit, Visit, Exclude };

		struct FChildPolicy
		{
			const void* Defaults = nullptr;
			bool RelativeElements = false;
			bool OverriddenChildren = false;
		};

		struct FDropEmptyPatch {};
		struct FRequireDescendant
		{
			size_t SoftDependencyCheckpoint;
			size_t WeakUseCheckpoint;
		};
		using FCloseRule = std::variant<std::monostate, FDropEmptyPatch, FRequireDescendant>;

		struct FFieldSelection
		{
			EFieldAction Action = EFieldAction::Emit;
			EProvenance Provenance = EProvenance::Explicit;
			FChildPolicy Children;
			FCloseRule Close;
		};

		// Tagged storage for one save. Capture policy and the formatter share these frames.
		struct FPackageSaveOutput
		{
			struct FScope
			{
				FArchiveLogicalTypeDescriptor Type;
				size_t PathLength;
				bool bField = false;
				bool bEditorOnly = false;
				bool ContainsRequired = false;
				bool bAssigned = false;
				bool bEmit = false;
				bool bHasFields = false;
				EArchiveStructBaseline Baseline = EArchiveStructBaseline::Complete;
				uint64 Start = 0, SizePosition = 0, BulkStart = 0;
				ObjectPackage::FSerializedValue* Output = nullptr;
				FChildPolicy Children;
				FCloseRule Close;
				ObjectPackage::FPropertyTypeName LinkerType;
				ObjectPackage::FContainerLayout Layout;
				FMutableByteView PackedTarget;
				// Next storage position within a container.
				size_t Cursor = 0;
				std::optional<uint64> Expected;
			};

			// Only detached edits own nested values. Both live visits reuse one leaf.
			ObjectPackage::Private::FLinkerSave* Save = nullptr;
			ObjectPackage::FSerializedValue Leaf;
			ObjectPackage::FPackageExport* Export = nullptr;
			TInlineArray<FScope, 4> Stack;

			// ImportIds keeps references stable across rehash. Tags and elements can
			// move as siblings are appended, so retain positions only for forward uses.
			struct FWeakUse
			{
				const ObjectPackage::FPackageIndex* Import;
				size_t ExportIndex;
				size_t FieldIndex;
				TInlineArray<size_t, 2> Children;
			};
			std::vector<FWeakUse> WeakUses;

			auto WeakReference(FPackageHarvester& Writer, const FSoftObjectPath& Path) -> void
			{
				if (Save)
				{
					if (Save->Main)
						if (auto It = Writer.ImportIds.find(Path); It != Writer.ImportIds.end()) Leaf.Reference = It->second;
					return;
				}
				const auto& Index = Writer.ImportIds[Path];
				const auto Frames = Stack.View();
				if (!Index.IsNull())
				{
					Frames.back().Output->Reference = Index;
					return;
				}
				auto& Use = WeakUses.emplace_back(&Index, Writer.Linker.Exports.size() - 1, Export->Properties.size() - 1);
				for (const auto& Parent : Frames.first(Frames.size() - 1))
				{
					const auto& Value = *Parent.Output;
					Use.Children.Push((Parent.Type.Kind == K::Struct ? Value.Properties.size() : Value.Elements.size()) - 1);
				}
			}

			auto ResolveWeakReferences(ObjectPackage::FLinkerTables& Linker) const -> void
			{
				for (const auto& Use : WeakUses)
				{
					if (Use.Import->IsNull()) continue;
					auto* Value = &Linker.Exports[Use.ExportIndex].Properties[Use.FieldIndex].Value;
					for (size_t Index : Use.Children.View())
						Value = Value->Properties.empty() ? &Value->Elements[Index] : &Value->Properties[Index].Value;
					Value->Reference = *Use.Import;
				}
			}

			auto OpenTag(FScope& Scope, FScope* Parent, const FArchiveFieldView& Field, EProvenance Provenance,
				FPackageCaptureError& CaptureFailure) -> bool
			{
				Scope.bEmit = true;
				ObjectPackage::FPropertyTag Header;
				auto& Tag = Save ? Header : (Parent ? Parent->Output->Properties : Export->Properties).emplace_back();
				Tag.bNative = !Field.Property;
				Tag.DeclaringType = Field.DeclaringType.ToString();
				Tag.FieldName = Field.Name.ToString();
				Tag.Provenance = Provenance;
				const auto Type = MakePackageType(Scope.Type);
				if (!Type)
				{
					CaptureFailure.Reason = Type.error();
					CaptureFailure.SchemaName = Tag.DeclaringType;
					CaptureFailure.FieldName = Tag.FieldName;
					return false;
				}
				Scope.LinkerType = Tag.Type = *Type;
				if (!Save) Scope.Output = &Tag.Value;
				else
				{
					if (Save->Main)
					{
						Scope.Start = Save->Main->Tell();
						Scope.BulkStart = Save->Bulk->Tell();
					}
					if (!Save->BeginField(Tag, Scope.SizePosition))
					{
						CaptureFailure.Reason = EPackageCaptureReason::InvalidFieldType;
						return false;
					}
				}
				return true;
			}

			auto CurrentScope() -> FScope*
			{
				auto Frames = Stack.View();
				return Frames.empty() ? nullptr : &Frames.back();
			}

			auto BeginContainer(FScope& Scope, uint64 Count) -> void
			{
				const uint64 Width = Scope.Type.Kind == K::Map ? 2 : 1;
				Scope.Expected = Count * Width;
				if (Save && Save->Main && Scope.bEmit) Save->Main->WriteVarUInt(Count);
				if (!Scope.Output) return;
				Scope.Layout = ObjectPackage::FContainerLayout(Scope.LinkerType);
				if (Scope.Layout.IsPacked()) Scope.Output->Bytes.resize(Count * Scope.Layout.GetStride());
				else Scope.Output->Elements.reserve(*Scope.Expected);
			}

			auto Push(FScope&& Scope) -> void
			{
				if (Scope.bEmit && Scope.Type.Kind == K::Struct && Scope.Children.Defaults)
				{
					Scope.Baseline = EArchiveStructBaseline::Parent;
					if (Scope.Output) Scope.Output->Baseline = Scope.Baseline;
				}
				if (Save && Scope.bEmit && Scope.Type.Kind != K::Struct && Scope.Type.Kind != K::Array
					&& Scope.Type.Kind != K::FixedArray && Scope.Type.Kind != K::Map)
				{
					Leaf.Reference = {};
					Leaf.Text.clear();
					Leaf.Bytes.clear();
					Scope.Output = &Leaf;
				}
				Stack.Push(std::move(Scope));
			}

			auto Element(K Kind, uint64 Index, bool MapValue = false) -> bool
			{
				if (Stack.View().empty()) return false;
				auto& Parent = Stack.View().back();
				const bool Map = Kind == K::Map;
				if (Parent.Type.Kind != Kind || !Parent.Expected || Parent.Cursor >= *Parent.Expected
					|| Index != Parent.Cursor / (Map ? 2 : 1) || (Map && MapValue != bool(Parent.Cursor % 2)))
					return false;
				const auto* Type = !Map ? Parent.Type.ElementType.get()
					: MapValue ? Parent.Type.ValueType.get() : Parent.Type.KeyType.get();
				if (!Type) return false;
				++Parent.Cursor;
				FScope Scope{*Type, Parent.PathLength};
				Scope.bEditorOnly = Parent.bEditorOnly;
				Scope.bEmit = Parent.bEmit;
				if (Save && Scope.bEmit) Scope.LinkerType = Parent.LinkerType.GetParameter(MapValue);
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
				Scope.Children.RelativeElements = Parent.Children.RelativeElements && (!Map || MapValue);
				Push(std::move(Scope));
				return true;
			}
		};

		class FPackageArchive final : public FObjectArchive
		{
		public:
			FPackageSaveOutput Output;

			FPackageArchive(const FPackageCaptureOptions& InOptions, FPackageHarvester& InWriter, bool bInDelta, bool bWriting = false)
				: FObjectArchive(MakeArchiveState(InOptions, InWriter.Save && !bWriting), FArchiveVersionContext{
					std::vector<FArchiveFormatVersion>{FArchiveFormatVersion{FName("DAST"), ObjectPackage::DastFormatVersion}}, {}})
				, Graph(InWriter.Graph), Options(InOptions), Writer(InWriter), bDelta(bInDelta)
			{
				Output.Save = Writer.Save;
				if (bWriting) EnableCapabilities(EArchiveCapability::CanonicalMapOrder);
			}

			FPackageCaptureError CaptureFailure;
			auto FailCapture(EPackageCaptureReason Reason, EArchiveFailureCode Code) -> void
			{
				if (IsError()) return;
				CaptureFailure.Reason = Reason;
				CaptureFailure.ArchiveCode = Code;
				if (CurrentDObject && CaptureFailure.ObjectPath.empty()) CaptureFailure.ObjectPath = CurrentDObject->GetObjectPath();
				if (CaptureFailure.Route.empty())
					for (const auto& Segment : GetSerializedPropertyChain().GetSegments())
						if (Segment.Kind == EPropertyVisitorSegmentKind::Field)
							CaptureFailure.Route.push_back(Segment.Name.ToString());
				if (CaptureFailure.FieldName.empty() && !CaptureFailure.Route.empty())
					CaptureFailure.FieldName = CaptureFailure.Route.front();
				Fail(Code, ToString(CaptureFailure));
			}

			auto SerializeRawBytes(FMutableByteView Bytes) -> void override
			{
				if (IsError()) return;
				auto* Scope = Output.CurrentScope();
				if (Scope && Scope->Type.Kind == K::Byte)
				{
					if (Bytes.size() != 1) return InvalidValue();
					if (!Assign(K::Byte)) return;
					if (!Scope->PackedTarget.empty()) Scope->PackedTarget.front() = Bytes.front();
					else if (Scope->Output) Scope->Output->Unsigned = std::to_integer<uint8>(Bytes.front());
					return;
				}
				if (!Scope || Scope->Type.Kind != K::Bytes)
					return FailCapture(EPackageCaptureReason::RawOutsideField, EArchiveFailureCode::MalformedSerializer);
				if (Scope->Output && (!Output.Save || Output.Save->Main)) Scope->Output->Bytes.insert(Scope->Output->Bytes.end(), Bytes.begin(), Bytes.end());
			}

			auto SerializeBulkData(
				FArchiveBulkDataValue& Value,
				const FArchiveBulkDataParameters& Parameters) -> void override
			{
				if (IsError()) return;
				if (GetBulkDataPolicy() == EArchiveBulkDataPolicy::Skip)
				{
					Assign(K::BulkData);
					return;
				}
				const bool bCooked = IsCooking();
				if (Value.StoredSize > ObjectPackage::DastMaximumBulkBytes)
				{
					CaptureFailure.Actual = Value.StoredSize;
					CaptureFailure.Expected = ObjectPackage::DastMaximumBulkBytes;
					return FailCapture(EPackageCaptureReason::BulkLimit, EArchiveFailureCode::LimitExceeded);
				}
				const uint64 PayloadIndex = ++BulkIndex;
				if (bCooked && !Value.PayloadId.IsValid())
					Value.PayloadId = {0x434f4f4bu, static_cast<uint32>(PayloadIndex >> 32),
						static_cast<uint32>(PayloadIndex), 0x4649454cu};
				const auto ValidPayload = [&] {
					if (Value.Buffer.GetSize() != Value.LogicalSize) return false;
					const auto Hash = FXxHash128::HashBuffer(Value.Buffer.GetBytes());
					if (bCooked && Value.ContentHash.IsZero()) Value.ContentHash = Hash;
					return Hash == Value.ContentHash;
				};
				if (!Value.PayloadId.IsValid() || Value.LogicalSize != Value.StoredSize || !ValidPayload())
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
				Value.StorageKind = bExternal
					? EArchiveBulkDataStorageKind::External
					: EArchiveBulkDataStorageKind::Inline;
				if (Output.Stack.View().empty())
					return FailCapture(EPackageCaptureReason::BulkOutsideValue, EArchiveFailureCode::MalformedSerializer);
				if (!Parameters.ElementSize || Parameters.ElementSize > std::numeric_limits<uint32>::max()) return InvalidValue();
				if (!Assign(K::BulkData)) return;
				if (auto* Out = Output.Stack.View().back().Output)
				{
					Out->BulkElementSize = static_cast<uint32>(Parameters.ElementSize);
					Out->BulkAlignment = Alignment;
					Out->BulkStorage = bExternal ? ObjectPackage::EBulkStorageKind::External : ObjectPackage::EBulkStorageKind::Inline;
					const auto Payload = Value.Buffer.GetBytes();
					if (!Output.Save) Out->Bytes.assign(Payload.begin(), Payload.end());
					else if (!Output.Save->WriteBulk(*Out, Payload, Value.ContentHash, "Values")) return InvalidValue();
				}
			}

			auto SerializeWeakObjectReference(FWeakObjectPtr& Reference) -> void override
			{
				if (IsError() || !Assign(K::WeakObject)) return;
				ReferenceValue(Reference.Get(), true);
			}

			auto SerializeObjectReference(DObject*& Value) -> void override
			{
				if (IsError() || !Assign(K::Object)) return;
				ReferenceValue(Value, false);
			}

			auto ReferenceValue(DObject* Value, bool Weak) -> void
			{
				if (!Value) return;
				auto* Out = Output.Stack.View().back().Output;
				if (const auto It = Graph.ObjectIds.find(Value); It != Graph.ObjectIds.end())
				{
					if (Out && !Writer.Schedule(It->second, Out->Reference)) return InvalidValue();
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
							Output.WeakReference(Writer, Path);
						return;
					}
				}
				if (Options.bCooking && !IsObjectIncludedForCook(Value, Options.TargetPlatform))
					return;
				if (Options.ObjectFilter && !Options.ObjectFilter(Value))
				{
					if (Output.Stack.View().back().bEditorOnly) return;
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
				if (!Writer.Import(TargetPath, Out)) InvalidValue();
			}

			auto SerializeSoftObjectValue(FSoftObjectPath& Value) -> void override
			{
				if (IsError() || !Assign(K::SoftObject) || !Value.IsValid()) return;
				const std::string Path = Value.ToString();
				if (Path.empty() || Path.size() > MaximumPackageStringBytes)
				{
					CaptureFailure.ObjectPath = Path;
					CaptureFailure.Actual = Path.size();
					CaptureFailure.Expected = MaximumPackageStringBytes;
					FailCapture(EPackageCaptureReason::SoftPathLimit, EArchiveFailureCode::InvalidPath);
					return;
				}
				if (auto* Out = Output.Stack.View().back().Output)
				{
					Out->Text = Path;
					if (!Output.Save || !Output.Save->Main) Writer.Linker.Metadata.SoftPackageDependencies.push_back(Value.GetPackagePath());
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
				if (!ArrayIndex && Output.Stack.View().empty() && Options.PropertyFilter && !Options.PropertyFilter(CurrentDObject, &Property))
					return EArchivePropertySaveDisposition::Omit;
				return ResolveOverride(Property, ArrayIndex, OutValue);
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
				if (IsError() || Property.GetKind() != DurinCodeGen::EPropertyGenFlags::Struct) return;
				const auto* Struct = static_cast<FStructProperty&>(Property).GetStruct();
				if (!Struct || !Struct->HasCompleteAuthoredFields() || Struct->HasSerializer())
					return FailCapture(EPackageCaptureReason::InvalidFieldType, EArchiveFailureCode::UnsupportedOperation);
				if (Output.Stack.View().empty()) return;
				auto& Scope = Output.Stack.View().back();
				if (!Scope.bField && Scope.bEmit && Scope.Children.RelativeElements)
				{
					Scope.Children.Defaults = Struct->GetDefaultValue();
					if (!Scope.Children.Defaults)
					{
						CaptureFailure.SchemaName = Struct->GetQualifiedName().ToString();
						return FailCapture(EPackageCaptureReason::MissingStructDefault, EArchiveFailureCode::InvalidData);
					}
					Scope.Baseline = EArchiveStructBaseline::TypeDefault;
					if (Scope.Output) Scope.Output->Baseline = Scope.Baseline;
				}
			}

			auto OnEnterObject(DObject& Object) -> void override
			{
				if (IsError()) return;
				if (CurrentDObject || !Graph.ObjectIds.contains(&Object))
					return FailCapture(EPackageCaptureReason::ObjectOutsideGraph, EArchiveFailureCode::MalformedSerializer);
				CurrentDObject = &Object;
				CurrentOverride = Options.SaveOverrides ? Options.SaveOverrides->FindObject(Object) : nullptr;
				ObjectFields = 0;
				auto Name = Object.GetName();
				ObjectNameLength = Name.size();
				auto& Entry = Writer.Candidates[Graph.ObjectIds.at(&Object) - 1];
				const bool Writing = Output.Save && Output.Save->Main;
				if (Writing)
				{
					Output.Export = &Writer.Linker.Exports[Entry.Index.GetTableIndex()];
					if (Output.Export->ObjectName != Name || Output.Export->ClassName != Object.GetClass()->GetQualifiedName().ToString())
						return InvalidValue();
				}
				if (bDelta)
				{
					FDefaultObjectGraphDiagnostic Diagnostic;
					if (!Defaults.Enter(&Object, Diagnostic))
					{
						CaptureFailure.Cause = std::move(Diagnostic);
						return FailCapture(EPackageCaptureReason::DefaultObjectGraphFailure, EArchiveFailureCode::InvalidData);
					}
					const bool bUseDefaults = Defaults.GetObject() != nullptr;
					if (Writing && Entry.bUseClassDefaults != bUseDefaults) return InvalidValue();
					Entry.bUseClassDefaults = bUseDefaults;
				}
				if (!Output.Save) Output.Export = &Writer.AddExport(Object, Entry);
				if (!IsCooking()) Overrides = FOverridableManager::GetOverriddenProperties(Object);
			}

			auto OnLeaveObject() -> void override
			{
				Output.Export = nullptr;
				CurrentDObject = nullptr;
				CurrentOverride = nullptr;
				ReplacementValues.clear();
			}

			auto OnEnterField(const FArchiveFieldView& Field) -> bool override
			{
				if (!CurrentDObject)
				{
					FailCapture(EPackageCaptureReason::FieldOutsideObject, EArchiveFailureCode::MalformedSerializer);
					return false;
				}
				if (!Field.Property && Output.Stack.View().empty() && Options.PropertyFilter)
					if (const auto* Property = ResolveFieldProperty(Field); Property && !Options.PropertyFilter(CurrentDObject, Property))
						return false;
				const auto Selection = Field.Property && (Defaults.GetObject() || Overrides)
					? SelectField(*Field.Property, Field.Source) : FFieldSelection{};
				if (Selection.Action == EFieldAction::Exclude || IsError()) return false;
				BeginField(Field, Selection);
				return !IsError();
			}

			auto BeginField(const FArchiveFieldView& Field, const FFieldSelection& Selection) -> void
			{
				if (!CanEnterValue()) return;
				auto* Parent = Output.CurrentScope();
				if (Parent && Parent->Type.Kind != K::Struct) return InvalidValue();
				if (++ObjectFields > ArchiveMaxFields) return Limit(ObjectFields, ArchiveMaxFields);
				const size_t Length = (Parent ? Parent->PathLength : ObjectNameLength)
					+ 1 + (Field.Name.HasNumber() ? Field.Name.ToString().size() : Field.Name.GetPlainNameView().size());
				if (Length > ArchiveMaxPathLength) return Limit(Length, ArchiveMaxPathLength);

				auto Descriptor = Field.MakeDescriptor();
				FPackageSaveOutput::FScope Scope{std::move(Descriptor.LogicalType), Length};
				Scope.bField = true;
				Scope.bEditorOnly = (Parent && Parent->bEditorOnly)
					|| (Field.Property && EnumHasAnyFlags(Descriptor.PropertyFlags, EPropertyFlags::EditorOnly));
				Scope.Children = Selection.Children;
				Scope.ContainsRequired = EnumHasAnyFlags(Descriptor.PropertyFlags, EPropertyFlags::AlwaysSerialize);
				if (Selection.Action == EFieldAction::Emit && (!Parent || Parent->bEmit))
				{
					Scope.Close = Selection.Close;
					if (!Output.OpenTag(Scope, Parent, Field, Selection.Provenance, CaptureFailure))
						return FailCapture(CaptureFailure.Reason, EArchiveFailureCode::InvalidData);
				}
				Output.Push(std::move(Scope));
			}

			auto OnLeaveValue(EPropertyVisitorSegmentKind) -> void override
			{
				if (!IsError() && std::uncaught_exceptions() == InitialExceptionDepth) Close();
				Output.Stack.Pop();
			}
			auto OnSelectElement(EPropertyVisitorSegmentKind Kind, uint64 Index) -> void override
			{
				using S = EPropertyVisitorSegmentKind;
				if (!CanEnterValue()) return;
				const K Type = Kind == S::FixedArrayElement ? K::FixedArray : Kind == S::ArrayElement ? K::Array : K::Map;
				if (!Output.Element(Type, Index, Kind == S::MapValue)) InvalidValue();
			}

		private:
			static auto MakeArchiveState(const FPackageCaptureOptions& InOptions, bool bHarvest) -> FArchiveState
			{
				const bool bCooked = InOptions.bCooking;
				return {
					.Direction = EArchiveDirection::Save,
					.Purpose = bCooked ? EArchivePurpose::CookedPackage : EArchivePurpose::AuthoredPackage,
					.Capabilities = EArchiveCapability::RawBytes,
					.bPersistent = bCooked,
					.bCooking = bCooked,
					.bFilterEditorOnly = bCooked && !InOptions.bRetainEditorOnlyData,
					.BulkDataPolicy = bHarvest ? EArchiveBulkDataPolicy::Skip : EArchiveBulkDataPolicy::Inline,
					.Target = InOptions.Target};
			}

		public:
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

			auto Assign(K Kind) -> bool
			{
				if (Output.Stack.View().empty())
				{
					FailCapture(CurrentDObject ? EPackageCaptureReason::ValueOutsideField : EPackageCaptureReason::ReferenceOutsideObject, EArchiveFailureCode::MalformedSerializer);
					return false;
				}
				auto& Scope = Output.Stack.View().back();
				if (Scope.Type.Kind != Kind || Scope.bAssigned)
				{
					InvalidValue();
					return false;
				}
				Scope.bAssigned = true;
				return true;
			}

		private:
			auto GetDeltaTraits(const FProperty* Property, size_t Depth = 0) -> FDeltaTraits
			{
				using Kind = DurinCodeGen::EPropertyGenFlags;
				if (!Property || Depth >= ArchiveMaxDepth) return {true, true, true};
				switch (Property->GetKind())
				{
				case Kind::Object: case Kind::WeakObject: return {.Reference = true};
				case Kind::BulkData: return {.Bulk = true};
				case Kind::Array: case Kind::Map: case Kind::Struct: break;
				default: return {};
				}

				// Until the declaration is complete a back edge must not skip the value.
				auto [It, Added] = TypeTraits.try_emplace(Property, FDeltaTraits{true, true, true});
				auto& Result = It->second;
				if (!Added) return Result;
				FDeltaTraits Found;
				if (Property->GetKind() == Kind::Array)
					Found = GetDeltaTraits(static_cast<const FArrayProperty*>(Property)->GetInner(), Depth + 1);
				else if (Property->GetKind() == Kind::Map)
				{
					const auto& Map = static_cast<const FMapProperty&>(*Property);
					Found = GetDeltaTraits(Map.GetKeyProp(), Depth + 1);
					Found.Include(GetDeltaTraits(Map.GetValueProp(), Depth + 1));
				}
				else
				{
					const auto* Struct = static_cast<const FStructProperty*>(Property)->GetStruct();
					if (!Struct || !Struct->HasCompleteAuthoredFields() || Struct->HasSerializer()) return Result;
					Struct->ForEachProperty([&](FProperty* Child) {
						if (!Private::ShouldSerializeReflectedProperty(*this, Child)) return;
						Found.Required |= Child->HasAnyPropertyFlags(EPropertyFlags::AlwaysSerialize);
						Found.Include(GetDeltaTraits(Child, Depth + 1));
					}, EPropertyScope::DeclaredOnly);
				}
				Result = Found;
				return Result;
			}

			// Called by SerializeReflectedFields before opening the tag. Native
			// EnterField calls have no reflected default-copy contract.
			auto SelectField(FProperty& Property, const void* Container) -> FFieldSelection
			{
				const auto* Parent = Output.CurrentScope();
				if (Parent && !Parent->bEmit) return {EFieldAction::Visit};
				FFieldSelection Selection;
				if (Overrides && (!Parent || Parent->Children.OverriddenChildren))
				{
					if (auto Path = GetSerializedPropertyChain().GetVisitorPath().ToDurablePath())
					{
						const auto Intent = Overrides->GetOverriddenPropertyOperation(*Path);
						if (Intent.Operation == EOverriddenPropertyOperation::Replace && !Intent.bInherited)
							Selection.Provenance = EProvenance::Forced;
						Selection.Children.OverriddenChildren = Intent.bHasOverriddenDescendants;
					}
				}
				const void* Baseline = Parent ? Parent->Children.Defaults : Defaults.GetObject();
				if (!Baseline || Selection.Provenance == EProvenance::Forced || Property.HasAnyPropertyFlags(EPropertyFlags::AlwaysSerialize))
					return Selection;
				const auto Info = GetDeltaTraits(&Property);
				if (Parent && Parent->Baseline == EArchiveStructBaseline::TypeDefault && Info.Reference)
					return Selection;
				Selection.Children.RelativeElements = true;
				if (Property.GetKind() == DurinCodeGen::EPropertyGenFlags::Struct && Property.GetArrayDim() == 1)
				{
					const auto* Struct = static_cast<FStructProperty&>(Property).GetStruct();
					if (!Struct || Struct->HasSerializer() || !Struct->HasCompleteAuthoredFields()) return Selection;
					Selection.Children.Defaults = Property.GetValuePtr(Baseline, 0);
					if (!Struct->HasIdentical())
					{
						if (!Selection.Children.OverriddenChildren) Selection.Close = FDropEmptyPatch{};
						return Selection;
					}
				}
				if (Selection.Children.OverriddenChildren) return Selection;

				FPropertyIdentityDiagnostic Diagnostic;
				switch (Private::ComparePersistentProperty(Property, Container, Baseline, Defaults.GetGraph(), Diagnostic))
				{
				case EPropertyIdentityResult::Different: return Selection;
				case EPropertyIdentityResult::Unsupported:
					CaptureFailure.Cause = std::move(Diagnostic);
					FailCapture(EPackageCaptureReason::UnsupportedIdentity, EArchiveFailureCode::InvalidData);
					return {EFieldAction::Exclude};
				case EPropertyIdentityResult::Identical:
					// A container of required fields can be empty. Only keep an equal
					// value if a required descendant is actually present.
					if (Info.Required)
					{
						Selection.Close = FRequireDescendant{Writer.Linker.Metadata.SoftPackageDependencies.size(), Output.WeakUses.size()};
						return Selection;
					}
					// A visit without a tag still collects hard imports and validates Bulk.
					return {Info.Reference || Info.Bulk ? EFieldAction::Visit : EFieldAction::Exclude};
				}
				return {EFieldAction::Exclude};
			}

		public:
			auto CanEnterValue() -> bool
			{
				const size_t Depth = Output.Stack.View().size() + 1;
				if (Depth <= ArchiveMaxDepth) return true;
				Limit(Depth, ArchiveMaxDepth);
				return false;
			}

		private:
			auto Close() -> void
			{
				const auto Frames = Output.Stack.View();
				const auto& Scope = Frames.back();
				switch (Scope.Type.Kind)
				{
				case K::FixedArray: case K::Array: case K::Map:
					if (Scope.Expected != Scope.Cursor) return InvalidValue();
					break;
				case K::String: case K::Name: case K::Guid:
				case K::Enum: case K::Scalar: case K::Bool: case K::Byte:
				case K::Object: case K::WeakObject: case K::SoftObject: case K::BulkData:
					if (!Scope.bAssigned) return InvalidValue();
					break;
				case K::Bytes: case K::Struct: break;
				}
				auto* Parent = Frames.size() > 1 ? &Frames[Frames.size() - 2] : nullptr;
				if (Parent) Parent->ContainsRequired |= Scope.ContainsRequired;
				if (!Scope.bEmit) return;
				const auto* Required = std::get_if<FRequireDescendant>(&Scope.Close);
				if ((Required && !Scope.ContainsRequired)
					|| (std::holds_alternative<FDropEmptyPatch>(Scope.Close) && !Scope.bHasFields))
				{
					// Soft dependencies follow emitted tags. Hard imports also cover omitted defaults.
					if (Required)
					{
						Writer.Linker.Metadata.SoftPackageDependencies.resize(Required->SoftDependencyCheckpoint);
						Output.WeakUses.resize(Required->WeakUseCheckpoint);
					}
					if (!Output.Save)
						(Parent ? Parent->Output->Properties : Output.Export->Properties).pop_back();
					else if (Output.Save->Main)
					{
						Output.Save->Main->Truncate(Scope.Start);
						Output.Save->Bulk->Truncate(Scope.BulkStart);
					}
					return;
				}
				if (Parent && Scope.bField) Parent->bHasFields = true;
				if (auto* Save = Output.Save)
				{
					if (Scope.Type.Kind == K::Struct)
					{
						if (Save->Main) Save->Main->WriteVarUInt(0);
					}
					else if (Scope.Type.Kind != K::BulkData && Scope.Output && !Save->TransferLeaf(Scope.LinkerType, *Scope.Output)) return InvalidValue();
					if (Scope.bField) Save->EndField(Scope.SizePosition);
					if (Save->Main && Save->Main->IsError()) return InvalidValue();
				}
			}

			const int InitialExceptionDepth = std::uncaught_exceptions();
			const FCaptureGraph& Graph;
			const FPackageCaptureOptions& Options;
			FPackageHarvester& Writer;
			bool bDelta;
			std::unordered_map<const FProperty*, FDeltaTraits> TypeTraits;
			Private::FPackageDefaults Defaults;
			std::shared_ptr<const FOverriddenPropertySet> Overrides;
			size_t BulkIndex = 0;
			DObject* CurrentDObject = nullptr;
			size_t ObjectFields = 0;
			size_t ObjectNameLength = 0;
			const FObjectSaveOverride* CurrentOverride = nullptr;
			std::unordered_map<const FProperty*, FReflectedValueStorage> ReplacementValues;
		};

		class FPackageSaveFormatter final : public FStructuredArchiveFormatter
		{
		public:
			explicit FPackageSaveFormatter(FPackageArchive& InContext)
				: FStructuredArchiveFormatter(InContext), Context(InContext) {}

			auto EnterRecord() -> void override
			{
				auto* Scope = Context.Output.CurrentScope();
				if (!Scope) return;
				if (Scope->Type.Kind != K::Struct && Scope->Type.Kind != K::Map) return Context.InvalidValue();
				if (Scope->bEmit && Scope->Type.Kind == K::Struct && Context.Output.Save && Context.Output.Save->Main)
					Context.Output.Save->Main->WriteInteger(static_cast<uint8>(Scope->Baseline));
			}

			auto EnterField(std::string_view) -> void override
			{
				Context.InvalidValue();
			}

			auto TryEnterField(std::string_view, bool) -> bool override
			{
				Context.InvalidValue();
				return false;
			}

			auto SerializeBytes(FByteBuffer& Value, uint64 MaximumBytes) -> void override
			{
				auto* Scope = Context.Output.CurrentScope();
				if (!Scope || Scope->Type.Kind != K::Bytes) return Context.InvalidValue();
				SerializeByteBuffer(Context, Value, MaximumBytes);
			}

			auto EnterArray(uint64& Count) -> void override
			{
				auto* Scope = Context.Output.CurrentScope();
				if (!Scope || Scope->Expected || (Scope->Type.Kind != K::Array && Scope->Type.Kind != K::Map)) return Context.InvalidValue();
				const uint64 Limit = ArchiveMaxFields / (Scope->Type.Kind == K::Map ? 2 : 1);
				if (Count > Limit) return Context.Limit(Count, Limit);
				Context.Output.BeginContainer(*Scope, Count);
			}

			auto EnterFixedArray(uint64 Count) -> void override
			{
				auto* Scope = Context.Output.CurrentScope();
				if (!Scope || Scope->Type.Kind != K::FixedArray || Scope->Type.FixedArrayDimension != Count)
					return Context.InvalidValue();
				if (Count > ArchiveMaxFields) return Context.Limit(Count, ArchiveMaxFields);
				Context.Output.BeginContainer(*Scope, Count);
			}

			auto TryWriteNumericMap(const FNumericMapRows& Rows) -> bool override
			{
				if (Context.Output.Save) return false;
				auto* Scope = Context.Output.CurrentScope();
				if (!Scope || Scope->Type.Kind != K::Map) return false;
				const auto* Key = Scope->Type.KeyType.get();
				const auto* Value = Scope->Type.ValueType.get();
				if (!Key || !Value || Key->Kind != K::Scalar || Value->Kind != K::Scalar
					|| Rows.KeySize > 8 || Rows.ValueSize > 8 || Key->BitWidth != Rows.KeySize * 8 || Value->BitWidth != Rows.ValueSize * 8
					|| Scope->Expected != Rows.Count * 2)
				{
					Context.InvalidValue();
					return true;
				}
				if (auto* Out = BeginNumericPayload(*Scope, Rows.Count * (Rows.KeySize + Rows.ValueSize)))
				{
					for (size_t Index = 0; Index < Rows.Count; ++Index)
					{
						const auto Row = Rows.At(Rows.Source, Index);
						if (Row.Key.size() != Rows.KeySize || Row.Value.size() != Rows.ValueSize)
						{
							Context.InvalidValue();
							return true;
						}
						std::memcpy(Out, Row.Key.data(), Rows.KeySize);
						std::memcpy(Out + Rows.KeySize, Row.Value.data(), Rows.ValueSize);
						Out += Rows.KeySize + Rows.ValueSize;
					}
				}
				return true;
			}

			auto TryWriteNumericArray(FByteView Bytes) -> bool override
			{
				if (Context.Output.Save) return false;
				auto* Scope = Context.Output.CurrentScope();
				if (!Scope) return false;
				const auto* Inner = Scope->Type.ElementType.get();
				if (Scope->Type.Kind != K::Array || !Inner || Inner->Kind != K::Scalar || !Scope->Expected
					|| Bytes.size() * 8 != *Scope->Expected * Inner->BitWidth)
					{ Context.InvalidValue(); return true; }
				if (auto* Out = BeginNumericPayload(*Scope, Bytes.size())) std::memcpy(Out, Bytes.data(), Bytes.size());
				return true;
			}

			auto Serialize(FGuid& Value) -> void override
			{
				if (Context.Assign(K::Guid))
					if (auto* Out = Context.Output.CurrentScope()->Output) Out->Guid = Value;
			}

			auto Serialize(FName& Value) -> void override
			{
				if (Context.Assign(K::Name))
					if (auto* Out = Context.Output.CurrentScope()->Output)
					{
						Out->Text = Value.GetPlainNameView();
						Out->NameNumber = Value.GetNumber();
					}
			}

			auto SerializeString(std::string& Value, uint64 Maximum) -> void override
			{
				if (Value.size() > Maximum) return Context.Limit(Value.size(), Maximum);
				if (Context.Assign(K::String) && (!Context.Output.Save || Context.Output.Save->Main))
					if (auto* Out = Context.Output.CurrentScope()->Output) Out->Text = Value;
			}

			template<typename T>
			auto Number(T Value) -> void
			{
				auto* Scope = Context.Output.CurrentScope();
				if (!Scope || (Scope->Type.Kind != K::Scalar && Scope->Type.Kind != K::Enum)
					|| Scope->Type.BitWidth != sizeof(T) * 8 || Scope->Type.bFloating != std::is_floating_point_v<T>
					|| Scope->Type.bSigned != std::is_signed_v<T>) return Context.InvalidValue();
				if (!Context.Assign(Scope->Type.Kind)) return;
				if (!Scope->PackedTarget.empty())
				{
					if (Scope->PackedTarget.size() != sizeof(T)) return Context.InvalidValue();
					auto Bytes = std::bit_cast<std::array<std::byte, sizeof(T)>>(Value);
					if constexpr (std::endian::native == std::endian::big) std::ranges::reverse(Bytes);
					std::memcpy(Scope->PackedTarget.data(), Bytes.data(), sizeof(T));
				}
				else if (auto* Out = Scope->Output)
				{
					if constexpr (std::is_floating_point_v<T>)
						Out->FloatingBits = std::bit_cast<std::conditional_t<sizeof(T) == 4, uint32, uint64>>(Value);
					else if constexpr (std::is_signed_v<T>) Out->Signed = Value;
					else Out->Unsigned = Value;
				}
			}
			auto Serialize(bool& Value) -> void override
			{
				auto* Scope = Context.Output.CurrentScope();
				if (Scope && Scope->Type.Kind == K::Scalar) return Number(Value);
				if (!Context.Assign(K::Bool)) return;
				if (!Scope->PackedTarget.empty()) Scope->PackedTarget.front() = static_cast<std::byte>(Value);
				else if (Scope->Output) Scope->Output->Bool = Value;
			}
			auto Serialize(int8& Value) -> void override { Number(Value); }
			auto Serialize(int16& Value) -> void override { Number(Value); }
			auto Serialize(int32& Value) -> void override { Number(Value); }
			auto Serialize(int64& Value) -> void override { Number(Value); }
			auto Serialize(uint8& Value) -> void override { Number(Value); }
			auto Serialize(uint16& Value) -> void override { Number(Value); }
			auto Serialize(uint32& Value) -> void override { Number(Value); }
			auto Serialize(uint64& Value) -> void override { Number(Value); }
			auto Serialize(float& Value) -> void override { Number(Value); }
			auto Serialize(double& Value) -> void override { Number(Value); }

		private:
			auto BeginNumericPayload(FPackageSaveOutput::FScope& Scope, size_t Size) -> std::byte*
			{
				if (!Context.CanEnterValue()) return nullptr;
				if (Scope.Cursor || (Scope.Output && Scope.Output->Bytes.size() != Size))
				{
					Context.InvalidValue();
					return nullptr;
				}
				Scope.Cursor = *Scope.Expected;
				return Scope.Output ? Scope.Output->Bytes.data() : nullptr;
			}

			FPackageArchive& Context;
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

		auto SerializeExports(const FPackageCaptureOptions& Options, FPackageHarvester& Writer, bool bDelta)
			-> std::expected<void, FPackageCaptureError>
		{
			FPackageArchive Archive(Options, Writer, bDelta);
			FPackageSaveFormatter Formatter(Archive);
			const auto& Objects = Writer.Objects;
			// References may append to the Cook queue while an export is open.
			for (size_t I = 0; I < Objects.size(); ++I)
			{
				auto* Object = Objects[I];
				{
					auto Scope = Archive.EnterObject(*Object);
					SerializeObject(Formatter, *Object);
				}
				if (Archive.IsError()) return TranslateArchiveFailure(Archive, *Object);
			}
			Archive.Output.ResolveWeakReferences(Writer.Linker);
			auto& Versions = Writer.Linker.Metadata.CustomVersions;
			Versions = Archive.GetVersionContext().CustomVersions;
			std::ranges::sort(Versions);
			return {};
		}

		auto CaptureAssetMetadata(FPackageHarvester& Writer, const FPackageCaptureOptions& Options)
			-> std::expected<void, FPackageCaptureError>
		{
			auto& Linker = Writer.Linker;
			for (auto* Asset : Writer.Objects)
			{
				const auto& Entry = Writer.Candidates[Writer.Graph.ObjectIds.at(Asset) - 1];
				if (Entry.Outer) continue;
				const auto Export = Entry.Index;
				FTopLevelAssetPath AssetPath;
				FSoftObjectPath RedirectDestination;
				const auto PathResult = FTopLevelAssetPath::TryCreateWithDiagnostic(Linker.Metadata.PackagePath, Asset->GetName(), AssetPath);
				if (!PathResult)
				{
					FPackageCaptureError Error{.Reason = EPackageCaptureReason::AssetIdentity, .ObjectPath = Asset->GetObjectPath()};
					Error.Cause = PathResult.error();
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
			return {};
		}

		auto CaptureExports(FCaptureGraph& Graph, const FPackageCaptureOptions& Options, FPackageHarvester& Writer,
			bool bDelta) -> std::expected<void, FPackageCaptureError>
		{
			auto& Linker = Writer.Linker;
			Linker.Exports.reserve(Writer.Objects.size());
			if (auto Result = SerializeExports(Options, Writer, bDelta); !Result) return Result;
			if (!Graph.IsUnchanged() || !Writer.IsSelectionValid())
				return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::SelectionMutation});
			if (Writer.Save && !Writer.FreezeTables())
				return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::ObjectTopology});
			if (auto Result = CaptureAssetMetadata(Writer, Options); !Result) return Result;
			if (!Graph.IsUnchanged() || !Writer.IsSelectionValid())
				return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::SelectionMutation});
			for (auto* Paths : {&Linker.Metadata.HardPackageDependencies, &Linker.Metadata.SoftPackageDependencies})
			{
				std::ranges::sort(*Paths);
				Paths->erase(std::ranges::unique(*Paths).begin(), Paths->end());
			}
			return {};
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
		case EPackageCaptureReason::BulkLimit: return "Bulk field exceeds the maximum payload size.";
		case EPackageCaptureReason::BulkOutsideValue: return "Package bulk capture requires an active value node.";
		case EPackageCaptureReason::ReferenceOutsideObject: return "An internal reference was serialized outside an object scope.";
		case EPackageCaptureReason::InvalidHardReference: return "Cross-package hard references must target an exact persistent object.";
		case EPackageCaptureReason::SoftPathLimit: return "Soft object path exceeds the authored package bound.";
		case EPackageCaptureReason::ObjectOutsideGraph: return "The serializer entered an unexpected object scope.";
		case EPackageCaptureReason::OuterOutsideGraph: return "Package inner object has an outer outside the frozen graph.";
		case EPackageCaptureReason::FieldOutsideObject: return "An authored field was entered outside an object scope.";
		case EPackageCaptureReason::ValueOutsideField: return "Authored values require an active named field.";
		case EPackageCaptureReason::ValueManifest: return "Archive events do not match the declared logical type.";
		case EPackageCaptureReason::ObjectTopology: return "Package exceeds the capture object limit.";
		case EPackageCaptureReason::AssetIdentity: return "A top-level asset has invalid linker identity.";
		case EPackageCaptureReason::PackageType: return "Only asset packages can be serialized.";
		case EPackageCaptureReason::MissingAssets: return "Package has no top-level assets.";
		case EPackageCaptureReason::CookTarget: return "Cooked package serialization requires an explicit target platform and profile.";
		case EPackageCaptureReason::PackagePath: return "Package has an invalid asset path.";
		case EPackageCaptureReason::ClassDefaults: return "Class default construction failed before delta capture.";
		case EPackageCaptureReason::OverrideOutsideGraph: return "A save override targets an object outside the frozen package graph.";
		case EPackageCaptureReason::OmittedAsset: return "A top-level asset cannot be omitted from its own package save.";
		case EPackageCaptureReason::SelectionMutation: return "The frozen package selection changed during capture.";
		case EPackageCaptureReason::CookGraph: return "Cooked object reachability discovery produced an invalid graph.";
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
				return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::SelectionMutation});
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
				return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::SelectionMutation});
			if (!Context.Result)
				return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::ArchiveFailure,
					.ObjectPath = Object->GetObjectPath(), .ArchiveCode = EArchiveFailureCode::InvalidData,
					.Message = std::move(Context.Result.Diagnostic)});
			if (Object->HasAnyObjectFlags(EObjectFlags::Transient)) SkippedRoot = Graph.ObjectIds.at(Object);
		}
		if (!Graph.FinishPreSave())
			return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::SelectionMutation,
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

	static auto PreparePackage(DPackage* Package, EPackageSaveMode Mode, const FPackageCaptureOptions& Policy,
		FPackageExportSnapshot* OutExports, ObjectPackage::Private::FLinkerSave* Save, auto&& Finish)
		-> std::expected<void, FPackageCaptureError>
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
		PackagePrivate::FPackageHarvester Writer(Graph);
		Writer.Save = Save;
		Writer.Linker.Metadata.PackagePath = PackagePath;
		if (!Writer.Select(Policy.bCooking && !Policy.bRetainEditorOnlyData))
			return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::OuterOutsideGraph});
		if (Policy.bCooking && !Policy.bRetainEditorOnlyData && Writer.Objects.empty())
			return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::CookGraph});

		std::vector<FPackagePath> BuildDependencies;
		if (!Policy.bCooking)
			if (auto Result = GatherBuildDependencies(Graph, BuildDependencies); !Result) return Result;
		if (Policy.PrepareExports)
			if (auto Result = Policy.PrepareExports(Graph.Objects); !Result) return Result;
		if (!Graph.IsUnchanged() || !Writer.IsSelectionValid())
			return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::SelectionMutation});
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
		if (auto Result = PackagePrivate::CaptureExports(Graph, Policy, Writer, bDelta); !Result) return Result;
		auto& OutLinker = Writer.Linker;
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
		if (auto Result = Finish(Writer, bDelta); !Result) return Result;
		if (Save && (!Graph.IsUnchanged() || !Writer.IsSelectionValid()))
			return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::SelectionMutation});
		if (OutExports)
		{
			*OutExports = FPackageExportSnapshot(Writer.Objects);
			OutExports->ModificationRevision = CapturedRevision;
		}
		return {};
	}

	auto CapturePackage(DPackage* Package, ObjectPackage::FLinkerTables& OutLinker,
		EPackageSaveMode Mode, const FPackageCaptureOptions& Policy, FPackageExportSnapshot* OutExports) -> std::expected<void, FPackageCaptureError>
	{
		return PreparePackage(Package, Mode, Policy, OutExports, nullptr,
			[&](auto& Writer, bool) -> std::expected<void, FPackageCaptureError> {
				OutLinker = std::move(Writer.Linker);
				return {};
			});
	}

	auto SavePackageToMemory(DPackage* Package, FByteBuffer& Bytes, FByteBuffer& External,
		EPackageSaveMode Mode, const FPackageCaptureOptions& Policy,
		ObjectPackage::FPackageMetadata* Registry, FPackageExportSnapshot* Exports) -> ObjectPackage::FPackageWriterResult
	{
		using namespace ObjectPackage;
		if (&Bytes == &External)
			return {EPackageWriterFailure::AliasedOutput, {}, EPackageWriterReason::AliasedOutput};
		ObjectPackage::Private::FLinkerSave Save;
		FPackageWriterResult Result;
		FByteBuffer Main, Bulk;
		FPackageMetadata Metadata;
		auto Write = [&](PackagePrivate::FPackageHarvester& Writer, bool bDelta) -> std::expected<void, FPackageCaptureError>
		{
			PackagePrivate::FPackageArchive Archive(Policy, Writer, bDelta, true);
			PackagePrivate::FPackageSaveFormatter Formatter(Archive);
			std::expected<void, FPackageCaptureError> Status;
			Save.SerializeExport = [&](uint32 Source)
			{
				auto& Object = *Writer.Objects[Source];
				{
					auto Scope = Archive.EnterObject(Object);
					SerializeObject(Formatter, Object);
				}
				Status = PackagePrivate::TranslateArchiveFailure(Archive, Object);
				return Status.has_value();
			};
			Result = Save.Save(Writer.Linker, Main, Bulk, Registry ? &Metadata : nullptr);
			Save.SerializeExport = {};
			if (!Status || !Result) return Status;
			auto Versions = Archive.GetVersionContext().CustomVersions;
			std::ranges::sort(Versions);
			if (Versions != Writer.Linker.Metadata.CustomVersions)
				return std::unexpected(FPackageCaptureError{.Reason = EPackageCaptureReason::ArchiveFailure,
					.ArchiveCode = EArchiveFailureCode::UnsupportedVersion, .Message = "Custom versions changed after harvest."});
			return {};
		};
		FPackageExportSnapshot Snapshot;
		if (auto Prepared = PreparePackage(Package, Mode, Policy, Exports ? &Snapshot : nullptr, &Save, Write); !Prepared)
		{
			if (!Result) return Result;
			const auto& Error = Prepared.error();
			return {.Failure = EPackageWriterFailure::InvalidInput,
				.Reason = Error.ArchiveCode == EArchiveFailureCode::UnsupportedVersion
					? EPackageWriterReason::UnsupportedVersion : EPackageWriterReason::None,
				.Cause = ToError(Error)};
		}
		if (!Result) return Result;
		if (Exports) *Exports = std::move(Snapshot);
		if (Registry) *Registry = std::move(Metadata);
		Bytes = std::move(Main);
		External = std::move(Bulk);
		return {};
	}
}
