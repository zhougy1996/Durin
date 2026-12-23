#pragma once

#include "Widgets/MControls.h"

namespace Durin::MonaSample
{
	auto SettingsTheme() -> std::shared_ptr<const FMonaStyleSet>;
	auto BuildSettings(const FMonaStyles& Styles) -> std::shared_ptr<MWidget>;
}
