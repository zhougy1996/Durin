#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"

#if DURIN_WITH_EDITOR
namespace Durin
{
	struct FUniformExpressionCache;

	// Observe one cache on its evaluating thread, independent of other demands in the same drain.
	struct FScopedUniformExpressionTrace
	{
		ENGINE_API explicit FScopedUniformExpressionTrace(const FUniformExpressionCache& Target);
		ENGINE_API ~FScopedUniformExpressionTrace();
		FScopedUniformExpressionTrace(const FScopedUniformExpressionTrace&) = delete;
		auto operator=(const FScopedUniformExpressionTrace&) -> FScopedUniformExpressionTrace& = delete;

		const FUniformExpressionCache& Cache;
		uint32 Demands = 0;
		uint32 Executions = 0;
		uint32 Rebindings = 0;
		uint32 Publications = 0;
	};
}
#endif
