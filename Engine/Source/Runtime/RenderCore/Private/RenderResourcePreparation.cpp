#include "RenderResourcePreparation.h"

namespace Durin
{
	static thread_local uint32 PreparedScopeDepth = 0;
	static thread_local uint32 CaptureOnlyDepth = 0;
	FPreparedShaderMapScope::FPreparedShaderMapScope() : FPreparedShaderMapScope(false) {}
	FPreparedShaderMapScope::FPreparedShaderMapScope(bool bAllowAsyncRequests)
		: bAllowsAsyncRequests(bAllowAsyncRequests)
	{
		++PreparedScopeDepth;
		if (!bAllowsAsyncRequests) ++CaptureOnlyDepth;
	}
	FPreparedShaderMapScope::~FPreparedShaderMapScope()
	{
		if (!bAllowsAsyncRequests) --CaptureOnlyDepth;
		--PreparedScopeDepth;
	}
	auto FPreparedShaderMapScope::IsActive() -> bool { return PreparedScopeDepth != 0; }
	auto FPreparedShaderMapScope::AllowsAsyncRequests() -> bool { return IsActive() && CaptureOnlyDepth == 0; }
}
