#pragma once

#include "Materials/MaterialInterface.h"
#include "Materials/MaterialRenderProxy.h"
#if DURIN_WITH_EDITOR
#include "../../../../../Source/Runtime/Engine/Private/Materials/MaterialTranslatedProgram.h"
#endif

namespace Durin
{
	struct FMaterialProxyTestAccess
	{
		static void ReleaseOwner(FMaterialRenderProxy& Proxy) { Proxy.ReleaseOwner(); }

		static void RepublishMaterial(FMaterialRenderProxy& Proxy, std::shared_ptr<const FMaterial> Resource)
		{
			Proxy.SetMaterial_RenderThread(std::move(Resource), Proxy.ParameterValues);
		}

		static auto MakePSOResource(ERHIFeatureLevel Level, std::shared_ptr<const FMaterialShaderMap> Map)
			-> std::shared_ptr<FMaterialResource>
		{
			auto Resource = std::make_shared<FMaterialResource>(FMaterialCompilationConfiguration{Level});
			Resource->ShaderMap = std::move(Map);
			return Resource;
		}

		static void ClearProgram(FMaterial& Material) { Material.ClearAcceptedProgram(); }

#if DURIN_WITH_EDITOR
		static auto GraphCapture(const FMaterial& Resource) -> std::shared_ptr<const FMaterialGraphCapture>
		{
			return Resource.GraphCapture;
		}

		static auto DropGraphCapture(DMaterialInterface& Material) -> void
		{
			const auto Config = Material.GetRenderingConfiguration();
			Material.GetCompilationResource(Config.FeatureLevel, Config.Quality)->GraphCapture.reset();
		}

		static auto SubmitForCook(MIR::FCompilerInput Input, FMaterialShaderMapId Id,
			std::shared_ptr<const FMaterialShaderMapLayout> Layout = {}) -> std::shared_ptr<FMaterialResource>
		{
			auto Resource = std::make_shared<FMaterialResource>(
				FMaterialCompilationConfiguration{Input.Environment.FeatureLevel, Input.Environment.Quality});
			if (!Layout) Layout = AcquireMaterialShaderMapLayout(Input.StaticProperties, Input.Environment, Input.IR.Domain);
			auto Capture = std::make_shared<const FMaterialGraphCapture>(std::move(Input), Input.Environment, *Layout);
			Resource->BeginCompileShaderMap(std::move(Capture), std::move(Input.Environment), nullptr, std::move(Layout), Id);
			return Resource;
		}

		// Supply detached inputs for cancellation, diagnostic and invalid-input fixtures.
		static auto Submit(DMaterialInterface& Material, MIR::FCompilerInput Input) -> bool
		{
			auto Resource = Material.GetCompilationResource(Input.Environment.FeatureLevel, Input.Environment.Quality, true);
			auto Layout = AcquireMaterialShaderMapLayout(Input.StaticProperties, Input.Environment, Input.IR.Domain);
			auto Capture = std::make_shared<const FMaterialGraphCapture>(std::move(Input), Input.Environment, *Layout);
			Resource->BeginRequest(Material);
			return Resource->BeginCompileShaderMap(std::move(Capture), std::move(Input.Environment), nullptr, std::move(Layout));
		}
#endif
		static auto LocalCompilingShaderMapId(const DMaterialInterface& Material) -> uint64
		{
			for (const auto& Resource : Material.CompilationState.Resources)
				if (Resource->Configuration == Material.GetRenderingConfiguration())
					return Resource->GetGameThreadCompilingShaderMapId();
			return 0;
		}

		static auto AddInactiveResource(DMaterialInterface& Material) -> std::shared_ptr<FMaterialResource>
		{
			auto Key = Material.GetRenderingConfiguration();
			Key.Backend = Key.Backend == ERHIBackend::Vulkan ? ERHIBackend::Metal : ERHIBackend::Vulkan;
			auto Resource = std::make_shared<FMaterialResource>(Key);
			Material.CompilationState.Resources.push_back(Resource);
			return Resource;
		}

		static auto LocalResourceCount(const DMaterialInterface& Material) -> size_t
		{
			return Material.CompilationState.Resources.size();
		}
	};
}
