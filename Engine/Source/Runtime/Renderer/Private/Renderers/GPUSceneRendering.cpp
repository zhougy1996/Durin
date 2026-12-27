#include "SceneInfo.h"
#include "Scene.h"
#include "Renderers/GPUSceneRendering.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "GPUScene.h"
#include "PrimitiveSceneShaderData.h"
#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"

namespace Durin
{
	auto FGPUSceneView::MatchesSubmission(const FGPUSceneDynamicContext& Expected) const -> bool
	{
		return Context == &Expected && PersistentRevision == Expected.GetGPUScene().GetPersistentRevision();
	}

	auto FGPUSceneView::Bind(FGPUSceneDynamicContext& Submission, uint64 Revision, size_t NumDynamic) -> bool
	{
		CheckRenderingThread();
		using EState = FGPUSceneDynamicContext::ECollectionState;
		auto& Scene = Submission.GetGPUScene();
		const auto Current = Scene.GetPersistentRevision();
		if (Context || Submission.CollectionState == EState::Frozen || Submission.PendingInstances || NumDynamic > UINT32_MAX
			|| (Revision && Revision != Current) || (Submission.BoundRevision && Submission.BoundRevision != Current))
			return false;

		if (NumDynamic)
		{
			auto& Range = Submission.Allocations.emplace_back();
			Range = Scene.AllocateDynamicPrimitiveRange(static_cast<uint32>(NumDynamic));
			FirstDynamicInstance = Range.InstanceOffset;
			Submission.PendingInstances = Range.Count;
		}
		Submission.CollectionState = EState::Collecting;
		Submission.BoundRevision = PersistentRevision = Current;
		Context = &Submission;
		return true;
	}

	auto FGPUSceneView::WriteDynamicPrimitive(const FDynamicMeshBatch& Batch) -> FGPUScenePrimitiveData
	{
		CheckRenderingThread();
		if (!Context || !Context->PendingInstances) return {};
		const auto& Range = Context->Allocations.back();
		if (FirstDynamicInstance != Range.InstanceOffset || NumDynamicInstances != Range.Count - Context->PendingInstances) return {};
		auto& Scene = Context->GetGPUScene();
		if (Batch.bFetchInstanceCountFromScene || Batch.InstanceRuns
			|| !Scene.WriteDynamicPrimitive(Range, NumDynamicInstances, Batch.LocalToWorld, Batch.WorldBounds,
			Batch.CustomPrimitiveData, Batch.CustomInstanceData))
		{
			Scene.ReleaseDynamicPrimitiveRange(Range);
			Context->Allocations.pop_back();
			Context->PendingInstances = 0;
			*this = {};
			return {};
		}
		--Context->PendingInstances;
		return {.InstanceId = FirstDynamicInstance + NumDynamicInstances++, .bSceneRow = Batch.InstanceSceneDataId.IsValid()};
	}

	auto FGPUSceneDynamicContext::UploadInstanceIds(FRDGBuilder& Graph, std::span<const uint32> Ids) -> FRDGBufferRef
	{
		if (Ids.empty() || Ids.size() > UINT32_MAX / sizeof(uint32)) return nullptr;
		const auto Bytes = static_cast<uint32>(Ids.size_bytes());
		const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(Bytes, sizeof(uint32),
			EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::DestinationCopy)}, "GPUScene.InstanceIds");
		TrackInstanceIdUpload(Graph.QueueBufferUpload(Buffer, 0, std::as_bytes(Ids)), Bytes, true);
		return Buffer;
	}

	FGPUSceneDynamicContext::FGPUSceneDynamicContext(std::shared_ptr<FGPUScene> InGPUScene) : GPUScene(InGPUScene ? InGPUScene : CreateRenderResource<FGPUScene>()) {}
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
		for (const auto& [Pass, Bytes, CreatesBuffer] : InstanceIdUploads)
			if (Graph.GetPassQueueInfo(Pass)) GPUScene->RecordInstanceIdUpload(Bytes, CreatesBuffer);
		InstanceIdUploads.clear();
		return bCommitted;
	}
	auto FGPUSceneDynamicContext::Upload(FRDGBuilder& Graph) -> bool
	{
		CheckRenderingThread();
		if (PendingInstances || CollectionState == ECollectionState::Frozen || (BoundRevision && BoundRevision != GPUScene->GetPersistentRevision())) return false;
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
			return Range.GetBuffer() ? Graph.CreateSRV(Range) : nullptr;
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

namespace Durin
{
	auto FGPUSceneView::GetPersistentInstance(const FPrimitiveSceneInfo& Info, const FMeshBatch& Mesh) const
		-> FResolvedSceneInstance
	{
		using E = EInstanceSelectionError;
		if (!Context || !MatchesSubmission(*Context) || !Info.GetScene() || Info.GetScene()->GPUScene.get() != &Context->GetGPUScene())
			return std::unexpected(E::Stale);
		if ((Mesh.InstanceSceneDataId.IsValid() && (Mesh.bFetchInstanceCountFromScene || Mesh.InstanceRuns))
			|| (Mesh.bFetchInstanceCountFromScene && (Mesh.InstanceRuns || (Mesh.Winding != 1 && Mesh.Winding != -1))))
			return std::unexpected(E::InvalidAddress);
		if (!Info.NumInstanceSceneDataEntries) return std::unexpected(E::Empty);
		if (Mesh.bFetchInstanceCountFromScene)
		{
			if (!Info.GetInstanceRangeCount(Mesh.Winding)) return std::unexpected(E::Empty);
			if (Info.InstanceGroups)
			{
				const auto& Group = (*Info.InstanceGroups)[Mesh.Winding < 0];
				return FGPUScenePrimitiveData{Info.InstanceSceneDataOffset, Info.NumInstanceSceneDataEntries, {Info.InstanceGroups, &Group}};
			}
			return FGPUScenePrimitiveData{Info.InstanceSceneDataOffset, Info.NumInstanceSceneDataEntries};
		}
		if (Mesh.InstanceRuns)
		{
			// Published runs already exclude inactive rows and fit this primitive.
			if (Info.InstanceGroups && std::ranges::any_of(*Info.InstanceGroups, [&](const auto& Group) {
				return &Group == Mesh.InstanceRuns.get() && Group.NumInstances;
			})) return FGPUScenePrimitiveData{Info.InstanceSceneDataOffset, Info.NumInstanceSceneDataEntries, Mesh.InstanceRuns};
			if (Info.bHasInactiveInstances) return std::unexpected(E::InvalidAddress);
			uint64 Count = 0;
			for (const auto& Page : Mesh.InstanceRuns->Pages)
			{
				for (const auto& Run : Page.GetRuns(Mesh.InstanceRuns->Sign))
				{
					if (Run.LastRelativeInstance < Run.FirstRelativeInstance || Run.LastRelativeInstance >= Info.NumInstanceSceneDataEntries)
						return std::unexpected(E::InvalidAddress);
					Count += Run.GetNumInstances();
				}
			}
			if (!Count || Count != Mesh.InstanceRuns->NumInstances) return std::unexpected(E::InvalidAddress);
			return FGPUScenePrimitiveData{Info.InstanceSceneDataOffset, Info.NumInstanceSceneDataEntries, Mesh.InstanceRuns};
		}
		// Dynamic allocation can relocate the instance array while gather workers
		// run. Resolve and test the persistent row together on the render thread.
		const auto& GPUScene = Context->GetGPUScene();
		const auto Id = Mesh.InstanceSceneDataId.IsValid()
			? GPUScene.FindInstanceId(Info.GetPersistentIndex(), Mesh.InstanceSceneDataId).value_or(INDEX_NONE_U32)
			: Info.InstanceSceneDataOffset;
		if (Id == INDEX_NONE_U32) return std::unexpected(E::InvalidAddress);
		if (Info.bHasInactiveInstances && !GPUScene.GetInstanceSceneData()[Id].IsActive()) return std::unexpected(E::Empty);
		return FGPUScenePrimitiveData{.InstanceId = Id, .bSceneRow = Mesh.InstanceSceneDataId.IsValid()};
	}

}
