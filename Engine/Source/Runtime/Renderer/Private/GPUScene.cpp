#include "GPUScene.h"
#include "Rendering/InstanceSceneDataBuffers.h"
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
		std::weak_ptr<void> BuilderLifetime;
		FBufferRHIRef Primitive, Instance, Payload;
		FGPUSceneResourceParameters Parameters;
		uint64 ResourceGeneration = 0;
		bool bRebuilt = false;
		bool bCompleted = false;

		auto BelongsTo(const FRDGBuilder& Builder) const -> bool
		{
			return !BuilderLifetime.expired() && Graph == &Builder;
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
			uint64 Generation = 0;
			uint8 DirtyState = 0;
			uint32 TransformBatch = INDEX_NONE_U32;
			std::vector<uint32> InstanceIds;
			std::unique_ptr<FInstanceBlock[]> InstanceBlocks;
			auto WillRefreshInstances() const -> bool
			{
				return DirtyState && DirtyState != static_cast<uint8>(EGPUSceneDirtyState::PrimitiveCustomData);
			}
		};
		struct FQueuedUpdate
		{
			FGPUScenePrimitiveHandle Handle;
			FPrimitiveInstanceId PayloadId{}; // Zero selects the primitive's accumulated dirty flags.
		};
		struct FFreeRange
		{
			uint32 Offset = 0, Count = 0;
		};
		std::vector<FEntry> Entries;
		std::vector<FPrimitiveSceneShaderData> Primitives;
		std::vector<FInstanceSceneShaderData> Instances;
		std::vector<FPrimitiveCustomData> Payload;
		FDirtyRecords PrimitiveDirty, InstanceDirty, PayloadDirty;
		std::vector<FQueuedUpdate> PrimitivesToUpdate;
		std::vector<std::vector<uint32>> TransformBatches;
		std::vector<FFreeRange> FreePrimitives, FreeInstances;
		FBufferRHIRef PrimitiveBuffer, InstanceBuffer, PayloadBuffer;
		uint32 CommittedNumPrimitives = 0, CommittedNumInstances = 0;
		std::weak_ptr<FGPUSceneUpdate> Pending;
		uint64 Revision = 0, PersistentRevision = 1, ResourceGeneration = 1;
		std::unordered_map<uint64, FGPUSceneDynamicAllocation> DynamicAllocations;
        FGPUSceneStatistics Statistics;

		auto RequireNoPendingUpdate() const -> void
		{
			const auto Active = Pending.lock();
			requiref(!Active || Active->bCompleted || Active->BuilderLifetime.expired(), "GPUScene mutation must follow graph completion or abandonment.");
		}
		static auto TakeRange(std::vector<FFreeRange>& Free, uint32 Count) -> std::optional<uint32>
		{
			std::ranges::sort(Free, {}, &FFreeRange::Offset);
			for (size_t Index = 1; Index < Free.size();)
			{
				auto& Previous = Free[Index - 1];
				const auto& Current = Free[Index];
				if (Previous.Offset + Previous.Count == Current.Offset)
				{ Previous.Count += Current.Count; Free.erase(Free.begin() + Index); }
				else ++Index;
			}
			for (auto It = Free.begin(); It != Free.end(); ++It)
				if (It->Count >= Count)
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
		auto FreeDynamic(const FGPUSceneDynamicAllocation& Allocation) -> void
		{
			const auto Found = DynamicAllocations.find(Allocation.Id); require(Found != DynamicAllocations.end());
			const auto Range = Found->second;
			FreePrimitives.push_back({Range.PrimitiveOffset, Range.Count});
			FreeInstances.push_back({Range.InstanceOffset, Range.Count});
			DynamicAllocations.erase(Found);
		}
		auto FreeInstanceRange(FPrimitiveSceneInfo& Info) -> void
		{
			if (Info.NumInstanceSceneDataEntries == 0) return;
			FreeInstances.push_back({Info.InstanceSceneDataOffset, Info.NumInstanceSceneDataEntries});
			for (uint32 Index = Info.InstanceSceneDataOffset; Index < Info.InstanceSceneDataOffset + Info.NumInstanceSceneDataEntries; ++Index)
			{
				Store(Instances, InstanceDirty, Index, FInstanceSceneShaderData{});
				Store(Payload, PayloadDirty, Index, FPrimitiveCustomData{});
			}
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

		auto Refresh(FPrimitiveSceneInfo& Info, uint8 Dirty, std::span<const uint32> TransformRows) -> void
		{
			const uint32 PrimitiveIndex = Info.GetPersistentIndex().Index;
			const auto& Proxy = Info.GetProxy();
			if (TransformRows.empty() && Dirty == static_cast<uint8>(EGPUSceneDirtyState::PrimitiveCustomData))
			{
				auto Updated = Primitives[PrimitiveIndex];
				if (Updated.IsActive()) Updated.SetCustomData(Proxy.GetCustomPrimitiveData());
				Store(Primitives, PrimitiveDirty, PrimitiveIndex, Updated);
				return;
			}
			const auto* Source = Proxy.GetInstanceSceneDataBuffers();
			const uint32 Count = Source ? static_cast<uint32>(Source->GetInstances().size()) : 1u;
			auto& SourceIds = Entries[PrimitiveIndex].InstanceIds;
			SourceIds.resize(Count);
			if (Count != Info.NumInstanceSceneDataEntries)
			{
				FreeInstanceRange(Info);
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
			const auto Primitive = FPrimitiveUniformShaderParametersBuilder()
				.WorldBounds(Info.GetWorldBounds()).CustomPrimitiveData(Proxy.GetCustomPrimitiveData())
				.InstanceSceneData(Info.InstanceSceneDataOffset, Count).Build(Proxy.GetLocalToWorld());
			Store(Primitives, PrimitiveDirty, PrimitiveIndex, Primitive.value_or(FPrimitiveSceneShaderData{}));
			FInstanceGroupBuilder Builder{Info, Entries[PrimitiveIndex].InstanceBlocks,
				TransformRows.empty() ? int8(0) : Info.DenseInstanceWinding};
			if (!TransformRows.empty())
			{
				for (uint32 Id : TransformRows)
					Store(Instances, InstanceDirty, Info.InstanceSceneDataOffset + Id, PackInstance(Builder, *Source, Id));
				Builder.Publish();
				return;
			}
			for (uint32 RelativeId = 0; RelativeId < Count; ++RelativeId)
			{
				const uint32 Index = Info.InstanceSceneDataOffset + RelativeId;
				const uint32 PayloadOffset = Index * (PrimitiveCustomDataFloatCount / 4);
				FInstanceSceneShaderData Packed;
				if (Source)
				{
					const auto& Item = Source->GetByRelativeId(RelativeId);
					SourceIds[RelativeId] = Item.Id.Id;
					Store(Payload, PayloadDirty, Index, Item.CustomData);
					Packed = PackInstance(Builder, *Source, RelativeId);
				}
				else
				{
					SourceIds[RelativeId] = 0;
					Store(Payload, PayloadDirty, Index, Proxy.GetDefaultInstanceCustomData());
					Packed = FInstanceSceneShaderData::FromPrimitive(Primitives[PrimitiveIndex], PrimitiveIndex, PayloadOffset);
					Info.bHasInactiveInstances = !Packed.IsActive();
					Info.DenseInstanceWinding = 0;
				}
				Store(Instances, InstanceDirty, Index, Packed);
			}
			Builder.Publish();
		}
	};

	FGPUScene::FGPUScene() : State(std::make_unique<FState>()) {}
	FGPUScene::~FGPUScene() = default;
	auto FGPUScene::GetPersistentRevision() const -> uint64 { return State->PersistentRevision; }

	auto FGPUScene::AllocateDynamicPrimitiveRange(uint32 Count) -> FGPUSceneDynamicAllocation
	{
		CheckRenderingThread(); State->RequireNoPendingUpdate();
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
		const auto Primitive = FPrimitiveUniformShaderParametersBuilder().WorldBounds(Bounds)
		.CustomPrimitiveData(PrimitiveData).InstanceSceneData(InstanceId, 1).Build(Transform);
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
		// Only the allocator changes here. Pending uploads own their bytes, and
		// RequireNoPendingUpdate gates every allocation that could reuse them.
		State->FreeDynamic(Allocation);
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
		return FindPrimitiveByHandle(Handle);
	}
	auto FGPUScene::FindPrimitiveByHandle(FGPUScenePrimitiveHandle Handle) const -> FPrimitiveSceneInfo*
	{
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
		State->PrimitivesToUpdate.push_back({Info.GPUSceneHandle});
		++State->PersistentRevision;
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
			if (!Entry.DirtyState && Entry.TransformBatch == INDEX_NONE_U32)
				State->PrimitivesToUpdate.push_back({{PrimitiveIndex, Entry.Generation}});
			Entry.DirtyState |= static_cast<uint8>(Dirty);
			++State->PersistentRevision;
			++State->Revision;
		}
		return true;
	}

	auto FGPUScene::QueueInstancePayload(const FPrimitiveSceneInfo& Info, FPrimitiveInstanceId Id) -> void
	{
		CheckRenderingThread();
		// An unpublished primitive will gather the current proxy rows when added.
		if (FindPrimitiveByHandle(Info.GPUSceneHandle) != &Info) return;
		if (State->Entries[Info.GetPersistentIndex().Index].WillRefreshInstances()) return;
		State->PrimitivesToUpdate.push_back({Info.GPUSceneHandle, Id});
		++State->PersistentRevision;
		++State->Revision;
	}

	auto FGPUScene::QueueInstanceTransforms(const FPrimitiveSceneInfo& Info, std::vector<uint32> RelativeIds) -> void
	{
		CheckRenderingThread();
		if (FindPrimitiveByHandle(Info.GPUSceneHandle) != &Info) return;
		auto& Entry = State->Entries[Info.GetPersistentIndex().Index];
		if (Entry.WillRefreshInstances()) return;
		if (Entry.TransformBatch == INDEX_NONE_U32)
		{
			if (!Entry.DirtyState) State->PrimitivesToUpdate.push_back({Info.GPUSceneHandle});
			Entry.TransformBatch = static_cast<uint32>(State->TransformBatches.size());
			State->TransformBatches.push_back(std::move(RelativeIds));
		}
		else
		{
			auto& Batch = State->TransformBatches[Entry.TransformBatch];
			Batch.insert(Batch.end(), RelativeIds.begin(), RelativeIds.end());
		}
		++State->PersistentRevision;
		++State->Revision;
	}

	auto FGPUScene::RemovePrimitive(FPrimitiveSceneInfo& Info) -> void
	{
		CheckRenderingThread(); State->RequireNoPendingUpdate();
		const auto Handle = Info.GPUSceneHandle;
		if (!Handle.PersistentPrimitiveIndex.IsValid()) return;
		auto& Entry = State->Entries[Handle.PersistentPrimitiveIndex.Index];
		require(Entry.Info == &Info && Entry.Generation == Handle.Generation);
		State->FreeInstanceRange(Info);
		FState::Store(State->Primitives, State->PrimitiveDirty, Handle.PersistentPrimitiveIndex.Index, FPrimitiveSceneShaderData{});
		State->FreePrimitives.push_back({Handle.PersistentPrimitiveIndex.Index, 1});
		Entry.Info = nullptr; Entry.DirtyState = 0;
		Entry.TransformBatch = INDEX_NONE_U32;
		Entry.InstanceIds.clear();
		Info.GPUSceneHandle = {};
		++State->PersistentRevision;
		++State->Revision;
	}

	auto FGPUScene::UpdateCPUData() -> void
	{
		CheckRenderingThread();
		if (State->PrimitivesToUpdate.empty()) return;
		State->RequireNoPendingUpdate();
		for (const auto& [Handle, PayloadId] : State->PrimitivesToUpdate)
		{
			++State->Statistics.CPUPrimitiveUpdateVisits;
			auto* Info = FindPrimitiveByHandle(Handle);
			if (!Info) continue;
			auto& Entry = State->Entries[Handle.PersistentPrimitiveIndex.Index];
			if (!PayloadId.IsValid())
			{
				const auto Batch = std::exchange(Entry.TransformBatch, INDEX_NONE_U32);
				std::span<const uint32> TransformRows;
				if (Batch != INDEX_NONE_U32 && !Entry.WillRefreshInstances())
					TransformRows = State->TransformBatches[Batch];
				State->Refresh(*Info, std::exchange(Entry.DirtyState, uint8(0)), TransformRows);
				continue;
			}
			// A later replacement supersedes earlier patches. Resolve offsets only after admission.
			if (Entry.WillRefreshInstances()) continue;
			const auto Offset = FindInstanceId(Handle.PersistentPrimitiveIndex, PayloadId);
			if (!Offset) continue; // A coalesced replacement may already have retired this ID.
			const auto* Source = Info->GetProxy().GetInstanceSceneDataBuffers();
			require(Source);
			const auto& Row = Source->GetByRelativeId(*Offset - Info->InstanceSceneDataOffset);
			FState::Store(State->Payload, State->PayloadDirty, *Offset, Row.CustomData);
		}
		State->PrimitivesToUpdate.clear();
		State->TransformBatches.clear();
	}
	auto FGPUScene::Update(FRDGBuilder& Graph) -> FGPUSceneUpdateResult
	{
		State->RequireNoPendingUpdate();
		if (const auto Previous = State->Pending.lock())
			requiref(!Previous->BelongsTo(Graph), "GPUScene update requires a fresh graph");
		requiref(State->PrimitivesToUpdate.empty(), "Publish scene changes before recording GPUScene uploads.");
		if (!IsInitialized()) InitResource(FRHICommandListImmediate::Get());

		auto Transaction = std::make_shared<FGPUSceneUpdate>();
		// Resolve the entire candidate set before recording writes to any reused buffer.
		constexpr auto PrimitiveName = "GPUScene.PrimitiveSceneData";
		constexpr auto InstanceName = "GPUScene.InstanceSceneData";
		constexpr auto PayloadName = "GPUScene.InstancePayloadData";
		auto Prepare = []<typename T>(const std::vector<T>& Values, const FBufferRHIRef& Existing, const char* Name) -> FBufferRHIRef
		{
			const auto RequiredCount = std::max<size_t>(1, Values.size());
			if (Existing && Existing->GetSize() / sizeof(T) >= RequiredCount) return Existing;
			uint64 Capacity = 1;
			while (Capacity < RequiredCount) Capacity *= 2;
			require(Capacity * sizeof(T) <= UINT32_MAX);
			const auto Flags = EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy;
			return GDynamicRHI->RHICreateBuffer(FRHICommandListImmediate::Get(),
				FRHIBufferCreateDesc::Create(Name, static_cast<uint32>(Capacity * sizeof(T)), 16, Flags));
		};
		Transaction->Primitive = Prepare(State->Primitives, State->PrimitiveBuffer, PrimitiveName);
		if (!Transaction->Primitive) return {};
		Transaction->Instance = Prepare(State->Instances, State->InstanceBuffer, InstanceName);
		if (!Transaction->Instance) return {};
		Transaction->Payload = Prepare(State->Payload, State->PayloadBuffer, PayloadName);
		if (!Transaction->Payload) return {};

		Transaction->Graph = &Graph;
		Transaction->ResourceGeneration = State->ResourceGeneration;
		Transaction->BuilderLifetime = Graph.GetBuilderLifetime();
		Graph.AllocObject<std::shared_ptr<FGPUSceneUpdate>>(Transaction);
		State->Pending = Transaction;
		FGPUSceneUpdateResult Result;
		Result.Update = Transaction; Result.Revision = State->Revision;
		auto Upload = [&]<typename T>(const std::vector<T>& Values, FState::FDirtyRecords& Dirty,
			const FBufferRHIRef& Existing, const FBufferRHIRef& Destination, const char* Name) -> FRDGBufferSRVRef
		{
			constexpr auto ReadAccess = ERHIAccess::GraphicsShaderRead;
			const bool Rebuild = Destination != Existing;
			const auto Buffer = Graph.RegisterExternalBuffer(Destination, Name, Rebuild ? ERHIAccess::None : ReadAccess, ReadAccess);
			const uint32 Bytes = Destination->GetSize();
			if (Rebuild)
			{
				FByteBuffer Initial(Bytes);
				const auto Source = std::as_bytes(std::span(Values));
				std::ranges::copy(Source, Initial.begin());
				Graph.QueueBufferUploadOwned(Buffer, 0, std::move(Initial));
				Result.UploadBytes += Bytes; ++Result.UploadRanges; ++Result.BufferRebuilds;
			}
			else
			{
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
			return Graph.CreateSRV(Buffer);
		};
		Result.Parameters.GPUScenePrimitiveSceneData = Upload(State->Primitives, State->PrimitiveDirty, State->PrimitiveBuffer, Transaction->Primitive, PrimitiveName);
		Result.Parameters.GPUSceneInstanceSceneData = Upload(State->Instances, State->InstanceDirty, State->InstanceBuffer, Transaction->Instance, InstanceName);
		Result.Parameters.GPUSceneInstancePayloadData = Upload(State->Payload, State->PayloadDirty, State->PayloadBuffer, Transaction->Payload, PayloadName);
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
		if (const auto Pending = State->Pending.lock(); Pending && !Pending->bCompleted && Pending->BelongsTo(Graph))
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
		if (!Pending) return false;
		require(State->Pending.lock() == Pending && !Pending->bCompleted && Pending->BelongsTo(Graph));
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
		return true;
	}

    auto FGPUScene::GetStatistics() const -> FGPUSceneStatistics
    {
        CheckRenderingThread();
        auto Result = State->Statistics;
        Result.MirrorCapacityBytes = State->Primitives.capacity() * sizeof(FPrimitiveSceneShaderData)
            + State->Instances.capacity() * sizeof(FInstanceSceneShaderData) + State->Payload.capacity() * sizeof(FPrimitiveCustomData);
        for (const auto& Buffer : GetResourceBuffers()) if (Buffer) Result.CapacityBytes += Buffer->GetSize();
		Result.UpdateQueueCapacityBytes = State->PrimitivesToUpdate.capacity() * sizeof(FState::FQueuedUpdate);
		Result.UpdateQueueCapacityBytes += State->TransformBatches.capacity() * sizeof(std::vector<uint32>);
		for (const auto& Batch : State->TransformBatches) Result.UpdateQueueCapacityBytes += Batch.capacity() * sizeof(uint32);
		for (const auto* Dirty : {&State->PrimitiveDirty, &State->InstanceDirty, &State->PayloadDirty})
			Result.UpdateQueueCapacityBytes += Dirty->Indices.capacity() * sizeof(uint32) + (Dirty->Membership.capacity() + 7) / 8;
        return Result;
    }

	auto FGPUScene::RecordInstanceIdUpload(uint32 Bytes, bool CreatesBuffer) -> void
	{
		if (CreatesBuffer) ++State->Statistics.InstanceIdBufferCreates;
		State->Statistics.InstanceIdUploadBytes += Bytes;
	}

	auto FGPUScene::ReleaseRHI() -> void
	{
		CheckRenderingThread();
		State->PrimitiveBuffer = {}; State->InstanceBuffer = {}; State->PayloadBuffer = {};
		State->CommittedNumPrimitives = 0; State->CommittedNumInstances = 0;
		++State->ResourceGeneration;
		State->PrimitiveDirty.MarkAll();
		State->InstanceDirty.MarkAll();
		State->PayloadDirty.MarkAll();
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
