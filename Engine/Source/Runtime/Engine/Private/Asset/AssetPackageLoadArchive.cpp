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
#include "DObject/AssetPath.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/Object.h"
#include "DObject/Package.h"

namespace Durin::AssetPrivate
{
	namespace
	{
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
				, Object(InObject), Fields(InFields), Linker(InLinker), Objects(InObjects), Bindings(InBindings),
				  Consumed(InFields.size(), 0), LoadContext(InLoadContext)
			{
				if (bCollectRestoration) PrepareOverriddenPropertyRestoration(Object);
			}

			auto Preload(DObject* Target) -> void override
			{
				if (IsError() || !Target) return;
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
				if (!LoadContext.IsError() && OnValidatedValues)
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
				for (size_t Index = 0; Index < Fields.size(); ++Index)
				{
					if (Consumed[Index]) continue;
					const auto& Tag = Fields[Index];
					if (!IsCooking() && LinkerSchema::ResolveTag(Tag).Route == LinkerSchema::EPropertyLoadRoute::Removed)
					{
						++LoadContext.DiscardedFieldCount;
						continue;
					}
					return LoadContext.Fail(Durin::UnifiedError::FError{Durin::AssetLoadErrors::UnsupportedProperty, std::format("Object '{}' has an unconsumed field '{}::{}' of kind '{}'.",
							Object.GetObjectPath(), Tag.DeclaringType, Tag.FieldName, static_cast<uint32>(Tag.Type.GetKind()))});
				}
				return;
			}

			auto GetLoadedDeprecatedProperties(FName DeclaringType) const
				-> std::span<const FName> override
			{
				if (!IsCurrentFieldAvailable()) return {};
				const auto& Scope = Scopes.back();
				return Scope.Type.GetKind() == K::Struct && Scope.Type.GetQualifiedName() == DeclaringType.ToString()
					? std::span<const FName>(Scope.DeprecatedProperties) : std::span<const FName>{};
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
				if (Bytes.size() > Scope.Value->Bytes.size() - Scope.Cursor)
				{
					FailLoad(EArchiveFailureCode::TruncatedPayload, Durin::UnifiedError::FError{Durin::PackageReadErrors::CorruptFile, "Opaque byte field is truncated."});
					return;
				}
				if (!Bytes.empty()) std::memcpy(Bytes.data(), Scope.Value->Bytes.data() + Scope.Cursor, Bytes.size());
				Scope.Cursor += Bytes.size();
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
					DClass* Expected = FindClassByQualifiedName(FName(Scope.Type.GetQualifiedName()));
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
					return Scopes.back().Value->Bytes.size() - Scopes.back().Cursor;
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
					if (Kind != P::UInt64 || Scope.Cursor != 0) { Invalid("Containers require one unsigned 64-bit count read."); return true; }
					*static_cast<uint64*>(Out) = Scope.Count;
					++Scope.Cursor;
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
				const auto Descriptor = Field.MakeDescriptor();
				if (!Scopes.empty() && Scopes.back().Layout != 0)
				{ EnterIntrinsicField(Descriptor); return; }
				const bool bTopLevel = Scopes.empty();
				FLoadScope* Parent = bTopLevel ? nullptr : &Scopes.back();
				if (Parent && Parent->Type.GetKind() != K::Struct) { Invalid("Nested fields require a struct value."); Scopes.emplace_back(); return; }
				DStructBase* DeclaringStruct = FindClassByQualifiedName(Descriptor.DeclaringType);
				if (!DeclaringStruct) DeclaringStruct = FindStructByQualifiedName(Descriptor.DeclaringType);
				FProperty* Property = Field.Property;
				if (!Property && DeclaringStruct)
					Property = DeclaringStruct->FindPropertyByName(Descriptor.Name, EPropertyScope::DeclaredOnly);
				const bool bByteStorage = Property && (Property->GetKind() == DurinCodeGen::EPropertyGenFlags::Byte || Property->GetKind() == DurinCodeGen::EPropertyGenFlags::Blob);
				const auto ExpectedKind = Property && !bByteStorage ? PackagePrivate::GetSerializedKind(*Property)
					: PackagePrivate::GetNativeKind(Descriptor.LogicalType);
				std::string ExpectedSignature;
				if (Property && !bByteStorage)
					ExpectedSignature = PackagePrivate::GetSerializedTypeSignature(Property);
				else
				{
					// Linker tags encode the struct version separately from the type signature.
					auto Type = Descriptor.LogicalType;
					Type.NativeFieldVersion = 0;
					ExpectedSignature = PackagePrivate::GetNativeTypeSignature(Type);
				}
				const auto* Deprecation = Property ? Property->GetDeprecation() : nullptr;
				const std::string Name = Deprecation ? Deprecation->HistoricalName.ToString() : Descriptor.Name.ToString();
				const std::string Owner = Descriptor.DeclaringType.ToString();
				const auto Tags = bTopLevel ? Fields : std::span<const ObjectPackage::FPropertyTag>(Parent->Value->Properties);
				auto& Used = bTopLevel ? Consumed : Parent->Consumed;
				if (Used.empty()) Used.resize(Tags.size(), 0);
				for (size_t Index = 0; Index < Tags.size(); ++Index)
				{
					const auto& Tag = Tags[Index];
					if (Used[Index] || Tag.FieldName != Name || Tag.DeclaringType != Owner) continue;
					if (LinkerSchema::TypeKind(Tag.Type) != ExpectedKind || LinkerSchema::TypeSignature(Tag.Type) != ExpectedSignature) continue;
					const auto Route = LinkerSchema::ResolvePropertyForLoad(DeclaringStruct, Name, ExpectedKind, ExpectedSignature).Route;
					// A native serializer explicitly requesting this exact top-level field
					// owns it even when it has no reflected property. Unrequested tags
					// still follow the removed-field policy in ValidateConsumption.
					if (!IsCooking() && !bTopLevel && Route == LinkerSchema::EPropertyLoadRoute::Removed) continue;
					if (!Deprecation && Route == LinkerSchema::EPropertyLoadRoute::Deprecated) continue;
					if (Tag.Type.GetKind() == K::Struct && Tag.Type.GetNumericParameter()
						&& Tag.Type.GetNumericParameter() != Descriptor.LogicalType.NativeFieldVersion)
					{
						Scopes.emplace_back();
						Invalid("Native struct version requires conversion.");
						return;
					}
					Used[Index] = 1;
					if (Deprecation && Parent) Parent->DeprecatedProperties.push_back(Property->NamePrivate);
					const bool bForced = Tag.Provenance == ObjectPackage::EPropertyProvenance::Forced;
					PushValue(Tag.Type, Tag.Value);
					if (bForced && Route == LinkerSchema::EPropertyLoadRoute::Current) ObserveOverriddenProperty();
					return;
				}
				if (Parent && !Deprecation && ExpectedKind == DurinCodeGen::EPropertyGenFlags::Object)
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
				const ObjectPackage::FSerializedValue* Value = nullptr;
				size_t Cursor = 0;
				std::vector<uint8> Consumed;
				uint64 Layout = 0;
				size_t ComponentOffset = 0;
				ObjectPackage::FContainerLayout Container;
				size_t Count = 0;
				std::vector<FName> DeprecatedProperties;

				auto IsIntrinsicComponent() const -> bool
				{ return !Type.IsEmpty() && Type.GetKind() == K::Intrinsic && Layout == 0; }
			};

			auto FailLoad(EArchiveFailureCode Code, UnifiedError::FError Error) -> void
			{ if (!IsError()) { LoadFailure = std::move(Error); Fail(Code, LoadFailure->ToString()); } }
			auto Invalid(std::string_view Message) -> void
			{ FailLoad(EArchiveFailureCode::InvalidData, Durin::UnifiedError::FError{Durin::PackageReadErrors::CorruptFile, Message}); }
			auto TakeAtomic(FLoadScope& Scope) -> bool
			{ if (Scope.Cursor != 0) return false; ++Scope.Cursor; return true; }
			auto PushValue(ObjectPackage::FPropertyTypeName Type, const ObjectPackage::FSerializedValue& Value) -> void
			{
				FLoadScope Scope{.Type = Type, .Value = &Value};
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
					|| Index >= Parent.Count || (Kind != K::FixedArray && Parent.Cursor != 1))
				{ Invalid("Invalid container element scope or missing count read."); Scopes.emplace_back(); return; }
				if (Parent.Consumed.empty()) Parent.Consumed.resize(Parent.Count * Arity, 0);
				const size_t Position = static_cast<size_t>(Index) * Arity + Side;
				if (Parent.Consumed[Position]) { Invalid("Container element was consumed twice."); Scopes.emplace_back(); return; }
				Parent.Consumed[Position] = 1;
				PushValue(Parent.Type.GetParameters()[Side], Parent.Container.At(*Parent.Value, Index, Side, Scalar));
			}

			auto EnterIntrinsicField(const FArchiveFieldDescriptor& Descriptor) -> void
			{
				auto& Parent = Scopes.back();
				if (Descriptor.DeclaringType.ToString() != LinkerSchema::IntrinsicName(Parent.Layout))
				{ Invalid("Intrinsic field has an incompatible owner."); Scopes.emplace_back(); return; }
				const std::array<std::string_view, 4> Lower{"x", "y", "z", "w"};
				const std::array<std::string_view, 4> Color{"R", "G", "B", "A"};
				const std::array<std::string_view, 3> Transform{"Rotation", "Translation", "Scale3D"};
				const size_t Count = Parent.Layout == 5 ? 3 : Parent.Layout == 1 ? 2 : Parent.Layout == 2 ? 3 : 4;
				if (Parent.Consumed.empty()) Parent.Consumed.resize(Count, 0);
				const auto Name = Descriptor.Name.ToString();
				for (size_t Index = 0; Index < Count; ++Index)
				{
					const auto Expected = Parent.Layout == 5 ? Transform[Index] : Parent.Layout == 6 ? Color[Index]
						: Parent.Layout == 4 ? Lower[(Index + 3) % 4] : Lower[Index];
					if (Name != Expected) continue;
					if (Parent.Consumed[Index]) { Invalid("Intrinsic field was consumed twice."); break; }
					Parent.Consumed[Index] = 1;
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
						if (Scope.Cursor != 1) Invalid("Stored value was not consumed exactly once.");
					}
					else if (Kind == K::Bytes)
					{
						if (Scope.Cursor != Scope.Value->Bytes.size()) Invalid("Opaque byte field has trailing payload.");
					}
					else
					{
						const size_t Count = Scope.Layout != 0 ? (Scope.Layout == 5 ? 3 : Scope.Layout == 1 ? 2 : Scope.Layout == 2 ? 3 : 4)
							: Kind == K::Struct ? Scope.Value->Properties.size() : Scope.Count * (Kind == K::Map ? 2 : 1);
						if ((Kind == K::Array || Kind == K::Map) && Scope.Cursor != 1) Invalid("Container count was not consumed.");
						for (size_t Index = 0; Index < Count && !IsError(); ++Index)
						{
							if (Index < Scope.Consumed.size() && Scope.Consumed[Index]) continue;
							if (Kind == K::Struct && !IsCooking())
							{
								if (LinkerSchema::ResolveTag(Scope.Value->Properties[Index]).Route == LinkerSchema::EPropertyLoadRoute::Removed) continue;
							}
							FailLoad(EArchiveFailureCode::MalformedSerializer, Durin::UnifiedError::FError{Durin::AssetLoadErrors::UnsupportedProperty, "Stored field or container element was not consumed."});
						}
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
			std::vector<uint8> Consumed;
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
		struct FScopedObject
		{
			DObject*& Current;
			DObject* Previous;
			~FScopedObject() { Current = Previous; }
		} ObjectScope{CurrentObject, std::exchange(CurrentObject, &Object)};
		FScopedObjectLoadPhase Timing(Linker.Metadata.PackagePath, EObjectLoadPhase::SerializeExports, 1, Fields.size());
		FPackageLoadArchive Archive(
			Object, Fields, Linker, Objects, Bindings, Context, bool(OnValidatedValues), *this);
		// The serializer/restoration callback boundary owns exception translation.
		// Once recorded, failures travel through normal void returns and cleanup.
		// Keep the object scope alive while translating callback exceptions, so
		// scope-closing diagnostics cannot replace an exception thrown before base Serialize.
		auto ArchiveScope = Archive.EnterObject(Object);
		try
		{
			if (Context.bCooking) Object.SerializeCooked(Archive);
			else Object.Serialize(Archive);
			ArchiveScope = {};
			Archive.Complete(OnValidatedValues);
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
}
