#include "Renderers/CachedMeshDrawCommands.h"
#include "Renderers/MeshDrawCommandMetadata.h"
#include "PSOPrecache.h"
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

	auto FMeshDrawCommand::GetStateBucketHash(const FVertexDeclarationElementList& Elements) const -> std::optional<uint32>
	{
		const auto Count = std::visit([](const auto& Args) { return Args.InstanceCount; }, DrawParameters);
		if (!HasSingleInstanceGeometry(Count, Elements)) return std::nullopt;
		return GetDynamicInstancingHash();
	}

	auto FStateBucketMap::Acquire(FMeshDrawCommand&& Draw, uint32 Hash) -> int32
	{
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

	auto FPrimitiveSceneInfo::RemoveCachedMeshDrawCommands() -> void
	{
		if (Scene) Scene->WaitForCacheMeshDrawCommandsTask();
		++StaticMeshCommandRevision;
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
		std::ranges::fill(StaticMeshRelevances, FStaticMeshBatchRelevance{});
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
}
