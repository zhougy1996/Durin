#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialRenderProxy.h"
#include "RenderingThread.h"

namespace Durin::Testing
{
	// The caller keeps the render queue alive across publication and inspection.
	template<class Read>
	auto ReadMaterialProxy(const DMaterialInterface& Material, Read Inspect)
	{
		const auto Proxy = Material.GetRenderProxy();
		decltype(Inspect(*Proxy)) Result{};
		EnqueueRenderCommand("CapturePublishedMaterialResource", [Proxy, &Result, Inspect](FRHICommandListImmediate&) {
			if (Proxy) Result = Inspect(*Proxy);
		});
		FlushRenderingCommands();
		return Result;
	}
	inline auto CaptureMaterialRepresentation(const DMaterialInterface& Material) -> FMaterialRenderRepresentation
	{
		return ReadMaterialProxy(Material, [](const FMaterialRenderProxy& Proxy) {
			return Proxy.EvaluateUniformExpressions_RenderThread()
				? Proxy.GetUniformExpressionCache().Representation : FMaterialRenderRepresentation{};
		});
	}

	inline auto CaptureMaterialShaderMap(const DMaterialInterface& Material) -> std::shared_ptr<const FMaterialShaderMap>
	{
		return ReadMaterialProxy(Material, [](const FMaterialRenderProxy& Proxy) {
			const auto* Resource = Proxy.GetMaterialNoFallback(Proxy.GetFeatureLevel());
			return Resource ? Resource->GetRenderingThreadShaderMap() : nullptr;
		});
	}
}
