#pragma once

#include "DObject/DurinPropertyTypes.h"

namespace Durin::Private
{
	// Native layout only. Byte order is a constraint of the wire representation,
	// not of comparing two values on the same host.
	inline auto HasDirectNumericLayout(const FProperty& Inner) -> bool
	{
		return Inner.IsA<FNumericProperty>() && Inner.GetElementSize() == Inner.GetValueSize() && !Inner.HasValueAccessors()
			&& Inner.GetOffset() == 0 && Inner.GetArrayDim() == 1;
	}

	inline auto HasContiguousNumericLayout(const FArrayProperty& Array) -> bool
	{
		return HasDirectNumericLayout(*Array.GetInner());
	}

	// Borrow a nonempty range using the count already obtained by the caller.
	inline auto GetNumericArrayBytes(const FArrayProperty& Array, const void* Container, uint32 ArrayIndex,
		uint64 Count) -> FByteView
	{
		const size_t Width = Array.GetInner()->GetElementSize();
		const void* Data = FConstScriptArrayHelper(Array, Array.GetValuePtr(Container, ArrayIndex)).GetElement(0);
		if (!Width || Count > std::numeric_limits<size_t>::max() / Width || !Data)
			return {};
		return {static_cast<const std::byte*>(Data), Count * Width};
	}
}
