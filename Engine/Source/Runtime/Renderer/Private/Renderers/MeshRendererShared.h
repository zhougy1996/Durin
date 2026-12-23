#pragma once

#include "CoreMinimal.h"
#include "Renderers/MaterialShaderInputs.h"
#include "Renderers/RenderStageTimings.h"
#include "Materials/MaterialShaderMap.h"
#include "Renderers/MeshVertexFactory.h"

#include "Renderers/MeshRenderingCommon.h"
#include "Renderers/SurfaceMaterial.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/ViewPreparationMath.h"
#include "Renderers/DirectionalShadowView.h"

#include "Renderers/RendererResourceDiagnostics.h"
#include "Resources/DefaultTextureResources.h"
#include "Resources/EnvironmentLightingResources.h"
#include "Resources/RendererResourceCoordinator.h"
#include "Resources/RenderTargetLayouts.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "Math/Operations.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Scene.h"
#include "SceneView.h"
#include "Shader/Shader.h"
#include "Shader/MaterialShader.h"
#include "Shader/ShaderCompilerCore.h"
#include "StaticMesh/StaticMeshResources.h"
#include "StaticMesh/LocalVertexFactory.h"
#include "Rendering/StaticMeshBatchBinding.h"

namespace Durin::RendererPrivate
{
	class FSplineMeshVertexFactoryShaderParameters
	{
	public:
		BEGIN_SHADER_PARAMETERS(FSplineMeshVertexFactoryShaderParameters)
#include "Material/SplineParameters.inl"
		END_SHADER_PARAMETERS();
		static auto GetParametersMetadata() -> const FShaderParametersMetadata*
		{ return GetShaderParametersMetadataOrNull<FSplineMeshVertexFactoryShaderParameters>(); }
		static auto GetElementShaderBindings(const FVertexFactoryBinding& Binding, FParameters& Out) -> bool
		{
			const auto* Spline = dynamic_cast<const FSplineMeshBatchBinding*>(&Binding);
			if (!Spline || !Spline->UniformBuffer) return false;
			Out.SplineMesh = Spline->UniformBuffer->GetRange();
			return true;
		}
	};
}

namespace Durin
{
	DURIN_IMPLEMENT_VERTEX_FACTORY_PARAMETER_TYPE(FSplineMeshBatchBinding, EShaderFrequency::Vertex,
		RendererPrivate::FSplineMeshVertexFactoryShaderParameters);
}

namespace Durin::RendererPrivate
{
	inline auto GetLocalVertexFactoryShaderType() -> const FVertexFactoryType&
	{
		static const FVertexFactoryType Type("LocalVertexFactory",
			EVertexFactoryFlags::SupportsPSOPrecaching | EVertexFactoryFlags::SupportsPositionOnly,
			&FLocalVertexFactory::GetPSOPrecacheVertexFetchElements,
			{.ShaderModules = {"VertexFactory.LocalVertexFactory"}, .MaterialEntryInclude = "VertexFactory/LocalMaterialEntry.slang"});
		return Type;
	}

	inline auto GetSplineVertexFactoryShaderType() -> const FVertexFactoryType&
	{
		static const FVertexFactoryType Type("SplineVertexFactory",
			EVertexFactoryFlags::SupportsPSOPrecaching | EVertexFactoryFlags::SupportsPositionOnly,
			&FLocalVertexFactory::GetPSOPrecacheVertexFetchElements,
			FVertexFactoryShaderDescription{.ShaderModules = {"VertexFactory.LocalVertexFactory", "VertexFactory.SplineMeshVertexFactory"}, .MaterialEntryInclude = "VertexFactory/SplineMaterialEntry.slang",
			 .ModifyEnvironment = [](const FShaderPermutationParameters&, FShaderCompileOptions& O) {
				if (!std::ranges::any_of(O.Macros, [](const auto& M) { return M.Name == "DURIN_SPLINE_MESH"; })) O.Macros.emplace_back("DURIN_SPLINE_MESH", "1");
			 }}.RegisterParameters<FSplineMeshBatchBinding, EShaderFrequency::Vertex>());
		return Type;
	}


	inline constexpr uint32 MaterialMeshPassForward = 0;
	inline constexpr uint32 MaterialMeshPassGBuffer = 1;
	inline constexpr uint32 MaterialMeshPassShadow = 2;

	inline auto PrepareMeshVertexMaterial(const FMaterialShaderBindingLayout& Layout,
		FMeshDrawShaderBindings Bindings,
		const FRHIUniformBufferRange& Uniform,
		std::span<const FRHIUniformBufferRange> Collections)
		-> FMeshDrawShaderBindings
	{
		if (!Bindings || !Layout.IsValid()) return {};
		if (Layout.GetEntries().empty()) return Bindings;
		FMeshDrawShaderBindings Additional;
		if (!PrepareCompiledSurfaceMaterial(Bindings.Shader, Layout, Uniform,
			{}, {}, {}, Collections, Additional, ESurfaceBindingMode::MeshDrawCommand)) return {};
		Bindings.Parameters.insert(Bindings.Parameters.end(), Additional.Parameters.begin(), Additional.Parameters.end());
		Bindings.StaticBindings = std::move(Additional.StaticBindings);
		return Bindings;
	}

	class FStaticMeshVertexShader : public FMeshMaterialShader
	{
	public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::LocalVertex,
				.GetRequiredProperties = MaterialShaderInputs::WorldPositionOffset, .GeometryUsage = 1, .PassUsage = 31, .VertexFactory = []() -> const FVertexFactoryType* { return &GetLocalVertexFactoryShaderType(); }}; }

		BEGIN_SHADER_PARAMETERS(FStaticMeshVertexShader)
				MATERIAL_PARAMETER(Material, Material, ConstantBuffer<MaterialUniform>, UniformBuffer, UniformBufferDynamic, true, Draw);
#include "Material/ViewParameters.inl"
#include "Material/GPUSceneParameters.inl"
			END_SHADER_PARAMETERS();

		DURIN_DECLARE_MESH_MATERIAL_SHADER(
			FStaticMeshVertexShader,
			ResolveSurfaceBinding,
			"/Engine/StaticMeshBasePass",
			EShaderFrequency::Vertex,
			"VertexMain"
		);
	};

	class FSplineMeshVertexShader : public FMeshMaterialShader
	{
	public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::SplineVertex,
				.GetRequiredProperties = MaterialShaderInputs::WorldPositionOffset, .GeometryUsage = 2, .PassUsage = 31, .VertexFactory = []() -> const FVertexFactoryType* { return &GetSplineVertexFactoryShaderType(); }}; }

		static auto ModifyCompilationEnvironment(const FShaderPermutationParameters& Parameters, FShaderCompileOptions& Options) -> void
		{
			GetSplineVertexFactoryShaderType().ModifyCompilationEnvironment(Parameters, Options);
		}
		BEGIN_SHADER_PARAMETERS(FSplineMeshVertexShader)
				MATERIAL_PARAMETER(Material, Material, ConstantBuffer<MaterialUniform>, UniformBuffer, UniformBufferDynamic, true, Draw);
#include "Material/ViewParameters.inl"
#include "Material/GPUSceneParameters.inl"
			END_SHADER_PARAMETERS();
		DURIN_DECLARE_MESH_MATERIAL_SHADER(FSplineMeshVertexShader, ResolveSurfaceBinding, "/Engine/StaticMeshBasePass", EShaderFrequency::Vertex, "SplineVertexMain");
	};


} // namespace Durin::RendererPrivate
