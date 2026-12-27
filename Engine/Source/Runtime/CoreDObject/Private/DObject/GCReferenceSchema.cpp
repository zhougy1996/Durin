#include "GCReferenceSchema.h"

#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/ObjectLifecycle.h"

namespace Durin::Private
{
	namespace
	{
		enum class EGCReferenceOperation : uint8
		{
			Object,
			Struct,
			Array,
			Map
		};

		struct FGCReferenceOperation
		{
			EGCReferenceOperation Kind;
			FProperty* Property = nullptr;
			std::shared_ptr<const FGCReferenceOperation> Inner;
			std::shared_ptr<const FGCReferenceOperation> Key;
			std::shared_ptr<const FGCReferenceOperation> Value;
		};

		auto CompileProperty(FProperty* Property, bool bIncludeRawObjectReferences = false) -> std::shared_ptr<const FGCReferenceOperation>;
		auto VisitOperation(const FGCReferenceOperation& Operation, void* Container, FReferenceCollector& Collector) -> void;

		struct FArrayReferenceVisitContext
		{
			const FGCReferenceOperation& Inner;
			FReferenceCollector& Collector;
		};

		auto VisitArrayReference(void* RawContext, uint64, void* Element) -> bool
		{
			auto& Context = *static_cast<FArrayReferenceVisitContext*>(RawContext);
			VisitOperation(Context.Inner, Element, Context.Collector);
			return true;
		}

		// A const map key cannot be cleared in place. Drop entries whose identity
		// was eliminated after traversal, without creating duplicate null keys.
		struct FKeyCollector final : FReferenceCollector
		{
			explicit FKeyCollector(FReferenceCollector& In) : Collector(In) {}
			void AddReferencedObject(DObject*& Object) override
			{
				auto* Reference = Object;
				Collector.AddReferencedObject(Reference);
				bChanged |= Reference != Object;
			}
			FReferenceCollector& Collector;
			bool bChanged = false;
		};

		struct FMapReferenceVisitContext
		{
			const FGCReferenceOperation& Operation;
			FReferenceCollector& Collector;
			std::vector<FReflectedValueStorage> RemovedKeys;
		};

		auto VisitMapReference(void* RawContext, const void* Key, void* Value) -> bool
		{
			auto& Context = *static_cast<FMapReferenceVisitContext*>(RawContext);
			if (Context.Operation.Key)
			{
				FKeyCollector Keys(Context.Collector);
				VisitOperation(*Context.Operation.Key, const_cast<void*>(Key), Keys);
				if (Keys.bChanged)
				{
					auto* Property = Context.Operation.Key->Property;
					auto Copied = Context.RemovedKeys.emplace_back().CopyConstruct(Property, Property->GetValuePtr(Key));
					require(Copied.has_value());
					return true;
				}
			}
			if (Context.Operation.Value)
				VisitOperation(*Context.Operation.Value, Value, Context.Collector);
			return true;
		}
	}

	class FGCReferenceSchema
	{
	public:
		std::vector<std::shared_ptr<const FGCReferenceOperation>> Operations;
	};

	namespace
	{
		auto MakeOperation(EGCReferenceOperation Kind, FProperty* Property) -> std::shared_ptr<FGCReferenceOperation>
		{
			auto Operation = std::make_shared<FGCReferenceOperation>();
			Operation->Kind = Kind;
			Operation->Property = Property;
			return Operation;
		}

		auto CompileProperty(FProperty* Property, bool bIncludeRawObjectReferences) -> std::shared_ptr<const FGCReferenceOperation>
		{
			if (!Property) return nullptr;

			switch (Property->GetKind())
			{
			case DurinCodeGen::EPropertyGenFlags::Object:
			{
				auto* ObjectProperty = static_cast<FObjectProperty*>(Property);
				return ObjectProperty->IsObjectPtrWrapper() || bIncludeRawObjectReferences
					? MakeOperation(EGCReferenceOperation::Object, Property) : nullptr;
			}
			case DurinCodeGen::EPropertyGenFlags::Struct:
			{
				auto* StructProperty = static_cast<FStructProperty*>(Property);
				DStruct* Struct = StructProperty->GetStruct();
				check(Struct && "Reflected struct properties must resolve their DStruct before GC schema assembly.");
				// Parameter schemas retain a live struct operation, even before its ordinary
				// member layout is registered. Visit reads the published schema.
				if (bIncludeRawObjectReferences) return MakeOperation(EGCReferenceOperation::Struct, Property);
				return FGCReferenceSchemaRegistry::HasReferences(Struct)
					? MakeOperation(EGCReferenceOperation::Struct, Property)
					: nullptr;
			}
			case DurinCodeGen::EPropertyGenFlags::Array:
			{
				auto* ArrayProperty = static_cast<FArrayProperty*>(Property);
				auto Inner = CompileProperty(ArrayProperty->GetInner(), bIncludeRawObjectReferences);
				if (!Inner) return nullptr;
				check(ArrayProperty->HasArrayOps()
					&& ArrayProperty->HasCapability(EArrayOpsFlags::MutableTraversal)
					&& "Reference-bearing reflected arrays require mutable traversal.");
				auto Operation = MakeOperation(EGCReferenceOperation::Array, Property);
				Operation->Inner = std::move(Inner);
				return Operation;
			}
			case DurinCodeGen::EPropertyGenFlags::Map:
			{
				auto* MapProperty = static_cast<FMapProperty*>(Property);
				auto Key = CompileProperty(MapProperty->GetKeyProp(), bIncludeRawObjectReferences);
				auto Value = CompileProperty(MapProperty->GetValueProp(), bIncludeRawObjectReferences);
				if (!Key && !Value) return nullptr;
				check(MapProperty->HasMapOps()
					&& MapProperty->HasCapability(EMapOpsFlags::MutableMappedTraversal)
					&& "Reference-bearing reflected maps require mutable value traversal.");
				auto Operation = MakeOperation(EGCReferenceOperation::Map, Property);
				Operation->Key = std::move(Key);
				Operation->Value = std::move(Value);
				return Operation;
			}
			default:
				return nullptr;
			}
		}

		auto VisitOperationValue(const FGCReferenceOperation& Operation, void* Container, uint32 ArrayIndex, FReferenceCollector& Collector) -> void
		{
			switch (Operation.Kind)
			{
			case EGCReferenceOperation::Object:
			{
				auto* ObjectProperty = static_cast<FObjectProperty*>(Operation.Property);
				DObject* ReferencedObject = ObjectProperty->GetObjectPropertyValue(Container, ArrayIndex);
				auto* Original = ReferencedObject;
				Collector.AddReferencedObject(ReferencedObject);
				if (ReferencedObject != Original)
					ObjectProperty->SetObjectPropertyValue(Container, ReferencedObject, ArrayIndex);
				break;
			}
			case EGCReferenceOperation::Struct:
			{
				auto* StructProperty = static_cast<FStructProperty*>(Operation.Property);
				void* StructValue = StructProperty->GetValuePtr(Container, ArrayIndex);
				FGCReferenceSchemaRegistry::Visit(StructProperty->GetStruct(), StructValue, Collector);
				break;
			}
			case EGCReferenceOperation::Array:
			{
				auto* ArrayProperty = static_cast<FArrayProperty*>(Operation.Property);
				FArrayReferenceVisitContext Context{*Operation.Inner, Collector};
				const EContainerOpResult Result = ArrayProperty->VisitMutableElements(
					Container, &VisitArrayReference, &Context, ArrayIndex);
				checkf(Result == EContainerOpResult::Success,
					"Reference-bearing reflected array traversal failed.");
				break;
			}
			case EGCReferenceOperation::Map:
			{
				auto* MapProperty = static_cast<FMapProperty*>(Operation.Property);
				FMapReferenceVisitContext Context{Operation, Collector, {}};
				const EContainerOpResult Result = MapProperty->VisitMutableEntries(
					Container, &VisitMapReference, &Context, ArrayIndex);
				checkf(Result == EContainerOpResult::Success,
					"Reference-bearing reflected map traversal failed.");
				for (const auto& Key : Context.RemovedKeys)
				{
					const auto Removed = MapProperty->RemoveChecked(Container, Key.GetValue(), ArrayIndex);
					require(Removed == EContainerOpResult::Success);
				}
				break;
			}
			}
		}

		auto VisitOperation(const FGCReferenceOperation& Operation, void* Container, FReferenceCollector& Collector) -> void
		{
			for (uint32 ArrayIndex = 0; ArrayIndex < Operation.Property->GetArrayDim(); ++ArrayIndex)
			{
				VisitOperationValue(Operation, Container, ArrayIndex, Collector);
			}
		}
	}

	// A worker must never assemble a schema, call native struct code or trace
	// a mapped value that would be discarded along with an eliminated key.
	auto FGCReferenceSchemaRegistry::CanVisitInParallel(const DStructBase* Type) -> bool
	{
		if (!Type || !Type->ReferenceSchema) return false;
		for (const auto& Root : Type->ReferenceSchema->Operations)
		{
			const auto* Op = Root.get();
			while (Op->Kind == EGCReferenceOperation::Array || Op->Kind == EGCReferenceOperation::Map)
			{
				if (Op->Key) return false;
				Op = Op->Inner ? Op->Inner.get() : Op->Value.get();
			}
			if (Op->Kind == EGCReferenceOperation::Struct)
			{
				const auto* Struct = static_cast<FStructProperty*>(Op->Property)->GetStruct();
				if (Struct->HasReferenceCollector() || !CanVisitInParallel(Struct)) return false;
			}
		}
		return true;
	}

	auto FGCReferenceSchemaRegistry::CompileParameters(const DStructBase& Type) -> std::shared_ptr<const FGCReferenceSchema>
	{
		auto Schema = std::make_shared<FGCReferenceSchema>();
		Type.ForEachProperty([&](FProperty* Property) {
			if (auto Operation = CompileProperty(Property, true)) Schema->Operations.push_back(std::move(Operation));
		}, EPropertyScope::DeclaredOnly);
		return Schema;
	}

	auto FGCReferenceSchemaRegistry::Visit(const FGCReferenceSchema& Schema, void* Instance, FReferenceCollector& Collector) -> void
	{
		if (!Instance) return;
		for (const auto& Operation : Schema.Operations) VisitOperation(*Operation, Instance, Collector);
	}

	auto FGCReferenceSchemaRegistry::CompileMembers(const DStructBase& Type) -> std::shared_ptr<const FGCReferenceSchema>
	{
		const auto* Super = Type.GetSuperStructBase();
		if (!Type.GetChildProperties() && Super) return Super->ReferenceSchema;

		auto Schema = std::make_shared<FGCReferenceSchema>();
		if (Super) Schema->Operations = Super->ReferenceSchema->Operations;
		Type.ForEachProperty([&](FProperty* Property) {
			if (auto Operation = CompileProperty(Property)) Schema->Operations.push_back(std::move(Operation));
		}, EPropertyScope::DeclaredOnly);
		return Schema;
	}

	auto FGCReferenceSchemaRegistry::Visit(const DStructBase* Type, void* Instance, FReferenceCollector& Collector) -> void
	{
		if (!Type || !Instance) return;
		// Native classes without declared fields can inherit a linked layout directly.
		while (Type && !Type->ReferenceSchema)
		{
			requiref(!Type->GetChildProperties(), "Unlinked reflected fields on '{}'.", Type->GetName());
			Type = Type->GetSuperStructBase();
		}
		if (Type) Visit(*Type->ReferenceSchema, Instance, Collector);
	}

	auto FGCReferenceSchemaRegistry::Visit(
		const DStruct* Type,
		void* Instance,
		FReferenceCollector& Collector) -> void
	{
		Visit(static_cast<const DStructBase*>(Type), Instance, Collector);
		if (Type && Instance && Type->HasReferenceCollector())
		{
			Type->GetOps().CollectReferences(Instance, Collector);
		}
	}

	auto FGCReferenceSchemaRegistry::VisitProperty(
		FProperty* Property,
		void* Container,
		uint32 ArrayIndex,
		FReferenceCollector& Collector,
		bool bIncludeRawObjectReferences) -> void
	{
		if (!Property || !Container || ArrayIndex >= Property->GetArrayDim()) return;
		if (auto Operation = CompileProperty(Property, bIncludeRawObjectReferences))
		{
			VisitOperationValue(*Operation, Container, ArrayIndex, Collector);
		}
	}

	auto FGCReferenceSchemaRegistry::HasReferences(const DStruct* Type) -> bool
	{
		require(Type && (Type->ArePropertiesLinked() || !Type->GetChildProperties()));
		return Type->HasReferenceCollector() || (Type->ReferenceSchema && !Type->ReferenceSchema->Operations.empty());
	}
}
