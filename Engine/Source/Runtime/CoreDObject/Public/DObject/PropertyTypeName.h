#pragma once

#include "CoreMinimal.h"
#include "CoreDObjectAPI.h"

namespace Durin::ObjectPackage
{
	enum class EValueKind : uint8
	{
		Bool,
		I8,
		I16,
		I32,
		I64,
		U8,
		U16,
		U32,
		U64,
		F32,
		F64,
		String,
		Name,
		Guid,
		Enum,
		Intrinsic,
		Struct,
		FixedArray,
		Array,
		Map,
		HardReference,
		SoftReference,
		Byte,
		Bytes,
		BulkData,
	};

	// Process-local identity. Serialize the description and never the index.
	class FPropertyTypeName
	{
	public:
		// Returns an empty handle on invalid input. Children are ordered container parameters.
		[[nodiscard]] COREDOBJECT_API static auto TryIntern(EValueKind Kind,
			std::string_view QualifiedName = {}, uint64 Parameter = 0,
			std::span<const FPropertyTypeName> Children = {}) -> FPropertyTypeName;

		COREDOBJECT_API auto operator<=>(FPropertyTypeName Other) const -> std::strong_ordering;
		auto IsEmpty() const -> bool { return Index == 0; }
		auto operator==(const FPropertyTypeName&) const -> bool = default;

		// GetKind requires a nonempty handle. Name views remain valid across insertions.
		COREDOBJECT_API auto GetKind() const -> EValueKind;
		COREDOBJECT_API auto GetQualifiedName() const -> const std::string&;
		COREDOBJECT_API auto GetNumericParameter() const -> uint64;
		COREDOBJECT_API auto GetParameterCount() const -> int32;
		COREDOBJECT_API auto GetParameters() const -> std::span<const FPropertyTypeName>;
		// An out-of-range parameter returns the empty handle.
		COREDOBJECT_API auto GetParameter(int32 ParamIndex) const -> FPropertyTypeName;

	private:
		uint32 Index = 0;
	};

	static_assert(sizeof(FPropertyTypeName) == sizeof(uint32));
}
