#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class FStreamableHandle;
	using FStreamableDelegate = std::function<void(FStreamableHandle&)>;
}
