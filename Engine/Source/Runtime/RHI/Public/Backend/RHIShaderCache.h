#pragma once

#include "RHIResources.h"

namespace Durin
{
	// Device-local index of live shaders. Only validated compiled stages enter this cache.
	class FRHIShaderCache
	{
	public:
		RHI_API auto Find(FXxHash128 Identity) -> TRefCountPtr<FRHIShader>;
		RHI_API auto Publish(TRefCountPtr<FRHIShader> Shader) -> TRefCountPtr<FRHIShader>;

	private:
		friend class FRHIShader;
		std::mutex Mutex;
		std::unordered_map<FXxHash128, FRHIShader*> Shaders;
	};
}
