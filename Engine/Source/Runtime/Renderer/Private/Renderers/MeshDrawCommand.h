#pragma once

#include "CoreMinimal.h"
#include "Misc/Build.h"
#include "RendererAPI.h"
#include "Renderers/GraphicsMinimalPipelineState.h"
#include "Renderers/MeshRenderPreparationCommon.h"
#include "Renderers/SurfaceMaterial.h"

#ifndef MESH_DRAW_COMMAND_DEBUG_DATA
#define MESH_DRAW_COMMAND_DEBUG_DATA (!DURIN_BUILD_SHIPPING)
#endif

namespace Durin
{
	class FVertexFactoryType;
	class FVertexFactoryInputBinding;
	struct FMeshBatchElementView;
}

namespace Durin::RendererPrivate
{
	struct FMeshDrawCommandSceneArgs;
#if MESH_DRAW_COMMAND_DEBUG_DATA
	struct FMeshDrawCommandDebugData
	{
		const FVertexFactoryType* VertexFactoryType = nullptr;
		int32 PSOCollectorIndex = INDEX_NONE;
	};
#endif

	// Commands borrow pipeline state. Geometry and parameter resources belong to the sources.
	struct FMeshDrawCommand
	{
		RENDERER_API auto SetDrawParameters(const FVertexFactoryInputBinding& Binding, const FMeshBatchElementView& Geometry) -> void;
		RENDERER_API auto SubmitVisible(FRHICommandList& Commands, const FGraphicsMinimalPipelineStateSet& Pipelines,
			const std::array<float, 3>& Bias, FMeshDrawCommandStateCache* Cache, const FMeshDrawCommandSceneArgs& SceneArgs) const -> bool;
		RENDERER_API auto MatchesForDynamicInstancing(const FMeshDrawCommand& Other) const -> bool;
		RENDERER_API auto GetDynamicInstancingHash() const -> uint32;
		auto GetStateBucketHash(const FVertexDeclarationElementList& Elements) const -> std::optional<uint32>;
		auto GetFirstInstance() const -> uint32
		{
			return std::visit([](const auto& Draw) { return Draw.FirstInstance; }, DrawParameters);
		}
		using FVertexStream = FMeshDrawVertexStream;
		std::vector<FVertexStream> VertexStreams;
		FRHIBuffer* IndexBuffer = nullptr;
		uint32 IndexBufferOffset = 0;
		FGraphicsMinimalPipelineStateId CachedPipelineId;
		std::variant<FRHIDrawArguments, FRHIDrawIndexedArguments> DrawParameters;
		FRHIBuffer* IndirectArgs = nullptr;
		uint64 IndirectArgsOffset = 0;
		std::array<float, 3> DepthBias{};
		bool bFinalized = false;
		bool bCached = false;
#if DURIN_WITH_EDITOR
		bool bUsesMaterialView = false;
#endif
		FMeshDrawShaderBindings VertexBindings, FragmentBindings;
#if MESH_DRAW_COMMAND_DEBUG_DATA
		FMeshDrawCommandDebugData DebugData;
#endif
	};
}
