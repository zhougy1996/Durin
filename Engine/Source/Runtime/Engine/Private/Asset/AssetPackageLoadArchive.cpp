#include "DObject/PackageFormat.h"
#include "DObject/PackageContainer.h"
#include "AssetPackageArchive.h"
#include <exception>
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "AssetObjectLoadTiming.h"
#include "AssetRuntimeStateInternal.h"
#include "AssetPackageLinkerSchema.h"
#include "Asset/EditorBulkData.h"
#include "AssetPackageTaggedCodec.h"
#include "DObject/PackageTypeSignature.h"

#include "DObject/Archive.h"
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
		using FTags = std::span<const ObjectPackage::FPropertyTag>;

		// Position counts the consumed prefix in the units of the current value.
		// Only a named record read out of order needs a bitmap.
		struct FLoadCursor
		{
			size_t Position = 0;
			std::vector<bool> ReadAhead;
			std::vector<FName> DeprecatedProperties;

			auto FindTag(FTags Tags, FName Owner, FName Name) const -> size_t
			{
				if (Position == Tags.size()) return Tags.size();
				if (Owner.HasNumber() || Name.HasNumber()) return FindKey(Tags, Owner.ToString(), Name.ToString());
				return FindKey(Tags, Owner.GetPlainNameView(), Name.GetPlainNameView());
			}

			auto FindKey(FTags Tags, std::string_view Owner, std::string_view Name) const -> size_t
			{
				const auto Key = std::pair{Owner, Name};
				const auto First = LinkerSchema::TagKey(Tags[Position]);
				if (Key == First) return Position;
				if (Key < First) return Tags.size();
				const auto It = std::ranges::lower_bound(Tags.begin() + Position + 1, Tags.end(), Key, {}, LinkerSchema::TagKey);
				if (It == Tags.end() || LinkerSchema::TagKey(*It) != Key) return Tags.size();
				const size_t Index = It - Tags.begin();
				return !ReadAhead.empty() && ReadAhead[Index] ? Tags.size() : Index;
			}

			auto ConsumeTag(size_t Index, size_t Count) -> void
			{
				if (Index == Position)
				{
					++Position;
					while (Position < ReadAhead.size() && ReadAhead[Position]) ++Position;
					return;
				}
				if (ReadAhead.empty()) ReadAhead.resize(Count);
				ReadAhead[Index] = true;
			}

			auto Unconsumed(FTags Tags, LinkerSchema::FLoadSchema& Schema, bool bCooking, uint64* Discarded = nullptr) const
				-> const ObjectPackage::FPropertyTag*
			{
				for (size_t Index = Position; Index < Tags.size(); ++Index)
				{
					if (!ReadAhead.empty() && ReadAhead[Index]) continue;
					const auto& Tag = Tags[Index];
					if (bCooking || Schema.Resolve(Tag).Route != LinkerSchema::EPropertyLoadRoute::Removed)
						return &Tag;
					if (Discarded) ++*Discarded;
				}
				return nullptr;
			}
		};

		class FPackageLoadArchive final : public FObjectArchive
		{
		public:
			FPackageLoadArchive(
				DObject& InObject,
				std::span<const ObjectPackage::FPropertyTag> InFields,
				const ObjectPackage::FLinkerTables& InLinker,
				std::span<DObject* const> InObjects,
				const FPackageLoadBindings& InBindings,
				const FArchiveState& Context, bool bCollectRestoration,
				FPackageLoadContext& InLoadContext)
				: FObjectArchive({EArchiveDirection::Load,
					Context.bCooking ? EArchivePurpose::CookedPackage : EArchivePurpose::AuthoredPackage,
					EArchiveCapability::StructuredFields | EArchiveCapability::RawBytes
					| EArchiveCapability::ObjectReferences
					| EArchiveCapability::SoftObjectReferences
					| EArchiveCapability::RemainingPayload | EArchiveCapability::CustomVersions,
					true, Context.bCooking, Context.bFilterEditorOnly,
					EArchiveBulkDataPolicy::External, Context.Target},
					FArchiveVersionContext{
						std::vector<FArchiveFormatVersion>{FArchiveFormatVersion{FName("DAST"), ObjectPackage::DastFormatVersion}},
						InLinker.Metadata.CustomVersions})
				, LoadContext(InLoadContext), Object(InObject), Fields(InFields), Linker(InLinker)
				, Objects(InObjects), Bindings(InBindings)
			{
				if (bCollectRestoration) PrepareOverriddenPropertyRestoration(Object);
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
				if (!IsCurrentFieldAvailable()) return EArchiveStructBaseline::Complete;
				return Scopes.back().Value->Baseline;
			}
			auto Complete(const FPackageOverrideRestore& OnValidatedValues) -> void
			{
				ValidateConsumption();
				if (LoadContext.IsError() || !OnValidatedValues) return;
				Object.SetLoadedDeprecatedProperties(Record.DeprecatedProperties);
				OnValidatedValues(LoadContext, TakeOverriddenPropertyRestoration());
			}

			auto ValidateConsumption() const -> void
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
				if (const auto* Tag = Record.Unconsumed(Fields, LoadContext.Schema, IsCooking(), &LoadContext.DiscardedFieldCount))
					LoadContext.Fail(UnifiedError::FError{AssetLoadErrors::UnsupportedProperty,
						std::format("Object '{}' has an unconsumed field '{}::{}' of kind '{}'.",
							Object.GetObjectPath(), Tag->DeclaringType, Tag->FieldName, static_cast<uint32>(Tag->Type.GetKind()))});
			}

			auto GetLoadedDeprecatedProperties(FName DeclaringType) const
				-> std::span<const FName> override
			{
				if (!IsCurrentFieldAvailable()) return {};
				const auto& Scope = Scopes.back();
				return Scope.Type.GetKind() == K::Struct && Scope.Type.GetQualifiedName() == DeclaringType.ToString()
					? std::span<const FName>(Scope.Cursor.DeprecatedProperties) : std::span<const FName>{};
			}

			auto SerializeRawBytes(FMutableByteView Bytes) -> void override
			{
				if (IsError() || !IsCurrentFieldAvailable()) return;
				auto& Scope = Scopes.back();
				if (Scope.Type.GetKind() == K::Byte)
				{
					if (Bytes.size() != 1 || !TakeAtomic(Scope)) { Invalid("Byte fields require one byte transfer."); return; }
					Bytes[0] = static_cast<std::byte>(Scope.Value->Unsigned);
					return;
				}
				if (Scope.Type.GetKind() != K::Bytes)
				{ Invalid("Raw byte reads require an opaque Bytes field."); return; }
				if (Bytes.size() > Scope.Value->Bytes.size() - Scope.Cursor.Position)
				{
					FailLoad(EArchiveFailureCode::TruncatedPayload, Durin::UnifiedError::FError{Durin::PackageReadErrors::CorruptFile, "Opaque byte field is truncated."});
					return;
				}
				if (!Bytes.empty()) std::memcpy(Bytes.data(), Scope.Value->Bytes.data() + Scope.Cursor.Position, Bytes.size());
				Scope.Cursor.Position += Bytes.size();
			}

			auto SerializeBulkData(FArchiveBulkDataValue& Value, const FArchiveBulkDataParameters& Parameters) -> void override
			{
				if (IsError() || !IsCurrentFieldAvailable()) return;
				auto& Scope = Scopes.back();
				if (Scope.Type.GetKind() != K::BulkData || !TakeAtomic(Scope)) { Invalid("Expected one BulkData value."); return; }
				const auto& Source = *Scope.Value;
				const bool bExternal = Source.BulkStorage == ObjectPackage::EBulkStorageKind::External;
				const uint64 Size = Source.bBulkPayloadAvailable ? Source.Bytes.size() : Source.BulkStoredSize;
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
				else Loaded.Buffer = FSharedByteBuffer::Copy(Source.Bytes);
				Value = std::move(Loaded);
			}

			auto SerializeObjectReference(DObject*& Value) -> void override
			{
				FScopedObjectLoadPhase Timing(Linker.Metadata.PackagePath, EObjectLoadPhase::ResolveReferences, 0, 1);
				if (IsError() || !IsCurrentFieldAvailable()) return;
				auto& Scope = Scopes.back();
				if (Scope.Type.GetKind() != K::HardReference || !TakeAtomic(Scope)) { Invalid("Expected one hard reference."); return; }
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
				if (IsError() || !IsCurrentFieldAvailable()) return;
				auto& Scope = Scopes.back();
				if (Scope.Type.GetKind() != K::SoftReference || !TakeAtomic(Scope)) { Invalid("Expected one soft reference."); return; }
				if (Scope.Value->Text.empty()) { Value = {}; return; }
				FSoftObjectPath Loaded;
				if (auto Result = FSoftObjectPath::TryCreateWithDiagnostic(Scope.Value->Text, Loaded); !Result)
				{ FailLoad(EArchiveFailureCode::InvalidPath, Durin::UnifiedError::FError{Durin::AssetLoadErrors::InvalidPath, ToString(Result.error())}); return; }
				Value = std::move(Loaded);
			}

			auto GetRemainingPayloadBytes() const -> uint64 override
			{
				if (IsCurrentFieldAvailable() && Scopes.back().Type.GetKind() == K::Bytes)
					return Scopes.back().Value->Bytes.size() - Scopes.back().Cursor.Position;
				return std::numeric_limits<uint64>::max();
			}

			auto IsCurrentFieldAvailable() const -> bool override
			{ return !Scopes.empty() && Scopes.back().Value != nullptr; }

		protected:
			auto TryLoadLogicalPrimitive(EArchiveLogicalPrimitiveKind Kind, void* Out) -> bool override
			{
				if (IsError() || !IsCurrentFieldAvailable()) return true;
				auto& Scope = Scopes.back();
				if (Scope.Type.GetKind() == K::Bytes) return false; // Opaque native data retains its authored byte representation.
				using P = EArchiveLogicalPrimitiveKind;
				K StoredKind = Scope.Type.GetKind();
				if (StoredKind == K::Array || StoredKind == K::Map)
				{
					if (Kind != P::UInt64 || Scope.Cursor.Position != 0) { Invalid("Containers require one unsigned 64-bit count read."); return true; }
					*static_cast<uint64*>(Out) = Scope.Count;
					++Scope.Cursor.Position;
					return true;
				}
				if (StoredKind == K::Enum) StoredKind = static_cast<K>(Scope.Type.GetNumericParameter());
				if (Scope.IsIntrinsicComponent()) StoredKind = Scope.Type.GetNumericParameter() == 6 ? K::F32 : K::F64;
				if (StoredKind == K::Byte) StoredKind = K::U8;
				const auto& V = *Scope.Value;
				// Native boolean fields use the scalar U8 descriptor. Reflected
				// booleans instead have their own Bool kind; both encode only 0 or 1.
				if (Kind == P::Bool && StoredKind == K::U8)
				{
					if (V.Unsigned > 1 || !TakeAtomic(Scope)) Invalid("Native boolean storage requires one zero-or-one byte.");
					else *static_cast<bool*>(Out) = V.Unsigned != 0;
					return true;
				}
				auto Load = [&]<typename T>(K Expected, T Value) {
					if (StoredKind != Expected || !TakeAtomic(Scope))
						Invalid(std::format("Primitive read does not match the stored logical value (stored kind={}, requested kind={}).",
							static_cast<uint32>(Scope.Type.GetKind()), static_cast<uint32>(Expected)));
					else *static_cast<T*>(Out) = Value;
				};
				const uint64 Bits = Scope.IsIntrinsicComponent() ? V.ComponentBits[Scope.ComponentOffset] : V.FloatingBits;
				switch (Kind)
				{
				case P::Bool: Load(K::Bool, V.Bool); break;
				case P::Int8: Load(K::I8, static_cast<int8>(V.Signed)); break;
				case P::Int16: Load(K::I16, static_cast<int16>(V.Signed)); break;
				case P::Int32: Load(K::I32, static_cast<int32>(V.Signed)); break;
				case P::Int64: Load(K::I64, V.Signed); break;
				case P::UInt8: Load(K::U8, static_cast<uint8>(V.Unsigned)); break;
				case P::UInt16: Load(K::U16, static_cast<uint16>(V.Unsigned)); break;
				case P::UInt32: Load(K::U32, static_cast<uint32>(V.Unsigned)); break;
				case P::UInt64: Load(K::U64, V.Unsigned); break;
				case P::Float32: Load(K::F32, std::bit_cast<float>(static_cast<uint32>(Bits))); break;
				case P::Float64: Load(K::F64, std::bit_cast<double>(Bits)); break;
				case P::Guid: Load(K::Guid, V.Guid); break;
				}
				return true;
			}

			auto TryLoadLogicalText(EArchiveLogicalTextKind Kind, std::string& Out, uint64 MaximumBytes) -> bool override
			{
				if (IsError() || !IsCurrentFieldAvailable()) return true;
				auto& Scope = Scopes.back();
				if (Scope.Type.GetKind() == K::Bytes) return false;
				const auto Expected = Kind == EArchiveLogicalTextKind::Name ? K::Name : K::String;
				if (Scope.Type.GetKind() != Expected || !TakeAtomic(Scope)) { Invalid("Text read does not match the stored logical value."); return true; }
				if (Scope.Value->Text.size() > MaximumBytes)
				{ FailLoad(EArchiveFailureCode::LimitExceeded, Durin::UnifiedError::FError{Durin::PackageReadErrors::CorruptFile, "String exceeds its serialization limit."}); return true; }
				Out = Scope.Value->Text;
				return true;
			}

			auto OnEnterObject(DObject& EnteredObject) -> void override
			{
				if (&EnteredObject != &Object)
					FailLoad(EArchiveFailureCode::InvalidObjectReference, Durin::UnifiedError::FError{Durin::AssetLoadErrors::InvalidObjectGraph, "Serializer entered another object."});
			}

			auto OnEnterField(const FArchiveFieldView& Field) -> void override
			{
				if (IsError() || (!Scopes.empty() && !IsCurrentFieldAvailable())) { Scopes.emplace_back(); return; }
				if (!Scopes.empty() && Scopes.back().Layout != 0)
				{ EnterIntrinsicField(Field); return; }
				FLoadScope* Parent = Scopes.empty() ? nullptr : &Scopes.back();
				if (Parent && Parent->Type.GetKind() != K::Struct) { Invalid("Nested fields require a struct value."); Scopes.emplace_back(); return; }
				FProperty* Property = Field.Property;
				DStructBase* NativeOwner = nullptr;
				if (Field.Native)
				{
					NativeOwner = LoadContext.Schema.FindOwner(Field.DeclaringType);
					if (NativeOwner) Property = NativeOwner->FindPropertyByName(Field.Name, EPropertyScope::DeclaredOnly);
				}
				const auto* Deprecation = Property ? Property->GetDeprecation() : nullptr;
				const auto Name = Deprecation ? Deprecation->HistoricalName : Field.Name;
				const auto Tags = Parent ? FTags(Parent->Value->Properties) : Fields;
				auto& Cursor = Parent ? Parent->Cursor : Record;
				const size_t Index = Cursor.FindTag(Tags, Field.DeclaringType, Name);
				using G = DurinCodeGen::EPropertyGenFlags;
				const bool bReflected = Property && Property->GetKind() != G::Byte && Property->GetKind() != G::Blob;
				auto Missing = [&] {
					const bool bHardReference = Parent && !Deprecation && (bReflected
						? PackagePrivate::GetSerializedKind(*Property) == G::Object
						: Field.Native && PackagePrivate::GetNativeKind(Field.Native->LogicalType) == G::Object);
					EnterMissingField(bHardReference);
				};
				if (Index == Tags.size()) return Missing();
				const auto& Tag = Tags[Index];
				const auto Binding = Field.Native && !NativeOwner
					? LinkerSchema::FPropertyLoadBinding{} : LoadContext.Schema.Resolve(Tag);
				const auto Route = Binding.Route;
				if (bReflected)
				{
					// A historical and current field can request the same stored name.
					if (Binding.Property != Property) return Missing();
				}
				else
				{
					if (Field.Native ? !LinkerSchema::MatchesNativeType(Field.Native->LogicalType, Tag.Type)
						: LinkerSchema::TypeKind(Tag.Type) != G::Blob) return Missing();
					// A native serializer may own a top-level field without reflection.
					if (!IsCooking() && Parent && Route == LinkerSchema::EPropertyLoadRoute::Removed) return Missing();
					if (!Deprecation && Route == LinkerSchema::EPropertyLoadRoute::Deprecated) return Missing();
				}
				if (Tag.Type.GetKind() == K::Struct && Tag.Type.GetNumericParameter()
					&& Tag.Type.GetNumericParameter() != (Field.Native ? Field.Native->LogicalType.NativeFieldVersion : 0))
				{
					Scopes.emplace_back();
					Invalid("Native struct version requires conversion.");
					return;
				}
				Cursor.ConsumeTag(Index, Tags.size());
				if (Deprecation) Cursor.DeprecatedProperties.push_back(Property->NamePrivate);
				// Only current reflected paths carry intent. A replacement owns its entire subtree.
				const bool bCurrent = Route == LinkerSchema::EPropertyLoadRoute::Current && (!Parent || Parent->bRestoreChildren);
				const bool bForced = Tag.Provenance == ObjectPackage::EPropertyProvenance::Forced;
				PushValue(Tag.Type, Tag.Value, bCurrent && !bForced);
				if (bCurrent && bForced) ObserveOverriddenProperty();
			}

			auto EnterMissingField(bool bCheckHardReference) -> void
			{
				if (bCheckHardReference)
				{
					for (auto It = Scopes.rbegin(); It != Scopes.rend(); ++It)
					{
						if (It->Value->Baseline == EArchiveStructBaseline::Parent) continue;
						if (It->Value->Baseline == EArchiveStructBaseline::TypeDefault)
							Invalid("Type-default struct omitted a hard reference.");
						break;
					}
				}
				Scopes.emplace_back();
			}

			auto OnEnterFixedArrayElement(uint64 Index) -> void override { EnterElement(K::FixedArray, Index, 0); }
			auto OnEnterArrayElement(uint64 Index) -> void override { EnterElement(K::Array, Index, 0); }
			auto OnEnterMapKey(uint64 Index) -> void override { EnterElement(K::Map, Index, 0); }
			auto OnEnterMapValue(uint64 Index) -> void override
			{
				if (!IsError() && IsCurrentFieldAvailable())
				{
					const auto& Parent = Scopes.back();
					if (Parent.Type.GetKind() == K::Map
						&& Index < Parent.Count)
					{
						FByteBuffer Token;
						if (const auto Result = ObjectPackage::BuildCanonicalMapKeyToken(
							Parent.Type.GetParameter(0), Parent.Container.At(*Parent.Value, Index, 0, Scalar), Token); !Result)
							Invalid(ObjectPackage::ToString(Result.error()));
						else NotifyCanonicalMapKey(Index, Token);
					}
				}
				EnterElement(K::Map, Index, 1);
			}
			auto OnLeavePath() -> void override { LeaveValue(); }
			auto OnLeaveField() -> void override { LeaveValue(); }

		private:
			using K = ObjectPackage::EValueKind;
			// Only traversal state is owned here. Values and component storage belong to Linker.
			struct FLoadScope
			{
				ObjectPackage::FPropertyTypeName Type;
				bool bRestoreChildren = false;
				const ObjectPackage::FSerializedValue* Value = nullptr;
				FLoadCursor Cursor;
				uint64 Layout = 0;
				size_t ComponentOffset = 0;
				ObjectPackage::FContainerLayout Container;
				size_t Count = 0;

				// Dynamic containers consume their count first. Map rows alternate key and value.
				auto ElementPosition(size_t Index, size_t Side = 0) const -> size_t
				{
					const auto Kind = Type.GetKind();
					return (Kind != K::FixedArray) + Index * (Kind == K::Map ? 2 : 1) + Side;
				}

				auto IsIntrinsicComponent() const -> bool
				{ return !Type.IsEmpty() && Type.GetKind() == K::Intrinsic && Layout == 0; }
			};

			auto FailLoad(EArchiveFailureCode Code, UnifiedError::FError Error) -> void
			{ if (!IsError()) { LoadFailure = std::move(Error); Fail(Code, LoadFailure->ToString()); } }
			auto Invalid(std::string_view Message) -> void
			{ FailLoad(EArchiveFailureCode::InvalidData, Durin::UnifiedError::FError{Durin::PackageReadErrors::CorruptFile, Message}); }
			auto TakeAtomic(FLoadScope& Scope) -> bool
			{ if (Scope.Cursor.Position != 0) return false; ++Scope.Cursor.Position; return true; }
			auto PushValue(ObjectPackage::FPropertyTypeName Type, const ObjectPackage::FSerializedValue& Value,
				bool bRestoreChildren) -> void
			{
				FLoadScope Scope{.Type = Type, .bRestoreChildren = bRestoreChildren, .Value = &Value};
				const auto Kind = Type.GetKind();
				if (Kind == K::Intrinsic) Scope.Layout = Type.GetNumericParameter();
				if (Kind == K::Array || Kind == K::FixedArray || Kind == K::Map)
				{
					Scope.Container = ObjectPackage::FContainerLayout(Type);
					const auto Count = Scope.Container.Count(Value);
					if (!Count || *Count > ObjectPackage::DastMaximumContainerElements
						|| (Kind == K::FixedArray && *Count != Type.GetNumericParameter()))
					{ Invalid("Invalid container storage."); Scopes.emplace_back(); return; }
					Scope.Count = *Count;
				}
				Scopes.push_back(std::move(Scope));
			}

			auto EnterElement(K Kind, uint64 Index, size_t Side) -> void
			{
				if (IsError() || !IsCurrentFieldAvailable()) { Scopes.emplace_back(); return; }
				auto& Parent = Scopes.back();
				const size_t Arity = Kind == K::Map ? 2 : 1;
				if (Parent.Type.GetKind() != Kind || Parent.Type.GetParameters().size() != Arity
					|| Index >= Parent.Count || Parent.Cursor.Position != Parent.ElementPosition(Index, Side))
				{ Invalid("Unexpected container element or missing count read."); Scopes.emplace_back(); return; }
				++Parent.Cursor.Position;
				PushValue(Parent.Type.GetParameters()[Side], Parent.Container.At(*Parent.Value, Index, Side, Scalar),
					Parent.bRestoreChildren && (Kind != K::Map || Side == 1));
			}

			static auto IntrinsicCount(uint64 Layout) -> size_t
			{
				return Layout == 5 || Layout == 2 ? 3 : Layout == 1 ? 2 : 4;
			}

			auto EnterIntrinsicField(const FArchiveFieldView& Field) -> void
			{
				auto& Parent = Scopes.back();
				if (Field.DeclaringType.HasNumber() || Field.DeclaringType.GetPlainNameView() != LinkerSchema::IntrinsicName(Parent.Layout))
				{ Invalid("Intrinsic field has an incompatible owner."); Scopes.emplace_back(); return; }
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
					FLoadScope Child{.Type = Parent.Type, .Value = Parent.Value,
						.ComponentOffset = Parent.ComponentOffset};
					if (Parent.Layout == 5)
					{
						Child.Layout = Index == 0 ? 4 : 2;
						Child.ComponentOffset += Index == 0 ? 0 : Index == 1 ? 4 : 7;
					}
					else Child.ComponentOffset += Index;
					if (Child.ComponentOffset >= Child.Value->ComponentBits.size()) { Invalid("Intrinsic component storage is truncated."); break; }
					Scopes.push_back(std::move(Child));
					return;
				}
				Scopes.emplace_back();
			}

			auto LeaveValue() -> void
			{
				if (Scopes.empty()) return;
				auto& Scope = Scopes.back();
				// Unwinding balances scopes without replacing the callback exception.
				if (Scope.Value && std::uncaught_exceptions() > InitialExceptionDepth) bValueScopeUnwound = true;
				else if (!IsError() && Scope.Value)
				{
					const auto Kind = Scope.Type.GetKind();
					if (Scope.IsIntrinsicComponent() || (Kind != K::Struct && Kind != K::Intrinsic && Kind != K::FixedArray
						&& Kind != K::Array && Kind != K::Map && Kind != K::Bytes))
					{
						if (Scope.Cursor.Position != 1) Invalid("Stored value was not consumed exactly once.");
					}
					else if (Kind == K::Bytes)
					{
						if (Scope.Cursor.Position != Scope.Value->Bytes.size()) Invalid("Opaque byte field has trailing payload.");
					}
					else if ((Kind == K::Array || Kind == K::Map) && !Scope.Cursor.Position)
						Invalid("Container count was not consumed.");
					else if (Kind == K::Struct)
					{
						if (Scope.Cursor.Unconsumed(Scope.Value->Properties, LoadContext.Schema, IsCooking()))
							FailLoad(EArchiveFailureCode::MalformedSerializer, UnifiedError::FError{AssetLoadErrors::UnsupportedProperty, "Stored field was not consumed."});
					}
					else
					{
						const size_t Expected = Scope.Layout ? IntrinsicCount(Scope.Layout)
							: Scope.ElementPosition(Scope.Count);
						if (Scope.Cursor.Position != Expected)
							FailLoad(EArchiveFailureCode::MalformedSerializer, UnifiedError::FError{AssetLoadErrors::UnsupportedProperty, "Stored component or container element was not consumed."});
					}
				}
				Scopes.pop_back();
			}

			const int InitialExceptionDepth = std::uncaught_exceptions();
			bool bValueScopeUnwound = false;
			std::optional<UnifiedError::FError> LoadFailure;
			FPackageLoadContext& LoadContext;
			DObject& Object;
			std::span<const ObjectPackage::FPropertyTag> Fields;
			const ObjectPackage::FLinkerTables& Linker;
			std::span<DObject* const> Objects;
			const FPackageLoadBindings& Bindings;
			FLoadCursor Record;
			// Packed elements are leaves. Only one can be active at a time.
			ObjectPackage::FSerializedValue Scalar;
			std::vector<FLoadScope> Scopes;
		};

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
		FPackageExportRead(DObject& Object, std::span<const ObjectPackage::FPropertyTag> Fields,
			const ObjectPackage::FLinkerTables& Linker, std::span<DObject* const> Objects,
			const FPackageLoadBindings& Bindings, const FArchiveState& Context, FPackageOverrideRestore Restore,
			FPackageLoadContext& Load)
			: Object(Object), Restore(std::move(Restore)),
			  Archive(Object, Fields, Linker, Objects, Bindings, Context, bool(this->Restore), Load),
			  Scope(Archive.EnterObject(Object)) {}

		DObject& Object;
		FPackageOverrideRestore Restore;
		FPackageLoadArchive Archive;
		FArchiveObjectScope Scope;
	};

	auto FPackageLoadContext::SerializeExport(
		DObject& Object,
		std::span<const ObjectPackage::FPropertyTag> Fields,
		const ObjectPackage::FLinkerTables& Linker,
		std::span<DObject* const> Objects,
		const FPackageLoadBindings& Bindings,
		const FArchiveState& Context,
		const FPackageOverrideRestore& OnValidatedValues) -> void
	{
		if (IsError()) return;
		if (!Private::IsObjectOwnerThread()
			&& !FLoadingObjectEvent::Allows(ELoadingOperation::Restore, Object.GetClass(), &Object))
			return Fail(UnifiedError::FError{AssetLoadErrors::InUse, "Export restore requires loading access."});
		FScopedObjectLoadPhase Timing(Linker.Metadata.PackagePath, EObjectLoadPhase::SerializeExports, 1, Fields.size());
		FPackageExportRead Read(Object, Fields, Linker, Objects, Bindings, Context, OnValidatedValues, *this);
		SerializeValues(Read);
		FinishExport(Read);
	}

	auto FPackageLoadContext::BeginExport(DObject& Object, std::span<const ObjectPackage::FPropertyTag> Fields,
		const ObjectPackage::FLinkerTables& Linker, std::span<DObject* const> Objects,
		const FPackageLoadBindings& Bindings, const FArchiveState& Context, FPackageOverrideRestore Restore)
		-> std::shared_ptr<FPackageExportRead>
	{
		return std::make_shared<FPackageExportRead>(Object, Fields, Linker, Objects, Bindings, Context,
			std::move(Restore), *this);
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
		InvokeExport(Read, [&](auto& Archive) {
			if (Archive.IsCooking()) Read.Object.SerializeCooked(Archive);
			else Read.Object.Serialize(Archive);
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
