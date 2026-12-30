#include "DObject/PackageFormat.h"
#include "AssetPackageArchive.h"
#include "Serialization/StructuredArchiveFormatter.h"
#include <exception>
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "AssetObjectLoadTiming.h"
#include "AssetRuntimeStateInternal.h"
#include "AssetPackageLinkerSchema.h"
#include "Asset/EditorBulkData.h"
#include "AssetPackageTaggedCodec.h"

#include "DObject/TaggedPropertyArchive.h"
#include "DObject/Internal/ObjectLoading.h"
#include "DObject/AssetPath.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/Object.h"
#include "DObject/Package.h"

namespace Durin::AssetPrivate
{
	namespace
	{
		using K = ObjectPackage::EValueKind;
		using ERoute = LinkerSchema::EPropertyLoadRoute;

		struct FLoadField
		{
			const LinkerSchema::FBoundTag* Schema;
			uint32 Offset;
			ObjectPackage::EPropertyProvenance Provenance;
			std::string AuditPath;
		};

		struct FLoadCursor
		{
			size_t Position = 0;
			uint32 Next = 0;
			bool bEnd = false;
			bool bSuppressDeprecated = false;
			std::string AuditPath;
			std::vector<FName> DeprecatedProperties;
			// Only skipped siblings survive a named read. Normal reflected reads follow the wire.
			std::vector<FLoadField> Pending;
			std::set<std::pair<std::string_view, std::string_view>> Seen;
		};

		struct FPackageLoadInput
		{
			ObjectPackage::FExportData Export;
			FPackageLoadContext& Load;
			DObject& Object;
			LinkerSchema::FIdentityNormalizer Identities;
			bool bPrebound = false;

			FPackageLoadInput(const ObjectPackage::FExportData& Data, FPackageLoadContext& Context, DObject& Target)
				: Export(Data), Load(Context), Object(Target),
				  Identities(Load.Schema, Load.Linker.Metadata.PackagePath, Load.Compatibility.CanonicalizedIdentityCount,
					Load.Compatibility.Details ? &*Load.Compatibility.Details : nullptr)
			{
				if (Load.Compatibility.Details) Record.AuditPath = std::format("objects[{}]", Data.ExportIndex);
			}

			auto RecordDeprecated(const LinkerSchema::FBoundTag& Bound) -> void
			{
				++Load.Compatibility.DeprecatedFieldRouteCount;
				if (!Load.Compatibility.Details) return;
				ObjectPackage::FPackageIndex Index;
				std::string Path;
				if (!ObjectPackage::FPackageIndex::TryExport(Export.ExportIndex, Index)
					|| !Load.Linker.TryResolvePath(Index, Path))
					return Load.Fail(UnifiedError::FError{PackageReadErrors::CorruptFile, "Invalid export path."});
				Load.Compatibility.Details->DeprecatedRouteEvidence.push_back({Load.Linker.Metadata.PackagePath,
					std::move(Path), Bound.DeclaringType, Bound.FieldName, Bound.Binding.Property->NamePrivate.ToString()});
			}

			auto ReadNext(FLoadCursor& Cursor, DClass* Class) -> std::optional<FLoadField>
			{
				while (!Cursor.bEnd && !Load.IsError())
				{
					ObjectPackage::FExportData::FField Field;
					if (!Export.ReadField(Load.Linker, Cursor.Next, Field))
					{
						Load.Fail(UnifiedError::FError{PackageReadErrors::CorruptFile, "Invalid property header."});
						return {};
					}
					if (!Field.Name)
					{
						Cursor.bEnd = true;
						return {};
					}
					std::string Path;
					if (!Cursor.AuditPath.empty())
						Path = std::format("{}.properties[{}]", Cursor.AuditPath, Cursor.Position++);
					const LinkerSchema::FLoadSchema::FKey Key{Field.Owner, Field.Name, Field.Type, Field.bNative, Class};
					auto& Bindings = Load.Schema.Bindings;
					auto It = Bindings.find(Key);
					if (It == Bindings.end())
					{
						if (bPrebound)
						{
							Load.Fail(UnifiedError::FError{PackageReadErrors::CorruptFile, "Missing owner-bound schema."});
							return {};
						}
						const auto& Names = Load.Linker.Names;
						ObjectPackage::FPropertyTag Tag{Names[Field.Owner - 1], Names[Field.Name - 1], Field.Type};
						Tag.bNative = Field.bNative;
						const auto Binding = Load.BindTag(Identities, Tag, Class, &Path);
						if (Load.IsError()) return {};
						It = Bindings.emplace(Key, LinkerSchema::FBoundTag{
							std::move(Tag.DeclaringType), std::move(Tag.FieldName), Tag.Type, Binding}).first;
					}
					const auto& Bound = It->second;
					const auto Route = Bound.Binding.Route;
					if (!bPrebound)
					{
						if (!Cursor.Seen.emplace(Bound.DeclaringType, Bound.FieldName).second)
						{
							Load.Fail(UnifiedError::FError{PackageReadErrors::CorruptFile, "Duplicate property identities after name resolution."});
							return {};
						}
						if (Route == ERoute::Removed) ++Load.Compatibility.DiscardedFieldCount;
						if (Route == ERoute::Deprecated && !Cursor.bSuppressDeprecated)
							RecordDeprecated(Bound);
					}
					if (Route != ERoute::Removed)
						return FLoadField{&Bound, Field.Offset, Field.Provenance, std::move(Path)};
				}
				return {};
			}

			// Reused objects need schema checks without mutation. For a worker restore
			// the same walk resolves reflection on the owner, retaining only distinct bindings.
			static auto HasRecord(ObjectPackage::FPropertyTypeName Type) -> bool
			{
				if (Type.GetKind() == K::Struct) return true;
				for (auto Child : Type.GetParameters()) if (HasRecord(Child)) return true;
				return false;
			}

			auto BindValue(ObjectPackage::FPropertyTypeName Type, uint32& Offset, bool Suppress,
				const std::string& Path) -> void
			{
				uint32 Count = 0;
				FByteView Payload;
				if (!Export.Read(Load.Linker, Type, Offset, Scalar, Count, &Payload))
					return Load.Fail(UnifiedError::FError{PackageReadErrors::CorruptFile, "Invalid record storage."});
				if (Type.GetKind() == K::Struct)
				{
					FLoadCursor Cursor{.Next = Offset, .bSuppressDeprecated = Suppress, .AuditPath = Path};
					BindRecord(Cursor, nullptr);
					Offset = Cursor.Next;
				}
				else
				{
					for (uint32 I = 0; I < Count && !Load.IsError(); ++I)
						for (int32 Side = 0; Side < Type.GetParameterCount(); ++Side)
							BindValue(Type.GetParameter(Side), Offset, Suppress || (Type.GetKind() == K::Map && !Side), Path);
				}
			}

			auto BindRecord(FLoadCursor& Cursor, DClass* Class) -> void
			{
				while (auto Field = ReadNext(Cursor, Class))
					if (HasRecord(Field->Schema->Type))
						BindValue(Field->Schema->Type, Field->Offset,
							Cursor.bSuppressDeprecated || Field->Schema->Binding.Route == ERoute::Deprecated, Field->AuditPath);
			}

			auto BindSchema() -> void
			{
				FLoadCursor Root{.AuditPath = Record.AuditPath};
				BindRecord(Root, Object.GetClass());
				bPrebound = true;
				Record.AuditPath.clear();
			}

			auto CurrentRecord() -> FLoadCursor& { return Scopes.empty() ? Record : Scopes.back().Cursor; }

			auto Find(FLoadCursor& Cursor, auto Matches) -> std::optional<FLoadField>
			{
				if (Load.IsError()) return {};
				auto& Pending = Cursor.Pending;
				if (auto It = std::ranges::find_if(Pending, Matches); It != Pending.end())
				{
					auto Field = std::move(*It);
					Pending.erase(It);
					return Field;
				}
				while (auto Field = ReadNext(Cursor, &Cursor == &Record ? Object.GetClass() : nullptr))
				{
					if (Matches(*Field)) return Field;
					Pending.push_back(std::move(*Field));
				}
				return {};
			}

			struct FLoadScope
			{
				ObjectPackage::FPropertyTypeName Type;
				bool bRestoreChildren = false;
				const ObjectPackage::FSerializedValue* Value = nullptr;
				FLoadCursor Cursor;
				uint64 Layout = 0;
				size_t ComponentOffset = 0;
				size_t Count = 0;
				uint32 Next = 0;
				EArchiveStructBaseline Baseline = EArchiveStructBaseline::Complete;
				FByteView Payload;

				// Dynamic containers consume their count first. Map rows alternate key and value.
				auto ElementPosition(size_t Index, size_t Side = 0) const -> size_t
				{
					const auto Kind = Type.GetKind();
					return (Kind != K::FixedArray) + Index * (Kind == K::Map ? 2 : 1) + Side;
				}

				auto TakeAtomic() -> bool
				{
					if (Cursor.Position) return false;
					++Cursor.Position;
					return true;
				}

				auto ReadBytes(FArchive& Ar, FMutableByteView Bytes) -> void
				{
					if (Type.GetKind() == K::Byte)
					{
						if (Bytes.size() != 1 || !TakeAtomic())
							return Ar.Fail(EArchiveFailureCode::InvalidData, "Byte fields require one byte transfer.");
						Bytes[0] = static_cast<std::byte>(Value->Unsigned);
						return;
					}
					if (Type.GetKind() != K::Bytes)
						return Ar.Fail(EArchiveFailureCode::InvalidData, "Raw byte reads require an opaque Bytes field.");
					if (Bytes.size() > Payload.size() - Cursor.Position)
						return Ar.Fail(EArchiveFailureCode::TruncatedPayload, "Opaque byte field is truncated.");
					if (!Bytes.empty()) std::memcpy(Bytes.data(), Payload.data() + Cursor.Position, Bytes.size());
					Cursor.Position += Bytes.size();
				}

				auto IsIntrinsicComponent() const -> bool
				{ return !Type.IsEmpty() && Type.GetKind() == K::Intrinsic && Layout == 0; }
			};

			FLoadCursor Record;
			std::optional<FLoadField> Visiting;
			std::vector<FLoadScope> Scopes;
			// A leaf is consumed before its next sibling. Intrinsic components share its bits.
			ObjectPackage::FSerializedValue Scalar;

			auto PushValue(ObjectPackage::FPropertyTypeName Type, uint32 Offset, bool bRestoreChildren,
				bool Suppress, std::string AuditPath) -> bool
			{
				auto& Scope = Scopes.emplace_back();
				Scope.Type = Type;
				Scope.bRestoreChildren = bRestoreChildren;
				Scope.Next = Offset;
				uint32 Count = 0;
				if (!Export.Read(Load.Linker, Type, Scope.Next, Scalar, Count, &Scope.Payload))
				{
					Scopes.pop_back();
					return false;
				}
				Scope.Count = Count;
				const auto Kind = Type.GetKind();
				if (Kind == K::Struct)
				{
					Scope.Baseline = Scalar.Baseline;
					Scope.Cursor.Next = Scope.Next;
				}
				else if (Kind != K::Array && Kind != K::FixedArray && Kind != K::Map) Scope.Value = &Scalar;
				if (!Scope.Value)
				{
					Scope.Cursor.bSuppressDeprecated = Suppress;
					Scope.Cursor.AuditPath = std::move(AuditPath);
				}
				if (Kind == K::Intrinsic) Scope.Layout = Type.GetNumericParameter();
				return true;
			}

			auto EnterElement(K Kind, uint64 Index, size_t Side) -> bool
			{
				if (Scopes.empty()) return false;
				auto& Parent = Scopes.back();
				const size_t Arity = Kind == K::Map ? 2 : 1;
				if (Parent.Type.GetKind() != Kind || Parent.Type.GetParameters().size() != Arity
					|| Index >= Parent.Count || Parent.Cursor.Position != Parent.ElementPosition(Index, Side)) return false;
				++Parent.Cursor.Position;
				const auto Type = Parent.Type.GetParameter(Side);
				const auto Offset = Parent.Next;
				const bool Restore = Parent.bRestoreChildren && (Kind != K::Map || Side == 1);
				return PushValue(Type, Offset, Restore, Parent.Cursor.bSuppressDeprecated || (Kind == K::Map && !Side),
					Parent.Cursor.AuditPath);
			}

			static auto IntrinsicCount(uint64 Layout) -> size_t
			{
				return Layout == 5 || Layout == 2 ? 3 : Layout == 1 ? 2 : 4;
			}

			auto EnterIntrinsicField(FArchive& Ar, const FArchiveFieldView& Field) -> bool
			{
				auto& Parent = Scopes.back();
				if (Field.DeclaringType.HasNumber() || Field.DeclaringType.GetPlainNameView() != LinkerSchema::IntrinsicName(Parent.Layout))
				{ Ar.Fail(EArchiveFailureCode::InvalidData, "Intrinsic field has an incompatible owner."); return false; }
				const std::array<std::string_view, 4> Lower{"x", "y", "z", "w"};
				const std::array<std::string_view, 4> Color{"R", "G", "B", "A"};
				const std::array<std::string_view, 3> Transform{"Rotation", "Translation", "Scale3D"};
				const size_t Count = IntrinsicCount(Parent.Layout);
				const auto Name = Field.Name.GetPlainNameView();
				for (size_t Index = 0; Index < Count; ++Index)
				{
					const auto Expected = Parent.Layout == 5 ? Transform[Index] : Parent.Layout == 6 ? Color[Index]
						: Parent.Layout == 4 ? Lower[(Index + 3) % 4] : Lower[Index];
					if (Field.Name.HasNumber() || Name != Expected) continue;
					// FObjectArchive already enforces unique sibling names.
					++Parent.Cursor.Position;
					const auto Layout = Parent.Layout;
					const auto Type = Parent.Type;
					const auto* Value = Parent.Value;
					const auto Offset = Parent.ComponentOffset + (Layout == 5 ? (Index == 0 ? 0 : Index == 1 ? 4 : 7) : Index);
					if (Offset >= Value->ComponentBits.size()) { Ar.Fail(EArchiveFailureCode::InvalidData, "Intrinsic component storage is truncated."); return false; }
					auto& Child = Scopes.emplace_back();
					Child.Type = Type;
					Child.Value = Value;
					Child.ComponentOffset = Offset;
					if (Layout == 5) Child.Layout = Index == 0 ? 4 : 2;
					return true;
				}
				return false;
			}
		};

		class FPackageLoadArchive final : public FTaggedPropertyArchive
		{
		public:
			FPackageLoadInput Input;

			FPackageLoadArchive(
				DObject& InObject,
				const ObjectPackage::FExportData& Data,
				std::span<DObject* const> InObjects,
				const FPackageLoadBindings& InBindings,
				bool bCollectRestoration,
				FPackageLoadContext& InLoadContext)
				: FTaggedPropertyArchive(InLoadContext.State, InLoadContext.Versions)
				, Input(Data, InLoadContext, InObject), LoadContext(InLoadContext), Object(InObject), Linker(InLoadContext.Linker)
				, Objects(InObjects), Bindings(InBindings)
			{
				if (bCollectRestoration) PrepareOverriddenPropertyRestoration(Object);
			}

			auto VisitStoredProperties(const std::function<void(FProperty*)>& Visit) -> bool override
			{
				if (!Input.Scopes.empty())
				{
					const auto& Parent = Input.Scopes.back();
					if (Parent.Type.GetKind() != K::Struct || Parent.Baseline != EArchiveStructBaseline::Complete)
						return false;
				}
				while (!IsError() && !LoadContext.IsError())
				{
					Input.Visiting = Input.Find(Input.CurrentRecord(), [](const FLoadField& Tag) {
						return Tag.Schema->Binding.Property != nullptr;
					});
					if (!Input.Visiting) break;
					Visit(Input.Visiting->Schema->Binding.Property);
					if (Input.Visiting && !IsError())
						FailLoad(EArchiveFailureCode::MalformedSerializer,
							UnifiedError::FError{AssetLoadErrors::UnsupportedProperty, "Stored property was not consumed."});
				}
				return true;
			}

			auto Preload(DObject* Target) -> void override
			{
				if (IsError() || !Target) return;
				if (!Private::IsObjectOwnerThread())
				{
					if (Target != &Object)
						FailLoad(EArchiveFailureCode::InvalidObjectReference,
							UnifiedError::FError{AssetLoadErrors::InUse, "Worker serializers cannot recursively preload peers."});
					return;
				}
				PreloadPackageObject(LoadContext, Target);
				if (LoadContext.IsError())
					Fail(EArchiveFailureCode::InvalidObjectReference, "Referenced object preload failed.");
			}

			auto GetStructBaseline() -> EArchiveStructBaseline override
			{
				if (Input.Scopes.empty()) return EArchiveStructBaseline::Complete;
				return Input.Scopes.back().Baseline;
			}
			auto Complete(const FPackageOverrideRestore& OnValidatedValues) -> void
			{
				ValidateConsumption();
				if (LoadContext.IsError() || !OnValidatedValues) return;
				Object.SetLoadedDeprecatedProperties(Input.Record.DeprecatedProperties);
				OnValidatedValues(LoadContext, TakeOverriddenPropertyRestoration());
			}

			auto ValidateConsumption() -> void
			{
				// A nested preload already owns its complete diagnostic in this context.
				if (LoadContext.IsError()) return;
				if (const auto* Failure = GetFailure())
				{
					auto Error = LoadFailure;
					if (!Error)
					{
						std::string Reason = Failure->Message;
						const auto Cause = std::visit([](const auto& Value) -> std::string {
							using T = std::decay_t<decltype(Value)>;
							if constexpr (std::is_same_v<T, FObjectPathError>) return ToString(Value);
							else if constexpr (std::is_same_v<T, FPropertyValueError>) return ToString(Value);
							else if constexpr (std::is_same_v<T, FReflectedMapKeyError>) return ToString(Value);
							else if constexpr (std::is_same_v<T, FObjectValidationError>) return ToString(Value);
							else return {};
						}, GetValueFailureCause());
						if (!Cause.empty()) Reason += (Reason.empty() ? "" : " ") + Cause;
						const auto Id = Failure->Code == EArchiveFailureCode::UnsupportedVersion
							? PackageReadErrors::UnsupportedVersion
							: Failure->Code == EArchiveFailureCode::UnsupportedType
								|| Failure->Code == EArchiveFailureCode::UnsupportedOperation
								|| Failure->Code == EArchiveFailureCode::MalformedSerializer
								|| Failure->Code == EArchiveFailureCode::MissingBaseReflectedFields
							? AssetLoadErrors::UnsupportedProperty : PackageReadErrors::CorruptFile;
						Error.emplace(Id, std::move(Reason));
					}
					Error->PushContext("field", Failure->Path)
						.PushContext("archive code", std::to_string(static_cast<uint32>(Failure->Code)));
					return LoadContext.Fail(std::move(*Error));
				}
				if (bValueScopeUnwound)
					return LoadContext.Fail(UnifiedError::FError{AssetLoadErrors::UnsupportedProperty,
						"Serializer recovery after a stored value scope unwinds is not supported."});
				if (auto Tag = Input.Find(Input.Record, [](const auto&) { return true; }))
					LoadContext.Fail(UnifiedError::FError{AssetLoadErrors::UnsupportedProperty,
						std::format("Object '{}' has an unconsumed field '{}::{}' of kind '{}'.",
							Object.GetObjectPath(), Tag->Schema->DeclaringType, Tag->Schema->FieldName, static_cast<uint32>(Tag->Schema->Type.GetKind()))});
			}

			auto GetLoadedDeprecatedProperties(FName DeclaringType) const
				-> std::span<const FName> override
			{
				if (Input.Scopes.empty()) return {};
				const auto& Scope = Input.Scopes.back();
				return Scope.Type.GetKind() == K::Struct && Scope.Type.GetQualifiedName() == DeclaringType.ToString()
					? std::span<const FName>(Scope.Cursor.DeprecatedProperties) : std::span<const FName>{};
			}

			auto SerializeRawBytes(FMutableByteView Bytes) -> void override
			{
				if (RequireValue()) Input.Scopes.back().ReadBytes(*this, Bytes);
			}

			auto SerializeBulkData(FArchiveBulkDataValue& Value, const FArchiveBulkDataParameters& Parameters) -> void override
			{
				if (!RequireValue()) return;
				auto& Scope = Input.Scopes.back();
				if (Scope.Type.GetKind() != K::BulkData || !Scope.TakeAtomic()) { Invalid("Expected one BulkData value."); return; }
				const auto& Source = *Scope.Value;
				const bool bExternal = Source.BulkStorage == ObjectPackage::EBulkStorageKind::External;
				const uint64 Size = Source.bBulkPayloadAvailable ? Scope.Payload.size() : Source.BulkStoredSize;
				const auto Hash = Source.BulkContentHash;
				if (Parameters.ElementSize == 0 || Source.BulkElementSize != Parameters.ElementSize
					|| Size % Parameters.ElementSize != 0 || Size > MaximumAuthoredBulkBytes || Hash.IsZero()
					|| (Source.BulkStorage != ObjectPackage::EBulkStorageKind::Inline && !bExternal)
					|| (!bExternal && (!Source.bBulkPayloadAvailable || Source.BulkAlignment != 1))
					|| (bExternal && (Source.BulkAlignment != EditorBulkDataExternalAlignment
						|| Source.BulkOffset % Source.BulkAlignment != 0)))
				{ Invalid("Invalid bulk descriptor metadata or element size."); return; }
				const auto Id = TaggedPackage::BulkPayloadId(Hash);
				FArchiveBulkDataValue Loaded{.PayloadId = Id, .LogicalSize = Size, .StoredSize = Size,
					.ContentHash = Hash, .StorageKind = bExternal ? EArchiveBulkDataStorageKind::External : EArchiveBulkDataStorageKind::Inline,
					.SegmentOffset = bExternal ? Source.BulkOffset : 0, .Alignment = Source.BulkAlignment};
				if (bExternal)
				{
					if (!Bindings.BulkResource) { Invalid("External bulk payload requires a resource binding."); return; }
					Loaded.PackageResource = Bindings.BulkResource;
				}
				else Loaded.Buffer = FSharedByteBuffer::Copy(Scope.Payload);
				Value = std::move(Loaded);
			}

			auto SerializeObjectReference(DObject*& Value) -> void override
			{
				FScopedObjectLoadPhase Timing(Linker.Metadata.PackagePath, EObjectLoadPhase::ResolveReferences, 0, 1);
				if (!RequireValue()) return;
				auto& Scope = Input.Scopes.back();
				if (Scope.Type.GetKind() != K::HardReference || !Scope.TakeAtomic()) { Invalid("Expected one hard reference."); return; }
				const auto Reference = Scope.Value->Reference;
				DObject* Loaded = nullptr;
				if (Reference.IsExport())
				{
					if (Reference.GetTableIndex() >= Objects.size())
					{ FailLoad(EArchiveFailureCode::InvalidObjectReference, Durin::UnifiedError::FError{Durin::AssetLoadErrors::InvalidObjectGraph, "Invalid object export index."}); return; }
					Loaded = Objects[Reference.GetTableIndex()];
				}
				else if (Reference.IsImport())
				{
					const ObjectPackage::FPackageImport* Import = nullptr;
					if (!Linker.TryGetImport(Reference, Import) || !Import) { Invalid("Invalid hard-reference import."); return; }
					if (!Bindings.ResolveExternalObject)
					{ FailLoad(EArchiveFailureCode::InvalidObjectReference, Durin::UnifiedError::FError{Durin::AssetLoadErrors::MissingDependency, "No resolver for package dependency."}); return; }
					auto Result = Bindings.ResolveExternalObject(Import->ObjectPath, Loaded);
					if (!Result || !Loaded)
					{
						auto Error = Result ? UnifiedError::FError{AssetLoadErrors::MissingDependency, "Resolver returned no object."} : std::move(Result.error());
						Error.PushContext("dependency", Import->ObjectPath.ToString());
						FailLoad(EArchiveFailureCode::InvalidObjectReference, std::move(Error));
						return;
					}
				}
				if (Loaded && !Scope.Type.GetQualifiedName().empty())
				{
					auto* Expected = Cast<DClass>(LoadContext.Schema.FindOwner(FName(Scope.Type.GetQualifiedName())));
					if (Expected && !Loaded->IsA(Expected))
					{ FailLoad(EArchiveFailureCode::InvalidData, Durin::UnifiedError::FError{Durin::AssetLoadErrors::TypeMismatch, "Resolved object has an incompatible class."}); return; }
				}
				Value = Loaded;
			}

			auto SerializeSoftObjectValue(FSoftObjectPath& Value) -> void override
			{
				if (!RequireValue()) return;
				auto& Scope = Input.Scopes.back();
				if (Scope.Type.GetKind() != K::SoftReference || !Scope.TakeAtomic()) { Invalid("Expected one soft reference."); return; }
				if (Scope.Value->Text.empty()) { Value = {}; return; }
				FSoftObjectPath Loaded;
				if (auto Result = FSoftObjectPath::TryCreateWithDiagnostic(Scope.Value->Text, Loaded); !Result)
				{ FailLoad(EArchiveFailureCode::InvalidPath, Durin::UnifiedError::FError{Durin::AssetLoadErrors::InvalidPath, ToString(Result.error())}); return; }
				Value = std::move(Loaded);
			}

			auto GetRemainingPayloadBytes() const -> uint64 override
			{
				if (!Input.Scopes.empty() && Input.Scopes.back().Type.GetKind() == K::Bytes)
					return Input.Scopes.back().Payload.size() - Input.Scopes.back().Cursor.Position;
				return std::numeric_limits<uint64>::max();
			}

		protected:
			auto OnEnterObject(DObject& EnteredObject) -> void override
			{
				if (&EnteredObject != &Object)
					FailLoad(EArchiveFailureCode::InvalidObjectReference, Durin::UnifiedError::FError{Durin::AssetLoadErrors::InvalidObjectGraph, "Serializer entered another object."});
			}

			auto OnEnterField(const FArchiveFieldView& Field) -> bool override
			{
				if (!Input.Scopes.empty() && Input.Scopes.back().Layout != 0)
					return Input.EnterIntrinsicField(*this, Field);
				auto* Parent = Input.Scopes.empty() ? nullptr : &Input.Scopes.back();
				if (Parent && Parent->Type.GetKind() != K::Struct) { Invalid("Nested fields require a struct value."); return false; }
				FProperty* Property = Field.Property;
				const auto* Deprecation = Property ? Property->GetDeprecation() : nullptr;
				auto& Cursor = Input.CurrentRecord();
				auto Found = std::exchange(Input.Visiting, std::nullopt);
				if (!Found && Property)
					Found = Input.Find(Cursor, [&](const FLoadField& Tag) { return Tag.Schema->Binding.Property == Property; });
				else if (!Found)
				{
					const auto Owner = Field.DeclaringType.ToString();
					const auto Name = Field.Name.ToString();
					Found = Input.Find(Cursor, [&](const FLoadField& Tag) {
						return Tag.Schema->DeclaringType == Owner && Tag.Schema->FieldName == Name;
					});
				}
				auto Missing = [&] {
					if (Parent && !Deprecation)
					{
						using G = DurinCodeGen::EPropertyGenFlags;
						using E = FArchiveLogicalTypeDescriptor::EKind;
						if (Property)
						{
							if (Property->GetKind() == G::Object || Property->GetKind() == G::WeakObject) CheckMissingReference();
						}
						else if (Field.Native)
						{
							const auto& Type = Field.Native->LogicalType;
							const auto Kind = Type.Kind == E::FixedArray && Type.ElementType ? Type.ElementType->Kind : Type.Kind;
							if (Kind == E::Object || Kind == E::WeakObject) CheckMissingReference();
						}
					}
					return false;
				};
				if (!Found) return Missing();
				const auto& Tag = *Found;
				const auto Binding = Tag.Schema->Binding;
				const auto Route = Binding.Route;
				if (Binding.Property != Property || (Route == ERoute::Native) != (Field.Native != nullptr)
					|| (Field.Native && !LinkerSchema::MatchesNativeType(Field.Native->LogicalType, Tag.Schema->Type)))
				{
					FailLoad(EArchiveFailureCode::MalformedSerializer,
						UnifiedError::FError{AssetLoadErrors::UnsupportedProperty, "Incompatible named field."});
					return false;
				}
				if (Deprecation) Cursor.DeprecatedProperties.push_back(Property->NamePrivate);
				// Only current reflected paths carry intent. A replacement owns its entire subtree.
				const bool bCurrent = Route == LinkerSchema::EPropertyLoadRoute::Current && (!Parent || Parent->bRestoreChildren);
				const bool bForced = Tag.Provenance == ObjectPackage::EPropertyProvenance::Forced;
				if (bCurrent && bForced) ObserveOverriddenProperty();
				if (IsError()) return false;
				if (Input.PushValue(Tag.Schema->Type, Tag.Offset, bCurrent && !bForced,
					Cursor.bSuppressDeprecated || Route == ERoute::Deprecated, std::move(Found->AuditPath))) return true;
				Invalid("Invalid container storage.");
				return false;
			}

			auto CheckMissingReference() -> void
			{
				for (auto It = Input.Scopes.rbegin(); It != Input.Scopes.rend(); ++It)
				{
					if (It->Baseline == EArchiveStructBaseline::Parent) continue;
					if (It->Baseline == EArchiveStructBaseline::TypeDefault)
						Invalid("Type-default struct omitted a hard reference.");
					break;
				}
			}

			auto OnSelectElement(EPropertyVisitorSegmentKind Kind, uint64 Index) -> void override
			{
				using S = EPropertyVisitorSegmentKind;
				const K Type = Kind == S::FixedArrayElement ? K::FixedArray : Kind == S::ArrayElement ? K::Array : K::Map;
				if (!IsError() && !Input.EnterElement(Type, Index, Kind == S::MapValue))
					Invalid("Unexpected container element or missing count read.");
			}

		public:
			auto FailLoad(EArchiveFailureCode Code, UnifiedError::FError Error) -> void
			{ if (!IsError()) { LoadFailure = std::move(Error); Fail(Code, LoadFailure->ToString()); } }
			auto RequireValue() -> bool
			{
				if (IsError()) return false;
				if (!Input.Scopes.empty()) return true;
				Invalid("Package input requires a declared value.");
				return false;
			}

			auto Invalid(std::string_view Message) -> void
			{ FailLoad(EArchiveFailureCode::InvalidData, Durin::UnifiedError::FError{Durin::PackageReadErrors::CorruptFile, Message}); }

		protected:
			auto OnLeaveValue(EPropertyVisitorSegmentKind) -> void override
			{
				auto& Scope = Input.Scopes.back();
				// Unwinding balances scopes without replacing the callback exception.
				if (std::uncaught_exceptions() > InitialExceptionDepth) bValueScopeUnwound = true;
				else if (!IsError())
				{
					const auto Kind = Scope.Type.GetKind();
					if (Scope.IsIntrinsicComponent() || (Kind != K::Struct && Kind != K::Intrinsic && Kind != K::FixedArray
						&& Kind != K::Array && Kind != K::Map && Kind != K::Bytes))
					{
						if (Scope.Cursor.Position != 1) Invalid("Stored value was not consumed exactly once.");
					}
					else if (Kind == K::Bytes)
					{
						if (Scope.Cursor.Position != Scope.Payload.size()) Invalid("Opaque byte field has trailing payload.");
					}
					else if ((Kind == K::Array || Kind == K::Map) && !Scope.Cursor.Position)
						Invalid("Container count was not consumed.");
					else if (Kind == K::Struct)
					{
						if (Input.Find(Scope.Cursor, [](const auto&) { return true; }))
							FailLoad(EArchiveFailureCode::MalformedSerializer, UnifiedError::FError{AssetLoadErrors::UnsupportedProperty, "Stored field was not consumed."});
					}
					else
					{
						const size_t Expected = Scope.Layout ? FPackageLoadInput::IntrinsicCount(Scope.Layout)
							: Scope.ElementPosition(Scope.Count);
						if (Scope.Cursor.Position != Expected)
							FailLoad(EArchiveFailureCode::MalformedSerializer, UnifiedError::FError{AssetLoadErrors::UnsupportedProperty, "Stored component or container element was not consumed."});
					}
				}
				if (Input.Scopes.size() > 1)
				{
					auto& Parent = Input.Scopes[Input.Scopes.size() - 2];
					if (!Parent.Value && Parent.Type.GetKind() != K::Struct)
						Parent.Next = Scope.Type.GetKind() == K::Struct ? Scope.Cursor.Next : Scope.Next;
				}
				Input.Scopes.pop_back();
			}

		private:
			const int InitialExceptionDepth = std::uncaught_exceptions();
			bool bValueScopeUnwound = false;
			std::optional<UnifiedError::FError> LoadFailure;
			FPackageLoadContext& LoadContext;
			DObject& Object;
			const ObjectPackage::FLinkerTables& Linker;
			std::span<DObject* const> Objects;
			const FPackageLoadBindings& Bindings;
		};

		class FPackageLoadFormatter final : public FStructuredArchiveFormatter
		{
		public:
			explicit FPackageLoadFormatter(FPackageLoadArchive& InContext)
				: FStructuredArchiveFormatter(InContext), Context(InContext) {}

			auto EnterRecord() -> void override
			{
				if (Context.Input.Scopes.empty()) return;
				auto& Scope = Context.Input.Scopes.back();
				const auto Kind = Scope.Type.GetKind();
				if (Kind != K::Struct && Kind != K::Map && !Scope.Layout)
					return Context.Invalid("Expected a struct or map entry.");
			}

			auto EnterField(std::string_view) -> void override
			{
				Context.Invalid("Package fields require a declaration.");
			}

			auto TryEnterField(std::string_view, bool) -> bool override
			{
				Context.Invalid("Optional positional fields are unsupported in packages.");
				return false;
			}

			auto SerializeBytes(FByteBuffer& Value, uint64 MaximumBytes) -> void override
			{
				if (!Context.RequireValue()) return;
				if (Context.Input.Scopes.back().Type.GetKind() != K::Bytes) return Context.Invalid("Expected opaque bytes.");
				SerializeByteBuffer(Context, Value, MaximumBytes);
			}

			auto EnterFixedArray(uint64 Count) -> void override
			{
				if (!Context.RequireValue()) return;
				const auto& Scope = Context.Input.Scopes.back();
				if (Scope.Type.GetKind() != K::FixedArray || Scope.Count != Count)
					Context.Invalid("Fixed array does not match the stored dimension.");
			}

			auto EnterArray(uint64& Count) -> void override
			{
				if (!Context.RequireValue()) return;
				auto& Scope = Context.Input.Scopes.back();
				const auto Kind = Scope.Type.GetKind();
				if ((Kind != K::Array && Kind != K::Map) || Scope.Cursor.Position)
					return Context.Invalid("Expected an array or map count.");
				Count = Scope.Count;
				++Scope.Cursor.Position;
			}

			template<typename T>
			auto Load(T& Out, K Expected) -> void
			{
				if (!Context.RequireValue()) return;
				auto& Scope = Context.Input.Scopes.back();
				K Stored = Scope.Type.GetKind();
				if (Stored == K::Enum) Stored = static_cast<K>(Scope.Type.GetNumericParameter());
				if (Scope.IsIntrinsicComponent()) Stored = Scope.Type.GetNumericParameter() == 6 ? K::F32 : K::F64;
				if (!Scope.Value) return Context.Invalid("Primitive read requires a leaf value.");
				const auto& V = *Scope.Value;
				if constexpr (std::is_same_v<T, bool>)
				{
					if (Stored == K::U8)
					{
						if (V.Unsigned > 1 || !Scope.TakeAtomic()) return Context.Invalid("Boolean storage requires one zero-or-one byte.");
						Out = V.Unsigned != 0;
						return;
					}
				}
				if (Stored != Expected || !Scope.TakeAtomic())
					return Context.Invalid("Primitive read does not match the stored logical value.");
				if constexpr (std::is_same_v<T, bool>) Out = V.Bool;
				else if constexpr (std::is_same_v<T, FGuid>) Out = V.Guid;
				else if constexpr (std::is_floating_point_v<T>)
				{
					const auto Bits = Scope.IsIntrinsicComponent() ? V.ComponentBits[Scope.ComponentOffset] : V.FloatingBits;
					using U = std::conditional_t<sizeof(T) == 4, uint32, uint64>;
					Out = std::bit_cast<T>(static_cast<U>(Bits));
				}
				else if constexpr (std::is_signed_v<T>) Out = static_cast<T>(V.Signed);
				else Out = static_cast<T>(V.Unsigned);
			}
			auto Serialize(bool& Value) -> void override { Load(Value, K::Bool); }
			auto Serialize(int8& Value) -> void override { Load(Value, K::I8); }
			auto Serialize(int16& Value) -> void override { Load(Value, K::I16); }
			auto Serialize(int32& Value) -> void override { Load(Value, K::I32); }
			auto Serialize(int64& Value) -> void override { Load(Value, K::I64); }
			auto Serialize(uint8& Value) -> void override { Load(Value, K::U8); }
			auto Serialize(uint16& Value) -> void override { Load(Value, K::U16); }
			auto Serialize(uint32& Value) -> void override { Load(Value, K::U32); }
			auto Serialize(uint64& Value) -> void override { Load(Value, K::U64); }
			auto Serialize(float& Value) -> void override { Load(Value, K::F32); }
			auto Serialize(double& Value) -> void override { Load(Value, K::F64); }
			auto Serialize(FGuid& Value) -> void override { Load(Value, K::Guid); }

			auto Serialize(FName& Out) -> void override
			{
				if (!Context.RequireValue()) return;
				auto& Scope = Context.Input.Scopes.back();
				if (Scope.Type.GetKind() != K::Name || !Scope.TakeAtomic()) return Context.Invalid("Expected a name.");
				const auto Name = FName::TryCreateFromPlainName(Scope.Value->Text, Scope.Value->NameNumber);
				if (!Name) return Context.Invalid("Invalid name or internal number.");
				Out = *Name;
			}

			auto SerializeString(std::string& Out, uint64 MaximumBytes) -> void override
			{
				if (!Context.RequireValue()) return;
				auto& Scope = Context.Input.Scopes.back();
				if (Scope.Type.GetKind() != K::String || !Scope.TakeAtomic()) return Context.Invalid("Expected a string.");
				if (Scope.Value->Text.size() > MaximumBytes)
					return Context.FailLoad(EArchiveFailureCode::LimitExceeded, UnifiedError::FError{PackageReadErrors::CorruptFile, "String exceeds its serialization limit."});
				Out = Scope.Value->Text;
			}

		private:
			FPackageLoadArchive& Context;
		};

	}

	FPackageLoadContext::FPackageLoadContext(const ObjectPackage::FLinkerTables& Tables, FArchiveState Options)
		: Linker(Tables),
		  State{EArchiveDirection::Load,
			Options.bCooking ? EArchivePurpose::CookedPackage : EArchivePurpose::AuthoredPackage,
			EArchiveCapability::RawBytes
				| EArchiveCapability::RemainingPayload | EArchiveCapability::CustomVersions,
			true, Options.bCooking, Options.bCooking || Options.bFilterEditorOnly,
			EArchiveBulkDataPolicy::External, std::move(Options.Target)},
		  Versions{{{FName("DAST"), ObjectPackage::DastFormatVersion}}, Tables.Metadata.CustomVersions}
	{
	}

	auto FPackageLoadContext::Fail(UnifiedError::FError Error, std::string_view ObjectPath) -> void
	{
		if (IsError()) return;
		if (!ObjectPath.empty()) Error.PushContext("object", std::string(ObjectPath));
		else if (CurrentObject) Error.PushContext("object", CurrentObject->GetObjectPath());
		Failure = std::move(Error);
	}

	class FPackageExportRead
	{
	public:
		FPackageExportRead(DObject& Object, const ObjectPackage::FExportData& Data,
			std::span<DObject* const> Objects,
			const FPackageLoadBindings& Bindings, FPackageOverrideRestore Restore,
			FPackageLoadContext& Load)
			: Object(Object), Restore(std::move(Restore)),
			  Archive(Object, Data, Objects, Bindings, bool(this->Restore), Load),
			  Scope(Archive.EnterObject(Object)) {}

		DObject& Object;
		FPackageOverrideRestore Restore;
		FPackageLoadArchive Archive;
		FArchiveObjectScope Scope;
	};

	auto FPackageLoadContext::ValidateExisting(DObject& Object, const ObjectPackage::FExportData& Data) -> void
	{
		FPackageLoadInput(Data, *this, Object).BindSchema();
	}

	auto FPackageLoadContext::SerializeExport(DObject& Object, const ObjectPackage::FExportData& Data,
		std::span<DObject* const> Objects, const FPackageLoadBindings& Bindings,
		const FPackageOverrideRestore& OnValidatedValues) -> void
	{
		if (IsError()) return;
		if (!Private::IsObjectOwnerThread())
			return Fail(UnifiedError::FError{AssetLoadErrors::InUse, "Export restore requires loading access."});
		FScopedObjectLoadPhase Timing(Linker.Metadata.PackagePath, EObjectLoadPhase::SerializeExports, 1, Data.PropertyCount);
		FPackageExportRead Read(Object, Data, Objects, Bindings, OnValidatedValues, *this);
		SerializeValues(Read);
		FinishExport(Read);
	}

	auto FPackageLoadContext::BeginExport(DObject& Object, const ObjectPackage::FExportData& Data,
		std::span<DObject* const> Objects,
		const FPackageLoadBindings& Bindings, FPackageOverrideRestore Restore)
		-> std::shared_ptr<FPackageExportRead>
	{
		auto Read = std::make_shared<FPackageExportRead>(Object, Data, Objects, Bindings,
			std::move(Restore), *this);
		Read->Archive.Input.BindSchema();
		return Read;
	}

	auto FPackageLoadContext::InvokeExport(FPackageExportRead& Read, auto Callback) -> void
	{
		auto& Archive = Read.Archive;
		struct FScopedObject
		{
			DObject*& Current;
			DObject* Previous;
			~FScopedObject() { Current = Previous; }
		} ObjectScope{CurrentObject, std::exchange(CurrentObject, &Read.Object)};
		try
		{
			Callback(Archive);
		}
		catch (const std::exception& Error)
		{
			if (Archive.IsError()) Archive.ValidateConsumption();
			if (IsError()) return;
			Fail(UnifiedError::FError{AssetLoadErrors::InvalidObjectGraph,
				std::string("Object load callback threw: ") + Error.what()});
		}
		catch (...)
		{
			if (Archive.IsError()) Archive.ValidateConsumption();
			if (IsError()) return;
			Fail(UnifiedError::FError{AssetLoadErrors::InvalidObjectGraph, "Object load callback threw."});
		}
	}

	auto FPackageLoadContext::SerializeValues(FPackageExportRead& Read) -> void
	{
		if (!Private::IsObjectOwnerThread()
			&& !FLoadingObjectEvent::Allows(ELoadingOperation::Restore, Read.Object.GetClass(), &Read.Object))
			return Fail(UnifiedError::FError{AssetLoadErrors::InUse, "Worker restore requires access to this export."});
		InvokeExport(Read, [&](auto& Archive) {
			FPackageLoadFormatter Formatter(Archive);
			SerializeObject(Formatter, Read.Object);
		});
	}

	auto FPackageLoadContext::FinishExport(FPackageExportRead& Read) -> void
	{
		InvokeExport(Read, [&](auto& Archive) {
			Read.Scope = {};
			Archive.Complete(Read.Restore);
		});
	}
}
