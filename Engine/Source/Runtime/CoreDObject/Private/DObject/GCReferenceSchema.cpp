#include "GCReferenceSchema.h"

#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/ObjectLifecycle.h"
#include "Templates/GuardValue.h"

namespace Durin::Private
{
	namespace
	{
		// Preorder layout: a container is followed by its children, map key first.
		// Relative lengths survive vector growth and copying a superclass prefix.
		struct FGCReferenceOperation
		{
			FProperty* Property;
			uint32 SubtreeSize = 1;
			uint32 KeySize = 0;
		};

		struct FTraversal
		{
			FReferenceCollector& Collector;
			FDeferredReferenceClears* Clears = nullptr;

			auto Visit(const FGCReferenceSchema& Schema, void* Instance) const -> void;
			auto Visit(const DStruct* Type, void* Instance) const -> void;
		};

		auto VisitOperation(const FGCReferenceOperation* Operation, void* Container, FTraversal Traversal) -> void;

		struct FArrayReferenceVisitContext
		{
			const FGCReferenceOperation* Inner;
			FTraversal Traversal;
		};

		auto VisitArrayReference(void* RawContext, uint64, void* Element) -> bool
		{
			auto& Context = *static_cast<FArrayReferenceVisitContext*>(RawContext);
			VisitOperation(Context.Inner, Element, Context.Traversal);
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
			const FGCReferenceOperation* Key;
			const FGCReferenceOperation* Value;
			FTraversal Traversal;
			std::vector<FReflectedValueStorage> RemovedKeys;
		};

		auto VisitMapReference(void* RawContext, const void* Key, void* Value) -> bool
		{
			auto& Context = *static_cast<FMapReferenceVisitContext*>(RawContext);
			if (Context.Key)
			{
				FKeyCollector Keys(Context.Traversal.Collector);
				VisitOperation(Context.Key, const_cast<void*>(Key), {Keys});
				if (Keys.bChanged)
				{
					auto* Property = Context.Key->Property;
					auto Copied = Context.RemovedKeys.emplace_back().CopyConstruct(Property, Property->GetValuePtr(Key));
					require(Copied.has_value());
					return true;
				}
			}
			if (Context.Value)
				VisitOperation(Context.Value, Value, Context.Traversal);
			return true;
		}
	}

	class FGCReferenceSchema
	{
	public:
		std::vector<FGCReferenceOperation> Operations;
		bool bRequiresGameThread = false;

		template<typename Visitor>
		auto ForEachMember(Visitor&& Visit) const -> void
		{
			for (size_t Index = 0; Index < Operations.size(); Index += Operations[Index].SubtreeSize)
				Visit(&Operations[Index]);
		}
	};

	struct FGCReferenceSchemaRegistry::FPropertyCompiler
	{
		bool bIncludeRawObjectReferences = false;
		FGCReferenceSchema Schema{};

		// Reserve the parent before compiling children. Keep only indices across
		// recursive calls, which can reallocate the operation buffer.
		auto FinishContainer(size_t Start, size_t KeySize = 0) -> bool
		{
			auto& Operations = Schema.Operations;
			const size_t Size = Operations.size() - Start;
			if (Size == 1)
			{
				Operations.pop_back();
				return false;
			}
			require(Size <= UINT32_MAX);
			Operations[Start].SubtreeSize = static_cast<uint32>(Size);
			Operations[Start].KeySize = static_cast<uint32>(KeySize);
			return true;
		}

		auto Compile(FProperty* Property) -> void
		{
			if (!Property) return;
			auto& Operations = Schema.Operations;
			switch (Property->GetKind())
			{
			case DurinCodeGen::EPropertyGenFlags::Object:
			{
				auto* ObjectProperty = static_cast<FObjectProperty*>(Property);
				if (ObjectProperty->IsObjectPtrWrapper() || bIncludeRawObjectReferences)
					Operations.push_back({Property});
				return;
			}
			case DurinCodeGen::EPropertyGenFlags::Struct:
			{
				auto* StructProperty = static_cast<FStructProperty*>(Property);
				DStruct* Struct = StructProperty->GetStruct();
				check(Struct && "Reflected struct properties must resolve their DStruct before GC schema assembly.");
				// Parameter schemas retain a live struct operation, even before its ordinary
				// member layout is registered. Visit reads the published schema.
				require(bIncludeRawObjectReferences || Struct->ArePropertiesLinked() || !Struct->GetChildProperties());
				if (bIncludeRawObjectReferences || Struct->HasReferenceCollector()) Schema.bRequiresGameThread = true;
				else
				{
					const auto& Nested = Struct->ReferenceSchema;
					if (!Nested || Nested->Operations.empty()) return;
					Schema.bRequiresGameThread |= Nested->bRequiresGameThread;
				}
				Operations.push_back({Property});
				return;
			}
			case DurinCodeGen::EPropertyGenFlags::Array:
			{
				auto* Array = static_cast<FArrayProperty*>(Property);
				const size_t Start = Operations.size();
				Operations.push_back({Property});
				Compile(Array->GetInner());
				if (FinishContainer(Start))
					check(Array->HasArrayOps() && Array->HasCapability(EArrayOpsFlags::MutableTraversal)
						&& "Reference-bearing reflected arrays require mutable traversal.");
				return;
			}
			case DurinCodeGen::EPropertyGenFlags::Map:
			{
				auto* Map = static_cast<FMapProperty*>(Property);
				const size_t Start = Operations.size();
				Operations.push_back({Property});
				Compile(Map->GetKeyProp());
				const size_t KeySize = Operations.size() - Start - 1;
				// Eliminating a key must skip its value before marking can retain it.
				if (KeySize) Schema.bRequiresGameThread = true;
				Compile(Map->GetValueProp());
				if (FinishContainer(Start, KeySize))
					check(Map->HasMapOps() && Map->HasCapability(EMapOpsFlags::MutableMappedTraversal)
						&& "Reference-bearing reflected maps require mutable value traversal.");
				return;
			}
			default:
				return;
			}
		}

		auto CompileDeclared(const DStructBase& Type, const DStructBase* Super = nullptr) -> std::shared_ptr<const FGCReferenceSchema>
		{
			Type.ForEachProperty([&](FProperty* Property) { Compile(Property); }, EPropertyScope::DeclaredOnly);
			if (Super)
			{
				if (Schema.Operations.empty()) return Super->ReferenceSchema;
				const auto& Parent = *Super->ReferenceSchema;
				Schema.Operations.insert_range(Schema.Operations.begin(), Parent.Operations);
				Schema.bRequiresGameThread |= Parent.bRequiresGameThread;
			}
			return std::make_shared<const FGCReferenceSchema>(std::move(Schema));
		}
	};

	namespace
	{
		auto VisitOperationValue(const FGCReferenceOperation* Operation, void* Container, uint32 ArrayIndex, FTraversal Traversal) -> void
		{
			switch (Operation->Property->GetKind())
			{
			case DurinCodeGen::EPropertyGenFlags::Object:
			{
				auto* ObjectProperty = static_cast<FObjectProperty*>(Operation->Property);
				DObject* ReferencedObject = ObjectProperty->GetObjectPropertyValue(Container, ArrayIndex);
				auto* Original = ReferencedObject;
				Traversal.Collector.AddReferencedObject(ReferencedObject);
				if (ReferencedObject == Original) break;
				if (Traversal.Clears)
				{
					check(!ReferencedObject);
					Traversal.Clears->Add(ObjectProperty, Container, ArrayIndex);
				}
				else ObjectProperty->SetObjectPropertyValue(Container, ReferencedObject, ArrayIndex);
				break;
			}
			case DurinCodeGen::EPropertyGenFlags::Struct:
			{
				auto* StructProperty = static_cast<FStructProperty*>(Operation->Property);
				void* StructValue = StructProperty->GetValuePtr(Container, ArrayIndex);
				Traversal.Visit(StructProperty->GetStruct(), StructValue);
				break;
			}
			case DurinCodeGen::EPropertyGenFlags::Array:
			{
				auto* ArrayProperty = static_cast<FArrayProperty*>(Operation->Property);
				FArrayReferenceVisitContext Context{Operation + 1, Traversal};
				const EContainerOpResult Result = ArrayProperty->VisitMutableElements(
					Container, &VisitArrayReference, &Context, ArrayIndex);
				checkf(Result == EContainerOpResult::Success,
					"Reference-bearing reflected array traversal failed.");
				break;
			}
			case DurinCodeGen::EPropertyGenFlags::Map:
			{
				auto* MapProperty = static_cast<FMapProperty*>(Operation->Property);
				const auto ValueOffset = 1 + Operation->KeySize;
				FMapReferenceVisitContext Context{
					Operation->KeySize ? Operation + 1 : nullptr,
					ValueOffset < Operation->SubtreeSize ? Operation + ValueOffset : nullptr,
					Traversal, {}};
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
			default:
				check(false && "Invalid property in GC reference schema.");
			}
		}

		auto VisitOperation(const FGCReferenceOperation* Operation, void* Container, FTraversal Traversal) -> void
		{
			for (uint32 ArrayIndex = 0; ArrayIndex < Operation->Property->GetArrayDim(); ++ArrayIndex)
			{
				VisitOperationValue(Operation, Container, ArrayIndex, Traversal);
			}
		}

		auto FTraversal::Visit(const FGCReferenceSchema& Schema, void* Instance) const -> void
		{
			Schema.ForEachMember([&](const auto* Operation) { VisitOperation(Operation, Instance, *this); });
		}

		auto FTraversal::Visit(const DStruct* Type, void* Instance) const -> void
		{
			if (!Type || !Instance) return;
			if (const auto* Schema = FGCReferenceSchemaRegistry::GetMemberSchema(Type)) Visit(*Schema, Instance);
			if (Type->HasReferenceCollector()) Type->GetOps().CollectReferences(Instance, Collector);
		}
	}

	auto FDeferredReferenceClears::Apply() -> void
	{
		for (const FSlot& Slot : Slots)
			Slot.Property->SetObjectPropertyValue(Slot.Container, nullptr, Slot.ArrayIndex);
		Slots.clear();
	}

	auto FGCReferenceSchemaRegistry::TryVisitInParallel(DObject& Object, FReferenceCollector& Collector,
		FDeferredReferenceClears& Clears) -> bool
	{
		const auto* Type = Object.GetClass();
		if (!Type || !Type->UsesDefaultReferenceCollector(Object)) return false;
		const auto* Schema = Type->ReferenceSchema.get();
		if (!Schema || Schema->bRequiresGameThread) return false;
		FTraversal{Collector, &Clears}.Visit(*Schema, &Object);
		return true;
	}

	auto FGCReferenceSchemaRegistry::CompileParameters(const DStructBase& Type) -> std::shared_ptr<const FGCReferenceSchema>
	{
		return FPropertyCompiler{.bIncludeRawObjectReferences = true}.CompileDeclared(Type);
	}

	auto FGCReferenceSchemaRegistry::Visit(const FGCReferenceSchema& Schema, void* Instance, FReferenceCollector& Collector) -> void
	{
		if (!Instance) return;
		FTraversal{Collector}.Visit(Schema, Instance);
	}

	auto FGCReferenceSchemaRegistry::CompileMembers(const DStructBase& Type) -> std::shared_ptr<const FGCReferenceSchema>
	{
		return FPropertyCompiler{}.CompileDeclared(Type, Type.GetSuperStructBase());
	}

	auto FGCReferenceSchemaRegistry::GetMemberSchema(const DStructBase* Type) -> const FGCReferenceSchema*
	{
		// Native classes without declared fields can inherit a linked layout directly.
		while (Type && !Type->ReferenceSchema)
		{
			requiref(!Type->GetChildProperties(), "Unlinked reflected fields on '{}'.", Type->GetName());
			Type = Type->GetSuperStructBase();
		}
		return Type ? Type->ReferenceSchema.get() : nullptr;
	}

	auto FGCReferenceSchemaRegistry::Visit(DObject& Object, FReferenceCollector& Collector) -> void
	{
		const auto* Schema = GetMemberSchema(Object.GetClass());
		if (!Schema) return;
		Schema->ForEachMember([&](const auto* Operation) {
			TGuardValue<const FProperty*> Scope(Collector.ReferencingProperty, Operation->Property);
			VisitOperation(Operation, &Object, {Collector});
		});
	}

	auto FGCReferenceSchemaRegistry::Visit(const DStruct* Type, void* Instance, FReferenceCollector& Collector) -> void
	{
		FTraversal{Collector}.Visit(Type, Instance);
	}
}
