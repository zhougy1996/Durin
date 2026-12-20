#pragma once
#include "CoreMinimal.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialShaderMap.h"
#include "RenderingThread.h"
namespace Durin::Testing
{
	inline auto QueueTestShaderMap(FMaterialRenderProxy& Proxy, std::shared_ptr<const FMaterialShaderMap> Map,
		FMaterialStaticProperties Properties = {}, bool Compiling = false) -> void
	{
		auto Resource = std::make_shared<FMaterialResource>(FMaterialCompilationConfiguration{});
		EnqueueRenderCommand("InstallTestMaterial", [Resource, Map = std::move(Map), Properties, Compiling](FRHICommandListImmediate&) {
			Resource->SetRenderingThreadShaderMap(Map, Properties, Compiling);
		});
		Proxy.SetMaterial_GameThread(std::move(Resource), {});
	}

	inline auto InstallTestShaderMap_RenderThread(FMaterialRenderProxy& Proxy, std::shared_ptr<const FMaterialShaderMap> Map,
		const FMaterialStaticProperties& Properties = {}, bool Compiling = false) -> void
	{
		auto Resource = std::make_shared<FMaterialResource>(FMaterialCompilationConfiguration{});
		Resource->SetRenderingThreadShaderMap(std::move(Map), Properties, Compiling);
		Proxy.SetMaterial_RenderThread(std::move(Resource), {});
	}
}
