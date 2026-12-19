#include "Renderers/SceneOcclusion.h"
#include "Renderers/ComputePass.h"

#include "PrimitiveBounds.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "RDG/RDGBufferTransfer.h"
#include "Renderers/GBufferRendering.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Scene.h"
#include "SceneInfo.h"
#include "Shader/GlobalShader.h"
#include "DynamicRHI.h"
#include "RHICapabilities.h"
#include "PipelineStateCache.h"
#include "RHICommandList.h"

namespace Durin
{
	namespace
	{
		constexpr uint32 TileSize = 16;
		constexpr uint32 MaxExtent = 4096;
		constexpr uint32 MaxCandidates = 4096;
		constexpr double ProbablyVisibleSeconds = 8.0;

		auto TileCount(uint32 Extent) -> uint32 { return (Extent + TileSize - 1) / TileSize; }

		class FHZBReduceDepthCS final : public FGlobalShader
		{
		public:
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(FHZBReduceDepthCS, "SceneOcclusion.Reduce", ERDGPassType::Compute)
				RDG_SHADER_TEXTURE_SRV(SceneDepth, "Texture2D")
				RDG_SHADER_STORAGE_BUFFER(DepthTiles, ERDGUse::Write)
			END_RDG_SHADER_PARAMETER_STRUCT()
			DURIN_DECLARE_GLOBAL_SHADER(FHZBReduceDepthCS, FGlobalShader, "/Engine/SceneOcclusion", EShaderFrequency::Compute, "ReduceDepth");
		};
		DURIN_IMPLEMENT_GLOBAL_SHADER(FHZBReduceDepthCS);
		class FHZBTestBoundsCS final : public FGlobalShader
		{
		public:
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(FHZBTestBoundsCS, "SceneOcclusion.TestBounds", ERDGPassType::Compute)
				RDG_SHADER_STORAGE_BUFFER(TestDepthTiles, ERDGUse::ReadWrite)
				RDG_SHADER_STORAGE_BUFFER(TestBounds, ERDGUse::Read)
				RDG_SHADER_STORAGE_BUFFER(Occluded, ERDGUse::Write)
			END_RDG_SHADER_PARAMETER_STRUCT()
			DURIN_DECLARE_GLOBAL_SHADER(FHZBTestBoundsCS, FGlobalShader, "/Engine/SceneOcclusionBounds", EShaderFrequency::Compute, "TestBoundsMain");
		};
		DURIN_IMPLEMENT_GLOBAL_SHADER(FHZBTestBoundsCS);
		const FGlobalShaderSetRegistration GHZBShaders("Renderer", "SceneOcclusion",
			EShaderRequestEligibility::GameAndEditor, {&FHZBReduceDepthCS::StaticType()});

		const FGlobalShaderSetRegistration GHZBBoundsShaders("Renderer", "SceneOcclusionBounds",
			EShaderRequestEligibility::GameAndEditor, {&FHZBTestBoundsCS::StaticType()});

	}

	auto FOcclusionViewKey::CanReuseResults(const FOcclusionViewKey& Previous) const -> bool
	{
		if (Scene.owner_before(Previous.Scene) || Previous.Scene.owner_before(Scene)
			|| SceneRevision != Previous.SceneRevision || Generation != Previous.Generation
			|| Projection != Previous.Projection || FeatureLevel != Previous.FeatureLevel || FadeRange != Previous.FadeRange
			|| Viewport != Previous.Viewport || Width != Previous.Width || Height != Previous.Height
			|| Depth != Previous.Depth || LODMode != Previous.LODMode) return false;
		if (View == Previous.View) return Origin == Previous.Origin && ViewProjection == Previous.ViewProjection;

		// UE IsLargeCameraMovement, using rows for Durin's column-vector world-to-view convention.
		constexpr double TranslationThreshold = 10000.0;
		constexpr float CosRotationThreshold = 0.70710678f; // 45 degrees
		const auto Delta = Origin - Previous.Origin;
		if (!Math::IsFinite(Delta) || glm::dot(Delta, Delta) > TranslationThreshold * TranslationThreshold) return false;
		for (int Axis = 0; Axis < 3; ++Axis)
		{
			const FVector3 Current(View[0][Axis], View[1][Axis], View[2][Axis]);
			const FVector3 Prior(Previous.View[0][Axis], Previous.View[1][Axis], Previous.View[2][Axis]);
			if (!(glm::dot(Current, Prior) >= CosRotationThreshold)) return false;
		}
		return true;
	}


	static auto ProjectBounds(const FSceneView& View, const FMatrix& Matrix, const FBox& Bounds, uint32 Width, uint32 Height) -> FHZBProjectedBounds
	{
		if (!Width || !Height || Width > MaxExtent || Height > MaxExtent || !View.ViewRect.Width || !View.ViewRect.Height
			|| uint64(View.ViewRect.X) + View.ViewRect.Width > Width || uint64(View.ViewRect.Y) + View.ViewRect.Height > Height
			|| !Bounds.bIsValid
			|| !Math::IsFinite(Bounds.Min) || !Math::IsFinite(Bounds.Max) || glm::any(glm::greaterThan(Bounds.Min, Bounds.Max))) return {};
		const bool bReversed = View.DepthConvention == ESceneDepthConvention::ReversedZ;
		FVector2 Min(1.0), Max(-1.0);
		double Nearest = bReversed ? 0.0 : 1.0;
		for (uint32 Corner = 0; Corner < 8; ++Corner)
		{
			const FVector4 Position(FVector3(Corner & 1 ? Bounds.Max.x : Bounds.Min.x,
				Corner & 2 ? Bounds.Max.y : Bounds.Min.y, Corner & 4 ? Bounds.Max.z : Bounds.Min.z) - View.ViewLocation, 1.0);
			const FVector4 Clip = Matrix * Position;
			if (!Math::IsFinite(Clip) || Clip.w <= 1.e-5) return {};
			// Reject ill-conditioned projections before using a finite pixel/depth guard band.
			const FVector4 Magnitudes = glm::abs(Matrix[0] * Position.x) + glm::abs(Matrix[1] * Position.y)
				+ glm::abs(Matrix[2] * Position.z) + glm::abs(Matrix[3]);
			if (glm::any(glm::greaterThan(Magnitudes, FVector4(16.0 * Clip.w)))) return {};
			const FVector3 Ndc = FVector3(Clip) / Clip.w;
			if (std::abs(Ndc.x) >= 1 || std::abs(Ndc.y) >= 1 || Ndc.z <= 0 || Ndc.z >= 1) return {};
			Min = glm::min(Min, FVector2(Ndc));
			Max = glm::max(Max, FVector2(Ndc));
			Nearest = bReversed ? std::max(Nearest, Ndc.z) : std::min(Nearest, Ndc.z);
		}
		const FVector2 Extent(View.ViewRect.Width, View.ViewRect.Height), Origin(View.ViewRect.X, View.ViewRect.Y);
		const auto First = glm::floor(Origin + (Min * 0.5 + 0.5) * Extent) - 1.0;
		const auto Last = glm::ceil(Origin + (Max * 0.5 + 0.5) * Extent) + 1.0;
		if (glm::any(glm::lessThan(First, Origin)) || glm::any(glm::greaterThanEqual(Last, Origin + Extent))) return {};
		return {uint32(First.x) / TileSize, uint32(First.y) / TileSize, uint32(Last.x) / TileSize,
			uint32(Last.y) / TileSize, TileCount(Width), uint32(bReversed), std::nextafter(float(Nearest), bReversed ? 1.f : 0.f)};
	}


	auto IsOccludedByDepthTiles(const FSceneView& View, const FBox& Bounds, uint32 Width, uint32 Height,
		std::span<const FVector2f> Tiles) -> bool
	{
		const auto B = ProjectBounds(View, View.GetTranslatedWorldToClip(), Bounds, Width, Height);
		if (!B.Stride || Tiles.size() != size_t(B.Stride) * TileCount(Height)) return false;
		for (uint32 Y = B.FirstY; Y <= B.LastY; ++Y)
			for (uint32 X = B.FirstX; X <= B.LastX; ++X)
			{
				const auto Z = Tiles[size_t(Y) * TileCount(Width) + X];
				if (!std::isfinite(Z.x) || !std::isfinite(Z.y) || Z.x < 0 || Z.y > 1 || Z.x > Z.y
					|| (B.Reversed ? B.Nearest >= Z.x - 1.e-4f : B.Nearest <= Z.y + 1.e-4f)) return false;
			}
		return true;
	}

	auto FHZBOcclusionTester::Invalidate() -> void
	{
		LastFrame.reset();
		for (auto& Slot : Slots)
		{
			if (!Slot) continue;
			if (Slot->Readback.IsInFlight()) Slot->bValid = false;
			else Slot.reset();
		}
	}

	auto FHZBOcclusionTester::MapResults(FHZBOcclusionFrame& Frame, double Time) -> void
	{
		// Only cross pending copies for an unchanged camera and uninterrupted view submissions.
		for (size_t Age = 0; Age < Slots.size() && Age < Sequence; ++Age)
		{
			const auto Slot = std::ranges::find_if(Slots, [&](const auto& Feedback) {
				return Feedback && Feedback->bValid && Feedback->Sequence == Sequence - Age;
			});
			if (Slot == Slots.end() || Time - (*Slot)->RenderTime > ProbablyVisibleSeconds) return;
			const auto& Batch = (*Slot)->Batch;
			if (!Frame.Key.CanReuseResults(Batch->Key))
			{
				if (!Age) Invalidate();
				return;
			}
			auto& Readback = (*Slot)->Readback;
			if (Readback.IsReady())
			{
				if (Age && !Frame.Key.SameCamera(Batch->Key)) return;
				const uint32 Bytes = uint32(Batch->Bounds.size()) * sizeof(uint32);
				if (Readback.GetDataSize() != Bytes) return;
				Frame.Values.resize(Batch->Bounds.size());
				if (const auto* Values = static_cast<const uint32*>(Readback.Lock(Bytes)))
				{
					std::copy_n(Values, Frame.Values.size(), Frame.Values.begin());
					Readback.Unlock();
					Frame.Previous = Batch;
				}
				return;
			}
			if (Age == Frame.Intervening.size() || !Readback.IsInFlight() || !Frame.Key.SameCamera(Batch->Key)) return;
			Frame.Intervening[Age] = Batch;
		}
	}

	auto FHZBOcclusionTester::BeginView(const FSceneView& View, const FScene& Scene,
		const FRenderResourceGeneration& Generation, uint32 Width, uint32 Height, uint64 Frame, double RealTimeSeconds)
		-> std::shared_ptr<const FHZBOcclusionFrame>
	{
		if (!Width || !Height || Width > MaxExtent || Height > MaxExtent
			|| View.Settings.Mode.RenderMode != ERenderMode::Lit || View.Settings.Mode.RasterMode != ERasterMode::Solid
			|| View.Settings.Mode.VisibilityMode != EViewVisibilityMode::Normal) { Invalidate(); return {}; }
		if (View.bDiscardHistory || (LastFrame && (Frame <= *LastFrame || RealTimeSeconds < LastRenderTime - 0.0001
			|| RealTimeSeconds - LastRenderTime > ProbablyVisibleSeconds))) Invalidate();
		auto Snapshot = std::make_shared<FHZBOcclusionFrame>();
		Snapshot->WorldToClip = View.GetTranslatedWorldToClip();
		Snapshot->Key = {Scene.GPUScene, Scene.GetOcclusionRevision_RenderThread(), Generation, View.ViewMatrix,
			View.ProjectionMatrix, View.ViewProjectionMatrix, View.FeatureLevel, {View.ViewFadeStart, View.ViewRenderDistance},
			View.ViewLocation, {View.ViewRect.X, View.ViewRect.Y, View.ViewRect.Width, View.ViewRect.Height},
			Width, Height, View.DepthConvention, View.Settings.Mode.LODMode};
		if (LastFrame) MapResults(*Snapshot, RealTimeSeconds);
		++Sequence;
		LastRenderTime = RealTimeSeconds;
		LastFrame = Frame;
		return Snapshot;
	}

	auto FHZBOcclusionFrame::Test(const FSceneView& View, const FPrimitiveSceneInfo& Info,
		const FPrimitiveFlagsCompact& Flags, FHZBRange& Range) const -> EOcclusionResult
	{
		if (!Flags.bRenderInMainPass) return EOcclusionResult::Unknown;
		// Even untested geometry beyond the query budget can affect shared depth.
		if (!Flags.bHasStableDepth) Range.bUntrustedDepth = true;
		const auto Id = Info.GetId();
		if (Range.bUntrustedDepth || !Flags.bCanBeOccluded || !Id.IsValid() || Range.Tests.size() >= MaxCandidates)
			return EOcclusionResult::Unknown;

		uint32 Index = INDEX_NONE_U32;
		if (Previous)
			if (const auto Found = Previous->TestIndices.find(Id); Found != Previous->TestIndices.end())
				Index = Found->second;
		const bool bMatch = Index != INDEX_NONE_U32;
		const auto Bounds = bMatch && Key.SameCamera(Previous->Key)
			? Previous->Bounds[Index] : ProjectBounds(View, WorldToClip, Info.GetOcclusionBounds(), Key.Width, Key.Height);
		Range.Tests.push_back({Id, Bounds});
		if (!bMatch || !Bounds.Stride || !Previous->Bounds[Index].Stride) return EOcclusionResult::Unknown;
		for (const auto& Pending : Intervening)
		{
			if (!Pending) break;
			if (!Pending->TestIndices.contains(Id)) return EOcclusionResult::Unknown;
		}
		if (Values[Index] > 1) return EOcclusionResult::Unknown;
		++Range.HistoryHits;
		return Values[Index] == 1 ? EOcclusionResult::Occluded : EOcclusionResult::Visible;
	}

	auto FHZBOcclusionFrame::BuildBatch(std::span<const FHZBRange> Ranges) const -> std::shared_ptr<FHZBBoundsBatch>
	{
		size_t Count = 0;
		for (const auto& Range : Ranges)
		{
			if (Range.bUntrustedDepth) return {};
			Count = std::min<size_t>(MaxCandidates, Count + Range.Tests.size());
		}
		if (!Count) return {};
		auto Batch = std::make_shared<FHZBBoundsBatch>();
		Batch->Key = Key;
		for (const auto& Range : Ranges) Batch->HistoryHits += Range.HistoryHits;
		Batch->Bounds.reserve(Count);
		Batch->TestIndices.reserve(Count);
		for (const auto& Range : Ranges)
			for (const auto& Test : Range.Tests)
			{
				if (Batch->Bounds.size() == Count) break;
				if (!Batch->TestIndices.emplace(Test.Id, uint32(Batch->Bounds.size())).second) return {};
				Batch->Bounds.push_back(Test.Bounds);
			}
		// Identical projection data needs no upload, regardless of component identity.
		if (Previous && Previous->Bounds == Batch->Bounds) Batch->BoundsBuffer = Previous->BoundsBuffer;
		return Batch;
	}

	auto FHZBOcclusionTester::Prepare(FRHICommandListImmediate& Commands, std::shared_ptr<FHZBBoundsBatch> Batch)
		-> std::shared_ptr<FOcclusionFeedback>
	{
		if (!Batch || !LastFrame) return {};
		auto* Oldest = &Slots.front();
		for (auto& Slot : Slots)
		{
			if (!Slot) { Oldest = &Slot; break; }
			if (!Slot->Readback.IsInFlight() && (Slot->Frame < (*Oldest)->Frame || (*Oldest)->Readback.IsInFlight())) Oldest = &Slot;
		}
		if (*Oldest && (*Oldest)->Readback.IsInFlight()) return {};
		if (!Batch->BoundsBuffer)
		{
			auto Desc = FRHIBufferCreateDesc::Create("Scene.Occlusion.Bounds", uint32(Batch->Bounds.size() * sizeof(FHZBProjectedBounds)),
				sizeof(FHZBProjectedBounds), EBufferUsageFlags::StructuredBuffer);
			Desc.InitialData = {Batch->Bounds.data(), Desc.Size};
			Batch->BoundsBuffer = GDynamicRHI->RHICreateBuffer(Commands, Desc);
			if (!Batch->BoundsBuffer) return {};
		}
		auto Feedback = std::make_shared<FOcclusionFeedback>();
		Feedback->Batch = std::move(Batch);
		Feedback->Frame = *LastFrame;
		Feedback->Sequence = Sequence;
		Feedback->RenderTime = LastRenderTime;
		*Oldest = Feedback;
		return Feedback;
	}

	auto FHZBOcclusionTester::Submit(FRDGBuilder& Graph, const FGBufferGraphOutput& GBuffer, const FResolvedStaticMeshView& Meshes,
		const std::shared_ptr<FOcclusionFeedback>& Feedback) -> void
	{
		if (!Feedback || !GBuffer.Textures || !GBuffer.bHasDrawCommands) return;
		const auto X = TileCount(Feedback->Batch->Key.Width), Y = TileCount(Feedback->Batch->Key.Height);
		const uint32 Bytes = X * Y * sizeof(FVector2f);
		const auto* Caps = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
		if (!Caps || Caps->MaxComputeWorkGroupCount[0] < X || Caps->MaxComputeWorkGroupCount[1] < Y || Caps->MaxStorageBufferRange < Bytes) return;
		const auto Shader = GetGlobalShaderMap().GetShader<FHZBReduceDepthCS>();
		auto* RHIShader = Shader.GetRHIShader(false);
		if (!RHIShader) return;
		FComputePipelineStateInitializer Init;
		Init.ComputeShader = RHIShader; Init.PipelineLayout = Shader.GetPipelineLayout();
		auto& Pipeline = Feedback->ReducePipeline;
		Pipeline = PipelineStateCache::PrecacheComputePipelineState(Init, "SceneOcclusion");
		if (!Pipeline || Pipeline->GetState() != ERHIPipelineState::Ready) return;
		const auto TestShader = GetGlobalShaderMap().GetShader<FHZBTestBoundsCS>();
		FComputePipelineStateInitializer TestInit;
		TestInit.ComputeShader = TestShader.GetRHIShader(false);
		if (!TestInit.ComputeShader) return;
		TestInit.PipelineLayout = TestShader.GetPipelineLayout();
		auto& TestPipeline = Feedback->TestPipeline;
		TestPipeline = PipelineStateCache::PrecacheComputePipelineState(TestInit, "SceneOcclusion.TestBounds");
		if (!TestPipeline || TestPipeline->GetState() != ERHIPipelineState::Ready) return;
		static_assert(sizeof(FHZBProjectedBounds) == 7 * sizeof(uint32));
		const uint32 Count = uint32(Feedback->Batch->Bounds.size());
		const uint32 BoundsBytes = Count * sizeof(FHZBProjectedBounds);
		const uint32 ResultBytes = Count * sizeof(uint32);
		if (Count > Caps->MaxComputeWorkGroupCount[0] || BoundsBytes > Caps->MaxStorageBufferRange) return;
		const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(Bytes, sizeof(FVector2f),
			EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess)}, "Scene.Occlusion.DepthTiles");
		auto Reduce = Graph.AllocParameters<FHZBReduceDepthCS::FParameters>();
		Reduce->SceneDepth = Graph.CreateSRV(GBuffer.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1});
		Reduce->DepthTiles = Graph.CreateUAV(Buffer, 0, Bytes);
		RendererPrivate::AddComputePass(Graph, "Scene.Occlusion.Reduce", Reduce,
			Shader, Pipeline, {X, Y, 1});
		const auto Bounds = Graph.RegisterExternalBuffer(Feedback->Batch->BoundsBuffer, "Scene.Occlusion.Bounds",
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto Results = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(ResultBytes, sizeof(uint32),
			EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::SourceCopy)}, "Scene.Occlusion.Results");
		auto Test = Graph.AllocParameters<FHZBTestBoundsCS::FParameters>();
		Test->TestDepthTiles = Graph.CreateUAV(Buffer, 0, Bytes);
		Test->TestBounds = Graph.CreateSRV(Bounds, 0, BoundsBytes);
		Test->Occluded = Graph.CreateUAV(Results, 0, ResultBytes);
		RendererPrivate::AddComputePass(Graph, "Scene.Occlusion.TestBounds", Test,
			TestShader, TestPipeline, {Count, 1, 1});
		using P = FRDGBufferReadbackParameters;
		auto Copy = Graph.AllocParameters<P>();
		Copy->Source = RDGCopySource({Results, 0, ResultBytes});
		const auto Pass = Graph.AddPass(RDG_EVENT_NAME("Scene.Occlusion.Readback"), ERDGPassType::Copy, Copy,
			[Feedback, &Meshes, &Graph](FRHICommandListImmediate& Commands, const P& Params) {
				if (Meshes.CanPublishGBufferFeedback(Graph) && !Meshes.Observations.ResourcePreparationRejectedDraws)
					EnqueueRDGBufferReadback(Commands, Params.Source, Feedback->Readback);
			});
		Graph.MarkPassRoot(Pass, "Persistent view occlusion feedback");
		Graph.AddDispatchHint(Pass);
	}
}
