#pragma once

#include "PropertyEditor/RetainedPropertyLayout.h"

namespace Durin::PropertyEditor
{
	auto MakeColorEditor(DObject& Owner, const std::shared_ptr<IPropertyHandle>& Handle,
		const FDetailWidgetContext& Context, FRetainedPropertyRefresh& Rows) -> std::shared_ptr<MWidget>;
}
