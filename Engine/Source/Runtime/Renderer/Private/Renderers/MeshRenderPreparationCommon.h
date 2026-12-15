#pragma once

#include "CoreMinimal.h"
#include "Containers/InlineAllocator.h"
#include "RDG/RDGParameters.h"
#include "Renderers/MeshPassShaderBindings.h"

#include "Materials/MaterialRenderProxy.h"
#include "RHIResources.h"
#include "RHIShaderParameters.h"
#include "Renderers/MeshPipelineDescription.h"
#include "RendererAPI.h"

namespace Durin
{
	enum class EGeometryResolutionStatus : uint8
	{
		Complete,
		Partial
	};

	struct FGeometryResolutionResult
	{
		EGeometryResolutionStatus Status = EGeometryResolutionStatus::Complete;
		size_t AttemptedDraws = 0;
		size_t ResolvedDraws = 0;
		size_t RejectedDraws = 0;

		operator bool() const
		{
			return Status == EGeometryResolutionStatus::Complete;
		}
	};

	enum class EMeshBasePass : uint8
	{
		Opaque,
		Masked,
		Translucent,
	};

	enum class ERenderPreparationMode : uint8
	{
		Full,
		SkyCapture,
		ShadowDepth,
		HitProxy,
	};

	enum class EVertexDeformationDomain : uint8
	{
		Local,
		Spline
	};

	struct FEffectiveMeshPipelineKey
	{
		FMaterialPlanningPassIdentity Material;
		FRasterizerStateInitializerRHI Rasterizer;
		FDepthStencilStateInitializerRHI Depth;
		FRHIColorBlendState ColorBlend;
		EVertexDeformationDomain VertexDomain = EVertexDeformationDomain::Local;
		FXxHash64 FactoryKey;
		FXxHash64 LayoutKey;
		FVertexDeclarationRHIRef VertexDeclaration;
		FGraphicsPipelineStateInitializer::EPrimitiveTopology Topology = FGraphicsPipelineStateInitializer::EPrimitiveTopology::TriangleList;

		auto operator==(const FEffectiveMeshPipelineKey&) const -> bool = default;
	};

	// Retains the publication rather than allocating another uniform payload per
	// sort key. Ordering is still by bytes, independent of publication order.
	struct FMaterialUniformSortKey
	{
		FMaterialRenderRepresentation Representation;
		auto operator<=>(const FMaterialUniformSortKey& Other) const -> std::strong_ordering
		{
			if (Representation.GetRecordId() == Other.Representation.GetRecordId())
				return std::strong_ordering::equal;
			const auto Left = Representation.GetUniformPayload();
			const auto Right = Other.Representation.GetUniformPayload();
			return std::lexicographical_compare_three_way(Left.begin(), Left.end(), Right.begin(), Right.end());
		}
		auto operator==(const FMaterialUniformSortKey& Other) const -> bool
		{
			return (*this <=> Other) == 0;
		}
	};

	// Complete ordering facts with owned immutable payloads. Stable identity is kept last so state
	// grouping happens before deterministic primitive/section tie breaking.
	struct FMeshDrawSortKey
	{
		std::array<uint32, 35> Pipeline{};
		FMaterialUniformSortKey MaterialUniform;
		// Owned values; trailing empty attributes need no storage.
		std::vector<uint32> VertexFactory;
		std::array<uint32, 6> Geometry{};
		uint64 PrimitiveId = 0;
		uint64 BatchId = 0;
		uint32 SelectedLODIndex = 0;
		uint64 SectionIndex = 0;

		auto operator<=>(const FMeshDrawSortKey&) const = default;
	};

	// Retains stable ordering arrays through an aliasing template reference.
	struct FVisibleMeshDrawSortKey
	{
		std::shared_ptr<const FMeshDrawSortKey> State;
		uint64 PrimitiveId = 0;
		uint64 BatchId = 0;
		uint32 SelectedLODIndex = 0;
		auto GetState() const -> const FMeshDrawSortKey&
		{
			static const FMeshDrawSortKey Empty;
			return State ? *State : Empty;
		}
		auto operator<=>(const FVisibleMeshDrawSortKey& Other) const
		{
			if (State == Other.State)
				return std::tie(PrimitiveId, BatchId, SelectedLODIndex)
					<=> std::tie(Other.PrimitiveId, Other.BatchId, Other.SelectedLODIndex);
			const auto& A = GetState();
			const auto& B = Other.GetState();
			return std::tie(A.Pipeline, A.MaterialUniform, A.VertexFactory, A.Geometry,
				PrimitiveId, BatchId, SelectedLODIndex, A.SectionIndex)
				<=> std::tie(B.Pipeline, B.MaterialUniform, B.VertexFactory, B.Geometry,
					Other.PrimitiveId, Other.BatchId, Other.SelectedLODIndex, B.SectionIndex);
		}
		auto operator==(const FVisibleMeshDrawSortKey& Other) const -> bool { return (*this <=> Other) == 0; }
	};


	class FRHIShaderParameterBatch;
	namespace RendererPrivate
	{
		struct FMeshDrawCommandPassStats;
		struct FMeshDrawShaderBindings;
		struct FMeshDrawCommand;

		// Scene-local indices are valid only within the current static mesh update/read phase.
		struct FCachedMeshDrawCommandInfo
		{
			int32 CommandIndex = INDEX_NONE;
			int32 StateBucketId = INDEX_NONE;
			EMeshPipelinePass MeshPass = EMeshPipelinePass::Forward;
			explicit operator bool() const { return CommandIndex != INDEX_NONE; }
			auto operator==(const FCachedMeshDrawCommandInfo&) const -> bool = default;
		};
	}


	class FRHICommandList;
	class FRHIParallelRenderPassInfo;
	template<typename T> class TRDGUniformBufferRef;
	struct FInstanceIdShaderParameters;
	struct FShaderBindingState
	{
		FRHIShader* Shader = nullptr;
		std::vector<FRHIShaderParameterResource> Parameters;
		std::vector<FRHIShaderParameterResource> Changed;
	};
	struct FMeshDrawVertexStream
	{
		uint8 StreamIndex = 0;
		FRHIBuffer* VertexBuffer = nullptr;
		uint32 Offset = 0;
		uint16 Stride = 0;
		auto operator==(const FMeshDrawVertexStream&) const -> bool = default;
	};
	// One uninterrupted recording span; reset after foreign RHI state changes.
	struct FMeshDrawCommandStateCache
	{
		RENDERER_API auto SelectInstanceIdUniform(FRHICommandList& Commands, TRDGUniformBufferRef<FInstanceIdShaderParameters> Ids) -> bool;
		uint32 DrawCalls = 0;
		const FRHICommandList* CommandList = nullptr;
		std::shared_ptr<const FRHIParallelRenderPassInfo> RenderPass;
		RendererPrivate::FGraphicsMinimalPipelineStateId PipelineId;
		FShaderBindingState Vertex, Fragment;
		std::vector<FMeshDrawVertexStream> VertexStreams;
		FRHIBuffer* IndexBuffer = nullptr;
		uint32 IndexBufferOffset = 0;
		std::optional<std::array<float, 3>> DepthBias;
	};

	struct FResolvedMeshDrawRecord
	{
		struct FPass
		{
			RendererPrivate::FMeshPassShaderBindings ShaderBindings;
			RendererPrivate::FCachedMeshDrawCommandInfo Source;
			auto GetPass() const -> RendererPrivate::EMeshPipelinePass { return ShaderBindings.GetPass(); }
		};
		// Most draws have one pass. Water and isolated GBuffer capture can add a second.
		TInlineArray<FPass, 1> Passes;
		auto HasPass(RendererPrivate::EMeshPipelinePass Pass) const -> bool
		{
			return std::ranges::contains(Passes.View(), Pass, &FPass::GetPass);
		}
		auto AddPass(RendererPrivate::FMeshPassShaderBindings Bindings, RendererPrivate::FCachedMeshDrawCommandInfo Source = {}) -> void
		{
			check(Bindings && !HasPass(Bindings.GetPass()) && (!Source || Source.MeshPass == Bindings.GetPass()));
			Passes.Push({std::move(Bindings), Source});
			if (Passes.View().size() > 1)
				std::ranges::sort(Passes.View(), {}, &FPass::GetPass);
		}
		bool bReady = false;
	};

	template <typename... TBuckets>
	auto AssignResolvedIndices(TBuckets&... Buckets) -> uint32
	{
		uint32 NextIndex = 0;
		auto AssignBucket = [&NextIndex](auto& Bucket) {
			for (auto& Item : Bucket) Item.ResolvedIndex = NextIndex++;
		};
		(AssignBucket(Buckets), ...);
		return NextIndex;
	}
} // namespace Durin
