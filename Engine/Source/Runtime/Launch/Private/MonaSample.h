#pragma once

#include "CoreMinimal.h"

namespace Durin { class MWindow; }

namespace Durin::MonaSample
{
	auto Initialize(const std::shared_ptr<MWindow>& Owner) -> bool;
	auto Tick() -> void;
	auto Shutdown() -> void;
}
