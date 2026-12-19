#pragma once

#include "CoreMinimal.h"
#include "RendererAPI.h"
#include "RenderResourceCreation.h"
#include "RHIGPUReadback.h"
#include "SceneView.h"
#include "GPUScene.h"
#include "Rendering/PrimitiveComponentId.h"

namespace Durin
{
	class FRDGBuilder;
	class FPrimitiveSceneInfo;
	struct FGBufferGraphOutput;
	struct FPrimitiveFlagsCompact;
	struct FResolvedStaticMeshView;

	struct FOcclusionViewKey
	{
		std::weak_ptr<FGPUScene> Scene;
		uint64 SceneRevision;
		FRenderResourceGeneration Generation;
		FMatrix View, Projection, ViewProjection;
		ERHIFeatureLevel FeatureLevel;
		FVector2 FadeRange;
		FVector3 Origin;
		std::array<uint32, 4> Viewport;
		uint32 Width = 0, Height = 0;
		ESceneDepthConvention Depth{};
		EViewLODMode LODMode{};
		auto CanReuseResults(const FOcclusionViewKey& Previous) const -> bool;
		auto SameCamera(const FOcclusionViewKey& Other) const -> bool
		{
			return View == Other.View && Origin == Other.Origin && ViewProjection == Other.ViewProjection;
		}
	};

	// One farthest-depth level, with both depth conventions. Each word pair covers an entire 16x16 tile.
	RENDERER_API auto IsOccludedByDepthTiles(const FSceneView& View, const FBox& Bounds,
		uint32 Width, uint32 Height, std::span<const FVector2f> Tiles) -> bool;

	// Tile rectangle in the producing view. A zero stride always yields visible.
	struct FHZBProjectedBounds
	{
		uint32 FirstX, FirstY, LastX, LastY;
		uint32 Stride, Reversed;
		float Nearest;
		auto operator==(const FHZBProjectedBounds&) const -> bool = default;
	};

	struct FHZBBoundsBatch
	{
		FOcclusionViewKey Key;
		std::unordered_map<FPrimitiveComponentId, uint32, FPrimitiveComponentIdHash> TestIndices;
		std::vector<FHZBProjectedBounds> Bounds;
		FBufferRHIRef BoundsBuffer;
		uint32 HistoryHits = 0;
	};

	struct FHZBRange
	{
		struct FTest
		{
			FPrimitiveComponentId Id;
			FHZBProjectedBounds Bounds;
		};
		std::vector<FTest> Tests;
		uint32 HistoryHits = 0;
		bool bUntrustedDepth = false;
	};

	enum class EOcclusionResult : uint8 { Unknown, Visible, Occluded };

	inline constexpr size_t OcclusionSlotCount = 3;

	// Render-thread snapshot. Workers never borrow a mapped RHI pointer.
	struct FHZBOcclusionFrame
	{
		FOcclusionViewKey Key;
		FMatrix WorldToClip;
		std::shared_ptr<const FHZBBoundsBatch> Previous;
		std::array<std::shared_ptr<const FHZBBoundsBatch>, OcclusionSlotCount - 1> Intervening;
		std::vector<uint32> Values;

		RENDERER_API auto Test(const FSceneView& View, const FPrimitiveSceneInfo& Info,
			const FPrimitiveFlagsCompact& Flags, FHZBRange& Range) const -> EOcclusionResult;
		RENDERER_API auto BuildBatch(std::span<const FHZBRange> Ranges) const -> std::shared_ptr<FHZBBoundsBatch>;
	};

	struct FOcclusionFeedback
	{
		std::shared_ptr<const FHZBBoundsBatch> Batch;
		uint64 Frame = 0;
		uint64 Sequence = 0;
		double RenderTime = 0;
		FRHIGPUBufferReadback Readback;
		std::shared_ptr<class FComputePipelineState> ReducePipeline, TestPipeline;
		bool bValid = true;
	};

	class FScene;
	class FHZBOcclusionTester
	{
	public:
		RENDERER_API auto Invalidate() -> void;

		RENDERER_API auto BeginView(const FSceneView& View, const FScene& Scene,
			const FRenderResourceGeneration& Generation, uint32 Width, uint32 Height,
			uint64 Frame, double RealTimeSeconds) -> std::shared_ptr<const FHZBOcclusionFrame>;
		RENDERER_API auto Prepare(FRHICommandListImmediate& Commands, std::shared_ptr<FHZBBoundsBatch> Batch)
			-> std::shared_ptr<FOcclusionFeedback>;
		auto Submit(FRDGBuilder& Graph, const FGBufferGraphOutput& GBuffer, const FResolvedStaticMeshView& Meshes,
			const std::shared_ptr<FOcclusionFeedback>& Feedback) -> void;
	private:
		auto MapResults(FHZBOcclusionFrame& Frame, double Time) -> void;
		std::array<std::shared_ptr<FOcclusionFeedback>, OcclusionSlotCount> Slots;
		uint64 Sequence = 0;
		std::optional<uint64> LastFrame;
		double LastRenderTime = 0;
	};

}
