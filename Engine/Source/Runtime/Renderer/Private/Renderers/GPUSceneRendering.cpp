#include "Renderers/GPUSceneRendering.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "GPUScene.h"
#include "PrimitiveSceneShaderData.h"
#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"

namespace Durin
{
	auto FGPUSceneDynamicContext::UploadInstanceIds(FRHICommandListImmediate& Commands, std::span<const uint32> Ids, FRDGBuilder* Graph) -> FBufferRHIRef
	{
		const auto Upload = GPUScene->UploadInstanceIds(Commands, Ids, Graph);
		if (!Upload) return {};
		if (std::ranges::find(InstanceIdUploads, Upload) == InstanceIdUploads.end()) InstanceIdUploads.push_back(Upload);
		return Upload->Buffer;
	}

	auto FGPUSceneDynamicContext::GetInstanceIdsParameter(FRDGBuilder& Graph, const FBufferRHIRef& Buffer) const -> FRDGBufferParameter
	{
		for (const auto& Upload : InstanceIdUploads)
			if (Upload->Buffer == Buffer && FGPUScene::HasPendingInstanceIdUpload(Graph, *Upload))
				return FRDGBufferParameter{Graph.FindExternalBuffer(Buffer), 0, static_cast<uint32>(Upload->Ids.size() * sizeof(uint32))};
		return RegisterGPUSceneBuffer(Graph, Buffer);
	}

	auto FGPUSceneBufferSet::GetShaderParameters() const -> FGPUSceneShaderParameters
	{
		auto Range = [](const FBufferRHIRef& Buffer) -> FRHIStorageBufferRange { return {Buffer, 0, Buffer ? Buffer->GetSize() : 0}; };
		return {Range(SceneData[0]), Range(SceneData[1]), Range(SceneData[2]), Range(InstanceIds)};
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
		if (PendingUpdate)
		{
			bCommitted = GPUScene->CompleteUpdate(Graph, *PendingUpdate);
			PendingUpdate.reset();
		}
		else GPUScene->RegisterGraphUse(Graph);
		for (const auto& Upload : InstanceIdUploads)
		{
			GPUScene->FinishInstanceIdUpload(Graph, Upload);
			if (Graph.GetGPUCompletion()) Upload->LastUse = Graph.GetGPUCompletion();
		}
		return bCommitted;
	}
	auto FGPUScenePrimitiveCollector::Commit(FGPUSceneDynamicContext& Context, std::span<FGPUScenePrimitiveData> Results) const -> bool
	{
		if (Primitives.empty()) return true;
		decltype(Context.DynamicInstances) NewRecords;
		for (const auto& [Index, Record] : Primitives)
			if (!Context.DynamicInstances.contains(Record))
				NewRecords.try_emplace(Record, static_cast<uint32>(NewRecords.size()));

		if (!NewRecords.empty())
		{
			const auto Allocation = Context.GPUScene->AllocateDynamicPrimitiveRange(static_cast<uint32>(NewRecords.size()));
			if (Allocation.Count != NewRecords.size()) return false;
			Context.Allocations.push_back(Allocation);
			for (auto& [Record, Offset] : NewRecords)
			{
				if (!Context.GPUScene->WriteDynamicPrimitive(Allocation, Offset, Record->LocalToWorld, Record->WorldBounds,
					Record->CustomPrimitiveData, Record->CustomInstanceData)) return false;
				Offset += Allocation.InstanceOffset;
			}
			Context.DynamicInstances.merge(NewRecords);
		}
		for (const auto& [Index, Record] : Primitives)
			Results[Index].InstanceId = Context.DynamicInstances.at(Record);
		return true;
	}

	auto FGPUSceneDynamicContext::AppendInstanceIds(std::span<FGPUScenePrimitiveData> Results, std::span<const uint32> Counts,
		const FGPUScenePrimitiveCollector& Dynamic) -> bool
	{
		CheckRenderingThread();
		check(Results.size() == Counts.size());
		uint64 NumIds = InstanceIds.size();
		for (const uint32 Count : Counts) NumIds += Count;
		if (NumIds == InstanceIds.size()) return true;
		if (NumIds > UINT32_MAX / sizeof(uint32) || !Dynamic.Commit(*this, Results)) return false;

		auto Buffers = std::make_shared<FGPUSceneBufferSet>();
		Buffers->DynamicContext = shared_from_this();
		Buffers->bStandaloneScene = bStandaloneScene;
		InstanceIds.reserve(static_cast<size_t>(NumIds));
		for (size_t Index = 0; Index < Results.size(); ++Index)
		{
			if (!Counts[Index]) continue;
			auto& Result = Results[Index];
			Result.Buffers = Buffers;
			Result.InstanceIdOffset = static_cast<uint32>(InstanceIds.size());
			if (Result.InstanceRanges.empty())
				InstanceIds.insert(InstanceIds.end(), Counts[Index], Result.InstanceId);
			else
				for (const auto& Range : Result.InstanceRanges)
					for (uint32 Offset = 0; Offset < Range.NumInstances; ++Offset)
						InstanceIds.push_back(Range.FirstInstance + Offset);
		}
		PendingBufferSets.push_back(Buffers);
		return true;
	}
	auto FGPUSceneDynamicContext::UploadImmediate(FRHICommandListImmediate& Commands, FRDGResourceAllocator& Allocator) -> bool
	{
		if (PendingBufferSets.empty()) return true;
		FRDGBuilder Graph;
		if (!Upload(Graph))
		{
			RegisterGraphUse(Graph);
			return false;
		}
		Graph.Execute(Commands, &Allocator);
		return RegisterGraphUse(Graph);
	}

	auto FGPUSceneDynamicContext::Upload(FRDGBuilder& Graph) -> bool
	{
		CheckRenderingThread();
		if (PendingBufferSets.empty()) return true;
		std::array<FBufferRHIRef, 3> SceneData;
		if (!GPUScene->PrepareDrawBuffers(Graph, SceneData, PendingUpdate)) return false;
		const auto UploadedIds = InstanceIds.empty() ? FBufferRHIRef{} : UploadInstanceIds(FRHICommandListImmediate::Get(), InstanceIds, &Graph);
		if (!InstanceIds.empty() && !UploadedIds) return false;
		for (const auto& Weak : PendingBufferSets) if (const auto Buffers = Weak.lock())
		{
			Buffers->SceneData = SceneData;
			Buffers->InstanceIds = UploadedIds;
		}
		PendingBufferSets.clear();
		InstanceIds.clear();
		return true;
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
		if (!Buffer.operator->() && GPUScene) Buffer = GraphBuilder.CreateUniformBuffer(*GPUScene);
		return Buffer;
	}
}
