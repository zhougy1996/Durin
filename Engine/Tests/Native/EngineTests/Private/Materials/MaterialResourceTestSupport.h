#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialRenderProxy.h"
#include "RenderingThread.h"

namespace Durin::Testing
{
	// The caller keeps the render queue alive across publication and inspection.
	template<class Read>
	auto ReadMaterialProxy(const FMaterialRenderProxyRef& Proxy, Read Inspect)
	{
		decltype(Inspect(*Proxy)) Result{};
		EnqueueRenderCommand("CapturePublishedMaterialResource", [Proxy, &Result, Inspect](FRHICommandListImmediate&) {
			if (Proxy) Result = Inspect(*Proxy);
		});
		FlushRenderingCommands();
		return Result;
	}

	template<class Read>
	auto ReadMaterialProxy(const DMaterialInterface& Material, Read Inspect)
	{
		return ReadMaterialProxy(Material.GetRenderProxy(), Inspect);
	}

	inline auto CaptureMaterialShaderMap(const FMaterialRenderProxyRef& Target) -> std::shared_ptr<const FMaterialShaderMap>
	{
		return ReadMaterialProxy(Target, [](const FMaterialRenderProxy& Proxy) {
			const auto* Resource = Proxy.GetMaterialNoFallback(Proxy.GetFeatureLevel());
			return Resource ? Resource->GetRenderingThreadShaderMap() : nullptr;
		});
	}

	inline auto CaptureMaterialShaderMap(const DMaterialInterface& Material) -> std::shared_ptr<const FMaterialShaderMap>
	{
		return CaptureMaterialShaderMap(Material.GetRenderProxy());
	}
}
