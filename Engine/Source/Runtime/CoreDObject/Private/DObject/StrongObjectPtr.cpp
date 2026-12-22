#include "DObject/StrongObjectPtr.h"

#include "CoreGlobals.h"
#include "DObject/DObjectArray.h"
#include "DObject/ObjectKey.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	auto DObject::ReleaseRef() const -> void
	{
		GDObjectArray.GetSlotChecked(this).ReleaseRef();
	}

	namespace Private
	{
		auto ReleaseDObject(const DObject* Object) -> void
		{
			// A static owner can outlive both its object and the object array.
			if (!FDObjectArray::IsExitPurge()) Object->ReleaseRef();
		}

		auto GetStrongObjectReferenceCount(FObjectKey Handle) -> uint32
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
			const auto* Object = GDObjectArray.Resolve(Handle);
			return Object ? GDObjectArray.GetStrongReferenceCount(Object) : 0;
		}
	}
}
