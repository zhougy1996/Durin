#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshSelectionDiagnostics.h"
#include "SceneInfo.h"
#include "RenderingThread.h"

namespace Durin::RendererPrivate
{
	auto FCachedMeshDrawCommandStorage::MakeKey(FStaticMeshLocation Mesh, const FMaterialRenderProxy* Proxy,
		FMeshDrawPipelineKey Pipeline, const FRHIResource* MaterialUniform) -> FKey
	{
		FKey Key;
		Key.Mesh = std::move(Mesh);
		Key.Bindings = {reinterpret_cast<uint64>(Proxy), reinterpret_cast<uint64>(MaterialUniform)};
		Key.Pipeline = std::move(Pipeline);
		return Key;
	}
	FCachedMeshDrawCommandStorage::~FCachedMeshDrawCommandStorage()
	{
		WaitForCacheMeshDrawCommandsTask();
		if (IsInitialized()) ReleaseResource();
		Reset();
		for (auto* Source : Sources) Source->DrawLists = nullptr;
	}
	auto FCachedMeshDrawCommandStorage::Attach(FPrimitiveSceneInfo& Owner) -> void
	{
		if (Owner.DrawLists == this) return;
		if (Owner.DrawLists) Owner.DrawLists->Detach(Owner);
		Sources.insert(&Owner);
		Owner.DrawLists = this;
	}

	auto FCachedMeshDrawCommandStorage::FCachedPassMeshDrawList::FindOrAddStateBucket(FStoredDraw&& Draw) -> int32
	{
		const auto Hash = Draw.Command.GetDynamicInstancingHash();
		const auto [First, Last] = StateBucketLookup.equal_range(Hash);
		for (auto It = First; It != Last; ++It)
		{
			auto& Bucket = *StateBuckets.Find(It->second);
			// Run formation can ignore FirstInstance. A canonical stored draw cannot.
			if (Bucket.Draw.Pipeline == Draw.Pipeline && Bucket.Draw.Command.DrawParameters == Draw.Command.DrawParameters
				&& Draw.Command.MatchesForDynamicInstancing(Bucket.Draw.Command))
			{
				++Bucket.Num;
				return It->second;
			}
		}

		const int32 Id = StateBuckets.Emplace(std::move(Draw), Hash, 1u);
		try
		{
			StateBucketLookup.emplace(Hash, Id);
		}
		catch (...)
		{
			StateBuckets.Erase(Id);
			throw;
		}
		return Id;
	}

	auto FCachedMeshDrawCommandStorage::FCachedPassMeshDrawList::ReleaseStateBucket(int32 Id) -> void
	{
		auto* Bucket = StateBuckets.Find(Id);
		require(Bucket && Bucket->Num > 0);
		if (--Bucket->Num != 0) return;

		const auto [First, Last] = StateBucketLookup.equal_range(Bucket->Hash);
		const auto Found = std::find_if(First, Last, [Id](const auto& Pair) { return Pair.second == Id; });
		require(Found != Last);
		StateBucketLookup.erase(Found);
		StateBuckets.Erase(Id);
	}

	auto FCachedMeshDrawCommandStorage::FCachedPassMeshDrawList::GetDraw(const FCachedMeshDrawCommandInfo& Info) const
		-> const FStoredDraw*
	{
		if (Info.CommandIndex != INDEX_NONE) return Commands.Find(Info.CommandIndex);
		const auto* Bucket = StateBuckets.Find(Info.StateBucketId);
		return Bucket ? &Bucket->Draw : nullptr;
	}

	auto FCachedMeshDrawCommandStorage::RemoveCommand(const FCachedMeshDrawCommandInfo& Info) -> void
	{
		++RemovalSerial;
		auto& Pass = *Passes[static_cast<size_t>(Info.MeshPass)];
		if (Info.StateBucketId != INDEX_NONE)
			Pass.ReleaseStateBucket(Info.StateBucketId);
		else
			require(Pass.Commands.Erase(Info.CommandIndex));
		--NumSources;
	}

	auto FCachedMeshDrawCommandStorage::RemovePrimitive(FPrimitiveSceneInfo& Owner) -> void
	{
		if (Owner.DrawLists != this) return;
		for (const auto& Source : Owner.StaticMeshCommandInfos)
			if (Source.Info) RemoveCommand(Source.Info);
		Owner.StaticMeshCommandInfos.clear();
		std::ranges::fill(Owner.StaticMeshRelevances, FStaticMeshBatchRelevance{});
	}

	auto FCachedMeshDrawCommandStorage::BeginPublication(FPrimitiveSceneInfo& Owner,
		std::vector<FStaticMeshBatchRelevance>&& Relevances) -> void
	{
		Attach(Owner);
		if (!Owner.StaticMeshCommandInfos.empty()) RemovePrimitive(Owner);
		size_t Count = 0;
		for (auto& Mesh : Relevances)
		{
			Mesh.CommandInfosBase = static_cast<uint32>(Count);
			Count += std::popcount(Mesh.CommandInfosMask);
			require(Count <= INT32_MAX);
		}
		Owner.StaticMeshCommandInfos.resize(Count);
		Owner.StaticMeshRelevances = std::move(Relevances);
	}

	auto FCachedMeshDrawCommandStorage::Detach(FPrimitiveSceneInfo& Owner) -> void
	{
		if (Owner.DrawLists != this) return;
		RemovePrimitive(Owner);
		Sources.erase(&Owner);
		Owner.DrawLists = nullptr;
	}

	auto FCachedMeshDrawCommandStorage::Reset() -> void
	{
		WaitForCacheMeshDrawCommandsTask();
		for (auto* Source : Sources) RemovePrimitive(*Source);
		require(NumSources == 0);
		for (auto& Pass : Passes)
		{
			require(!Pass || (Pass->Commands.size() == 0 && Pass->StateBuckets.size() == 0 && Pass->StateBucketLookup.empty()));
			Pass.reset();
		}
	}

	auto FCachedMeshDrawCommandStorage::FindSource(const FPrimitiveSceneInfo& Owner, const FStaticMeshBatchList* List,
		uint32 MeshIndex, EMeshPipelinePass Pass, const FVertexFactoryInputBinding* Input) const
		-> const FCachedMeshDrawCommandSource*
	{
		if (Pass >= EMeshPipelinePass::Num || !List || Owner.DrawLists != this || Owner.StaticMeshes.get() != List
			|| MeshIndex >= Owner.StaticMeshRelevances.size()) return nullptr;
		const int32 Offset = Owner.StaticMeshRelevances[MeshIndex].GetStaticMeshCommandInfoIndex(Pass);
		if (Offset < 0 || static_cast<size_t>(Offset) >= Owner.StaticMeshCommandInfos.size()) return nullptr;
		const auto& Source = Owner.StaticMeshCommandInfos[Offset];
		if (!Source.Info || Source.Info.MeshPass != Pass || (Input && Source.Input != Input)) return nullptr;
		return &Source;
	}

	auto FCachedMeshDrawCommandStorage::SelectStaticCommand(const FPrimitiveSceneInfo& Owner, const FStaticMeshBatchList& List,
		uint32 MeshIndex, EMeshPipelinePass Pass, const FVertexFactoryInputBinding* Input) const -> FSelectedCommand
	{
		const auto* Source = FindSource(Owner, &List, MeshIndex, Pass, Input);
		if (!Source) return {};
		const auto* Draw = Passes[static_cast<size_t>(Pass)]->GetDraw(Source->Info);
		if (!Draw) return {};
		return {Source->Info, &Draw->Command};
	}

	auto FCachedMeshDrawCommandStorage::FindCachedCommand(const FKey& Key, const FPrimitiveSceneInfo& Owner,
		const FVertexFactoryInputBinding* Input) const -> FCachedMeshDrawCommandInfo
	{
		const auto Pass = Key.Pipeline.Selection.Pass;
		const auto* Source = FindSource(Owner, Key.Mesh.List.get(), Key.Mesh.MeshIndex, Pass, Input);
		if (!Source || Source->Bindings != Key.Bindings) return {};
		const auto* Draw = Passes[static_cast<size_t>(Pass)]->GetDraw(Source->Info);
		if (!Draw || Draw->Pipeline != Key.Pipeline) return {};
		return Source->Info;
	}

	auto FCachedMeshDrawCommandStorage::Publish(FKey Key, FMeshDrawCommand Command, FPrimitiveSceneInfo& Owner,
		const FVertexFactoryInputBinding* Input, FMeshMaterialUniforms Material) -> FCachedMeshDrawCommandInfo
	{
		require(Command.bFinalized && Command.bCached && !Command.CachedPipelineId && Key.Pipeline.State);
		const auto& Mesh = Key.Mesh;
		const auto Pass = Key.Pipeline.Selection.Pass;
		if (Pass >= EMeshPipelinePass::Num || !Mesh.List || Mesh.List != Owner.StaticMeshes
			|| Mesh.MeshIndex >= Owner.StaticMeshRelevances.size()) return {};
		Attach(Owner);
		if (IsInRenderingThread() && !IsInitialized()) InitResource(FRHICommandListImmediate::Get());

		auto& Relevance = Owner.StaticMeshRelevances[Mesh.MeshIndex];
		const auto Bit = MeshPassMask(Pass);
		const auto Offset = Relevance.GetCommandInfoOffset(Bit);
		if (!(Relevance.CommandInfosMask & Bit))
		{
			// A single insertion outside a range publication extends the compact mask order.
			require(Owner.StaticMeshCommandInfos.size() < INT32_MAX);
			Owner.StaticMeshCommandInfos.emplace(Owner.StaticMeshCommandInfos.begin() + Offset);
			Relevance.CommandInfosMask |= Bit;
			for (size_t Next = Mesh.MeshIndex + 1; Next < Owner.StaticMeshRelevances.size(); ++Next)
				++Owner.StaticMeshRelevances[Next].CommandInfosBase;
		}

		TraceMeshSelection(nullptr, Pass, "static_publish");
		auto& List = Passes[static_cast<size_t>(Pass)];
		if (!List) List.emplace();
		FStoredDraw Draw{std::move(Key.Pipeline), std::move(Command)};
		Draw.Command.CachedPipelineId = Draw.Pipeline.State.get();
		const bool bShare = std::visit([](const auto& Args) { return Args.InstanceCount == 1; }, Draw.Command.DrawParameters)
			&& std::ranges::none_of(Draw.Pipeline.State->VertexDeclaration->GetElements(),
				[](const auto& Element) { return Element.InputRate == FRHIVertexElementIdentity::EInputRate::Instance; });

		FCachedMeshDrawCommandInfo Info{.MeshPass = Pass};
		if (bShare)
			Info.StateBucketId = List->FindOrAddStateBucket(std::move(Draw));
		else
			Info.CommandIndex = List->Commands.Emplace(std::move(Draw));

		// Acquire first so replacing the last reference to a matching bucket keeps it live.
		auto& Source = Owner.StaticMeshCommandInfos[Offset];
		if (Source.Info) RemoveCommand(Source.Info);
		Source = {Info, Key.Bindings, Input, std::move(Material)};
		++NumSources;
		return Info;
	}

	auto FCachedMeshDrawCommandStorage::ReleaseRHI() -> void { Reset(); }
	auto FCachedMeshDrawCommandStorage::ReleaseRHIForAllResources() -> void
	{
		std::vector<FCachedMeshDrawCommandStorage*> Storages;
		VisitInitializedRenderResources([&](FRenderResource& Resource) {
			if (auto* Storage = dynamic_cast<FCachedMeshDrawCommandStorage*>(&Resource)) Storages.push_back(Storage);
		});
		for (auto* Storage : Storages) Storage->ReleaseResource();
	}
	auto FCachedMeshDrawCommandStorage::SynchronizeCachedMeshDrawCommands(bool bUpdateStaticMeshElements) -> void
	{
		VisitInitializedRenderResources([bUpdateStaticMeshElements](FRenderResource& Resource) {
			if (auto* Storage = dynamic_cast<FCachedMeshDrawCommandStorage*>(&Resource))
			{
				Storage->WaitForCacheMeshDrawCommandsTask();
				Storage->bNeedsStaticMeshElementUpdate |= bUpdateStaticMeshElements;
			}
		});
	}
}
