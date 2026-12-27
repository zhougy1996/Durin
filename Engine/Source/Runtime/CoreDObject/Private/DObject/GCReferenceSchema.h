#pragma once

#include "CoreMinimal.h"

#include "Misc/CoreTypes.h"

namespace Durin
{
	class DObject;
	class DStructBase;
	class DStruct;
	class FProperty;
	class FReferenceCollector;

	namespace Private
	{
		class FGCReferenceSchema;

		// Reflection construction is the only writer. GC only observes the immutable
		// schema after the owning reflected type has finished attaching properties.
		class FGCReferenceSchemaRegistry
		{
		public:
			static auto CompileParameters(const DStructBase& Type) -> std::shared_ptr<const FGCReferenceSchema>;
			static auto Visit(const FGCReferenceSchema& Schema, void* Instance, FReferenceCollector& Collector) -> void;
			static auto GetParallelSchema(const DObject& Object) -> const FGCReferenceSchema*;
			static auto CompileMembers(const DStructBase& Type) -> std::shared_ptr<const FGCReferenceSchema>;
			static auto Visit(const DStructBase* Type, void* Instance, FReferenceCollector& Collector) -> void;
			static auto Visit(const DStruct* Type, void* Instance, FReferenceCollector& Collector) -> void;
			// Report each top-level member after visiting all of its elements and descendants.
			static auto VisitMembers(DObject& Object, FReferenceCollector& Collector,
				const std::function<void(FProperty*)>& OnMemberVisited) -> void;

		private:
			static auto GetMemberSchema(const DStructBase* Type) -> const FGCReferenceSchema*;
			struct FPropertyCompiler;
		};
	}
}
