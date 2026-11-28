#pragma once

#include "CoreMinimal.h"
#include "Logging/LogMacros.h"

namespace Durin
{
	// Bindings, notifications and transaction providers can invoke editor code.
	template <typename FCallback>
	bool InvokeTransformGizmoCallback(std::string_view Operation, FCallback&& Callback)
	{
		try { Callback(); }
		catch (const std::exception& Error)
		{
			DURIN_WARN("Transform {} failed: {}", Operation, Error.what());
			return false;
		}
		catch (...)
		{
			DURIN_WARN("Transform {} failed.", Operation);
			return false;
		}
		return true;
	}
}
