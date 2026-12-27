#pragma once

#include "DObject/DurinPropertyTypes.h"
#include "DObject/PropertyKindTraits.h"

namespace Durin::Private
{
	// Native layout only. Byte order is a constraint of the wire representation,
	// not of comparing two values on the same host.
	inline auto HasDirectNumericLayout(const FProperty& Inner) -> bool
	{
		return DurinCodeGen::IsNumericKind(Inner.GetKind()) && !Inner.HasValueAccessors()
			&& Inner.GetOffset() == 0 && Inner.GetArrayDim() == 1;
	}

	inline auto HasContiguousNumericLayout(const FArrayProperty& Array) -> bool
	{
		return HasDirectNumericLayout(*Array.GetInner())
			&& Array.HasCapability(EArrayOpsFlags::Contiguous | EArrayOpsFlags::RandomAccess);
	}

	// Borrow a nonempty range using the count already obtained by the caller.
	inline auto GetNumericArrayBytes(const FArrayProperty& Array, const void* Container, uint32 ArrayIndex,
		uint64 Count) -> FByteView
	{
		const size_t Width = Array.GetInner()->GetElementSize();
		const void* Data = nullptr;
		if (!Width || Count > std::numeric_limits<size_t>::max() / Width
			|| Array.GetElement(Container, 0, &Data, ArrayIndex) != EContainerOpResult::Success || !Data)
			return {};
		return {static_cast<const std::byte*>(Data), Count * Width};
	}
}
