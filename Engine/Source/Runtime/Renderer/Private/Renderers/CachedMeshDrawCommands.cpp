#include "Renderers/CachedMeshDrawCommands.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshSelectionDiagnostics.h"
#include "SceneInfo.h"
#include "Scene.h"

namespace Durin::RendererPrivate
{
	auto FStateBucketMap::Acquire(FCachedMeshDrawCommand&& Draw) -> int32
	{
		const auto Hash = Draw.Command.GetDynamicInstancingHash();
		const auto [First, Last] = Lookup.equal_range(Hash);
		for (auto It = First; It != Last; ++It)
		{
			auto& Bucket = *Buckets.Find(It->second);
			if (Bucket.Draw.MatchesForCachedStorage(Draw))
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

	auto FStateBucketMap::Release(int32 Id) -> void
	{
		auto* Bucket = Buckets.Find(Id);
		require(Bucket && Bucket->Num > 0);
		if (--Bucket->Num != 0) return;

		const auto [First, Last] = Lookup.equal_range(Bucket->Hash);
		const auto Found = std::find_if(First, Last, [Id](const auto& Pair) { return Pair.second == Id; });
		require(Found != Last);
		Lookup.erase(Found);
		Buckets.Erase(Id);
	}

	auto FStateBucketMap::Find(int32 Id) const -> const FCachedMeshDrawCommand*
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
		for (const auto& Source : StaticMeshCommandInfos)
		{
			const auto& Info = Source.Info;
			if (!Info) continue;
			const auto Slot = static_cast<size_t>(Info.MeshPass);
			if (Info.StateBucketId != INDEX_NONE)
				Scene->CachedMeshDrawCommandStateBuckets[Slot].Release(Info.StateBucketId);
			else
				require(Scene->CachedDrawLists[Slot].Commands.Erase(Info.CommandIndex));
			++Scene->CachedCommandRemovalSerial;
		}
		StaticMeshCommandInfos.clear();
	}

	auto FPrimitiveSceneInfo::PrepareStaticMeshCommandInfos(std::vector<FStaticMeshBatchRelevance>&& Relevances) -> void
	{
		require(Scene && IsIndexValid() && StaticMeshes && Relevances.size() == StaticMeshes->Meshes.size());
		ReleaseCachedMeshDrawCommands();
		size_t Count = 0;
		for (auto& Mesh : Relevances)
		{
			Mesh.CommandInfosBase = static_cast<uint32>(Count);
			Count += std::popcount(Mesh.CommandInfosMask);
			require(Count <= INT32_MAX);
		}
		StaticMeshCommandInfos.resize(Count);
		StaticMeshRelevances = std::move(Relevances);
	}

	auto FScene::SelectStaticCommand(const FPrimitiveSceneInfo& Owner, const FStaticMeshBatchList& List,
		uint32 MeshIndex, EMeshPipelinePass Pass, const FVertexFactoryInputBinding* Input) const -> FSelectedStaticCommand
	{
		if (Owner.GetScene() != this || Owner.StaticMeshes.get() != &List || Pass >= EMeshPipelinePass::Num
			|| MeshIndex >= Owner.StaticMeshRelevances.size()) return {};
		const auto Index = Owner.StaticMeshRelevances[MeshIndex].GetStaticMeshCommandInfoIndex(Pass);
		if (Index == INDEX_NONE) return {};
		const auto& Source = Owner.StaticMeshCommandInfos[Index];
		if (!Source.Info || (Input && Source.Input != Input)) return {};
		const auto Slot = static_cast<size_t>(Pass);
		const auto* Draw = Source.Info.StateBucketId != INDEX_NONE
			? CachedMeshDrawCommandStateBuckets[Slot].Find(Source.Info.StateBucketId)
			: CachedDrawLists[Slot].Commands.Find(Source.Info.CommandIndex);
		if (!Draw) return {};
		return {Source.Info, &Draw->Command};
	}

	auto FCachedPassMeshDrawListContextDeferred::StoreCommand(FPrimitiveSceneInfo& Owner, uint32 MeshIndex,
		FMeshDrawPipelineKey Pipeline, FMeshDrawCommand Command, const FVertexFactoryInputBinding* Input,
		FMeshMaterialUniforms Material) -> FCachedMeshDrawCommandInfo
	{
		require(Command.bFinalized && Command.bCached && !Command.CachedPipelineId && Pipeline.State);
		const auto Pass = Pipeline.Selection.Pass;
		auto& Scene = *Owner.GetScene();
		const auto Index = Owner.GetStaticMeshRelevance(MeshIndex).GetStaticMeshCommandInfoIndex(Pass);
		require(Index != INDEX_NONE);
		auto& Source = Owner.StaticMeshCommandInfos[Index];
		require(!Source.Info);

		TraceMeshSelection(nullptr, Pass, "static_publish");
		const auto Slot = static_cast<size_t>(Pass);
		FCachedMeshDrawCommand Draw{std::move(Pipeline), std::move(Command)};
		Draw.Command.CachedPipelineId = Draw.Pipeline.State.get();
		const auto Count = std::visit([](const auto& Args) { return Args.InstanceCount; }, Draw.Command.DrawParameters);
		const bool bShare = HasSingleInstanceGeometry(Count, Draw.Pipeline.State->VertexDeclaration->GetElements());

		FCachedMeshDrawCommandInfo Info{.MeshPass = Pass};
		if (bShare)
			Info.StateBucketId = Scene.CachedMeshDrawCommandStateBuckets[Slot].Acquire(std::move(Draw));
		else
			Info.CommandIndex = Scene.CachedDrawLists[Slot].Commands.Emplace(std::move(Draw));

		Source = {Info, Input, std::move(Material)};
		return Info;
	}
}
