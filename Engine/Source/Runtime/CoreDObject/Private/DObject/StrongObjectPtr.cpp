#include "DObject/StrongObjectPtr.h"

#include "DObject/DObjectArray.h"

namespace Durin
{
	auto DObject::CopyRef() const -> void
	{
		// A stable source owner guarantees a positive count, even after retirement.
		require(!FDObjectArray::IsExitPurge());
		const uint32 Count = GDObjectArray.GetSlotChecked(this).AddRef();
		require(Count > 1);
	}

	auto DObject::ReleaseRef(const DObject* Object) -> void
	{
		// Static owners can outlive the array. Never touch the object after the decrement.
		if (!FDObjectArray::IsExitPurge()) GDObjectArray.GetSlotChecked(Object).ReleaseRef();
	}
}
