#include "Renderers/GPUSceneRendering.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "GPUScene.h"
#include "PrimitiveSceneShaderData.h"
#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"

namespace Durin
{
	auto FGPUSceneDynamicContext::UploadInstanceIds(FRDGBuilder& Graph, std::span<const uint32> Ids) -> FRDGBufferRef
	{
		if (Ids.empty() || Ids.size() > UINT32_MAX / sizeof(uint32)) return nullptr;
		const auto Bytes = static_cast<uint32>(Ids.size_bytes());
		const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(Bytes, sizeof(uint32),
			EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::DestinationCopy)}, "GPUScene.InstanceIds");
		InstanceIdUploads.emplace_back(Graph.QueueBufferUpload(Buffer, 0, std::as_bytes(Ids)), Bytes);
		return Buffer;
	}

	FGPUSceneDynamicContext::FGPUSceneDynamicContext(std::shared_ptr<FGPUScene> InGPUScene) : GPUScene(InGPUScene ? InGPUScene : CreateRenderResource<FGPUScene>()), bStandaloneScene(!InGPUScene) {}
	FGPUSceneDynamicContext::~FGPUSceneDynamicContext()
	{
		if (Allocations.empty()) return;
		if (IsInRenderingThread()) for (const auto& Range : Allocations) GPUScene->ReleaseDynamicPrimitiveRange(Range);
		else EnqueueRenderCommand("ReleaseDynamicGPUSceneRanges", [Scene = std::move(GPUScene), Ranges = std::move(Allocations)](FRHICommandListImmediate&) {
			for (const auto& Range : Ranges) Scene->ReleaseDynamicPrimitiveRange(Range);
		});
	}
	auto FGPUSceneDynamicContext::RegisterGraphUse(const FRDGBuilder& Graph) -> bool
	{
		bool bCommitted = true;
		if (PendingUpdate.IsValid())
		{
			bCommitted = GPUScene->CompleteUpdate(Graph, PendingUpdate);
			PendingUpdate = {};
		}
		// Count recorded writes only. RDG may cull an unused direct stream.
		for (const auto& [Pass, Bytes] : InstanceIdUploads)
			if (Graph.GetPassQueueInfo(Pass)) GPUScene->RecordInstanceIdUpload(Bytes);
		InstanceIdUploads.clear();
		return bCommitted;
	}
	auto FGPUSceneDynamicContext::CommitPrimitives(FGPUScenePrimitiveCollection& Results, std::span<const uint32> Counts,
		const FGPUScenePrimitiveCollector& Dynamic, std::vector<uint32>* DirectIds) -> bool
	{
		CheckRenderingThread();
		check(Results.Records.size() == Counts.size());
		if (CollectionState == ECollectionState::Frozen) return false;
		if (std::ranges::none_of(Counts, [](uint32 Count) { return Count != 0; })) return true;
		// Ungrouped draws use one contiguous ID range per primitive.
		uint64 NumIds = DirectIds ? DirectIds->size() : 0;
		if (DirectIds) for (uint32 Count : Counts) NumIds += Count;
		if (NumIds > UINT32_MAX / sizeof(uint32) || !Dynamic.Commit(*this, Results.Records)) return false;

		CollectionState = ECollectionState::Collecting;
		Results.Context = this;
		if (!DirectIds) return true;
		DirectIds->reserve(static_cast<size_t>(NumIds));
		for (size_t Index = 0; Index < Results.Records.size(); ++Index)
		{
			if (!Counts[Index]) continue;
			auto& Result = Results.Records[Index];
			Result.InstanceIdOffset = static_cast<uint32>(DirectIds->size());
			DirectIds->insert(DirectIds->end(), Counts[Index], Result.InstanceId);
		}
		return true;
	}
	auto FGPUSceneDynamicContext::Upload(FRDGBuilder& Graph) -> bool
	{
		CheckRenderingThread();
		if (CollectionState == ECollectionState::Frozen) return false;
		const bool bHasPrimitives = CollectionState == ECollectionState::Collecting;
		CollectionState = ECollectionState::Frozen;
		if (!bHasPrimitives || !GPUScene->IsDirty()) return true;
		PendingUpdate = GPUScene->Update(Graph);
		return PendingUpdate.IsValid();
	}
	auto FGPUSceneResourceParameters::GetRDGParametersMetadata() -> const FRDGParametersMetadata*
	{
		using P = FGPUSceneResourceParameters;
		static const std::array Members{
#define GPU_SCENE_UNIFORM_PARAMETER(Owner, Name, ...) MakeMeshShaderBufferReadMetadata<P, decltype(Name)>(#Name, offsetof(P, Name)),
#include "Material/GPUSceneUniformParameters.inl"
#undef GPU_SCENE_UNIFORM_PARAMETER
			MakeRDGOpaqueMemberMetadata<P, decltype(GPUSceneNumAllocatedPrimitives)>("GPUSceneNumAllocatedPrimitives", offsetof(P, GPUSceneNumAllocatedPrimitives)),
			MakeRDGOpaqueMemberMetadata<P, decltype(GPUSceneNumAllocatedInstances)>("GPUSceneNumAllocatedInstances", offsetof(P, GPUSceneNumAllocatedInstances)),
			MakeRDGOpaqueMemberMetadata<P, decltype(GPUSceneResourceGeneration)>("GPUSceneResourceGeneration", offsetof(P, GPUSceneResourceGeneration))};
		static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FGPUSceneResourceParameters", Members, true, ERHIUniformBufferStaticSlot::Scene);
		return &Metadata;
	}
	auto RegisterGPUSceneBuffer(FRDGBuilder& Graph, const FBufferRHIRef& Buffer) -> FRDGBufferParameter
	{
		if (!Buffer) return {};
		const auto Existing = Graph.FindExternalBuffer(Buffer);
		const auto Name = Existing ? std::string{} : std::format("GPUScene.Read.{}", reinterpret_cast<uintptr_t>(Buffer.GetReference()));
		// Every registration still validates external entrance/final access.
		const auto Handle = Graph.RegisterExternalBuffer(Buffer, Name, ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		return FRDGBufferParameter{Handle, 0, Buffer->GetSize()};
	}

	auto FGPUSceneResourceParameters::Register(FRDGBuilder& Graph, const std::array<FBufferRHIRef, 3>& Buffers,
		uint32 NumPrimitives, uint32 NumInstances, uint64 Generation) -> FGPUSceneResourceParameters
	{
		FGPUSceneResourceParameters Result;
		const auto RegisterSRV = [&](const FBufferRHIRef& Buffer) -> FRDGBufferSRVRef {
			const auto Range = RegisterGPUSceneBuffer(Graph, Buffer);
			return Range.Buffer ? Graph.CreateSRV(Range.Buffer, Range.Offset, Range.Size) : nullptr;
		};
		Result.GPUScenePrimitiveSceneData = RegisterSRV(Buffers[0]);
		Result.GPUSceneInstanceSceneData = RegisterSRV(Buffers[1]);
		Result.GPUSceneInstancePayloadData = RegisterSRV(Buffers[2]);
		Result.GPUSceneNumAllocatedPrimitives = NumPrimitives;
		Result.GPUSceneNumAllocatedInstances = NumInstances;
		Result.GPUSceneResourceGeneration = Generation;
		return Result;
	}

	auto FSceneUniformBuffer::GetBuffer(FRDGBuilder& GraphBuilder)
		-> TRDGUniformBufferRef<FGPUSceneResourceParameters>
	{
		if (Buffer.operator->()) require(GraphBuilder.ContainsUniformBuffer(Buffer.operator->()));
		else if (GPUScene) Buffer = GraphBuilder.CreateUniformBuffer(GPUScene->GetShaderParameters(GraphBuilder));
		return Buffer;
	}
}
