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

		thread_local std::unordered_set<const DStructBase*> GAssemblingSchemas;
		std::vector<DStructBase*> GAssembledTypes;

		class FSchemaAssemblyScope
		{
		public:
			explicit FSchemaAssemblyScope(const DStructBase* InType)
				: Type(InType)
			{
				check(Type);
				check(!GAssemblingSchemas.contains(Type) && "Recursive reflected value layouts cannot assemble a GC reference schema.");
				GAssemblingSchemas.insert(Type);
			}

			~FSchemaAssemblyScope()
			{
				GAssemblingSchemas.erase(Type);
			}

		private:
			const DStructBase* Type;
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
				// Parameter schemas retain a live struct operation, even while its ordinary
				// member schema is provisional or empty. Visit observes later reassembly.
				if (bIncludeRawObjectReferences) return MakeOperation(EGCReferenceOperation::Struct, Property);
				FGCReferenceSchemaRegistry::Assemble(Struct);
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

	auto FGCReferenceSchemaRegistry::Assemble(DStructBase* Type) -> void
	{
		if (!Type || Type->ReferenceSchema) return;
		FSchemaAssemblyScope AssemblyScope(Type);

		auto Schema = std::make_shared<FGCReferenceSchema>();
		if (DStructBase* Super = Type->GetSuperStructBase())
		{
			Assemble(Super);
			if (Super->ReferenceSchema)
			{
				Schema->Operations.insert(
					Schema->Operations.end(),
					Super->ReferenceSchema->Operations.begin(),
					Super->ReferenceSchema->Operations.end()
				);
			}
		}

		Type->ForEachProperty([&](FProperty* Property) {
			if (auto Operation = CompileProperty(Property)) Schema->Operations.push_back(std::move(Operation));
		}, EPropertyScope::DeclaredOnly);
		Type->ReferenceSchema = std::move(Schema);
		if (!std::ranges::contains(GAssembledTypes, Type)) GAssembledTypes.push_back(Type);
	}

	auto FGCReferenceSchemaRegistry::FinalizeAndAssemble(DStructBase* Type) -> void
	{
		if (!Type) return;

		// A generated derived class can observe its superclass's inner metadata before
		// the superclass's outer registration attaches properties. Rebuild any schema
		// that copied that provisional superclass view when the superclass finalizes.
		std::vector<DStructBase*> Dependents;
		for (DStructBase* Candidate : GAssembledTypes)
		{
			for (DStructBase* Super = Candidate ? Candidate->GetSuperStructBase() : nullptr; Super; Super = Super->GetSuperStructBase())
			{
				if (Super == Type)
				{
					Dependents.push_back(Candidate);
					break;
				}
			}
		}

		Type->ReferenceSchema.reset();
		for (DStructBase* Dependent : Dependents) Dependent->ReferenceSchema.reset();
		Type->ValidateInheritedPropertyNames();
		for (const DStructBase* Dependent : Dependents) Dependent->ValidateInheritedPropertyNames();
		Assemble(Type);
		std::ranges::sort(Dependents, [](const DStructBase* Left, const DStructBase* Right) {
			auto Depth = [](const DStructBase* Candidate) {
				uint32 Result = 0;
				for (; Candidate; Candidate = Candidate->GetSuperStructBase()) ++Result;
				return Result;
			};
			return Depth(Left) < Depth(Right);
		});
		for (DStructBase* Dependent : Dependents) Assemble(Dependent);
	}

	auto FGCReferenceSchemaRegistry::Visit(const DStructBase* Type, void* Instance, FReferenceCollector& Collector) -> void
	{
		if (!Type || !Instance) return;
		if (!Type->ReferenceSchema) Assemble(const_cast<DStructBase*>(Type));
		Visit(*Type->ReferenceSchema, Instance, Collector);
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

	auto FGCReferenceSchemaRegistry::HasReferences(const DStructBase* Type) -> bool
	{
		return Type && Type->ReferenceSchema && !Type->ReferenceSchema->Operations.empty();
	}

	auto FGCReferenceSchemaRegistry::HasReferences(const DStruct* Type) -> bool
	{
		return Type && (HasReferences(static_cast<const DStructBase*>(Type)) || Type->HasReferenceCollector());
	}
}
