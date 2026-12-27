#include "DObject/DefaultDeltaPlan.h"
#include "DefaultDeltaFields.h"
#include "DObject/OverridableManager.h"

#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/Object.h"
#include "DObject/ObjectPtr.h"

namespace Durin
{
	namespace
	{
		using ETypeKind = FArchiveLogicalTypeDescriptor::EKind;

		struct FLogicalField;

		struct FLogicalValue
		{
			FLogicalValue() = default;
			FLogicalValue(FLogicalValue&&) noexcept = default;
			auto operator=(FLogicalValue&&) noexcept -> FLogicalValue& = default;

			FArchiveLogicalTypeDescriptor LogicalType;
			int64 SignedValue = 0;
			uint64 UnsignedValue = 0;
			uint64 FloatingBits = 0;
			std::string TextValue;
			FGuid GuidValue;
			FByteBuffer ByteValue;
			FByteBuffer CanonicalMapKeyToken;
			DObject* ObjectValue = nullptr;
			const void* SourceValue = nullptr;
			DStruct* SourceStruct = nullptr;
			bool bHasAtomicValue = false;
			bool bRequired = false;
			bool bHardReference = false;
			std::vector<FLogicalField> Fields;
			std::vector<FLogicalValue> Elements;
		};

		struct FLogicalField
		{
			FArchiveFieldDescriptor Descriptor;
			bool bClassDefault = false;
			// A struct comparison can reach a child before emission does. Reuse
			// it only for the same baseline (container elements may switch defaults).
			EPropertyIdentityResult Identity = EPropertyIdentityResult::Unsupported;
			const FLogicalValue* ComparedDefault = nullptr;
			FLogicalValue Value;

			auto Key() const -> Private::FDeltaFieldKey { return Private::FDeltaFieldKey::From(Descriptor); }
		};

		using Private::FDeltaFieldKey;
		using Private::DescriptorEquivalent;

		// Parent indices precede their children. Scalar slots need no entries:
		// their type comes from the container and their extent from its count.
		struct FDiscoveryManifest
		{
			struct FEntry
			{
				size_t Parent;
				size_t Index; // Descriptor index under a struct, element slot otherwise.
				uint64 Extent = 0;
				const FLogicalValue* Match = nullptr;
			};
			struct FMapKey
			{
				size_t Parent;
				size_t Slot;
				size_t End;
			};

			std::deque<FArchiveFieldDescriptor> Fields;
			std::vector<FEntry> Entries{{0, 0}};
			std::vector<FMapKey> Keys;
			FByteBuffer KeyBytes;

			auto Add(size_t Parent, size_t Index) -> size_t
			{
				Entries.push_back({Parent, Index});
				return Entries.size() - 1;
			}

			auto Matches(const FLogicalValue& Root, uint64 FieldCount, size_t KeyCount) -> bool
			{
				if (Fields.size() != FieldCount || Keys.size() != KeyCount) return false;
				Entries.front().Match = &Root;
				for (auto& Entry : std::span(Entries).subspan(1))
				{
					const auto& Parent = *Entries[Entry.Parent].Match;
					if (Parent.LogicalType.Kind == ETypeKind::Struct)
					{
						const auto& Descriptor = Fields[Entry.Index];
						const auto It = std::ranges::lower_bound(Parent.Fields,
							FDeltaFieldKey::From(Descriptor), {}, &FLogicalField::Key);
						if (It == Parent.Fields.end() || !DescriptorEquivalent(Descriptor, It->Descriptor)) return false;
						Entry.Match = &It->Value;
					}
					else
					{
						if (Entry.Index >= Parent.Elements.size()) return false;
						Entry.Match = &Parent.Elements[Entry.Index];
					}
					if (Entry.Match->Elements.size() != Entry.Extent) return false;
				}
				size_t Begin = 0;
				for (const auto& Key : Keys)
				{
					const auto& Token = Entries[Key.Parent].Match->Elements[Key.Slot].CanonicalMapKeyToken;
					if (!std::ranges::equal(Token, FByteView(KeyBytes).subspan(Begin, Key.End - Begin))) return false;
					Begin = Key.End;
				}
				return true;
			}
		};

		struct FCaptureTarget
		{
			const FArchiveLogicalTypeDescriptor* Type = nullptr;
			FLogicalValue* Node = nullptr;
		};

		struct FCaptureState
		{
			FCaptureTarget Target;
			size_t Entry = 0;
			uint64 Extent = 0;
			bool bCountSeen = false;
			uint64 ExpectedCount = 0;
			uint64 NextImplicitElement = 0;
		};

		class FLogicalValueCaptureArchive final : public FObjectArchive
		{
		public:
			explicit FLogicalValueCaptureArchive(
				EArchivePurpose Purpose, const FArchiveState& Context, FDiscoveryManifest& Manifest)
				: FObjectArchive({
					.Direction = EArchiveDirection::Save,
					.Purpose = Purpose,
					.Capabilities = EArchiveCapability::StructuredFields
					| EArchiveCapability::RawBytes
					| EArchiveCapability::CanonicalMapOrder
					| EArchiveCapability::ObjectReferences
					| EArchiveCapability::SoftObjectReferences
					| EArchiveCapability::MultiPassDiscovery,
					.bPersistent = Context.bPersistent,
					.bCooking = Context.bCooking,
					.bFilterEditorOnly = Context.bFilterEditorOnly,
					.BulkDataPolicy = EArchiveBulkDataPolicy::Skip,
					.Target = Context.Target})
				, Discovery(Purpose == EArchivePurpose::Discovery ? &Manifest : nullptr)
			{
			}

			std::vector<FLogicalField> RootFields;
			size_t KeyCount = 0;

			auto Finish() -> bool
			{
				return !IsError() && NodeStack.empty();
			}

			auto SerializeRawBytes(FMutableByteView Bytes) -> void override
			{
				auto [Type, Node] = CurrentTarget();
				if (!Type || Type->Kind != ETypeKind::Bytes)
				{
					Fail(EArchiveFailureCode::UnsupportedType,
						"Raw logical capture is valid only for an authored Bytes field.");
					return;
				}
				if (GetPurpose() != EArchivePurpose::AuthoredPackage) return;
				Node->ByteValue.insert(Node->ByteValue.end(), Bytes.begin(), Bytes.end());
				Node->bHasAtomicValue = true;
			}

			auto SerializeBulkData(
				FArchiveBulkDataValue& Value,
				const FArchiveBulkDataParameters& Parameters) -> void override
			{
				(void)Parameters;
				auto [Type, Node] = CurrentTarget();
				if (!Type || Type->Kind != ETypeKind::BulkData)
				{
					Fail(EArchiveFailureCode::UnsupportedType,
						"Bulk data does not match the active logical descriptor.");
					return;
				}
				if (Value.LogicalSize != Value.StoredSize)
				{
					Fail(EArchiveFailureCode::InvalidData,
						"Bulk data logical identity requires matching logical and stored sizes.");
					return;
				}
				if (GetPurpose() != EArchivePurpose::AuthoredPackage) return;
				const auto Append = [&Node](const auto& Part) {
					const auto Bytes = std::as_bytes(std::span{&Part, 1});
					Node->ByteValue.insert(Node->ByteValue.end(), Bytes.begin(), Bytes.end());
				};
				Append(Value.LogicalSize);
				Append(Value.ContentHash);
				Node->bHasAtomicValue = true;
			}

			auto SerializeObjectReference(DObject*& Value) -> void override
			{
				auto [Type, Node] = ResolveAtomicTarget();
				if (!Type || (Type->Kind != ETypeKind::Object && Type->Kind != ETypeKind::WeakObject))
				{
					Fail(EArchiveFailureCode::UnsupportedType,
						"Object reference does not match the active logical descriptor.");
					return;
				}
				if (!Node) return;
				Node->ObjectValue = Value;
				Node->bHasAtomicValue = true;
			}

			auto SerializeSoftObjectValue(FSoftObjectPath& Value) -> void override
			{
				auto [Type, Node] = ResolveAtomicTarget();
				if (!Type || Type->Kind != ETypeKind::SoftObject)
				{
					Fail(EArchiveFailureCode::UnsupportedType,
						"Soft reference does not match the active logical descriptor.");
					return;
				}
				if (GetPurpose() != EArchivePurpose::AuthoredPackage) return;
				Node->TextValue = Value.IsValid() ? Value.ToString() : std::string{};
				Node->bHasAtomicValue = true;
			}

		protected:
			auto OnReflectedPropertyValue(
				FProperty& Property,
				const void* Container,
				uint32 ArrayIndex) -> void override
			{
				FLogicalValue* Node = CurrentTarget().Node;
				if (!Node) return;
				Node->SourceValue = Property.GetValuePtr(Container, ArrayIndex);
				Node->SourceStruct = Property.GetKind() == DurinCodeGen::EPropertyGenFlags::Struct
					? static_cast<FStructProperty&>(Property).GetStruct() : nullptr;
			}

			auto OnEnterField(const FArchiveFieldView& View) -> void override
			{
				auto [Type, Parent] = CurrentTarget();
				if (Type && Type->Kind != ETypeKind::Struct)
				{
					Fail(EArchiveFailureCode::MalformedSerializer,
						"Nested named fields require an active Struct descriptor.");
					return;
				}
				if (Discovery)
				{
					const auto& Field = Discovery->Fields.emplace_back(View.MakeDescriptor());
					const size_t Entry = Discovery->Add(NodeStack.empty() ? 0 : NodeStack.back().Entry,
						Discovery->Fields.size() - 1);
					NodeStack.push_back({{&Field.LogicalType}, Entry});
					return;
				}
				auto& Field = (Parent ? Parent->Fields : RootFields).emplace_back();
				Field.Descriptor = View.MakeDescriptor();
				Field.Value.LogicalType = Field.Descriptor.LogicalType;
				Field.bClassDefault = !Parent && View.Property
					&& !View.Property->HasAnyPropertyFlags(EPropertyFlags::AlwaysSerialize)
					&& Cast<DClass>(View.Property->GetOwnerVariant().ToDObject());
				NodeStack.push_back({{&Field.Value.LogicalType, &Field.Value}});
			}

			auto OnLeaveField() -> void override { CloseNode(); }

			auto OnEnterFixedArrayElement(uint64 Index) -> void override
			{
				PushContainerElement(Index, false);
			}

			auto OnEnterArrayElement(uint64 Index) -> void override
			{
				PushContainerElement(Index, false);
			}

			auto OnEnterMapKey(uint64 Index) -> void override
			{
				PushContainerElement(Index, false);
			}

			auto OnEnterMapValue(uint64 Index) -> void override
			{
				PushContainerElement(Index, true);
			}

			auto OnCanonicalMapKey(uint64 Index, FByteView Token) -> void override
			{
				const auto* Type = CurrentTarget().Type;
				if (!Type || Type->Kind != ETypeKind::Map)
				{
					Fail(EArchiveFailureCode::MalformedSerializer,
						"Canonical Map key token has no active Map value.");
					return;
				}
				if (Index >= DefaultDeltaMaxFields / 2)
					return Fail(EArchiveFailureCode::InvalidData, "Logical Map key exceeds the planner bound.");
				const auto Key = MakeElement(Index * 2);
				if (!Key.Type) return;
				if (Discovery)
				{
					Discovery->KeyBytes.insert(Discovery->KeyBytes.end(), Token.begin(), Token.end());
					Discovery->Keys.push_back({NodeStack.back().Entry, Index * 2, Discovery->KeyBytes.size()});
				}
				else
				{
					++KeyCount;
					Key.Node->CanonicalMapKeyToken.assign(Token.begin(), Token.end());
				}
			}

			auto OnLeavePath() -> void override
			{
				CloseNode();
			}

			auto TryCaptureLogicalPrimitive(
				EArchiveLogicalPrimitiveKind Kind,
				const void* Value) -> bool override
			{
				const auto* Type = CurrentTarget().Type;
				if (!Type) return false;
				if ((Type->Kind == ETypeKind::Array || Type->Kind == ETypeKind::Map)
					&& !NodeStack.back().bCountSeen)
				{
					if (Kind != EArchiveLogicalPrimitiveKind::UInt64)
					{
						Fail(EArchiveFailureCode::MalformedSerializer,
							"Array and Map capture must begin with an unsigned 64-bit element count.");
						return true;
					}
					auto& State = NodeStack.back();
					State.bCountSeen = true;
					State.ExpectedCount = *static_cast<const uint64*>(Value);
					if (State.ExpectedCount > DefaultDeltaMaxFields)
						Fail(EArchiveFailureCode::InvalidData, "Logical container exceeds the planner element bound.");
					return true;
				}
				auto* Node = ResolveAtomicTarget().Node;
				if (!Node) return true;
				if (Kind == EArchiveLogicalPrimitiveKind::Bool)
				{
					Node->UnsignedValue = *static_cast<const bool*>(Value) ? 1 : 0;
				}
				else if (Kind >= EArchiveLogicalPrimitiveKind::Int8
					&& Kind <= EArchiveLogicalPrimitiveKind::Int64)
				{
					switch (Kind)
					{
					case EArchiveLogicalPrimitiveKind::Int8: Node->SignedValue = *static_cast<const int8*>(Value); break;
					case EArchiveLogicalPrimitiveKind::Int16: Node->SignedValue = *static_cast<const int16*>(Value); break;
					case EArchiveLogicalPrimitiveKind::Int32: Node->SignedValue = *static_cast<const int32*>(Value); break;
					case EArchiveLogicalPrimitiveKind::Int64: Node->SignedValue = *static_cast<const int64*>(Value); break;
					default: break;
					}
				}
				else if (Kind >= EArchiveLogicalPrimitiveKind::UInt8
					&& Kind <= EArchiveLogicalPrimitiveKind::UInt64)
				{
					switch (Kind)
					{
					case EArchiveLogicalPrimitiveKind::UInt8: Node->UnsignedValue = *static_cast<const uint8*>(Value); break;
					case EArchiveLogicalPrimitiveKind::UInt16: Node->UnsignedValue = *static_cast<const uint16*>(Value); break;
					case EArchiveLogicalPrimitiveKind::UInt32: Node->UnsignedValue = *static_cast<const uint32*>(Value); break;
					case EArchiveLogicalPrimitiveKind::UInt64: Node->UnsignedValue = *static_cast<const uint64*>(Value); break;
					default: break;
					}
				}
				else if (Kind == EArchiveLogicalPrimitiveKind::Float32)
					Node->FloatingBits = std::bit_cast<uint32>(*static_cast<const float*>(Value));
				else if (Kind == EArchiveLogicalPrimitiveKind::Float64)
					Node->FloatingBits = std::bit_cast<uint64>(*static_cast<const double*>(Value));
				else if (Kind == EArchiveLogicalPrimitiveKind::Guid)
					Node->GuidValue = *static_cast<const FGuid*>(Value);
				Node->bHasAtomicValue = true;
				return true;
			}

			auto TryCaptureLogicalText(
				EArchiveLogicalTextKind Kind,
				std::string_view Value) -> bool override
			{
				auto [Type, Node] = ResolveAtomicTarget();
				if (!Type) return !NodeStack.empty();
				const ETypeKind Expected = Kind == EArchiveLogicalTextKind::String
					? ETypeKind::String : ETypeKind::Name;
				if (Type->Kind != Expected)
				{
					Fail(EArchiveFailureCode::UnsupportedType,
						"Text value does not match the active logical descriptor.");
					return true;
				}
				if (GetPurpose() != EArchivePurpose::AuthoredPackage) return true;
				Node->TextValue.assign(Value);
				Node->bHasAtomicValue = true;
				return true;
			}

		private:
			// Siblings can relocate when appended. Only the active ancestry is
			// borrowed, and a child frame closes before its next sibling is added.
			std::vector<FCaptureState> NodeStack;
			FDiscoveryManifest* Discovery;

			auto CurrentTarget() const -> FCaptureTarget
			{
				return NodeStack.empty() ? FCaptureTarget{} : NodeStack.back().Target;
			}

			auto CloseNode() -> void
			{
				if (NodeStack.empty()) return;
				const auto State = NodeStack.back();
				NodeStack.pop_back();
				if (Discovery && State.Entry) Discovery->Entries[State.Entry].Extent = State.Extent;
				const auto Kind = State.Target.Type->Kind;
				if (IsError() || (!State.bCountSeen && Kind != ETypeKind::FixedArray)) return;
				const uint64 Expected = Kind == ETypeKind::FixedArray ? State.Target.Type->FixedArrayDimension
					: State.ExpectedCount * (Kind == ETypeKind::Map ? 2 : 1);
				if (State.Extent != Expected)
					Fail(EArchiveFailureCode::MalformedSerializer, "Logical container capture count does not match its descriptor or authored count.");
			}

			auto MakeElement(uint64 Slot) -> FCaptureTarget
			{
				if (Slot >= DefaultDeltaMaxFields)
				{
					Fail(EArchiveFailureCode::InvalidData, "Logical element slot exceeds the planner bound.");
					return {};
				}
				auto& State = NodeStack.back();
				const auto& Type = *State.Target.Type;
				const bool bMap = Type.Kind == ETypeKind::Map;
				if (bMap ? (!Type.KeyType || !Type.ValueType) : !Type.ElementType)
				{
					Fail(EArchiveFailureCode::MalformedSerializer, "Logical container child type is missing.");
					return {};
				}
				const auto ChildType = [&](uint64 Index) {
					return (bMap ? (Index % 2 == 0 ? Type.KeyType : Type.ValueType) : Type.ElementType).get();
				};
				State.Extent = std::max(State.Extent, Slot + 1);
				if (Discovery) return {ChildType(Slot)};
				auto& Elements = State.Target.Node->Elements;
				while (Elements.size() <= Slot)
				{
					const auto* Child = ChildType(Elements.size());
					Elements.emplace_back().LogicalType = *Child;
				}
				return {&Elements[Slot].LogicalType, &Elements[Slot]};
			}

			auto ResolveAtomicTarget() -> FCaptureTarget
			{
				const auto Target = CurrentTarget();
				if (Target.Type && (Target.Type->Kind == ETypeKind::Array
					|| Target.Type->Kind == ETypeKind::FixedArray || Target.Type->Kind == ETypeKind::Map))
					return MakeElement(NodeStack.back().NextImplicitElement++);
				return Target;
			}

			auto PushContainerElement(uint64 Index, bool bMapValue) -> void
			{
				const auto* Parent = CurrentTarget().Type;
				if (!Parent)
				{
					Fail(EArchiveFailureCode::MalformedSerializer, "Container path has no active value.");
					return;
				}
				uint64 Slot = Index;
				if (Parent->Kind == ETypeKind::Map)
				{
					if (Index >= DefaultDeltaMaxFields / 2)
						return Fail(EArchiveFailureCode::InvalidData, "Logical Map index exceeds the planner bound.");
					Slot = Index * 2 + (bMapValue ? 1 : 0);
				}
				else if (bMapValue || (Parent->Kind != ETypeKind::Array
					&& Parent->Kind != ETypeKind::FixedArray))
				{
					Fail(EArchiveFailureCode::MalformedSerializer, "Container path kind mismatches its descriptor.");
					return;
				}
				const auto Element = MakeElement(Slot);
				if (!Element.Type) return;
				const auto Kind = Element.Type->Kind;
				size_t Entry = 0;
				if (Discovery && (Kind == ETypeKind::Struct || Kind == ETypeKind::Array
					|| Kind == ETypeKind::Map || Kind == ETypeKind::FixedArray))
					Entry = Discovery->Add(NodeStack.back().Entry, Slot);
				NodeStack.push_back({Element, Entry});
			}
		};

		auto SortCapturedNode(FLogicalValue& Node, FDefaultDeltaDiagnostic& Diagnostic,
			std::string_view Path, uint64& FieldCount, uint32 Depth) -> bool
		{
			if (Depth > DefaultDeltaMaxDepth)
			{
				Diagnostic.Reason = EDefaultDeltaFailureReason::DepthLimit;
				Diagnostic.LogicalPath.assign(Path);
				Diagnostic.ObservedValue = Depth;
				Diagnostic.ApplicableLimit = DefaultDeltaMaxDepth;
				return false;
			}
			Node.bHardReference = Node.LogicalType.Kind == ETypeKind::Object || Node.LogicalType.Kind == ETypeKind::WeakObject;
			std::ranges::sort(Node.Fields, {}, &FLogicalField::Key);
			for (size_t Index = 1; Index < Node.Fields.size(); ++Index)
			{
				if (Node.Fields[Index - 1].Key() == Node.Fields[Index].Key())
				{
					Diagnostic.Reason = EDefaultDeltaFailureReason::DuplicateField;
					Diagnostic.LogicalPath.assign(Path);
					return false;
				}
			}
			for (FLogicalField& Field : Node.Fields)
			{
				if (++FieldCount > DefaultDeltaMaxFields)
				{
					Diagnostic.Reason = EDefaultDeltaFailureReason::FieldLimit;
					Diagnostic.LogicalPath.assign(Path);
					Diagnostic.ObservedValue = FieldCount;
					Diagnostic.ApplicableLimit = DefaultDeltaMaxFields;
					return false;
				}
				const std::string ChildPath = std::format("{}.{}", Path, Field.Descriptor.Name);
				if (ChildPath.size() > DefaultDeltaMaxPathLength)
				{
					Diagnostic.Reason = EDefaultDeltaFailureReason::PathLimit;
					Diagnostic.LogicalPath.assign(Path);
					Diagnostic.ObservedValue = ChildPath.size();
					Diagnostic.ApplicableLimit = DefaultDeltaMaxPathLength;
					return false;
				}
				if (!SortCapturedNode(Field.Value, Diagnostic, ChildPath, FieldCount, Depth + 1)) return false;
				Node.bRequired |= Field.Value.bRequired || EnumHasAnyFlags(Field.Descriptor.PropertyFlags, EPropertyFlags::AlwaysSerialize);
				Node.bHardReference |= Field.Value.bHardReference;
			}
			for (auto& Element : Node.Elements)
			{
				if (!SortCapturedNode(Element, Diagnostic, Path, FieldCount, Depth + 1)) return false;
				Node.bRequired |= Element.bRequired;
				Node.bHardReference |= Element.bHardReference;
			}
			return true;
		}

		enum class ECaptureRoot { Object, TypeDefault };

		auto CaptureWithDiscovery(ECaptureRoot Kind, std::string_view Path, const FArchiveState& Context,
			FDefaultDeltaDiagnostic& Diagnostic, std::vector<FLogicalField>& Values, auto Serialize) -> bool
		{
			FDiscoveryManifest Manifest;
			auto Run = [&](FLogicalValueCaptureArchive& Archive) {
				Serialize(Archive);
				if (Archive.Finish()) return true;
				Diagnostic.Reason = EDefaultDeltaFailureReason::ArchiveFailure;
				if (const auto* Failure = Archive.GetFailure())
				{
					Diagnostic.ArchiveReason = Failure->Code;
					Diagnostic.LogicalPath = Failure->Path;
				}
				return false;
			};
			{
				FLogicalValueCaptureArchive Discovery(EArchivePurpose::Discovery, Context, Manifest);
				if (!Run(Discovery)) return false;
			}

			// TypeDefault wraps a single reflected value. Its synthetic field
			// participates in matching but not the struct's planner limits.
			const bool bWrapped = Kind == ECaptureRoot::TypeDefault;
			const uint64 Discovered = Manifest.Fields.size();
			if (Discovered > DefaultDeltaMaxFields + bWrapped)
			{
				Diagnostic.Reason = EDefaultDeltaFailureReason::FieldLimit;
				Diagnostic.LogicalPath = Path;
				Diagnostic.ObservedValue = Discovered - bWrapped;
				Diagnostic.ApplicableLimit = DefaultDeltaMaxFields;
				return false;
			}
			const auto Purpose = !bWrapped && Context.bCooking
				? EArchivePurpose::CookedPackage : EArchivePurpose::AuthoredPackage;
			FLogicalValueCaptureArchive Capture(Purpose, Context, Manifest);
			if (!Run(Capture)) return false;
			if (bWrapped && Capture.RootFields.size() != 1)
			{
				Diagnostic.Reason = EDefaultDeltaFailureReason::ArchiveFailure;
				return false;
			}
			FLogicalValue Root;
			Root.LogicalType.Kind = ETypeKind::Struct;
			Root.Fields = std::move(Capture.RootFields);
			uint64 FieldCount = 0;
			if (!SortCapturedNode(bWrapped ? Root.Fields.front().Value : Root, Diagnostic, Path, FieldCount, 0))
				return false;
			if (!Manifest.Matches(Root, FieldCount + bWrapped, Capture.KeyCount))
			{
				Diagnostic.Reason = EDefaultDeltaFailureReason::ManifestMismatch;
				Diagnostic.LogicalPath = Path;
				return false;
			}
			Values = std::move(Root.Fields);
			return true;
		}

		auto CaptureChecked(DObject* Object, std::vector<FLogicalField>& Values,
			FDefaultDeltaDiagnostic& Diagnostic, const FArchiveState& Context,
			FAuthoredOverrideValidationWork* Work = nullptr) -> bool
		{
			auto Serialize = [&](FObjectArchive& Archive) {
				if (Work && !Archive.IsDiscovering()) ++Work->FullCaptures;
				auto Scope = Archive.EnterObject(*Object);
				if (Context.bCooking) Object->SerializeCooked(Archive);
				else Object->Serialize(Archive);
			};
			return CaptureWithDiscovery(ECaptureRoot::Object, Object->GetName(), Context, Diagnostic, Values, Serialize);
		}

		auto ManifestEquivalent(const FLogicalValue& Left, const FLogicalValue& Right) -> bool;

		auto FieldsManifestEquivalent(
			const std::vector<FLogicalField>& Left,
			const std::vector<FLogicalField>& Right) -> bool
		{
			if (Left.size() != Right.size()) return false;
			for (size_t Index = 0; Index < Left.size(); ++Index)
			{
				if (!DescriptorEquivalent(Left[Index].Descriptor, Right[Index].Descriptor)
					|| !ManifestEquivalent(Left[Index].Value, Right[Index].Value)) return false;
			}
			return true;
		}

		auto ManifestEquivalent(const FLogicalValue& Left, const FLogicalValue& Right) -> bool
		{
			if (!AreArchiveLogicalTypesEquivalent(Left.LogicalType, Right.LogicalType)) return false;
			if (Left.LogicalType.Kind == ETypeKind::Struct)
				return FieldsManifestEquivalent(Left.Fields, Right.Fields);
			return true;
		}

		auto ValidatePathTokens(const FAuthoredOverridePath& Path,
			FAuthoredOverrideDiagnostic& Diagnostic) -> bool
		{
			if (Path.empty())
			{
				Diagnostic.Reason = EAuthoredOverrideFailureReason::EmptyPath;
				return false;
			}
			if (Path.size() > DefaultDeltaMaxDepth)
			{
				Diagnostic.Reason = EAuthoredOverrideFailureReason::DepthLimit;
				return false;
			}
			size_t EncodedLength = 0;
			for (size_t Index = 0; Index < Path.size(); ++Index)
			{
				const auto& Token = Path[Index];
				EncodedLength += Token.DeclaringType.ToString().size()
					+ Token.FieldName.ToString().size() + Token.MapKeyToken.size() + sizeof(Token.Index) + 1;
				const bool bValidField = Token.Kind == EAuthoredOverridePathTokenKind::Field
					&& !Token.DeclaringType.IsNone() && !Token.FieldName.IsNone()
					&& Token.Index == 0 && Token.MapKeyToken.empty();
				const bool bValidIndex = (Token.Kind == EAuthoredOverridePathTokenKind::FixedArrayElement
					|| Token.Kind == EAuthoredOverridePathTokenKind::ArrayElement)
					&& Token.DeclaringType.IsNone() && Token.FieldName.IsNone() && Token.MapKeyToken.empty();
				const bool bValidMap = Token.Kind == EAuthoredOverridePathTokenKind::MapValue
					&& Token.DeclaringType.IsNone() && Token.FieldName.IsNone()
					&& Token.Index == 0 && !Token.MapKeyToken.empty();
				if ((!bValidField && !bValidIndex && !bValidMap) || (Index == 0 && !bValidField))
				{
					Diagnostic.Reason = EAuthoredOverrideFailureReason::InvalidToken;
					return false;
				}
			}
			if (EncodedLength > DefaultDeltaMaxPathLength)
			{
				Diagnostic.Reason = EAuthoredOverrideFailureReason::PathLimit;
				return false;
			}
			return true;
		}

		auto FindPathField(const std::vector<FLogicalField>& Fields,
			const FAuthoredOverridePathToken& Token) -> const FLogicalField*
		{
			const FDeltaFieldKey Key{Token.DeclaringType, Token.FieldName};
			const auto It = std::ranges::lower_bound(Fields, Key, {}, &FLogicalField::Key);
			return It != Fields.end() && It->Key() == Key ? &*It : nullptr;
		}

		auto ValidatePathAgainstFields(const std::vector<FLogicalField>& Fields,
			const FAuthoredOverridePath& Path, FAuthoredOverrideDiagnostic& Diagnostic) -> bool
		{
			const FLogicalField* Field = FindPathField(Fields, Path.front());
			if (!Field)
			{
				Diagnostic.Reason = EAuthoredOverrideFailureReason::FieldNotFound;
				return false;
			}
			const FLogicalValue* Node = &Field->Value;
			for (size_t Index = 1; Index < Path.size(); ++Index)
			{
				const auto& Token = Path[Index];
				switch (Token.Kind)
				{
				case EAuthoredOverridePathTokenKind::Field:
					if (Node->LogicalType.Kind != ETypeKind::Struct)
					{
						Diagnostic.Reason = EAuthoredOverrideFailureReason::TypeMismatch;
						return false;
					}
					Field = FindPathField(Node->Fields, Token);
					if (!Field)
					{
						Diagnostic.Reason = EAuthoredOverrideFailureReason::FieldNotFound;
						return false;
					}
					Node = &Field->Value;
					break;
				case EAuthoredOverridePathTokenKind::FixedArrayElement:
				case EAuthoredOverridePathTokenKind::ArrayElement:
					if ((Token.Kind == EAuthoredOverridePathTokenKind::FixedArrayElement
							&& Node->LogicalType.Kind != ETypeKind::FixedArray)
						|| (Token.Kind == EAuthoredOverridePathTokenKind::ArrayElement
							&& Node->LogicalType.Kind != ETypeKind::Array))
					{
						Diagnostic.Reason = EAuthoredOverrideFailureReason::TypeMismatch;
						return false;
					}
					if (Token.Index >= Node->Elements.size())
					{
						Diagnostic.Reason = EAuthoredOverrideFailureReason::IndexOutOfRange;
						return false;
					}
					Node = &Node->Elements[Token.Index];
					break;
				case EAuthoredOverridePathTokenKind::MapValue:
					if (Node->LogicalType.Kind != ETypeKind::Map)
					{
						Diagnostic.Reason = EAuthoredOverrideFailureReason::TypeMismatch;
						return false;
					}
					{
						const auto It = std::ranges::find_if(Node->Elements, [&](const auto& Element) {
							return Element.CanonicalMapKeyToken == Token.MapKeyToken;
						});
						if (It == Node->Elements.end())
						{
							const bool bAnyToken = std::ranges::any_of(Node->Elements,
								[](const auto& Element) { return !Element.CanonicalMapKeyToken.empty(); });
							Diagnostic.Reason = bAnyToken ? EAuthoredOverrideFailureReason::MapKeyNotFound
								: EAuthoredOverrideFailureReason::MapKeyUnavailable;
							return false;
						}
						const size_t KeyIndex = static_cast<size_t>(std::distance(Node->Elements.begin(), It));
						if ((KeyIndex % 2) != 0 || KeyIndex + 1 >= Node->Elements.size())
						{
							Diagnostic.Reason = EAuthoredOverrideFailureReason::SchemaMismatch;
							return false;
						}
						Node = &Node->Elements[KeyIndex + 1];
					}
					break;
				}
			}
			return true;
		}

		struct FPlannerContext
		{
			FDefaultDeltaDiagnostic& Diagnostic;
			const FDefaultObjectGraphMap* Graph = nullptr;
			std::span<const FAuthoredOverrideEntry> LedgerEntries;
			std::unordered_map<DStruct*, FLogicalValue> TypeDefaults;
			FArchiveState ArchiveContext;
			FAuthoredOverridePath Path;
		};

		// A descendant mark requires this field to be emitted, but does not replace it.
		auto FindAuthoredIntent(std::span<const FAuthoredOverrideEntry> Entries,
			const FAuthoredOverridePath& Path) -> std::optional<EDefaultDeltaDisposition>
		{
			const auto It = std::lower_bound(Entries.begin(), Entries.end(), Path,
				[](const auto& Entry, const auto& Candidate) {
					return CompareAuthoredOverridePaths(Entry.Path, Candidate) < 0;
				});
			if (It == Entries.end() || !IsAuthoredOverridePathPrefix(Path, It->Path)) return {};
			return It->Path.size() == Path.size()
				? EDefaultDeltaDisposition::Forced : EDefaultDeltaDisposition::Explicit;
		}

		auto AppendContainerPath(const FLogicalValue& Parent, size_t ElementIndex,
			FAuthoredOverridePath& Path) -> bool
		{
			if (Parent.LogicalType.Kind == ETypeKind::FixedArray)
				Path.push_back(FAuthoredOverridePathToken::FixedArrayElement(ElementIndex));
			else if (Parent.LogicalType.Kind == ETypeKind::Array)
				Path.push_back(FAuthoredOverridePathToken::ArrayElement(ElementIndex));
			else if (Parent.LogicalType.Kind == ETypeKind::Map)
			{
				if (ElementIndex % 2 == 0) return false;
				const auto& Key = Parent.Elements[ElementIndex - 1];
				if (Key.CanonicalMapKeyToken.empty()) return false;
				Path.push_back(FAuthoredOverridePathToken::MapValue(Key.CanonicalMapKeyToken));
			}
			else return false;
			return true;
		}

		auto CompareNodes(FLogicalValue& Left, const FLogicalValue& Right,
			FPlannerContext& Context) -> EPropertyIdentityResult;

		auto CompareField(FLogicalField& Field, const FLogicalValue& Default, FPlannerContext& Context)
			-> EPropertyIdentityResult
		{
			if (Field.ComparedDefault != &Default)
			{
				Field.Identity = CompareNodes(Field.Value, Default, Context);
				Field.ComparedDefault = &Default;
			}
			return Field.Identity;
		}

		auto CompareNodes(FLogicalValue& Left, const FLogicalValue& Right,
			FPlannerContext& Context) -> EPropertyIdentityResult
		{
			if (!AreArchiveLogicalTypesEquivalent(Left.LogicalType, Right.LogicalType))
				return EPropertyIdentityResult::Unsupported;
			switch (Left.LogicalType.Kind)
			{
			case ETypeKind::Scalar:
				if (!Left.bHasAtomicValue || !Right.bHasAtomicValue) return EPropertyIdentityResult::Unsupported;
				if (Left.LogicalType.bFloating) return Left.FloatingBits == Right.FloatingBits
					? EPropertyIdentityResult::Identical : EPropertyIdentityResult::Different;
				if (Left.LogicalType.bSigned) return Left.SignedValue == Right.SignedValue
					? EPropertyIdentityResult::Identical : EPropertyIdentityResult::Different;
				return Left.UnsignedValue == Right.UnsignedValue
					? EPropertyIdentityResult::Identical : EPropertyIdentityResult::Different;
			case ETypeKind::Enum:
				if (!Left.bHasAtomicValue || !Right.bHasAtomicValue) return EPropertyIdentityResult::Unsupported;
				return (Left.LogicalType.bSigned ? Left.SignedValue == Right.SignedValue
					: Left.UnsignedValue == Right.UnsignedValue)
					? EPropertyIdentityResult::Identical : EPropertyIdentityResult::Different;
			case ETypeKind::String:
			case ETypeKind::Name:
			case ETypeKind::SoftObject:
				return Left.bHasAtomicValue && Right.bHasAtomicValue
					? (Left.TextValue == Right.TextValue ? EPropertyIdentityResult::Identical : EPropertyIdentityResult::Different)
					: EPropertyIdentityResult::Unsupported;
			case ETypeKind::Guid:
				return Left.bHasAtomicValue && Right.bHasAtomicValue
					? (Left.GuidValue == Right.GuidValue ? EPropertyIdentityResult::Identical : EPropertyIdentityResult::Different)
					: EPropertyIdentityResult::Unsupported;
			case ETypeKind::Bytes:
			case ETypeKind::BulkData:
				return Left.bHasAtomicValue && Right.bHasAtomicValue
					? (Left.ByteValue == Right.ByteValue ? EPropertyIdentityResult::Identical : EPropertyIdentityResult::Different)
					: EPropertyIdentityResult::Unsupported;
			case ETypeKind::Object:
			case ETypeKind::WeakObject:
				if (!Left.bHasAtomicValue || !Right.bHasAtomicValue) return EPropertyIdentityResult::Unsupported;
				return (Left.ObjectValue == Right.ObjectValue
					|| (Context.Graph && Context.Graph->AreReferencesEquivalent(Left.ObjectValue, Right.ObjectValue)))
					? EPropertyIdentityResult::Identical : EPropertyIdentityResult::Different;
			case ETypeKind::Struct:
				if (Left.SourceStruct && Left.SourceStruct == Right.SourceStruct
					&& Left.SourceStruct->HasIdentical())
				{
					if (!Left.SourceValue || !Right.SourceValue) return EPropertyIdentityResult::Unsupported;
					return Left.SourceStruct->GetOps().Identical(Left.SourceValue, Right.SourceValue)
						? EPropertyIdentityResult::Identical : EPropertyIdentityResult::Different;
				}
				if (Left.Fields.size() != Right.Fields.size()) return EPropertyIdentityResult::Unsupported;
				for (size_t Index = 0; Index < Left.Fields.size(); ++Index)
				{
					if (!DescriptorEquivalent(Left.Fields[Index].Descriptor, Right.Fields[Index].Descriptor))
						return EPropertyIdentityResult::Unsupported;
					const auto Result = CompareField(Left.Fields[Index], Right.Fields[Index].Value, Context);
					if (Result != EPropertyIdentityResult::Identical) return Result;
				}
				return EPropertyIdentityResult::Identical;
			case ETypeKind::Array:
			case ETypeKind::Map:
			case ETypeKind::FixedArray:
				if (Left.Elements.size() != Right.Elements.size()) return EPropertyIdentityResult::Different;
				for (size_t Index = 0; Index < Left.Elements.size(); ++Index)
				{
					const auto Result = CompareNodes(Left.Elements[Index], Right.Elements[Index], Context);
					if (Result != EPropertyIdentityResult::Identical) return Result;
				}
				return EPropertyIdentityResult::Identical;
			}
			return EPropertyIdentityResult::Unsupported;
		}

		struct FPlanningBaseline
		{
			EDefaultDeltaBaselineKind Kind = EDefaultDeltaBaselineKind::None;
			const FLogicalValue* Value = nullptr;
			bool bAllowIndependent = false;
			bool bTypeRelative = false;
		};

		auto CaptureTypeDefault(DStruct* Struct, FPlannerContext& Context)
			-> const FLogicalValue*
		{
			if (const auto It = Context.TypeDefaults.find(Struct); It != Context.TypeDefaults.end())
				return &It->second;
			const void* Value = Struct->GetDefaultValue();
			if (!Value)
			{
				Context.Diagnostic.Reason = EDefaultDeltaFailureReason::MissingStructDefault;
				Context.Diagnostic.LogicalPath = Struct->GetQualifiedName().ToString();
				return nullptr;
			}
			FStructProperty Property(FFieldVariant(), FName("TypeDefault"), EObjectFlags::Transient,
				EPropertyFlags::None, 1, 0, Struct);
			std::vector<FLogicalField> Fields;
			if (!CaptureWithDiscovery(ECaptureRoot::TypeDefault, Struct->GetQualifiedName().ToString(),
				Context.ArchiveContext, Context.Diagnostic, Fields, [&](FObjectArchive& Archive) {
					SerializeReflectedPropertyValue(Archive, Property, const_cast<void*>(Value));
				})) return nullptr;
			return &Context.TypeDefaults.emplace(Struct, std::move(Fields.front().Value)).first->second;
		}

		auto PlanField(FLogicalField& Live, FPlannerContext& Context, FPlanningBaseline Baseline,
			FDefaultDeltaFieldPlan& Out) -> bool;

		auto BuildPlannedValue(FLogicalValue& Live, FPlannerContext& Context,
			FPlanningBaseline Baseline, FDefaultDeltaNode& Out) -> bool
		{
			const FLogicalValue* Default = Baseline.Value;
			if (Default && Live.LogicalType.Kind == ETypeKind::Struct && !Live.SourceStruct
				&& !FindStructByQualifiedName(Live.LogicalType.QualifiedType))
			{
				Context.Diagnostic.Reason = EDefaultDeltaFailureReason::MissingStructDefault;
				return false;
			}
			if (Live.LogicalType.Kind == ETypeKind::Struct && Live.SourceStruct
				&& (!Live.SourceStruct->HasCompleteAuthoredFields() || Live.SourceStruct->HasSerializer()))
			{
				Context.Diagnostic.Reason = EDefaultDeltaFailureReason::UnsupportedLogicalType;
				Context.Diagnostic.LogicalPath = Live.LogicalType.QualifiedType.ToString();
				return false;
			}
			if (Baseline.Kind == EDefaultDeltaBaselineKind::StructTypeDefault)
			{
				DStruct* Struct = Live.SourceStruct ? Live.SourceStruct
					: FindStructByQualifiedName(Live.LogicalType.QualifiedType);
				if (!Struct)
				{
					Context.Diagnostic.Reason = EDefaultDeltaFailureReason::MissingStructDefault;
					Context.Diagnostic.LogicalPath = Live.LogicalType.QualifiedType.ToString();
					return false;
				}
				if (!(Default = CaptureTypeDefault(Struct, Context))) return false;
			}
			Out.Baseline = Baseline.Kind;
			if (Live.LogicalType.Kind == ETypeKind::Struct)
			{
				if (Baseline.Kind == EDefaultDeltaBaselineKind::StructTypeDefault && !FieldsManifestEquivalent(Live.Fields, Default->Fields))
				{
					Context.Diagnostic.Reason = EDefaultDeltaFailureReason::ManifestMismatch;
					Context.Diagnostic.LogicalPath = Live.LogicalType.QualifiedType.ToString();
					return false;
				}
				Out.Fields.reserve(Live.Fields.size());
				for (size_t Index = 0; Index < Live.Fields.size(); ++Index)
				{
					auto& Field = Live.Fields[Index];
					const bool Complete = EnumHasAnyFlags(Field.Descriptor.PropertyFlags, EPropertyFlags::AlwaysSerialize)
						|| (Baseline.bTypeRelative && Field.Value.bHardReference);
					const auto Child = Complete ? FPlanningBaseline{} : FPlanningBaseline{
						Default ? EDefaultDeltaBaselineKind::ClassDefault : EDefaultDeltaBaselineKind::None,
						Default ? &Default->Fields[Index].Value : nullptr, Baseline.bAllowIndependent, Baseline.bTypeRelative};
					if (!PlanField(Field, Context, Child, Out.Fields.emplace_back())) return false;
				}
				return true;
			}

			// Atomic elements and map keys always serialize completely. Only
			// containers leading to struct values need positional decisions.
			if (Live.Elements.empty()) return true;
			const auto* Type = &Live.LogicalType;
			while (Type && Type->Kind != ETypeKind::Struct)
				Type = Type->Kind == ETypeKind::Map ? Type->ValueType.get() : Type->ElementType.get();
			if (!Type) return true;

			const bool Map = Live.LogicalType.Kind == ETypeKind::Map;
			Out.Elements.reserve(Map ? Live.Elements.size() / 2 : Live.Elements.size());
			for (size_t Index = Map ? 1 : 0; Index < Live.Elements.size(); Index += Map ? 2 : 1)
			{
				auto& Element = Live.Elements[Index];
				const bool TrackPath = !Context.LedgerEntries.empty();
				if (TrackPath && !AppendContainerPath(Live, Index, Context.Path))
					Context.Path.push_back(FAuthoredOverridePathToken::MapValue({}));
				const bool Relative = Baseline.bAllowIndependent
					&& (!TrackPath || FindAuthoredIntent(Context.LedgerEntries, Context.Path) != EDefaultDeltaDisposition::Forced);
				const bool TypeDefault = Relative && Element.LogicalType.Kind == ETypeKind::Struct
					&& (Element.SourceStruct || FindStructByQualifiedName(Element.LogicalType.QualifiedType));
				const FPlanningBaseline Child{TypeDefault ? EDefaultDeltaBaselineKind::StructTypeDefault
					: EDefaultDeltaBaselineKind::None, nullptr, Relative, Relative};
				if (!BuildPlannedValue(Element, Context, Child, Out.Elements.emplace_back())) return false;
				if (TrackPath) Context.Path.pop_back();
			}
			return true;
		}

		auto PlanField(FLogicalField& Live, FPlannerContext& Context, FPlanningBaseline Baseline,
			FDefaultDeltaFieldPlan& Out) -> bool
		{
			Out.DeclaringType = Live.Descriptor.DeclaringType;
			Out.Name = Live.Descriptor.Name;
			std::optional<EDefaultDeltaDisposition> Intent;
			if (!Context.LedgerEntries.empty())
			{
				Context.Path.push_back(FAuthoredOverridePathToken::Field(Out.DeclaringType, Out.Name));
				Intent = FindAuthoredIntent(Context.LedgerEntries, Context.Path);
			}
			if (Intent == EDefaultDeltaDisposition::Forced) Baseline = {};
			if (Baseline.Value && !Intent && !Live.Value.bRequired)
			{
				const auto Identity = CompareField(Live, *Baseline.Value, Context);
				if (Identity == EPropertyIdentityResult::Unsupported)
				{
					Context.Diagnostic.Reason = EDefaultDeltaFailureReason::UnsupportedIdentity;
					Context.Diagnostic.LogicalPath = Out.Name.ToString();
					return false;
				}
				if (Identity == EPropertyIdentityResult::Identical)
					Out.Disposition = EDefaultDeltaDisposition::Omitted;
			}
			else if (Intent) Out.Disposition = *Intent;
			if (Out.Disposition != EDefaultDeltaDisposition::Omitted
				&& !BuildPlannedValue(Live.Value, Context, Baseline, Out.Value)) return false;
			if (!Context.LedgerEntries.empty()) Context.Path.pop_back();
			return true;
		}

		auto GatherValidReplacements(DObject* Live, const std::vector<FLogicalField>& LiveValues,
			FDefaultDeltaDiagnostic& Diagnostic, std::vector<FAuthoredOverrideEntry>& Entries) -> bool
		{
			const auto State = FOverridableManager::GetOverriddenProperties(*Live);
			if (!State) return true;
			for (const FAuthoredOverrideEntry& Entry : State->GetEntries())
			{
				FAuthoredOverrideDiagnostic LedgerDiagnostic;
				if (ValidatePathTokens(Entry.Path, LedgerDiagnostic)
					&& ValidatePathAgainstFields(LiveValues, Entry.Path, LedgerDiagnostic))
				{
					Entries.push_back(Entry);
					continue;
				}
				if (LedgerDiagnostic.Reason == EAuthoredOverrideFailureReason::FieldNotFound
					|| LedgerDiagnostic.Reason == EAuthoredOverrideFailureReason::IndexOutOfRange
					|| LedgerDiagnostic.Reason == EAuthoredOverrideFailureReason::MapKeyNotFound)
					continue;
				Diagnostic.Reason = EDefaultDeltaFailureReason::AuthoredOverrideFailure;
				Diagnostic.AuthoredOverrideReason = LedgerDiagnostic.Reason;
				Diagnostic.LogicalPath = LedgerDiagnostic.LogicalPath;
				return false;
			}
			return true;
		}

		auto PlanObject(DObject* Live, const DObject* Default, const FDefaultObjectGraphMap* Graph,
			FDefaultDeltaPlan& Plan, FDefaultDeltaDiagnostic& Diagnostic, const FArchiveState& ArchiveContext) -> bool
		{
			std::vector<FLogicalField> Values, Defaults;
			if (!CaptureChecked(Live, Values, Diagnostic, ArchiveContext)) return false;
			if (Default)
			{
				if (!CaptureChecked(const_cast<DObject*>(Default), Defaults, Diagnostic, ArchiveContext)) return false;
				if (!FieldsManifestEquivalent(Values, Defaults))
				{
					Diagnostic.Reason = EDefaultDeltaFailureReason::ManifestMismatch;
					Diagnostic.LogicalPath = Live->GetName();
					return false;
				}
			}
			std::vector<FAuthoredOverrideEntry> Replacements;
			if (!ArchiveContext.bCooking && !GatherValidReplacements(Live, Values, Diagnostic, Replacements)) return false;
			FPlannerContext Context{.Diagnostic = Diagnostic, .Graph = Graph, .LedgerEntries = Replacements, .ArchiveContext = ArchiveContext};
			auto& ObjectPlan = Plan.Objects.emplace_back(FDefaultDeltaObjectPlan{.Object = Live, .ClassDefaultObject = Default});
			ObjectPlan.Fields.reserve(Values.size());
			for (size_t Index = 0; Index < Values.size(); ++Index)
			{
				auto& Field = Values[Index];
				const auto Baseline = Default && Field.bClassDefault
					? FPlanningBaseline{EDefaultDeltaBaselineKind::ClassDefault, &Defaults[Index].Value, true}
					: FPlanningBaseline{};
				if (!PlanField(Field, Context, Baseline, ObjectPlan.Fields.emplace_back())) return false;
			}
			return true;
		}
	}

	auto AreArchiveLogicalTypesEquivalent(
		const FArchiveLogicalTypeDescriptor& Left,
		const FArchiveLogicalTypeDescriptor& Right) -> bool
	{
		if (Left.Kind != Right.Kind || Left.bSigned != Right.bSigned
			|| Left.bFloating != Right.bFloating || Left.BitWidth != Right.BitWidth
			|| Left.QualifiedType != Right.QualifiedType
			|| Left.NativeFieldVersion != Right.NativeFieldVersion
			|| Left.FixedArrayDimension != Right.FixedArrayDimension) return false;
		auto ChildEqual = [](const auto& A, const auto& B) {
			return (!A && !B) || (A && B && AreArchiveLogicalTypesEquivalent(*A, *B));
		};
		return ChildEqual(Left.ElementType, Right.ElementType)
			&& ChildEqual(Left.KeyType, Right.KeyType)
			&& ChildEqual(Left.ValueType, Right.ValueType);
	}

	auto ValidateAuthoredOverridePath(DObject* Object, const FAuthoredOverridePath& Path,
		FAuthoredOverrideDiagnostic* OutDiagnostic) -> bool
	{
		const FAuthoredOverrideEntry Entry{Path, EAuthoredOverrideProvenance::Forced};
		return ValidateAuthoredOverrideEntries(Object, std::span(&Entry, 1), OutDiagnostic);
	}

	auto ValidateAuthoredOverrideEntries(DObject* Object,
		std::span<const FAuthoredOverrideEntry> Entries,
		FAuthoredOverrideDiagnostic* OutDiagnostic, FAuthoredOverrideValidationWork* Work) -> bool
	{
		FAuthoredOverrideDiagnostic Diagnostic;
		auto Fail = [&]() {
			if (OutDiagnostic) *OutDiagnostic = Diagnostic;
			return false;
		};
		if (!Object || !Object->GetClass())
		{
			Diagnostic.Reason = EAuthoredOverrideFailureReason::InvalidObject;
			return Fail();
		}
		if (Object->IsTemplateObject())
		{
			Diagnostic.Reason = EAuthoredOverrideFailureReason::TemplateObject;
			return Fail();
		}
		for (const FAuthoredOverrideEntry& Entry : Entries)
		{
			if (Work) Work->PathVisits += Entry.Path.size();
			if (!ValidatePathTokens(Entry.Path, Diagnostic)) return Fail();
		}
		FDefaultDeltaDiagnostic CaptureDiagnostic;
		std::vector<FLogicalField> Values;
		if (!CaptureChecked(Object, Values, CaptureDiagnostic, {}, Work))
		{
			Diagnostic.Reason = CaptureDiagnostic.Reason == EDefaultDeltaFailureReason::ManifestMismatch
				? EAuthoredOverrideFailureReason::SchemaMismatch : EAuthoredOverrideFailureReason::ArchiveFailure;
			Diagnostic.LogicalPath = CaptureDiagnostic.LogicalPath;
			return Fail();
		}
		for (const FAuthoredOverrideEntry& Entry : Entries)
			if (!ValidatePathAgainstFields(Values, Entry.Path, Diagnostic)) return Fail();
		if (OutDiagnostic) OutDiagnostic->Reset();
		return true;
	}

	static auto PlanOrderedObjects(std::span<DObject* const> Objects, EDefaultDeltaMode Mode,
		FDefaultDeltaPlan& OutPlan, FDefaultDeltaDiagnostic& Diagnostic, const FArchiveState& Context) -> bool
	{
		OutPlan.Reset();
		OutPlan.Mode = Mode;
		if (Objects.size() > DefaultDeltaMaxFields)
		{
			Diagnostic.Reason = EDefaultDeltaFailureReason::FieldLimit;
			return false;
		}
		if (std::ranges::any_of(Objects, [](const DObject* Object) {
			return !Object || Object->IsTemplateObject() || !Object->GetClass();
		}))
		{
			Diagnostic.Reason = EDefaultDeltaFailureReason::InvalidInput;
			Diagnostic.LogicalPath = "<objects>";
			return false;
		}
		OutPlan.Objects.reserve(Objects.size());

		// Each dynamic root starts a new CDO correspondence. In pre-order, the
		// next Outer either belongs to the current graph or resumes an ancestor.
		struct FScope
		{
			DObject* Root;
			FDefaultObjectGraphMap Graph;
		};
		std::vector<FScope> Scopes;
		for (auto* Live : Objects)
		{
			if (Mode == EDefaultDeltaMode::NoDelta)
			{
				if (!PlanObject(Live, nullptr, nullptr, OutPlan, Diagnostic, Context)) return false;
				continue;
			}
			const auto* Outer = Live->GetOuter();
			while (!Scopes.empty() && Scopes.back().Root != Outer && !Scopes.back().Graph.FindTemplate(Outer))
				Scopes.pop_back();

			const auto* Default = Scopes.empty() ? nullptr : Scopes.back().Graph.FindTemplate(Live);
			if (!Default)
			{
				auto& Scope = Scopes.emplace_back(FScope{.Root = Live});
				Default = Live->GetClass()->GetDefaultObject();
				if (!Default)
				{
					if (Live->GetClass() == DObject::StaticClass())
					{
						OutPlan.Objects.push_back({.Object = Live});
						continue;
					}
					Diagnostic.Reason = EDefaultDeltaFailureReason::MissingClassDefault;
					Diagnostic.LogicalPath = Live->GetClass()->GetQualifiedName().ToString();
					return false;
				}
				FDefaultObjectGraphDiagnostic GraphDiagnostic;
				if (!Scope.Graph.Build(Default, Live, &GraphDiagnostic))
				{
					Diagnostic.Reason = EDefaultDeltaFailureReason::DefaultObjectGraphFailure;
					Diagnostic.GraphReason = GraphDiagnostic.Reason;
					Diagnostic.LogicalPath = GraphDiagnostic.LogicalPath;
					return false;
				}
			}
			if (!PlanObject(Live, Default, &Scopes.back().Graph, OutPlan, Diagnostic, Context)) return false;
		}
		return true;
	}

	auto BuildDefaultDeltaPlan(std::span<DObject* const> Objects, EDefaultDeltaMode Mode,
		FDefaultDeltaPlan& OutPlan, FDefaultDeltaDiagnostic* OutDiagnostic,
		const FArchiveState& Context) -> bool
	{
		FDefaultDeltaDiagnostic Diagnostic;
		if (Context.bCooking) Mode = EDefaultDeltaMode::NoDelta;
		const bool Success = PlanOrderedObjects(Objects, Mode, OutPlan, Diagnostic, Context);
		if (!Success) OutPlan.Reset();
		if (OutDiagnostic) *OutDiagnostic = std::move(Diagnostic);
		return Success;
	}
}
