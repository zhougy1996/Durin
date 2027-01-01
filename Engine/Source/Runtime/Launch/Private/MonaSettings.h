#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class FMonaNamedStyleSet;
	class MWidget;
}

namespace Durin::MonaSample
{
	auto SettingsTheme() -> std::shared_ptr<const FMonaNamedStyleSet>;
	auto BuildSettings(const FMonaNamedStyleSet& Styles) -> std::shared_ptr<MWidget>;
}
