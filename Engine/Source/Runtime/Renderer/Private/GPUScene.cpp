#include "GPUScene.h"
#include "RDG/RDG.h"
#include "Rendering/InstanceSceneDataBuffers.h"
#include "Rendering/MeshBatch.h"
#include "Renderers/GPUSceneRendering.h"
#include "SceneInfo.h"
#include "Rendering/PrimitiveSceneProxy.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "UnifiedBuffer.h"

namespace Durin
{
	struct FGPUScene::FState
	{
		struct FInstanceBlock
		{
			static constexpr uint32 Width = 64;
			std::array<uint64, 2> Masks{};

			auto Set(uint32 Offset, int8 Winding, bool bActive) -> bool
			{
				const uint64 Bit = uint64(1) << Offset;
				const auto Old = Masks;
				// Neither bit means inactive. Both bits keep a packed zero winding
				// distinguishable from a hole until it becomes drawable again.
				Masks[0] = (Masks[0] & ~Bit) | (bActive && Winding >= 0 ? Bit : 0);
				Masks[1] = (Masks[1] & ~Bit) | (bActive && Winding <= 0 ? Bit : 0);
				return Masks != Old;
			}
		};
		struct FEntry
		{
			FPrimitiveSceneInfo* Info = nullptr;
			uint32 UpdateIndex = INDEX_NONE_U32;
			std::unique_ptr<FInstanceBlock[]> InstanceBlocks;
		};

		struct FUpdate
		{
			FPersistentPrimitiveIndex Index;
			EGPUSceneDirtyState DirtyState = EGPUSceneDirtyState::None;
			bool bNeedsRefresh = true;
			std::vector<uint32> TransformRows, PayloadRows;
			// Only the rows packed for classification before this submission.
			std::vector<FInstanceSceneShaderData> Packed;

			auto WillRefreshInstances() const -> bool
			{
				return DirtyState != EGPUSceneDirtyState::None && DirtyState != EGPUSceneDirtyState::PrimitiveCustomData;
			}
		};
		std::vector<FEntry> Entries;
		std::vector<FUpdate> PrimitivesToUpdate;
		std::vector<FGPUSceneInstanceRange> RangesToClear;
		uint32 NumAllocatedInstances = 0;
		bool bUpdateAllPrimitives = false;
		std::vector<uint32> FreePrimitiveIndices;
		std::vector<FGPUSceneInstanceRange> FreeInstances;
		FBufferRHIRef PrimitiveBuffer, InstanceBuffer, PayloadBuffer;
		FGPUSceneStatistics Statistics;

		auto QueuePrimitive(FPersistentPrimitiveIndex Index) -> FUpdate&
		{
			auto& Entry = Entries[Index.Index];
			check(Entry.Info);
			if (Entry.UpdateIndex == INDEX_NONE_U32)
			{
				Entry.UpdateIndex = static_cast<uint32>(PrimitivesToUpdate.size());
				PrimitivesToUpdate.emplace_back().Index = Index;
			}
			auto& Update = PrimitivesToUpdate[Entry.UpdateIndex];
			Update.bNeedsRefresh = true;
			return Update;
		}

		auto AllocateInstances(uint32 Count) -> uint32
		{
			check(Count);
			for (auto It = FreeInstances.begin(); It != FreeInstances.end(); ++It)
			{
				if (It->Count < Count) continue;
				const uint32 Offset = It->Offset;
				It->Offset += Count;
				It->Count -= Count;
				if (!It->Count) FreeInstances.erase(It);
				return Offset;
			}

			// Grow an undersized free tail instead of leaving a hole before the new rows.
			uint32 Offset = NumAllocatedInstances;
			if (!FreeInstances.empty() && FreeInstances.back().Offset + FreeInstances.back().Count == Offset)
			{
				Offset = FreeInstances.back().Offset;
				FreeInstances.pop_back();
			}
			require(uint64(Offset) + Count <= UINT32_MAX / sizeof(FInstanceSceneShaderData));
			NumAllocatedInstances = Offset + Count;
			return Offset;
		}

		// Free spans stay ordered and disjoint. Only the two neighbors can touch this span.
		auto ReleaseInstances(FGPUSceneInstanceRange Range) -> void
		{
			auto Next = std::ranges::lower_bound(FreeInstances, Range.Offset, {}, &FGPUSceneInstanceRange::Offset);
			check(Next == FreeInstances.end() || Range.Offset + Range.Count <= Next->Offset);
			if (Next != FreeInstances.begin())
			{
				auto& Prev = *(Next - 1);
				check(Prev.Offset + Prev.Count <= Range.Offset);
				if (Prev.Offset + Prev.Count == Range.Offset)
				{
					Prev.Count += Range.Count;
					if (Next != FreeInstances.end() && Prev.Offset + Prev.Count == Next->Offset)
					{
						Prev.Count += Next->Count;
						FreeInstances.erase(Next);
					}
					return;
				}
			}
			if (Next != FreeInstances.end() && Range.Offset + Range.Count == Next->Offset)
			{
				Next->Offset = Range.Offset;
				Next->Count += Range.Count;
			}
			else FreeInstances.insert(Next, Range);
		}
		auto FreeInstanceRange(FPrimitiveSceneInfo& Info) -> void
		{
			if (Info.NumInstanceSceneDataEntries == 0) return;
			const FGPUSceneInstanceRange Range{Info.InstanceSceneDataOffset, Info.NumInstanceSceneDataEntries};
			if (InstanceBuffer) RangesToClear.push_back(Range);
			ReleaseInstances(Range);
			Info.InstanceSceneDataOffset = INDEX_NONE_U32;
			Info.NumInstanceSceneDataEntries = 0;
			Entries[Info.GetPersistentIndex().Index].InstanceBlocks.reset();
			Info.bHasInactiveInstances = false;
			Info.DenseInstanceWinding = 0;
			Info.InstanceGroups.reset();
		}
		// Full refresh and transform deltas update the same relative-row masks.
		// Only the render thread sees them. A published run array is never edited.
		struct FInstanceGroupBuilder
		{
			FPrimitiveSceneInfo& Info;
			std::unique_ptr<FInstanceBlock[]>& Blocks;
			int8 Dense;
			uint64 ChangedBlocks = 0;

			static constexpr uint32 Width = FInstanceBlock::Width;
			static_assert(MaximumStaticMeshRenderInstances <= 64 * Width);
			static constexpr uint32 BlocksPerPage = 2;
			static constexpr uint32 MaxPages = (MaximumStaticMeshRenderInstances + Width * BlocksPerPage - 1) / (Width * BlocksPerPage);
			auto NumBlocks() const -> uint32 { return (Info.NumInstanceSceneDataEntries + Width - 1) / Width; }

			auto Set(uint32 Id, int8 Winding, bool bActive) -> void
			{
				const uint32 Count = Info.NumInstanceSceneDataEntries;
				if (Count == 1)
				{
					Info.DenseInstanceWinding = bActive ? Winding : 0;
					Info.bHasInactiveInstances = !bActive;
					return;
				}
				if (!Blocks)
				{
					// The first row seeds a full refresh. Deltas start with the published sign.
					if (!Dense && bActive) Dense = Winding;
					if (Dense && bActive && Dense == Winding) return;
					Blocks = std::make_unique<FInstanceBlock[]>(NumBlocks());
					if (Dense)
					{
						for (uint32 I = 0; I < NumBlocks(); ++I)
						{
							const uint32 Valid = std::min(Width, Count - I * Width);
							Blocks[I].Masks[Dense < 0] = UINT64_MAX >> (Width - Valid);
						}
					}
					ChangedBlocks = UINT64_MAX;
				}
				if (Blocks[Id / Width].Set(Id % Width, Winding, bActive))
					ChangedBlocks |= uint64(1) << (Id / Width);
			}

			auto Publish() const -> void
			{
				if (Info.NumInstanceSceneDataEntries <= 1) return;
				if (!Blocks)
				{
					Info.DenseInstanceWinding = Dense;
					Info.bHasInactiveInstances = false;
					return;
				}
				if (!ChangedBlocks) return;

				std::array<uint32, 2> RunCounts{}, InstanceCounts{};
				std::array<std::array<uint32, 2>, MaxPages> PageCounts{};
				std::array<uint64, 2> Carry{};
				uint32 Active = 0;
				bool bDisabled = false;
				for (uint32 I = 0; I < NumBlocks(); ++I)
				{
					const auto& Masks = Blocks[I].Masks;
					Active += std::popcount(Masks[0] | Masks[1]);
					bDisabled |= (Masks[0] & Masks[1]) != 0;
					for (uint32 Sign = 0; Sign < 2; ++Sign)
					{
						const uint64 Bits = Masks[Sign];
						InstanceCounts[Sign] += std::popcount(Bits);
						// A run starts at a set bit whose predecessor was clear.
						const uint32 Starts = std::popcount(Bits & ~((Bits << 1) | Carry[Sign]));
						RunCounts[Sign] += Starts;
						PageCounts[I / BlocksPerPage][Sign] += Starts;
						Carry[Sign] = Bits >> (Width - 1);
					}
				}
				Info.bHasInactiveInstances = Active != Info.NumInstanceSceneDataEntries;
				Info.DenseInstanceWinding = 0;
				const auto Previous = std::move(Info.InstanceGroups);
				if (bDisabled) return;
				if (!Info.bHasInactiveInstances && (!InstanceCounts[0] || !InstanceCounts[1]))
				{
					Info.DenseInstanceWinding = InstanceCounts[0] ? 1 : -1;
					Blocks.reset();
					return;
				}

				// Short selections stay contiguous. Large fragmented selections can
				// replace a page without copying the remainder of the snapshot.
				const uint32 PageCount = (NumBlocks() + BlocksPerPage - 1) / BlocksPerPage;
				bool bPaged = RunCounts[0] + RunCounts[1] > 256;
				if (bPaged && Previous)
				{
					// Scattered changes touching every page cannot share any payload.
					bPaged = false;
					for (uint32 Index = 0; Index < PageCount; ++Index)
					{
						constexpr uint64 PageMask = (uint64(1) << BlocksPerPage) - 1;
						if (!(ChangedBlocks & (PageMask << (Index * BlocksPerPage))))
						{
							bPaged = true;
							break;
						}
					}
				}
				const auto BuildPage = [&](uint32 Index) {
					const uint32 Begin = Index * BlocksPerPage;
					const uint32 End = bPaged ? std::min(Begin + BlocksPerPage, NumBlocks()) : NumBlocks();
					if (bPaged && Previous && Previous->GetPages().size() == PageCount)
					{
						const auto& Page = Previous->GetPages()[Index];
						if (CanReuse(Page, Begin, End)) return Page;
					}
					return FMeshInstanceRunPage(bPaged ? PageCounts[Index] : RunCounts,
						[&](uint32 Sign, std::span<FMeshInstanceRun> Runs) { WriteRuns(Sign, Begin, End, Runs); });
				};
				if (!bPaged) Info.InstanceGroups = FMeshInstanceGroups::Create<1>(1, InstanceCounts, BuildPage);
				else if (PageCount <= 8) Info.InstanceGroups = FMeshInstanceGroups::Create<8>(PageCount, InstanceCounts, BuildPage);
				else if (PageCount <= 16) Info.InstanceGroups = FMeshInstanceGroups::Create<16>(PageCount, InstanceCounts, BuildPage);
				else Info.InstanceGroups = FMeshInstanceGroups::Create<MaxPages>(PageCount, InstanceCounts, BuildPage);
			}

			auto CanReuse(const FMeshInstanceRunPage& Page, uint32 Begin, uint32 End) const -> bool
			{
				// The predecessor controls whether the first bit starts a run.
				const uint32 First = Begin ? Begin - 1 : 0;
				const uint64 Pending = ChangedBlocks >> First;
				if (!Pending) return true;
				const uint32 Changed = First + std::countr_zero(Pending);
				if (Changed < End) return false;
				// A run belongs to the page containing its start. A later edit
				// can shorten it or extend it at the first previously clear bit.
				for (uint32 Sign = 0; Sign < 2; ++Sign)
				{
					const auto Runs = Page.GetRuns(Sign);
					if (!Runs.empty() && Runs.back().LastRelativeInstance + 1 >= Changed * Width)
						return false;
				}
				return true;
			}

			auto WriteRuns(uint32 Sign, uint32 Begin, uint32 End, std::span<FMeshInstanceRun> Runs) const -> void
			{
				uint32 Written = 0;
				for (uint32 I = Begin; I < End; ++I)
				{
					uint64 Bits = Blocks[I].Masks[Sign];
					// Skip a leading fragment owned by an earlier page, even
					// when it spans multiple complete words.
					if (!Written && I && (Blocks[I - 1].Masks[Sign] >> (Width - 1))) Bits &= Bits + 1;
					while (Bits)
					{
						const uint32 First = std::countr_zero(Bits);
						const uint32 Length = std::countr_one(Bits >> First);
						const uint32 Id = I * Width + First;
						if (!First && Written && Runs[Written - 1].LastRelativeInstance + 1 == Id)
							Runs[Written - 1].LastRelativeInstance += Length;
						else
							Runs[Written++] = {Id, Id + Length - 1};
						// Carry through and clear the lowest consecutive set bits.
						Bits &= Bits + (uint64(1) << First);
					}
				}
				check(Written == Runs.size());
				auto& Last = Runs.back();
				for (uint32 I = End; I < NumBlocks() && Last.LastRelativeInstance + 1 == I * Width; ++I)
					Last.LastRelativeInstance += std::countr_one(Blocks[I].Masks[Sign]);
			}
		};

		auto PackInstance(FInstanceGroupBuilder& Builder, const FInstanceSceneDataBuffers& Source, uint32 RelativeId)
			-> FInstanceSceneShaderData
		{
			const auto& Info = Builder.Info;
			const auto& World = Source.GetWorldByRelativeId(RelativeId);
			const uint32 Index = Info.InstanceSceneDataOffset + RelativeId;
			FInstanceSceneShaderData Packed;
			Packed.Build(Info.GetPersistentIndex().Index, RelativeId, Index * (PrimitiveCustomDataFloatCount / 4),
				Source.GetByRelativeId(RelativeId).Id, World.LocalToWorld, World.Bounds);
			Builder.Set(RelativeId, World.Winding, Packed.IsActive());
			++Statistics.CPUInstanceTransformPacks;
			return Packed;
		}

		static auto BuildPrimitive(const FPrimitiveSceneInfo& Info) -> FPrimitiveSceneShaderData
		{
			const auto& Proxy = Info.GetProxy();
			return FPrimitiveUniformShaderParametersBuilder()
				.WorldBounds(Info.GetWorldBounds()).CustomPrimitiveData(Proxy.GetCustomPrimitiveData())
				.InstanceSceneData(Info.InstanceSceneDataOffset, Info.NumInstanceSceneDataEntries)
				.Build(Proxy.GetLocalToWorld()).value_or(FPrimitiveSceneShaderData{});
		}

		auto Refresh(FPrimitiveSceneInfo& Info, FUpdate& Update) -> void
		{
			const bool Full = Update.WillRefreshInstances();
			if (Full)
			{
				Update.TransformRows.clear();
				Update.PayloadRows.clear();
			}
			else
			{
				// Multiple publications can target the same relative row before a draw.
				for (auto* Rows : {&Update.TransformRows, &Update.PayloadRows})
				{
					std::ranges::sort(*Rows);
					Rows->erase(std::ranges::unique(*Rows).begin(), Rows->end());
				}
				if (Update.TransformRows.empty()) return;
			}
			const auto* Source = Info.GetProxy().GetInstanceSceneDataBuffers();
			const uint32 Count = Source ? static_cast<uint32>(Source->GetInstances().size()) : 1u;
			if (Count != Info.NumInstanceSceneDataEntries)
			{
				FreeInstanceRange(Info);
				if (Count != 0)
				{
					Info.InstanceSceneDataOffset = AllocateInstances(Count);
					Info.NumInstanceSceneDataEntries = Count;
				}
			}
			if (!Source)
			{
				Info.bHasInactiveInstances = !BuildPrimitive(Info).IsActive();
				Info.DenseInstanceWinding = 0;
				return;
			}
			FInstanceGroupBuilder Builder{Info, Entries[Update.Index.Index].InstanceBlocks,
				Full ? int8(0) : Info.DenseInstanceWinding};
			Update.Packed.clear();
			Update.Packed.reserve(Full ? Count : Update.TransformRows.size());
			if (Full)
			{
				for (uint32 Row = 0; Row < Count; ++Row)
					Update.Packed.push_back(PackInstance(Builder, *Source, Row));
			}
			else
			{
				for (uint32 Row : Update.TransformRows)
					Update.Packed.push_back(PackInstance(Builder, *Source, Row));
			}
			Builder.Publish();
		}
	};

	FGPUScene::FGPUScene() : State(std::make_unique<FState>()) {}
	FGPUScene::~FGPUScene() = default;

	FGPUScenePrimitiveCollector::FGPUScenePrimitiveCollector(FGPUSceneDynamicContext& Submission, size_t Count)
		: Context(Submission)
	{
		CheckRenderingThread();
		check(!Context.bCommitted);
		if (!Count) return;
		auto& State = Context.GetGPUScene().State;
		const size_t Start = State->Entries.size() + Context.NumDynamicPrimitives;
		constexpr size_t MaxRows = UINT32_MAX / sizeof(FPrimitiveSceneShaderData);
		require(Start <= MaxRows && Count <= MaxRows - Start);
		PrimitiveOffset = static_cast<uint32>(Start);
		Instances.Count = static_cast<uint32>(Count);
		Instances.Offset = State->AllocateInstances(Instances.Count);
		Context.InstanceRanges.push_back(Instances);
		Context.NumDynamicPrimitives += Instances.Count;
	}

	auto FGPUScenePrimitiveCollector::WriteDynamicPrimitive(const FDynamicMeshBatch& Batch) -> FGPUScenePrimitiveData
	{
		CheckRenderingThread();
		check(!Context.bCommitted);
		if (Written >= Instances.Count || Batch.bFetchInstanceCountFromScene || Batch.InstanceRuns
			|| !Batch.CustomInstanceData.IsValid()) return {};
		const uint32 PrimitiveId = PrimitiveOffset + Written;
		const uint32 InstanceId = Instances.Offset + Written;
		const auto Primitive = FPrimitiveUniformShaderParametersBuilder().WorldBounds(Batch.WorldBounds)
			.CustomPrimitiveData(Batch.CustomPrimitiveData).InstanceSceneData(InstanceId, 1).Build(Batch.LocalToWorld);
		if (!Primitive) return {};
		Context.DynamicPrimitives.push_back({PrimitiveId, InstanceId, *Primitive, Batch.CustomInstanceData});
		++Written;
		return {.InstanceId = InstanceId, .bSceneRow = Batch.InstanceSceneDataId.IsValid()};
	}

	FGPUSceneDynamicContext::~FGPUSceneDynamicContext()
	{
		if (InstanceRanges.empty()) return;
		auto Release = [Scene = std::move(GPUScene), Ranges = std::move(InstanceRanges)](FRHICommandListImmediate&) {
			for (const auto Range : Ranges) Scene->State->ReleaseInstances(Range);
		};
		if (IsInRenderingThread()) Release(FRHICommandListImmediate::Get());
		else EnqueueRenderCommand("ReleaseDynamicGPUSceneRanges", std::move(Release));
	}

	auto FGPUScene::GetPrimitiveSceneInfo(FPersistentPrimitiveIndex PrimitiveIndex) const -> FPrimitiveSceneInfo*
	{
		CheckRenderingThread();
		return PrimitiveIndex.IsValid() && PrimitiveIndex.Index < State->Entries.size() ? State->Entries[PrimitiveIndex.Index].Info : nullptr;
	}
	auto FGPUScene::AddPrimitive(FPrimitiveSceneInfo& Info) -> void
	{
		CheckRenderingThread();
		require(!Info.GetPersistentIndex().IsValid());
		uint32 Index;
		if (State->FreePrimitiveIndices.empty())
		{
			Index = static_cast<uint32>(State->Entries.size());
			require(Index < UINT32_MAX / sizeof(FPrimitiveSceneShaderData));
			State->Entries.emplace_back();
		}
		else
		{
			Index = State->FreePrimitiveIndices.back();
			State->FreePrimitiveIndices.pop_back();
		}
		State->Entries[Index].Info = &Info;
		Info.PersistentIndex = {Index};
		State->QueuePrimitive(Info.PersistentIndex).DirtyState |= EGPUSceneDirtyState::Added;
	}

	auto FGPUScene::AddPrimitiveToUpdate(FPersistentPrimitiveIndex Index, EGPUSceneDirtyState Dirty) -> void
	{
		CheckRenderingThread();
		if (!Index.IsValid() || Dirty == EGPUSceneDirtyState::None) return;
		State->QueuePrimitive(Index).DirtyState |= Dirty;
	}

	auto FGPUScene::QueueInstancePayload(FPersistentPrimitiveIndex Index, uint32 RelativeId) -> void
	{
		CheckRenderingThread();
		if (!Index.IsValid()) return;
		auto& Update = State->QueuePrimitive(Index);
		if (!Update.WillRefreshInstances()) Update.PayloadRows.push_back(RelativeId);
	}

	auto FGPUScene::QueueInstanceTransforms(FPersistentPrimitiveIndex Index, std::vector<uint32> RelativeIds) -> void
	{
		CheckRenderingThread();
		if (!Index.IsValid() || RelativeIds.empty()) return;
		auto& Update = State->QueuePrimitive(Index);
		if (Update.WillRefreshInstances()) return;
		if (Update.TransformRows.empty()) Update.TransformRows = std::move(RelativeIds);
		else Update.TransformRows.append_range(RelativeIds);
	}

	auto FGPUScene::RemovePrimitive(FPrimitiveSceneInfo& Info) -> void
	{
		CheckRenderingThread();
		const auto Index = Info.PersistentIndex;
		if (!Index.IsValid()) return;
		auto& Entry = State->Entries[Index.Index];
		require(Entry.Info == &Info);
		State->FreeInstanceRange(Info);
		State->FreePrimitiveIndices.push_back(Index.Index);
		// A replacement inherits the queue position, never the previous occupant's patches.
		Entry.Info = nullptr;
		if (Entry.UpdateIndex != INDEX_NONE_U32)
			State->PrimitivesToUpdate[Entry.UpdateIndex] = FState::FUpdate{.Index = Index};
		Info.PersistentIndex = {};
	}

	auto FGPUScene::UpdateCPUData() -> void
	{
		CheckRenderingThread();
		if (std::exchange(State->bUpdateAllPrimitives, false))
			for (const auto& Entry : State->Entries)
				if (Entry.Info) State->QueuePrimitive(Entry.Info->GetPersistentIndex()).DirtyState |= EGPUSceneDirtyState::Added;

		for (auto& Update : State->PrimitivesToUpdate)
		{
			if (!std::exchange(Update.bNeedsRefresh, false)) continue;
			if (auto* Info = State->Entries[Update.Index.Index].Info)
			{
				++State->Statistics.CPUPrimitiveUpdateVisits;
				State->Refresh(*Info, Update);
			}
		}
	}
	auto FGPUScene::Update(FRDGBuilder& Graph, FGPUSceneDynamicContext& Context)
		-> TRDGUniformBufferRef<FGPUSceneResourceParameters>
	{
		CheckRenderingThread();
		check(&Context.GetGPUScene() == this && !Context.bCommitted);
		Context.bCommitted = true;
		if (State->bUpdateAllPrimitives) UpdateCPUData();
		auto& Commands = FRHICommandListImmediate::Get();
		if (!IsInitialized()) InitResource(Commands);

		FGPUSceneResourceParameters Parameters;
		Parameters.GPUSceneNumAllocatedPrimitives = static_cast<uint32>(State->Entries.size()) + Context.NumDynamicPrimitives;
		Parameters.GPUSceneNumAllocatedInstances = State->NumAllocatedInstances;
		auto Allocate = [&](FBufferRHIRef& Storage, uint32 Count, uint32 Stride, const char* Name) {
			const auto Capacity = std::min(std::bit_ceil(std::max(1u, Count)), UINT32_MAX / Stride);
			const bool Fresh = !Storage;
			const auto Buffer = ResizeStructuredBufferIfNeeded(Graph, Storage, Capacity * Stride, Name);
			// A fresh table may contain only holes. RDG still needs a producer for its SRV.
			if (Fresh && Buffer) Graph.QueueBufferUploadOwned(Buffer, 0, FByteBuffer(16));
			return Buffer;
		};
		const auto Primitives = Allocate(State->PrimitiveBuffer, Parameters.GPUSceneNumAllocatedPrimitives,
			sizeof(FPrimitiveSceneShaderData), "GPUScene.PrimitiveSceneData");
		const auto Instances = Allocate(State->InstanceBuffer, State->NumAllocatedInstances,
			sizeof(FInstanceSceneShaderData), "GPUScene.InstanceSceneData");
		const auto Payload = Allocate(State->PayloadBuffer, State->NumAllocatedInstances,
			sizeof(FPrimitiveCustomData), "GPUScene.InstancePayloadData");
		if (!Primitives || !Instances || !Payload) return {};

		// Invalidate only the instance header. New owners write after this pass.
		if (!State->RangesToClear.empty())
		{
			FScatterUploadBuffer Headers(16);
			std::ranges::sort(State->RangesToClear, {}, &FGPUSceneInstanceRange::Offset);
			uint32 End = 0;
			for (const auto Range : State->RangesToClear)
			{
				End = std::max(End, Range.Offset);
				for (; End < Range.Offset + Range.Count; ++End)
					Headers.Add(End * FInstanceSceneShaderData::DataStrideInFloat4s + FInstanceSceneShaderData::HeaderOffset,
						std::array<uint32, 4>{INDEX_NONE_U32, 0, 0, 0});
			}
			std::move(Headers).Upload(Graph, Instances, "GPUScene.ClearInstanceHeaders");
			State->RangesToClear.clear();
		}

		FScatterUploadBuffer PrimitiveUpload(sizeof(FPrimitiveSceneShaderData));
		FScatterUploadBuffer InstanceUpload(sizeof(FInstanceSceneShaderData));
		FScatterUploadBuffer PayloadUpload(sizeof(FPrimitiveCustomData));
		auto AddSingle = [&](uint32 Id, uint32 Offset, const FPrimitiveSceneShaderData& Primitive, const FPrimitiveCustomData& Data) {
			InstanceUpload.Add(Offset, FInstanceSceneShaderData::FromPrimitive(Primitive, Id, Offset * (PrimitiveCustomDataFloatCount / 4)));
			PayloadUpload.Add(Offset, Data);
		};
		for (const auto& Update : State->PrimitivesToUpdate)
		{
			const uint32 Id = Update.Index.Index;
			auto& Entry = State->Entries[Id];
			Entry.UpdateIndex = INDEX_NONE_U32;
			if (!Entry.Info) continue;
			check(!Update.bNeedsRefresh);
			const auto& Info = *Entry.Info;
			const auto Offset = Info.InstanceSceneDataOffset;
			const auto* Source = Info.GetProxy().GetInstanceSceneDataBuffers();
			const bool Full = Update.WillRefreshInstances();
			if (Update.DirtyState != EGPUSceneDirtyState::None || !Update.TransformRows.empty())
			{
				const auto Primitive = FState::BuildPrimitive(Info);
				PrimitiveUpload.Add(Id, Primitive);
				if (Full && !Source) AddSingle(Id, Offset, Primitive, Info.GetProxy().GetDefaultInstanceCustomData());
			}
			for (uint32 I = 0; I < Update.Packed.size(); ++I)
			{
				InstanceUpload.Add(Offset + (Full ? I : Update.TransformRows[I]), Update.Packed[I]);
				if (Full) PayloadUpload.Add(Offset + I, Source->GetByRelativeId(I).CustomData);
			}
			for (uint32 Row : Update.PayloadRows)
				PayloadUpload.Add(Offset + Row, Source->GetByRelativeId(Row).CustomData);
		}
		State->PrimitivesToUpdate.clear();
		for (const auto& Row : Context.DynamicPrimitives)
		{
			PrimitiveUpload.Add(Row.PrimitiveId, Row.Primitive);
			AddSingle(Row.PrimitiveId, Row.InstanceId, Row.Primitive, Row.Payload);
		}
		Context.DynamicPrimitives.clear();
		std::move(PrimitiveUpload).Upload(Graph, Primitives, "GPUScene.Primitives");
		std::move(InstanceUpload).Upload(Graph, Instances, "GPUScene.Instances");
		std::move(PayloadUpload).Upload(Graph, Payload, "GPUScene.Payload");
		Parameters.GPUScenePrimitiveSceneData = Graph.CreateSRV(Primitives);
		Parameters.GPUSceneInstanceSceneData = Graph.CreateSRV(Instances);
		Parameters.GPUSceneInstancePayloadData = Graph.CreateSRV(Payload);
		return Graph.CreateUniformBuffer(Parameters);
	}

	auto FGPUScene::GetStatistics() const -> FGPUSceneStatistics
	{
		CheckRenderingThread();
		auto Result = State->Statistics;
		for (const auto* Buffer : {&State->PrimitiveBuffer, &State->InstanceBuffer, &State->PayloadBuffer})
			if (*Buffer) Result.CapacityBytes += (*Buffer)->GetSize();
		return Result;
	}

	auto FGPUScene::ReleaseRHI() -> void
	{
		CheckRenderingThread();
		State->PrimitiveBuffer = {}; State->InstanceBuffer = {}; State->PayloadBuffer = {};
		State->RangesToClear.clear();
		State->bUpdateAllPrimitives = true;
	}

	auto FGPUScene::IsInstanceActive(const FPrimitiveSceneInfo& Info, uint32 Id) const -> bool
	{
		if (!Info.bHasInactiveInstances) return true;
		if (Info.NumInstanceSceneDataEntries == 1) return false;
		const uint32 Row = Id - Info.InstanceSceneDataOffset;
		constexpr uint32 Width = FState::FInstanceBlock::Width;
		const auto& Masks = State->Entries[Info.GetPersistentIndex().Index].InstanceBlocks[Row / Width].Masks;
		return ((Masks[0] | Masks[1]) & (uint64(1) << (Row % Width))) != 0;
	}

	auto FGPUScene::FindInstanceId(FPersistentPrimitiveIndex Primitive, FPrimitiveInstanceId StableInstanceId) const -> std::optional<uint32>
	{
		const auto* Info = GetPrimitiveSceneInfo(Primitive);
		if (!Info) return {};
		const auto* Source = Info->GetProxy().GetInstanceSceneDataBuffers();
		if (!Source) return {};
		if (const auto Row = Source->FindRelativeId(StableInstanceId))
			return Info->InstanceSceneDataOffset + *Row;
		return {};
	}
}
