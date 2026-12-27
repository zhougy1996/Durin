#pragma once

#include "CoreMinimal.h"

#include "Misc/CoreTypes.h"

namespace Durin
{
	class DObject;
	class DStructBase;
	class DStruct;
	class FReferenceCollector;
	class FObjectProperty;

	namespace Private
	{
		class FGCReferenceSchema;

		// One dispatch block borrows value storage only until the game thread joins it.
		class FDeferredReferenceClears
		{
		public:
			auto Add(const FObjectProperty* Property, void* Container, uint32 ArrayIndex) -> void
			{
				Slots.push_back({Property, Container, ArrayIndex});
			}
			auto Apply() -> void;

		private:
			struct FSlot
			{
				const FObjectProperty* Property;
				void* Container;
				uint32 ArrayIndex;
			};
			std::vector<FSlot> Slots;
		};

		// Reflection construction is the only writer. GC only observes the immutable
		// schema after the owning reflected type has finished attaching properties.
		class FGCReferenceSchemaRegistry
		{
		public:
			static auto CompileParameters(const DStructBase& Type) -> std::shared_ptr<const FGCReferenceSchema>;
			static auto Visit(const FGCReferenceSchema& Schema, void* Instance, FReferenceCollector& Collector) -> void;
			static auto TryVisitInParallel(DObject& Object, FReferenceCollector& Collector,
				FDeferredReferenceClears& Clears) -> bool;
			static auto CompileMembers(const DStructBase& Type) -> std::shared_ptr<const FGCReferenceSchema>;
			static auto Visit(DObject& Object, FReferenceCollector& Collector) -> void;
			static auto Visit(const DStruct* Type, void* Instance, FReferenceCollector& Collector) -> void;

			static auto GetMemberSchema(const DStructBase* Type) -> const FGCReferenceSchema*;

		private:
			struct FPropertyCompiler;
		};
	}
}
