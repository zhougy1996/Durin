#include "Renderers/CachedMeshDrawCommands.h"
#include "Renderers/MeshPassProcessor.h"
#include "SceneInfo.h"
#include "Scene.h"

namespace Durin::RendererPrivate
{
	namespace
	{
		auto Combine(size_t& Hash, uint64 Value) -> void
		{ Hash ^= std::hash<uint64>{}(Value) + 0x9e3779b97f4a7c15ull + (Hash << 6) + (Hash >> 2); }
		auto BindingHash(const FMeshDrawShaderBindings& Bindings) -> size_t
		{
			size_t Hash = reinterpret_cast<uintptr_t>(Bindings.Shader);
			for (const auto& Binding : Bindings.Parameters)
			{
				Combine(Hash, reinterpret_cast<uintptr_t>(Binding.Resource));
				for (uint64 Value : {uint64(Binding.SetIndex), uint64(Binding.BindingIndex), uint64(Binding.ArrayElement),
					uint64(Binding.Type), uint64(Binding.Offset), uint64(Binding.Size), uint64(Binding.ResourceIndex)}) Combine(Hash, Value);
			}
			return Hash;
		}

		auto CanMatch(const FMeshDrawCommand& Draw) -> bool
		{
			return Draw.bFinalized && !Draw.IndirectArgs && Draw.CachedPipelineId;
		}

		auto MatchesStreamsAndBindings(const FMeshDrawCommand& A, const FMeshDrawCommand& B) -> bool
		{
			return A.IndexBuffer == B.IndexBuffer && A.IndexBufferOffset == B.IndexBufferOffset
				&& A.DepthBias == B.DepthBias && A.VertexStreams == B.VertexStreams
				&& A.VertexBindings == B.VertexBindings && A.FragmentBindings == B.FragmentBindings;
		}
	}

	auto FMeshDrawCommand::MatchesForDynamicInstancing(const FMeshDrawCommand& Other) const -> bool
	{
		if (!CanMatch(*this) || !CanMatch(Other) || CachedPipelineId != Other.CachedPipelineId)
			return false;
#if DURIN_WITH_EDITOR
		if (bUsesMaterialView != Other.bUsesMaterialView) return false;
#endif
#if PSO_PRECACHING_VALIDATE && MESH_DRAW_COMMAND_DEBUG_DATA
		// Only uncovered PSOs use the submitting factory to classify a miss.
		const auto CanTrack = [](const FMeshDrawCommandDebugData& Data) {
			return PSOPrecacheValidation::CanReportMiss(Data.PSOCollectorIndex, Data.VertexFactoryType);
		};
		if (CanTrack(DebugData) != CanTrack(Other.DebugData)) return false;
#endif
		return DrawParameters == Other.DrawParameters && MatchesStreamsAndBindings(*this, Other);
	}

	auto FMeshDrawCommand::GetDynamicInstancingHash() const -> uint32
	{
		size_t Hash = CachedPipelineId.GetHash();
		Combine(Hash, BindingHash(VertexBindings)); Combine(Hash, BindingHash(FragmentBindings));
		Combine(Hash, reinterpret_cast<uintptr_t>(IndexBuffer)); Combine(Hash, IndexBufferOffset);
		for (const auto& Stream : VertexStreams)
		{
			Combine(Hash, Stream.StreamIndex); Combine(Hash, reinterpret_cast<uintptr_t>(Stream.VertexBuffer));
			Combine(Hash, Stream.Offset); Combine(Hash, Stream.Stride);
		}
		Combine(Hash, DrawParameters.index());
		std::visit([&](const auto& Draw) {
			Combine(Hash, Draw.InstanceCount); Combine(Hash, Draw.FirstInstance);
			if constexpr (std::same_as<std::decay_t<decltype(Draw)>, FRHIDrawArguments>)
			{ Combine(Hash, Draw.VertexCount); Combine(Hash, Draw.FirstVertex); }
			else { Combine(Hash, Draw.IndexCount); Combine(Hash, Draw.FirstIndex); Combine(Hash, uint32(Draw.VertexOffset)); }
		}, DrawParameters);
		for (float Bias : DepthBias) Combine(Hash, std::hash<float>{}(Bias));
		return uint32(Hash) ^ uint32(Hash >> 32);
	}

	auto FStateBucketMap::Acquire(FMeshDrawCommand&& Draw) -> int32
	{
		const auto Hash = Draw.GetDynamicInstancingHash();
		const auto [First, Last] = Lookup.equal_range(Hash);
		for (auto It = First; It != Last; ++It)
		{
			auto& Bucket = *Buckets.Find(It->second);
			const auto& Stored = Bucket.Draw;
			if (Stored.MatchesForDynamicInstancing(Draw))
			{
				++Bucket.Num;
				return It->second;
			}
		}

		const int32 Id = Buckets.Emplace(std::move(Draw), Hash, 1u);
		try
		{
			Lookup.emplace(Hash, Id);
		}
		catch (...)
		{
			Buckets.Erase(Id);
			throw;
		}
		return Id;
	}

	auto FStateBucketMap::Release(int32 Id) -> FGraphicsMinimalPipelineStateId
	{
		auto* Bucket = Buckets.Find(Id);
		require(Bucket && Bucket->Num > 0);
		const auto PipelineId = Bucket->Draw.CachedPipelineId;
		if (--Bucket->Num != 0) return PipelineId;

		const auto [First, Last] = Lookup.equal_range(Bucket->Hash);
		const auto Found = std::find_if(First, Last, [Id](const auto& Pair) { return Pair.second == Id; });
		require(Found != Last);
		Lookup.erase(Found);
		Buckets.Erase(Id);
		return PipelineId;
	}

	auto FStateBucketMap::Find(int32 Id) const -> const FMeshDrawCommand*
	{
		const auto* Bucket = Buckets.Find(Id);
		return Bucket ? &Bucket->Draw : nullptr;
	}

	auto FStateBucketMap::Reset() -> void
	{
		require(Buckets.size() == 0 && Lookup.empty());
		Buckets.Reset();
		Lookup.rehash(0);
	}
}

namespace Durin
{
	using namespace RendererPrivate;

	// Called either by the sole publisher or after the render thread has joined it.
	auto FPrimitiveSceneInfo::ReleaseCachedMeshDrawCommands() -> void
	{
		for (const auto& Info : StaticMeshCommandInfos)
		{
			if (!Info) continue;
			const auto Slot = static_cast<size_t>(Info.MeshPass);
			FGraphicsMinimalPipelineStateId PipelineId;
			if (Info.StateBucketId != INDEX_NONE)
				PipelineId = Scene->CachedMeshDrawCommandStateBuckets[Slot].Release(Info.StateBucketId);
			else
			{
				auto& Commands = Scene->CachedDrawLists[Slot].Commands;
				const auto* Command = Commands.Find(Info.CommandIndex);
				require(Command);
				PipelineId = Command->CachedPipelineId;
				require(Commands.Erase(Info.CommandIndex));
			}
			ReleasePersistentPipelineState(PipelineId);
			++Scene->CachedCommandRemovalSerial;
		}
		StaticMeshCommandInfos.clear();
	}

	auto FPrimitiveSceneInfo::PrepareStaticMeshCommandInfos(std::vector<FStaticMeshBatchRelevance>&& Relevances) -> void
	{
		require(Scene && IsIndexValid() && StaticMeshes && Relevances.size() == StaticMeshes->Meshes.size());
		const uint64 Keep = ~std::exchange(PendingMeshPasses, UINT64_MAX);
		if (Keep)
		{
			require(StaticMeshRelevances.size() == Relevances.size());
			for (size_t Index = 0; Index < Relevances.size(); ++Index)
				Relevances[Index].CommandInfosMask |= StaticMeshRelevances[Index].CommandInfosMask & Keep;
		}
		size_t Count = 0;
		for (auto& Mesh : Relevances)
		{
			Mesh.CommandInfosBase = static_cast<uint32>(Count);
			Count += std::popcount(Mesh.CommandInfosMask);
			require(Count <= INT32_MAX);
		}
		if (Keep)
		{
			// Compact offsets can move even for untouched passes. Transfer their bucket and PSO references.
			std::vector<FCachedMeshDrawCommandInfo> Next(Count);
			for (size_t Index = 0; Index < Relevances.size(); ++Index)
			{
				const auto& Old = StaticMeshRelevances[Index];
				for (uint64 Bits = Old.CommandInfosMask & Keep; Bits; Bits &= Bits - 1)
				{
					const uint64 Bit = uint64(1) << std::countr_zero(Bits);
					Next[Relevances[Index].GetCommandInfoOffset(Bit)] =
						std::exchange(StaticMeshCommandInfos[Old.GetCommandInfoOffset(Bit)], {});
				}
			}
			ReleaseCachedMeshDrawCommands();
			StaticMeshCommandInfos = std::move(Next);
		}
		else
		{
			ReleaseCachedMeshDrawCommands();
			StaticMeshCommandInfos.resize(Count);
		}
		StaticMeshRelevances = std::move(Relevances);
	}

	auto FScene::SelectStaticCommand(const FPrimitiveSceneInfo& Owner, const FStaticMeshBatchList& List,
		uint32 MeshIndex, EMeshPipelinePass Pass) const -> FSelectedStaticCommand
	{
		if (Owner.GetScene() != this || Owner.StaticMeshes.get() != &List || Pass >= EMeshPipelinePass::Num
			|| MeshIndex >= Owner.StaticMeshRelevances.size()) return {};
		const auto Index = Owner.StaticMeshRelevances[MeshIndex].GetStaticMeshCommandInfoIndex(Pass);
		if (Index == INDEX_NONE) return {};
		const auto& Info = Owner.StaticMeshCommandInfos[Index];
		if (!Info) return {};
		const auto Slot = static_cast<size_t>(Pass);
		const auto* Draw = Info.StateBucketId != INDEX_NONE
			? CachedMeshDrawCommandStateBuckets[Slot].Find(Info.StateBucketId)
			: CachedDrawLists[Slot].Commands.Find(Info.CommandIndex);
		if (!Draw) return {};
		return {Info, Draw};
	}

	auto FCachedPassMeshDrawListContextDeferred::StoreCommand(FPrimitiveSceneInfo& Owner, uint32 MeshIndex,
		FGraphicsMinimalPipelineStateRef Pipeline, EMeshPipelinePass Pass,
		FMeshDrawCommand Command) -> FCachedMeshDrawCommandInfo
	{
		require(Command.bFinalized && Command.bCached && !Command.CachedPipelineId && Pipeline);
		auto& Scene = *Owner.GetScene();
		const auto Index = Owner.GetStaticMeshRelevance(MeshIndex).GetStaticMeshCommandInfoIndex(Pass);
		require(Index != INDEX_NONE);
		auto& Destination = Owner.StaticMeshCommandInfos[Index];
		require(!Destination);

		const auto Slot = static_cast<size_t>(Pass);
		Command.CachedPipelineId = Pipeline.GetId();
		const auto Count = std::visit([](const auto& Args) { return Args.InstanceCount; }, Command.DrawParameters);
		const bool bShare = HasSingleInstanceGeometry(Count, Pipeline->VertexDeclaration->GetElements());

		FCachedMeshDrawCommandInfo Info{.MeshPass = Pass};
		if (bShare)
			Info.StateBucketId = Scene.CachedMeshDrawCommandStateBuckets[Slot].Acquire(std::move(Command));
		else
			Info.CommandIndex = Scene.CachedDrawLists[Slot].Commands.Emplace(std::move(Command));

		Destination = Info;
		// Commit one reference per source, including hits on an existing bucket.
		(void)Pipeline.Detach();
		return Info;
	}
}
