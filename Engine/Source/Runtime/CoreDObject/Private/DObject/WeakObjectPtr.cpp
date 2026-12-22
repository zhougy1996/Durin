#include "DObject/WeakObjectPtr.h"

namespace Durin
{
	FWeakObjectPtr::FWeakObjectPtr(DObject* InObject)
		: Key(InObject)
	{
	}

	auto FWeakObjectPtr::Get() const -> DObject*
	{
		return Key.ResolveObjectPtr();
	}

	auto FWeakObjectPtr::SetObject(DObject* InObject) -> void
	{
		Key = FObjectKey(InObject);
	}

	auto FWeakObjectPtr::IsValid() const -> bool
	{
		return Get() != nullptr;
	}

	auto FWeakObjectPtr::operator=(DObject* InObject) -> FWeakObjectPtr&
	{
		SetObject(InObject);
		return *this;
	}
}
