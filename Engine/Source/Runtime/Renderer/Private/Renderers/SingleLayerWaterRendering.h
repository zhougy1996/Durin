#pragma once

#include "CoreMinimal.h"
#include "PipelineStateCache.h"
#include "RDG/RDGDefinitions.h"
#include "Renderers/SceneTextures.h"
#include "Shader/GlobalShader.h"

namespace Durin
{
	class FFullscreenGeometryResources;
	class FPostProcessVertexShader;
	struct FSceneColorGraphOutput;
	struct FSceneView;
	struct FPreparedStaticMeshView;
	struct FResolvedSceneResources;
	struct FSceneEnvironmentInputs;
	struct FRendererQualificationPolicy;
	class FWaterSnapshotFragmentShader;
	class FWaterReflectionFragmentShader;

	struct FPreparedWaterSnapshot
	{
		TShaderMapRef<FPostProcessVertexShader> VertexShader;
		TShaderMapRef<FWaterSnapshotFragmentShader> FragmentShader;
		FVertexDeclarationRHIRef VertexDeclaration;
		FGraphicsPipelineStateInitializer Pipeline;
	};

	struct FPreparedWaterReflection
	{
		TShaderMapRef<FPostProcessVertexShader> VertexShader;
		TShaderMapRef<FWaterReflectionFragmentShader> FragmentShader;
		FVertexDeclarationRHIRef VertexDeclaration;
		FGraphicsPipelineStateInitializer Pipeline;
	};

	auto PrepareSingleLayerWaterResources(FRHICommandListImmediate& Commands, FFullscreenGeometryResources& Geometry,
		const FPreparedStaticMeshView& Meshes, FResolvedSceneResources& Resolved,
		const FRendererQualificationPolicy& Qualification) -> bool;

	auto AddSingleLayerWaterPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FSceneView& View,
		const FSceneColorGraphOutput& Base,
		const FResolvedSceneResources& Resolved, const FFullscreenGeometryResources& Geometry,
		const FSceneEnvironmentInputs& Environment, std::optional<FRDGTextureHandle> DirectionalShadow,
		FSceneTextureExtent Extent, const FRendererQualificationPolicy& Qualification) -> FSceneColorGraphOutput;
}
