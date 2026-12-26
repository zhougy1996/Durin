#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class MWindow;
}

namespace Durin::LevelEditor
{
	auto CreateMonaPanelWindow(const std::string& Title, FVector2f Size, std::function<bool()> Activate) -> std::shared_ptr<MWindow>;
}
