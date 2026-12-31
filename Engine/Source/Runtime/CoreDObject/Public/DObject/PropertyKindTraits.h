#pragma once

#include "CoreMinimal.h"

#include "DObject/DObjectGlobals.h"

namespace Durin::DurinCodeGen
{
	constexpr auto IsSignedIntegralKind(EPropertyGenFlags Kind) -> bool
	{
		switch (Kind)
		{
		case EPropertyGenFlags::Int8:
		case EPropertyGenFlags::Int16:
		case EPropertyGenFlags::Int32:
		case EPropertyGenFlags::Int64:
			return true;
		default:
			return false;
		}
	}

	constexpr auto IsUnsignedIntegralKind(EPropertyGenFlags Kind) -> bool
	{
		switch (Kind)
		{
		case EPropertyGenFlags::UInt8:
		case EPropertyGenFlags::UInt16:
		case EPropertyGenFlags::UInt32:
		case EPropertyGenFlags::UInt64:
			return true;
		default:
			return false;
		}
	}

	constexpr auto IsIntegralKind(EPropertyGenFlags Kind) -> bool
	{
		return IsSignedIntegralKind(Kind) || IsUnsignedIntegralKind(Kind);
	}

	constexpr auto IsFloatingPointKind(EPropertyGenFlags Kind) -> bool
	{
		return Kind == EPropertyGenFlags::Float || Kind == EPropertyGenFlags::Double;
	}

	// Numeric kinds support arithmetic metadata; Bool, Enum, and Byte retain distinct semantics.
	constexpr auto IsNumericKind(EPropertyGenFlags Kind) -> bool
	{
		return IsIntegralKind(Kind) || IsFloatingPointKind(Kind);
	}
}
