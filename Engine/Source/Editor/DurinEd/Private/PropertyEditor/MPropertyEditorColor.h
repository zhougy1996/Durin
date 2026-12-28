#pragma once

#include "PropertyEditor/DetailRowBindings.h"

namespace Durin::PropertyEditor
{
	auto MakeColorEditor(const std::shared_ptr<IPropertyHandle>& Handle,
		const FDetailWidgetContext& Context, FDetailRowBindings& Rows) -> std::shared_ptr<MWidget>;
}
