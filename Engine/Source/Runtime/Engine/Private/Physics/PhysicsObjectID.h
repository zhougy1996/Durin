#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectKey.h"

namespace Durin::PhysicsPrivate
{
	// Physics compares these process-local values without depending on CoreDObject.
	inline auto MakeObjectID(const DObject* Object) -> uint64
	{
		const FObjectKey Key(Object);
		return Key.IsNull() ? 0 : std::bit_cast<uint64>(Key);
	}

	inline auto ResolveObjectID(uint64 ObjectID) -> DObject*
	{
		return ObjectID ? std::bit_cast<FObjectKey>(ObjectID).ResolveObjectPtr() : nullptr;
	}
}
