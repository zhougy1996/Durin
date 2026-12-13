#include "GPUScene.h"
#include "RHITransition.h"
#include "Rendering/InstancedStaticMeshRenderData.h"
#include "Renderers/GPUSceneRendering.h"
#include "SceneInfo.h"
#include "Rendering/PrimitiveSceneProxy.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "DynamicRHI.h"

namespace Durin
{
	struct FGPUSceneUpdate
	{
		const FRDGBuilder* Graph = nullptr;
		FBufferRHIRef Primitive, Instance, Payload;
		FGPUSceneResourceParameters Parameters;
		uint64 ResourceGeneration = 0;
		bool bRebuilt = false;
		bool bCompleted = false;
	};

	namespace
	{
		struct FGPUSceneUpdateLifetime
		{
			std::shared_ptr<FGPUSceneUpdate> Update;
			~FGPUSceneUpdateLifetime()
			{
				Update->bCompleted = true;
				Update->Graph = nullptr;
			}
		};
	}

	struct FGPUSceneInstanceIdBuffer::FUploadLifetime
	{
		std::shared_ptr<FGPUSceneInstanceIdBuffer> Upload;
		const FRDGBuilder& Graph;
		~FUploadLifetime()
		{
			if (Upload->UploadGraph == &Graph) Upload->UploadGraph = nullptr;
		}
	};

	struct FGPUScene::FState
	{
		// Membership bits deduplicate writes; the sparse list is the only work
		// visited during patch construction and successful transaction retirement.
		struct FDirtyRecords
		{
			std::vector<bool> Membership;
			std::vector<uint32> Indices;
			auto Mark(uint32 Index) -> void
			{
				if (Membership[Index]) return;
				Membership[Index] = true;
				Indices.push_back(Index);
			}
			auto Resize(size_t Count) -> void
			{
				const auto Previous = Membership.size();
				Membership.resize(Count, false);
				for (size_t Index = Previous; Index < Count; ++Index) Mark(static_cast<uint32>(Index));
			}
			auto Clear() -> void
			{
				for (uint32 Index : Indices) Membership[Index] = false;
				Indices.clear();
			}
			auto MarkAll() -> void
			{
				for (uint32 Index = 0; Index < Membership.size(); ++Index) Mark(Index);
			}
			auto IsDirty() const -> bool { return !Indices.empty(); }
		};
		struct FEntry
		{
			FPrimitiveSceneInfo* Info = nullptr;
			uint64 Generation = 0;
			uint8 DirtyState = 0;
			std::vector<uint32> InstanceIds;
		};
		struct FRetiredRange
		{
			uint32 Offset = 0, Count = 0;
			FRHIGPUSyncPointRef Completion;
		};
		std::vector<FEntry> Entries;
		std::vector<FPrimitiveSceneShaderData> Primitives;
		std::vector<FInstanceSceneShaderData> Instances;
		std::vector<FPrimitiveCustomData> Payload;
		FDirtyRecords PrimitiveDirty, InstanceDirty, PayloadDirty;
		std::vector<FGPUScenePrimitiveHandle> PrimitivesToUpdate, PrimitiveUpdateScratch;
		std::vector<FRetiredRange> FreePrimitives, FreeInstances;
		FBufferRHIRef PrimitiveBuffer, InstanceBuffer, PayloadBuffer;
		uint32 CommittedNumPrimitives = 0, CommittedNumInstances = 0;
		FRHIGPUSyncPointRef LastUse;
		std::weak_ptr<FGPUSceneUpdate> Pending;
		uint64 Revision = 0, ResourceGeneration = 1;
		std::unordered_map<uint64, FGPUSceneDynamicAllocation> DynamicAllocations;
		std::vector<FGPUSceneDynamicAllocation> PendingDynamicReleases;
		std::vector<std::shared_ptr<FGPUSceneInstanceIdBuffer>> InstanceIdBuffers;
        FGPUSceneStatistics Statistics;

		auto RequireNoPendingUpdate() const -> void
		{
			const auto Active = Pending.lock();
			requiref(!Active || Active->bCompleted, "GPUScene mutation must follow graph completion or abandonment.");
		}
		static auto TakeRange(std::vector<FRetiredRange>& Free, uint32 Count) -> std::optional<uint32>
		{
			// Only completed ranges can coalesce; never lose an in-flight prerequisite.
			for (auto& Range : Free) if (Range.Completion.IsComplete()) Range.Completion = {};
			std::ranges::sort(Free, {}, &FRetiredRange::Offset);
			for (size_t Index = 1; Index < Free.size();)
			{
				auto& Previous = Free[Index - 1];
				const auto& Current = Free[Index];
				if (!Previous.Completion && !Current.Completion && Previous.Offset + Previous.Count == Current.Offset)
				{ Previous.Count += Current.Count; Free.erase(Free.begin() + Index); }
				else ++Index;
			}
			for (auto It = Free.begin(); It != Free.end(); ++It)
				if (It->Count >= Count && (!It->Completion || It->Completion.IsComplete()))
				{
					const uint32 Result = It->Offset;
					It->Offset += Count; It->Count -= Count;
					if (It->Count == 0) Free.erase(It);
					return Result;
				}
			return {};
		}
		template<typename T> static auto Store(std::vector<T>& Values, FDirtyRecords& Dirty, uint32 Index, const T& Value) -> void
		{
			if (std::ranges::equal(std::as_bytes(std::span(&Values[Index], 1)), std::as_bytes(std::span(&Value, 1)))) return;
			Values[Index] = Value; Dirty.Mark(Index);
		}
		auto RetireDynamic(const FGPUSceneDynamicAllocation& Allocation) -> void
		{
			const auto Found = DynamicAllocations.find(Allocation.Id); require(Found != DynamicAllocations.end());
			const auto Range = Found->second;
			FreePrimitives.push_back({Range.PrimitiveOffset, Range.Count, LastUse});
			FreeInstances.push_back({Range.InstanceOffset, Range.Count, LastUse});
			DynamicAllocations.erase(Found);
		}
		auto DrainDynamicReleases() -> void
		{
			for (const auto& Range : PendingDynamicReleases) RetireDynamic(Range);
			PendingDynamicReleases.clear();
		}
		auto RetireInstances(FPrimitiveSceneInfo& Info) -> void
		{
			if (Info.NumInstanceSceneDataEntries == 0) return;
			FreeInstances.push_back({Info.InstanceSceneDataOffset, Info.NumInstanceSceneDataEntries, LastUse});
			for (uint32 Index = Info.InstanceSceneDataOffset; Index < Info.InstanceSceneDataOffset + Info.NumInstanceSceneDataEntries; ++Index)
			{
				Store(Instances, InstanceDirty, Index, FInstanceSceneShaderData{});
				Store(Payload, PayloadDirty, Index, FPrimitiveCustomData{});
			}
			Info.InstanceSceneDataOffset = INDEX_NONE_U32;
			Info.NumInstanceSceneDataEntries = 0;
		}
		auto Refresh(FPrimitiveSceneInfo& Info, uint8 Dirty) -> void
		{
			const uint32 PrimitiveIndex = Info.GetPersistentIndex().Index;
			auto RefreshPrimitive = [&] {
				const auto Primitive = FPrimitiveUniformShaderParametersBuilder().LocalToWorld(Info.GetProxy().GetLocalToWorld())
					.WorldBounds(Info.GetWorldBounds()).CustomPrimitiveData(Info.GetProxy().GetCustomPrimitiveData())
					.InstanceSceneData(Info.InstanceSceneDataOffset, Info.NumInstanceSceneDataEntries).Build();
				Store(Primitives, PrimitiveDirty, PrimitiveIndex, Primitive.value_or(FPrimitiveSceneShaderData{}));
			};
			if (Dirty == static_cast<uint8>(EGPUSceneDirtyState::PrimitiveCustomData)) { RefreshPrimitive(); return; }
			const auto Source = Info.GetProxy().GetInstanceSceneDataBuffers();
			std::vector<FInstanceSceneDataBuffers::FInstance> Default;
			if (!Source) Default.push_back({{}, FMatrix(1.0), Info.GetLocalBounds(), Info.GetProxy().GetDefaultInstanceCustomData()});
			auto Sorted = Source ? Source->Instances : std::move(Default);
			std::ranges::sort(Sorted, {}, [](const auto& Item) { return Item.Id.Id; });
			if (Source && (Sorted.size() > MaximumStaticMeshRenderInstances
				|| std::ranges::any_of(Sorted, [](const auto& Item) { return !Item.Id.IsValid() || !Item.CustomData.IsValid(); })
				|| std::ranges::adjacent_find(Sorted, {}, [](const auto& Item) { return Item.Id.Id; }) != Sorted.end())) Sorted.clear();
			const uint32 Count = static_cast<uint32>(Sorted.size());
			auto& SourceIds = Entries[PrimitiveIndex].InstanceIds;
			SourceIds.clear();
			for (const auto& Item : Sorted) SourceIds.push_back(Item.Id.Id);
			if (Count != Info.NumInstanceSceneDataEntries)
			{
				RetireInstances(Info);
				if (Count != 0)
				{
					const uint32 Offset = TakeRange(FreeInstances, Count).value_or(static_cast<uint32>(Instances.size()));
					require(uint64(Offset) + Count <= UINT32_MAX / sizeof(FInstanceSceneShaderData));
					if (Offset == Instances.size())
					{
						Instances.resize(size_t(Offset) + Count); Payload.resize(Instances.size());
						InstanceDirty.Resize(Instances.size()); PayloadDirty.Resize(Instances.size());
					}
					Info.InstanceSceneDataOffset = Offset;
					Info.NumInstanceSceneDataEntries = Count;
				}
			}
			RefreshPrimitive();
			for (uint32 RelativeId = 0; RelativeId < Count; ++RelativeId)
			{
				const auto& Item = Sorted[RelativeId];
				const uint32 Index = Info.InstanceSceneDataOffset + RelativeId;
				const uint32 PayloadOffset = Index * (PrimitiveCustomDataFloatCount / 4);
				FInstanceSceneShaderData Packed;
				if (Source)
				{
					const auto Transform = Info.GetProxy().GetLocalToWorld() * Item.LocalToPrimitive;
					Packed.Build(PrimitiveIndex, RelativeId, PayloadOffset, Item.Id,
						Transform, TransformPrimitiveBounds(Item.LocalBounds, Transform));
				}
				else
					Packed = FInstanceSceneShaderData::FromPrimitive(Primitives[PrimitiveIndex], PrimitiveIndex, PayloadOffset);
				Store(Instances, InstanceDirty, Index, Packed);
				Store(Payload, PayloadDirty, Index, Item.CustomData);
			}
		}
	};

	FGPUScene::FGPUScene() : State(std::make_unique<FState>()) {}
	FGPUScene::~FGPUScene() = default;

	auto FGPUScene::AllocateDynamicPrimitiveRange(uint32 Count) -> FGPUSceneDynamicAllocation
	{
		CheckRenderingThread(); State->RequireNoPendingUpdate(); State->DrainDynamicReleases();
		if (Count == 0) return {};
		FGPUSceneDynamicAllocation Result;
		static std::atomic<uint64> NextAllocation{1};
		Result.Id = NextAllocation.fetch_add(1, std::memory_order_relaxed); require(Result.Id != 0);
		Result.Count = Count;
		Result.PrimitiveOffset = FState::TakeRange(State->FreePrimitives, Count).value_or(static_cast<uint32>(State->Primitives.size()));
		Result.InstanceOffset = FState::TakeRange(State->FreeInstances, Count).value_or(static_cast<uint32>(State->Instances.size()));
		require(uint64(Result.PrimitiveOffset) + Count <= UINT32_MAX / sizeof(FPrimitiveSceneShaderData));
		require(uint64(Result.InstanceOffset) + Count <= UINT32_MAX / sizeof(FInstanceSceneShaderData));
		if (uint64(Result.PrimitiveOffset) + Count > State->Primitives.size())
		{
			State->Primitives.resize(size_t(Result.PrimitiveOffset) + Count);
			State->Entries.resize(State->Primitives.size()); State->PrimitiveDirty.Resize(State->Primitives.size());
		}
		if (uint64(Result.InstanceOffset) + Count > State->Instances.size())
		{
			State->Instances.resize(size_t(Result.InstanceOffset) + Count); State->Payload.resize(State->Instances.size());
			State->InstanceDirty.Resize(State->Instances.size()); State->PayloadDirty.Resize(State->Instances.size());
		}
		State->DynamicAllocations.emplace(Result.Id, Result); ++State->Revision;
		return Result;
	}
	auto FGPUScene::WriteDynamicPrimitive(const FGPUSceneDynamicAllocation& Allocation, uint32 Index,
		const FMatrix& Transform, const FBox& Bounds, const FPrimitiveCustomData& PrimitiveData, const FPrimitiveCustomData& InstanceData) -> bool
	{
		CheckRenderingThread(); State->RequireNoPendingUpdate();
		const auto Found = State->DynamicAllocations.find(Allocation.Id);
		if (Found == State->DynamicAllocations.end() || Index >= Found->second.Count || !InstanceData.IsValid()) return false;
		const auto& Range = Found->second;
		const auto PrimitiveId = Range.PrimitiveOffset + Index, InstanceId = Range.InstanceOffset + Index;
		const auto Primitive = FPrimitiveUniformShaderParametersBuilder().LocalToWorld(Transform).WorldBounds(Bounds)
			.CustomPrimitiveData(PrimitiveData).InstanceSceneData(InstanceId, 1).Build();
		if (!Primitive) return false;
		const auto Packed = FInstanceSceneShaderData::FromPrimitive(*Primitive, PrimitiveId, InstanceId * (PrimitiveCustomDataFloatCount / 4));
		FState::Store(State->Primitives, State->PrimitiveDirty, PrimitiveId, *Primitive);
		FState::Store(State->Instances, State->InstanceDirty, InstanceId, Packed);
		FState::Store(State->Payload, State->PayloadDirty, InstanceId, InstanceData);
		++State->Revision;
		return true;
	}
	auto FGPUScene::ReleaseDynamicPrimitiveRange(const FGPUSceneDynamicAllocation& Allocation) -> void
	{
		CheckRenderingThread();
		if (Allocation.Id == 0) return;
		const auto Pending = State->Pending.lock();
		if (Pending && !Pending->bCompleted) State->PendingDynamicReleases.push_back(Allocation);
		else { State->DrainDynamicReleases(); State->RetireDynamic(Allocation); }
		// A release never mutates packed data captured by an in-flight upload.
		// Completion/abandonment resolves its retirement prerequisite before reuse.
	}

	auto FPrimitiveSceneInfoRef::Resolve() const -> FPrimitiveSceneInfo*
	{
		CheckRenderingThread();
		const auto Scene = GPUScene.lock();
		return Scene ? Scene->ResolvePrimitive(Handle) : nullptr;
	}
	auto FGPUScene::GetResourceGeneration() const -> uint64 { CheckRenderingThread(); return State->ResourceGeneration; }
	auto FGPUScene::GetPrimitiveSceneInfo(FPersistentPrimitiveIndex PrimitiveIndex) const -> FPrimitiveSceneInfo*
	{
		CheckRenderingThread();
		return PrimitiveIndex.IsValid() && PrimitiveIndex.Index < State->Entries.size() ? State->Entries[PrimitiveIndex.Index].Info : nullptr;
	}
	auto FGPUScene::ResolvePrimitive(FGPUScenePrimitiveHandle Handle) const -> FPrimitiveSceneInfo*
	{
		CheckRenderingThread();
		const auto Index = Handle.PersistentPrimitiveIndex.Index;
		return Index < State->Entries.size() && State->Entries[Index].Generation == Handle.Generation ? State->Entries[Index].Info : nullptr;
	}
	auto FGPUScene::AddPrimitive(FPrimitiveSceneInfo& Info) -> void
	{
		CheckRenderingThread(); State->RequireNoPendingUpdate();
		require(!Info.GetPersistentIndex().IsValid());
		const uint32 Index = FState::TakeRange(State->FreePrimitives, 1).value_or(static_cast<uint32>(State->Entries.size()));
		if (Index == State->Entries.size())
		{
			require(uint64(Index) + 1 <= UINT32_MAX / sizeof(FPrimitiveSceneShaderData));
			State->Entries.emplace_back(); State->Primitives.emplace_back(); State->PrimitiveDirty.Resize(State->Primitives.size());
		}
		auto& Entry = State->Entries[Index];
		Entry.Info = &Info; ++Entry.Generation; Entry.DirtyState = static_cast<uint8>(EGPUSceneDirtyState::Added);
		Info.GPUSceneHandle = {{Index}, Entry.Generation};
		State->PrimitivesToUpdate.push_back(Info.GPUSceneHandle);
		++State->Revision;
	}

	auto FGPUScene::AddPrimitiveToUpdate(FPersistentPrimitiveIndex PrimitiveIndex, EGPUSceneDirtyState Dirty) -> bool
	{
		CheckRenderingThread(); State->RequireNoPendingUpdate();
		const uint32 Index = PrimitiveIndex.Index;
		if (Index >= State->Entries.size()) return false;
		auto& Entry = State->Entries[Index];
		if (!Entry.Info || (static_cast<uint8>(Dirty) & static_cast<uint8>(EGPUSceneDirtyState::Removed))) return false;
		if (Dirty != EGPUSceneDirtyState::None)
		{
			if (!Entry.DirtyState) State->PrimitivesToUpdate.push_back({PrimitiveIndex, Entry.Generation});
			Entry.DirtyState |= static_cast<uint8>(Dirty);
			++State->Revision;
		}
		return true;
	}

	auto FGPUScene::RemovePrimitive(FPrimitiveSceneInfo& Info) -> void
	{
		CheckRenderingThread(); State->RequireNoPendingUpdate();
		const auto Handle = Info.GPUSceneHandle;
		if (!Handle.PersistentPrimitiveIndex.IsValid()) return;
		auto& Entry = State->Entries[Handle.PersistentPrimitiveIndex.Index];
		require(Entry.Info == &Info && Entry.Generation == Handle.Generation);
		State->RetireInstances(Info);
		FState::Store(State->Primitives, State->PrimitiveDirty, Handle.PersistentPrimitiveIndex.Index, FPrimitiveSceneShaderData{});
		State->FreePrimitives.push_back({Handle.PersistentPrimitiveIndex.Index, 1, State->LastUse});
		Entry.Info = nullptr; Entry.DirtyState = 0;
		Entry.InstanceIds.clear();
		Info.GPUSceneHandle = {};
		++State->Revision;
	}

	auto FGPUScene::UpdateCPUData() -> void
	{
		CheckRenderingThread();
		if (const auto Active = State->Pending.lock(); Active && !Active->bCompleted && State->PrimitivesToUpdate.empty()) return;
		State->RequireNoPendingUpdate(); State->DrainDynamicReleases();
		State->PrimitivesToUpdate.swap(State->PrimitiveUpdateScratch);
		for (const auto Handle : State->PrimitiveUpdateScratch)
		{
			++State->Statistics.CPUPrimitiveUpdateVisits;
			auto& Entry = State->Entries[Handle.PersistentPrimitiveIndex.Index];
			if (!Entry.Info || Entry.Generation != Handle.Generation || !Entry.DirtyState) continue;
			const auto Dirty = std::exchange(Entry.DirtyState, uint8(0));
			State->Refresh(*Entry.Info, Dirty);
		}
		State->PrimitiveUpdateScratch.clear();
	}
	auto FGPUScene::Update(FRDGBuilder& Graph) -> FGPUSceneUpdateResult
	{
		return RecordUpdate(Graph, false);
	}

	auto FGPUScene::PrepareDrawBuffers(FRDGBuilder& Graph, std::array<FBufferRHIRef, 3>& Buffers,
		std::optional<FGPUSceneUpdateResult>& OwnedUpdate) -> bool
	{
		if (const auto Pending = State->Pending.lock(); Pending && !Pending->bCompleted)
		{
			require(Pending->Graph == &Graph && Pending->ResourceGeneration == State->ResourceGeneration);
			Buffers = {Pending->Primitive, Pending->Instance, Pending->Payload};
		}
		else if (IsDirty())
		{
			OwnedUpdate = RecordUpdate(Graph, true);
			const auto& Update = *OwnedUpdate->Update;
			Buffers = {Update.Primitive, Update.Instance, Update.Payload};
		}
		else Buffers = GetResourceBuffers();
		return Buffers[0] && Buffers[1] && Buffers[2];
	}

	auto FGPUScene::RecordUpdate(FRDGBuilder& Graph, bool bForDraw) -> FGPUSceneUpdateResult
	{
		State->RequireNoPendingUpdate();
		if (const auto Previous = State->Pending.lock())
			requiref(Previous->Graph != &Graph, "GPUScene update requires a fresh graph");
		UpdateCPUData();
		if (!IsInitialized()) InitResource(FRHICommandListImmediate::Get());

		auto Transaction = std::make_shared<FGPUSceneUpdate>();
		Transaction->Graph = &Graph;
		Transaction->ResourceGeneration = State->ResourceGeneration;
		Graph.AllocObject<FGPUSceneUpdateLifetime>(Transaction);
		State->Pending = Transaction;
		FGPUSceneUpdateResult Result;
		Result.Update = Transaction; Result.Revision = State->Revision;
		constexpr auto ReadAccess = ERHIAccess::GraphicsShaderRead;
		auto Upload = [&]<typename T>(const std::vector<T>& Values, FState::FDirtyRecords& Dirty,
			const FBufferRHIRef& Existing, FBufferRHIRef& Destination, const char* Name) -> FRDGBufferSRVRef
		{
			const uint32 RequiredCount = std::max(1u, static_cast<uint32>(Values.size()));
			const bool Rebuild = !Existing || Existing->GetSize() / sizeof(T) < RequiredCount;
			FRDGBufferRef Buffer = nullptr;
			uint32 Bytes;
			if (Rebuild)
			{
				uint64 Capacity = 1;
				while (Capacity < RequiredCount) Capacity *= 2;
				require(Capacity * sizeof(T) <= UINT32_MAX);
				Bytes = static_cast<uint32>(Capacity * sizeof(T));
				const auto Flags = EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy;
				if (bForDraw)
				{
					// Mesh commands need a native range during setup. Only this graph may use the candidate before completion.
					Destination = GDynamicRHI->RHICreateBuffer(FRHICommandListImmediate::Get(), FRHIBufferCreateDesc::Create(Name, Bytes, 16, Flags));
					if (!Destination) return {};
					Buffer = Graph.RegisterExternalBuffer(Destination, Name, ERHIAccess::None, ReadAccess);
				}
				else Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(Bytes, 16, Flags)}, Name, ReadAccess);
				FByteBuffer Initial(Bytes);
				const auto Source = std::as_bytes(std::span(Values));
				std::ranges::copy(Source, Initial.begin());
				Graph.QueueBufferUploadOwned(Buffer, 0, std::move(Initial));
				Result.UploadBytes += Bytes; ++Result.UploadRanges; ++Result.BufferRebuilds;
			}
			else
			{
				if (bForDraw) Destination = Existing;
				Bytes = Existing->GetSize();
				Buffer = Graph.RegisterExternalBuffer(Existing, Name, ReadAccess, ReadAccess);
				std::ranges::sort(Dirty.Indices);
				for (size_t Cursor = 0; Cursor < Dirty.Indices.size();)
				{
					const uint32 Begin = Dirty.Indices[Cursor++];
					uint32 End = Begin + 1;
					while (Cursor < Dirty.Indices.size() && Dirty.Indices[Cursor] == End) { ++Cursor; ++End; }
					const auto Data = std::as_bytes(std::span(Values).subspan(Begin, End - Begin));
					Graph.QueueBufferUpload(Buffer, Begin * sizeof(T), Data);
					Result.UploadBytes += Data.size(); ++Result.UploadRanges;
				}
			}
			if (!bForDraw) Graph.QueueBufferExtraction(Buffer, &Destination, ReadAccess);
			return Graph.CreateSRV(Buffer, 0, Bytes);
		};
		Result.Parameters.GPUScenePrimitiveSceneData = Upload(State->Primitives, State->PrimitiveDirty, State->PrimitiveBuffer, Transaction->Primitive, "GPUScene.PrimitiveSceneData");
		Result.Parameters.GPUSceneInstanceSceneData = Upload(State->Instances, State->InstanceDirty, State->InstanceBuffer, Transaction->Instance, "GPUScene.InstanceSceneData");
		Result.Parameters.GPUSceneInstancePayloadData = Upload(State->Payload, State->PayloadDirty, State->PayloadBuffer, Transaction->Payload, "GPUScene.InstancePayloadData");
		Result.Parameters.GPUSceneNumAllocatedPrimitives = static_cast<uint32>(State->Primitives.size());
		Result.Parameters.GPUSceneNumAllocatedInstances = static_cast<uint32>(State->Instances.size());
		Transaction->bRebuilt = Result.BufferRebuilds != 0;
		Result.Parameters.GPUSceneResourceGeneration = State->ResourceGeneration + (Transaction->bRebuilt ? 1u : 0u);
		Transaction->Parameters = Result.Parameters;
		return Result;
	}

	auto FGPUScene::GetShaderParameters(FRDGBuilder& Graph) const -> FGPUSceneResourceParameters
	{
		CheckRenderingThread();
		if (const auto Pending = State->Pending.lock(); Pending && !Pending->bCompleted && Pending->Graph == &Graph)
		{
			require(Pending->ResourceGeneration == State->ResourceGeneration);
			return Pending->Parameters;
		}
		// Other graphs read the last committed generation, never another graph's handles
		// or counts from a CPU mirror which may already contain uncommitted changes.
		return FGPUSceneResourceParameters::Register(Graph, GetResourceBuffers(),
			State->CommittedNumPrimitives, State->CommittedNumInstances, State->ResourceGeneration);
	}

	auto FGPUScene::CompleteUpdate(const FRDGBuilder& Graph, const FGPUSceneUpdateResult& Result) -> bool
	{
		CheckRenderingThread();
		const auto& Pending = Result.Update;
		require(Pending && State->Pending.lock() == Pending && !Pending->bCompleted && Pending->Graph == &Graph);
		Pending->bCompleted = true;
		if (Graph.GetState() != ERDGBuilderState::Recorded || Pending->ResourceGeneration != State->ResourceGeneration)
		{
			return false;
		}
		require(Pending->Primitive && Pending->Instance && Pending->Payload);
		State->PrimitiveBuffer = Pending->Primitive; State->InstanceBuffer = Pending->Instance; State->PayloadBuffer = Pending->Payload;
		if (Pending->bRebuilt) ++State->ResourceGeneration;
		State->CommittedNumPrimitives = Pending->Parameters.GPUSceneNumAllocatedPrimitives;
		State->CommittedNumInstances = Pending->Parameters.GPUSceneNumAllocatedInstances;
		State->PrimitiveDirty.Clear();
		State->InstanceDirty.Clear();
		State->PayloadDirty.Clear();
        State->Statistics.UploadBytes += Result.UploadBytes;
        State->Statistics.UploadRanges += Result.UploadRanges;
        State->Statistics.BufferRebuilds += Result.BufferRebuilds;
		State->LastUse = Graph.GetGPUCompletion();
		return true;
	}

    auto FGPUScene::GetStatistics() const -> FGPUSceneStatistics
    {
        CheckRenderingThread();
        auto Result = State->Statistics;
        Result.MirrorCapacityBytes = State->Primitives.capacity() * sizeof(FPrimitiveSceneShaderData)
            + State->Instances.capacity() * sizeof(FInstanceSceneShaderData) + State->Payload.capacity() * sizeof(FPrimitiveCustomData);
        for (const auto& Buffer : GetResourceBuffers()) if (Buffer) Result.CapacityBytes += Buffer->GetSize();
        for (const auto& Entry : State->InstanceIdBuffers) Result.InstanceIdCapacityBytes += Entry->Buffer->GetSize();
		Result.UpdateQueueCapacityBytes = (State->PrimitivesToUpdate.capacity() + State->PrimitiveUpdateScratch.capacity()) * sizeof(FGPUScenePrimitiveHandle);
		for (const auto* Dirty : {&State->PrimitiveDirty, &State->InstanceDirty, &State->PayloadDirty})
			Result.UpdateQueueCapacityBytes += Dirty->Indices.capacity() * sizeof(uint32) + (Dirty->Membership.capacity() + 7) / 8;
        return Result;
    }

	auto FGPUScene::UploadInstanceIds(FRHICommandListImmediate& Commands, std::span<const uint32> Ids, FRDGBuilder* Graph)
		-> std::shared_ptr<FGPUSceneInstanceIdBuffer>
	{
		CheckRenderingThread();
		if (Ids.empty() || Ids.size() > UINT32_MAX / sizeof(uint32)) return {};
		if (!IsInitialized()) InitResource(Commands);
		std::erase_if(State->InstanceIdBuffers, [](const auto& Entry) { return Entry->bPendingUpload && Entry.use_count() == 1; });
		const auto Hash = FXxHash64::HashBuffer(std::as_bytes(Ids));
		for (const auto& Entry : State->InstanceIdBuffers)
			if ((!Entry->bPendingUpload || (Graph && HasPendingInstanceIdUpload(*Graph, *Entry))) && Entry->Hash == Hash && std::ranges::equal(Entry->Ids, Ids))
			{ ++State->Statistics.InstanceIdBufferReuses; return Entry; }

		const uint64 RequiredBytes = Ids.size_bytes();
		std::shared_ptr<FGPUSceneInstanceIdBuffer> Allocation;
		for (const auto& Entry : State->InstanceIdBuffers)
			if (Entry.use_count() == 1 && Entry->LastUse.IsComplete() && Entry->Buffer->GetSize() >= RequiredBytes
				&& (!Allocation || Entry->Buffer->GetSize() < Allocation->Buffer->GetSize())) Allocation = Entry;
		const bool bReusedStorage = bool(Allocation);
		if (!Allocation)
		{
			uint64 Capacity = 256;
			while (Capacity < RequiredBytes) Capacity *= 2;
			if (Capacity > UINT32_MAX) Capacity = RequiredBytes;
			Allocation = std::make_shared<FGPUSceneInstanceIdBuffer>();
			Allocation->Buffer = GDynamicRHI->RHICreateBuffer(Commands, FRHIBufferCreateDesc::Create("GPUScene.InstanceIds",
				static_cast<uint32>(Capacity), sizeof(uint32), EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::DestinationCopy));
			if (!Allocation->Buffer) return {};
			++State->Statistics.InstanceIdBufferCreates;
			// Bound scene-owned native capacity. Outstanding/failed leases are never
			// overwritten or evicted to make room for an unrelated upload.
			constexpr uint64 MaximumRetainedBytes = 4ull * 1024 * 1024;
			uint64 RetainedBytes = 0;
			size_t RetainedCount = State->InstanceIdBuffers.size();
			for (const auto& Entry : State->InstanceIdBuffers) RetainedBytes += Entry->Buffer->GetSize();
			std::erase_if(State->InstanceIdBuffers, [&](const auto& Entry) {
				if (RetainedCount < 32 && RetainedBytes + Capacity <= MaximumRetainedBytes) return false;
				if (Entry.use_count() != 1 || !Entry->LastUse.IsComplete()) return false;
				RetainedBytes -= Entry->Buffer->GetSize();
				--RetainedCount;
				return true;
			});
			if (State->InstanceIdBuffers.size() < 32 && RetainedBytes + Capacity <= MaximumRetainedBytes)
				State->InstanceIdBuffers.push_back(Allocation);
		}
		else ++State->Statistics.InstanceIdBufferReuses;
		Allocation->LastUse = {};
		Allocation->Hash = Hash;
		Allocation->Ids.assign(Ids.begin(), Ids.end());
		const auto Buffer = Allocation->Buffer;
		if (Graph)
		{
			Graph->AllocObject<FGPUSceneInstanceIdBuffer::FUploadLifetime>(Allocation, *Graph);
			Allocation->bPendingUpload = true;
			Allocation->UploadGraph = Graph;
			const auto Handle = Graph->RegisterExternalBuffer(Buffer, std::format("GPUScene.InstanceIds.{}", reinterpret_cast<uintptr_t>(Buffer.GetReference())),
				bReusedStorage ? ERHIAccess::GraphicsShaderRead : ERHIAccess::None, ERHIAccess::GraphicsShaderRead);
			Graph->QueueBufferUpload(Handle, 0, std::as_bytes(Ids));
			return Allocation;
		}
		const std::array Before{FRHIBufferTransition::Whole(Buffer,
			bReusedStorage ? ERHIAccess::GraphicsShaderRead : ERHIAccess::None, ERHIAccess::TransferWrite)};
		Commands.TransitionBuffers(Before);
		Commands.WriteBuffer(Buffer, 0, std::as_bytes(Ids));
		const std::array After{FRHIBufferTransition::Whole(Buffer, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead)};
		Commands.TransitionBuffers(After);
		State->Statistics.InstanceIdUploadBytes += RequiredBytes;
		return Allocation;
	}

	auto FGPUScene::HasPendingInstanceIdUpload(const FRDGBuilder& Graph, const FGPUSceneInstanceIdBuffer& Upload) -> bool
	{
		return Upload.UploadGraph == &Graph;
	}

	auto FGPUScene::FinishInstanceIdUpload(const FRDGBuilder& Graph, const std::shared_ptr<FGPUSceneInstanceIdBuffer>& Upload) -> void
	{
		if (HasPendingInstanceIdUpload(Graph, *Upload))
		{
			Upload->UploadGraph = nullptr;
			if (Graph.GetState() == ERDGBuilderState::Recorded)
			{
				State->Statistics.InstanceIdUploadBytes += Upload->Ids.size() * sizeof(uint32);
				Upload->bPendingUpload = false;
			}
			else std::erase(State->InstanceIdBuffers, Upload);
		}
	}

	auto FGPUScene::ReleaseRHI() -> void
	{
		CheckRenderingThread();
		State->InstanceIdBuffers.clear();
		State->PrimitiveBuffer = {}; State->InstanceBuffer = {}; State->PayloadBuffer = {};
		State->CommittedNumPrimitives = 0; State->CommittedNumInstances = 0;
		State->LastUse = {}; ++State->ResourceGeneration;
		State->PrimitiveDirty.MarkAll();
		State->InstanceDirty.MarkAll();
		State->PayloadDirty.MarkAll();
		for (auto& Range : State->FreePrimitives) Range.Completion = {};
		for (auto& Range : State->FreeInstances) Range.Completion = {};
	}
	auto FGPUScene::GetPrimitiveSceneData() const -> std::span<const FPrimitiveSceneShaderData> { return State->Primitives; }
	auto FGPUScene::GetInstanceSceneData() const -> std::span<const FInstanceSceneShaderData> { return State->Instances; }
	auto FGPUScene::GetInstancePayloadData() const -> std::span<const FPrimitiveCustomData> { return State->Payload; }
	auto FGPUScene::GetResourceBuffers() const -> std::array<FBufferRHIRef, 3>
	{ return {State->PrimitiveBuffer, State->InstanceBuffer, State->PayloadBuffer}; }
	auto FGPUScene::IsDirty() const -> bool
	{
		return !State->PrimitiveBuffer || !State->PrimitivesToUpdate.empty()
			|| State->PrimitiveDirty.IsDirty() || State->InstanceDirty.IsDirty() || State->PayloadDirty.IsDirty();
	}
	auto FGPUScene::RegisterGraphUse(const FRDGBuilder& Graph) -> void
	{
		CheckRenderingThread();
		if (Graph.GetGPUCompletion()) State->LastUse = Graph.GetGPUCompletion();
	}
	auto FGPUScene::FindInstanceId(FPersistentPrimitiveIndex Primitive, FPrimitiveInstanceId StableInstanceId) const -> std::optional<uint32>
	{
		if (!Primitive.IsValid() || Primitive.Index >= State->Entries.size()) return {};
		const auto& Entry = State->Entries[Primitive.Index];
		if (!Entry.Info) return {};
		const auto It = std::ranges::lower_bound(Entry.InstanceIds, StableInstanceId.Id);
		if (It == Entry.InstanceIds.end() || *It != StableInstanceId.Id) return {};
		return Entry.Info->InstanceSceneDataOffset + static_cast<uint32>(It - Entry.InstanceIds.begin());
	}
}
