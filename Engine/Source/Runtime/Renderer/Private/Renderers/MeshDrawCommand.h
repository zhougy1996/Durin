#pragma once

#include "CoreMinimal.h"
#include "Misc/Build.h"
#include "RendererAPI.h"
#include "Renderers/GraphicsMinimalPipelineState.h"
#include "Renderers/MeshRenderPreparationCommon.h"
#include "RHIShaderParameters.h"

#ifndef MESH_DRAW_COMMAND_DEBUG_DATA
#define MESH_DRAW_COMMAND_DEBUG_DATA (!DURIN_BUILD_SHIPPING)
#endif

namespace Durin
{
	class FVertexFactoryType;
	class FVertexFactoryInputBinding;
	struct FMeshBatchElement;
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

	// Non-owning shader bindings. Sources outlive recording; RHI commands copy their payload.
	struct FMeshDrawShaderBindings
	{
		std::vector<FRHIShaderParameterResource> Parameters;
		auto SetOnCommandList(FRHICommandList& Commands, FShaderBindingState& State) const -> void;
		auto operator==(const FMeshDrawShaderBindings&) const -> bool = default;
	};

	// Commands borrow pipeline state. Geometry and parameter resources belong to the sources.
	struct FMeshDrawCommand
	{
		RENDERER_API auto SetDrawParameters(const FVertexFactoryInputBinding& Binding, const FMeshBatchElement& Geometry) -> void;
		RENDERER_API auto SubmitVisible(FRHICommandList& Commands, const FGraphicsMinimalPipelineStateSet& Pipelines,
			const std::array<float, 3>& Bias, FMeshDrawCommandStateCache* Cache, const FMeshDrawCommandSceneArgs& SceneArgs) const -> bool;
		RENDERER_API auto MatchesForDynamicInstancing(const FMeshDrawCommand& Other) const -> bool;
		RENDERER_API auto GetDynamicInstancingHash() const -> uint32;
		int32 PrimitiveIdStreamIndex = INDEX_NONE;
		bool bHasInstanceStreams = false;
		auto GetGeometryInstanceCount() const -> uint32
		{
			return std::visit([](const auto& Args) { return Args.InstanceCount; }, DrawParameters);
		}
		auto HasSingleInstance() const -> bool { return !bHasInstanceStreams && GetGeometryInstanceCount() == 1; }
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
