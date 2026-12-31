#pragma once

#include "CoreMinimal.h"
#include "DObject/PackageLinker.h"

namespace Durin::ObjectPackage
{
	// Derived once from the container type. Numeric rows use little-endian Bytes,
	// all other rows use Elements. A Map row contains a key followed by its value.
	class FContainerLayout
	{
	public:
		FContainerLayout() = default;
		COREDOBJECT_API explicit FContainerLayout(FPropertyTypeName Type);
		auto IsPacked() const -> bool { return Stride != 0; }
		auto GetStride() const -> size_t { return Stride; }
		auto Slot(FByteBuffer& Bytes, size_t Row, size_t Side) const -> FMutableByteView
		{
			return FMutableByteView(Bytes).subspan(Offset(Row, Side), Widths[Side]);
		}

		// Check shape before indexed traversal. Scratch is reused only for scalar leaves.
		COREDOBJECT_API auto Count(const FSerializedValue& Value) const -> std::optional<size_t>;
		COREDOBJECT_API auto At(const FSerializedValue& Value, size_t Row, size_t Side,
			FSerializedValue& Scratch) const -> const FSerializedValue&;
		COREDOBJECT_API auto StoreScalar(FByteBuffer& Bytes, size_t Row, size_t Side,
			const FSerializedValue& Scalar) const -> void;

	private:
		auto Offset(size_t Row, size_t Side) const -> size_t { return Row * Stride + Side * Widths[0]; }
		EPropertyTypeKind Kinds[2]{};
		uint8 Widths[2]{};
		uint8 Arity = 1;
		uint8 Stride = 0;
	};
}
