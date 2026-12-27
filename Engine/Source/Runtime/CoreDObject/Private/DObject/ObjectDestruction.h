#pragma once

#include "CoreMinimal.h"
#include "DObject/Object.h"
#include "DObject/DObjectArray.h"
#include "DObject/StructBase.h"

namespace Durin::Private
{
	auto CheckNoDeferredDestroyObjects(const char* Context) -> void;
	auto MarkTemplateObjectHierarchyAsGarbage(DObject* RootObject) -> void;

	inline auto IsPermanentObject(const DObject* Object) -> bool
	{
		return Object->HasAnyObjectFlags(EObjectFlags::Intrinsic)
			|| (Object->GetClass() && Object->IsA(DType::StaticClass()));
	}

	inline auto BeginObjectDestroy(DObject* Object) -> void
	{
		require(GDObjectArray.GetStrongReferenceCount(Object) == 0);
		Object->SetInternalFlags(EObjectInternalFlags::BeginDestroyed);
		Object->BeginDestroy();
	}

	// The caller schedules retries. Never poll resources after FinishDestroy releases them.
	inline auto TryFinishObjectDestroy(DObject* Object) -> bool
	{
		if (!Object->IsReadyForFinishDestroy()) return false;
		Object->FinishDestroy();
		Object->SetInternalFlags(EObjectInternalFlags::FinishDestroyed);
		return true;
	}

	inline auto FreeObjectStorage(void* Storage, size_t Alignment) -> void
	{
		if (Alignment > __STDCPP_DEFAULT_NEW_ALIGNMENT__) ::operator delete(Storage, std::align_val_t(Alignment));
		else ::operator delete(Storage);
	}
}
