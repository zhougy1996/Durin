#pragma once

#include "Containers/ContainersFwd.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ValueOps.h"
#include "Misc/Guid.h"
#include "Misc/Name.h"

namespace Durin::Private
{
	inline auto EnumStorageOps(const DEnum* Enum) -> const FStorageOps*
	{
		if (!Enum) return nullptr;
		using U = DurinCodeGen::EEnumUnderlyingType;
		switch (Enum->GetUnderlyingType())
		{
		case U::Int8: return &TNativeValueOps<int8>;
		case U::Int16: return &TNativeValueOps<int16>;
		case U::Int32: return &TNativeValueOps<int32>;
		case U::Int64: return &TNativeValueOps<int64>;
		case U::UInt8: return &TNativeValueOps<uint8>;
		case U::UInt16: return &TNativeValueOps<uint16>;
		case U::UInt32: return &TNativeValueOps<uint32>;
		case U::UInt64: return &TNativeValueOps<uint64>;
		default: return nullptr;
		}
	}
}
