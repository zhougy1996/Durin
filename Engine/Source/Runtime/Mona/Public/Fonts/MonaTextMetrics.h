#pragma once

#include "CoreMinimal.h"

namespace Durin::Mona
{
	// A shaped cluster boundary in UTF-8 bytes and logical label coordinates.
	struct FCaretStop
	{
		size_t Byte;
		float X;
	};
}
