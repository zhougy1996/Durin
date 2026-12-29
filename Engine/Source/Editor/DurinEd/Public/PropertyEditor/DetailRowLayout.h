#pragma once

#include "Widgets/MWidget.h"

namespace Durin::PropertyEditor
{
	inline constexpr FMonaMargin DetailControlPadding{2, 1, 2, 2};
	inline constexpr FMonaMargin DetailTextPadding{9, 1, 2, 2};
	// Custom rows already have the control inset around their content.
	inline constexpr FMonaMargin DetailInnerTextPadding{.Left = DetailTextPadding.Left - DetailControlPadding.Left};
}
