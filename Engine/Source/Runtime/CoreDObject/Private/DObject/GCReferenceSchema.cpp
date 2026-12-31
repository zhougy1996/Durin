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
		struct FTraversal;
		struct FGCReferenceOperation
		{
			FProperty* Property;
			void (*Visit)(const FGCReferenceOperation*, void*, uint32, FTraversal);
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

		auto VisitObject(const FGCReferenceOperation* Operation, void* Container, uint32 ArrayIndex, FTraversal Traversal) -> void
		{
			auto* ObjectProperty = static_cast<FObjectProperty*>(Operation->Property);
			DObject* ReferencedObject = ObjectProperty->GetObjectPropertyValue(Container, ArrayIndex);
			auto* Original = ReferencedObject;
			Traversal.Collector.AddReferencedObject(ReferencedObject);
			if (ReferencedObject == Original) return;
			if (Traversal.Clears)
			{
				check(!ReferencedObject);
				Traversal.Clears->Add(ObjectProperty, Container, ArrayIndex);
			}
			else ObjectProperty->SetObjectPropertyValue(Container, ReferencedObject, ArrayIndex);
		}

		auto VisitStruct(const FGCReferenceOperation* Operation, void* Container, uint32 ArrayIndex, FTraversal Traversal) -> void
		{
			auto* StructProperty = static_cast<FStructProperty*>(Operation->Property);
			void* StructValue = StructProperty->GetValuePtr(Container, ArrayIndex);
			Traversal.Visit(StructProperty->GetStruct(), StructValue);
		}

		auto VisitArray(const FGCReferenceOperation* Operation, void* Container, uint32 ArrayIndex, FTraversal Traversal) -> void
		{
			auto* ArrayProperty = static_cast<FArrayProperty*>(Operation->Property);
			FArrayReferenceVisitContext Context{Operation + 1, Traversal};
			const auto Result = FScriptArrayHelper(*ArrayProperty, ArrayProperty->GetValuePtr(Container, ArrayIndex))
				.VisitMutable(&VisitArrayReference, &Context);
			checkf(Result == EContainerOpResult::Success,
				"Reference-bearing reflected array traversal failed.");
		}

		auto VisitMap(const FGCReferenceOperation* Operation, void* Container, uint32 ArrayIndex, FTraversal Traversal) -> void
		{
			auto* MapProperty = static_cast<FMapProperty*>(Operation->Property);
			const auto ValueOffset = 1 + Operation->KeySize;
			FMapReferenceVisitContext Context{
				Operation->KeySize ? Operation + 1 : nullptr,
				ValueOffset < Operation->SubtreeSize ? Operation + ValueOffset : nullptr,
				Traversal, {}};
			const FScriptMapHelper Map(*MapProperty, MapProperty->GetValuePtr(Container, ArrayIndex));
			const auto Result = Map.VisitMutable(&VisitMapReference, &Context);
			checkf(Result == EContainerOpResult::Success,
				"Reference-bearing reflected map traversal failed.");
			for (const auto& Key : Context.RemovedKeys)
			{
				const auto Removed = Map.Remove(Key.GetValue());
				require(Removed == EContainerOpResult::Success);
			}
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

	struct FGCReferenceBuilder
	{
		bool bIncludeRawObjectReferences = false;
		FGCReferenceSchema Schema{};

		// Reserve the parent before compiling children. Keep only indices across
		// recursive calls, which can reallocate the operation buffer.
		auto FinishContainer(size_t Start, size_t KeySize = 0) -> void
		{
			auto& Operations = Schema.Operations;
			const size_t Size = Operations.size() - Start;
			if (Size == 1)
			{
				Operations.pop_back();
				return;
			}
			require(Size <= UINT32_MAX);
			Operations[Start].SubtreeSize = static_cast<uint32>(Size);
			Operations[Start].KeySize = static_cast<uint32>(KeySize);
		}

		auto Compile(FProperty* Property) -> void
		{
			if (Property) Property->EmitReferenceInfo(*this);
		}

		auto Emit(FObjectProperty& Property) -> void
		{
			if (Property.IsObjectPtrWrapper() || bIncludeRawObjectReferences)
				Schema.Operations.push_back({&Property, VisitObject});
		}

		auto Emit(FStructProperty& Property) -> void
		{
			DStruct* Struct = Property.GetStruct();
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
			Schema.Operations.push_back({&Property, VisitStruct});
		}

		auto Emit(FArrayProperty& Array) -> void
		{
			const size_t Start = Schema.Operations.size();
			Schema.Operations.push_back({&Array, VisitArray});
			Compile(Array.GetInner());
			FinishContainer(Start);
		}

		auto Emit(FMapProperty& Map) -> void
		{
			const size_t Start = Schema.Operations.size();
			Schema.Operations.push_back({&Map, VisitMap});
			Compile(Map.GetKeyProp());
			const size_t KeySize = Schema.Operations.size() - Start - 1;
			// Eliminating a key must skip its value before marking can retain it.
			if (KeySize) Schema.bRequiresGameThread = true;
			Compile(Map.GetValueProp());
			FinishContainer(Start, KeySize);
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
		auto VisitOperation(const FGCReferenceOperation* Operation, void* Container, FTraversal Traversal) -> void
		{
			for (uint32 ArrayIndex = 0; ArrayIndex < Operation->Property->GetArrayDim(); ++ArrayIndex)
			{
				Operation->Visit(Operation, Container, ArrayIndex, Traversal);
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
		return FGCReferenceBuilder{.bIncludeRawObjectReferences = true}.CompileDeclared(Type);
	}

	auto FGCReferenceSchemaRegistry::Visit(const FGCReferenceSchema& Schema, void* Instance, FReferenceCollector& Collector) -> void
	{
		if (!Instance) return;
		FTraversal{Collector}.Visit(Schema, Instance);
	}

	auto FGCReferenceSchemaRegistry::CompileMembers(const DStructBase& Type) -> std::shared_ptr<const FGCReferenceSchema>
	{
		return FGCReferenceBuilder{}.CompileDeclared(Type, Type.GetSuperStructBase());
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

namespace Durin
{
	auto FObjectProperty::EmitReferenceInfo(Private::FGCReferenceBuilder& Builder) -> void { Builder.Emit(*this); }
	auto FStructProperty::EmitReferenceInfo(Private::FGCReferenceBuilder& Builder) -> void { Builder.Emit(*this); }
	auto FArrayProperty::EmitReferenceInfo(Private::FGCReferenceBuilder& Builder) -> void { Builder.Emit(*this); }
	auto FMapProperty::EmitReferenceInfo(Private::FGCReferenceBuilder& Builder) -> void { Builder.Emit(*this); }
}
