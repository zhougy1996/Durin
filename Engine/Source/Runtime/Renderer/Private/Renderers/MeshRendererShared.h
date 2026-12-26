#pragma once

#include "CoreMinimal.h"
#include "Renderers/MaterialShaderInputs.h"
#include "Renderers/RenderStageTimings.h"
#include "Materials/MaterialShaderMap.h"

#include "Renderers/MeshRenderPreparationCommon.h"
#include "Renderers/SurfaceMaterial.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/ViewPreparationMath.h"
#include "Renderers/DirectionalShadowView.h"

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
	class FStaticMeshVertexShader : public FMeshMaterialShader
	{
	public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::LocalVertex,
				.GetRequiredProperties = MaterialShaderInputs::WorldPositionOffset, .GeometryUsage = 1, .PassUsage = 31, .VertexFactory = FStaticMeshBatchBinding::StaticType()}; }

		BEGIN_SHADER_PARAMETERS(FStaticMeshVertexShader)
				MATERIAL_PARAMETER(Material, Material, ConstantBuffer<MaterialUniform>, UniformBuffer, UniformBufferDynamic, true, Draw);
#include "Material/ViewParameters.inl"
#include "Material/GPUSceneParameters.inl"
			END_SHADER_PARAMETERS();

		DURIN_DECLARE_MESH_MATERIAL_SHADER(
			FStaticMeshVertexShader,
			ResolveSurfaceStaticUniform,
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
				.GetRequiredProperties = MaterialShaderInputs::WorldPositionOffset, .GeometryUsage = 2, .PassUsage = 31, .VertexFactory = FSplineMeshBatchBinding::StaticType()}; }

		static auto ModifyCompilationEnvironment(const FShaderPermutationParameters& Parameters, FShaderCompileOptions& Options) -> void
		{
			FSplineMeshBatchBinding::StaticType()->ModifyCompilationEnvironment(Parameters, Options);
		}
		BEGIN_SHADER_PARAMETERS(FSplineMeshVertexShader)
				MATERIAL_PARAMETER(Material, Material, ConstantBuffer<MaterialUniform>, UniformBuffer, UniformBufferDynamic, true, Draw);
#include "Material/ViewParameters.inl"
#include "Material/GPUSceneParameters.inl"
			END_SHADER_PARAMETERS();
		DURIN_DECLARE_MESH_MATERIAL_SHADER(FSplineMeshVertexShader, ResolveSurfaceStaticUniform, "/Engine/StaticMeshBasePass", EShaderFrequency::Vertex, "SplineVertexMain");
	};


} // namespace Durin::RendererPrivate
