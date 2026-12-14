#pragma once

#include "CoreMinimal.h"
#include "RenderCoreAPI.h"

namespace Durin
{
	// A thumbnail capture may consume completed outputs, never compile on demand.
	// Resource preparation may opt into asynchronous demand; nested captures still
	// forbid new requests. Neither mode permits waiting for compilation.
	class RENDERCORE_API FPreparedShaderMapScope
	{
	public:
		FPreparedShaderMapScope();
		explicit FPreparedShaderMapScope(bool bAllowAsyncRequests);
		~FPreparedShaderMapScope();
		FPreparedShaderMapScope(const FPreparedShaderMapScope&) = delete;
		static auto IsActive() -> bool;
		static auto AllowsAsyncRequests() -> bool;
	private:
		bool bAllowsAsyncRequests = false;
	};

}
