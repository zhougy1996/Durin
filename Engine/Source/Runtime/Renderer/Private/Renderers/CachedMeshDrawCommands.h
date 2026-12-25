#pragma once

#include "Containers/PagedSparseArray.h"
#include "Renderers/CachedMeshDrawCommandInfo.h"
#include "Renderers/MeshDrawCommand.h"

namespace Durin::RendererPrivate
{
	struct FCachedMeshDrawCommand
	{
		auto MatchesForCachedStorage(const FCachedMeshDrawCommand& Other) const -> bool;

		// A direct entry or shared bucket owns the pipeline until after command destruction.
		FMeshDrawPipelineKey Pipeline;
		FMeshDrawCommand Command;
	};

	struct FCachedPassMeshDrawList
	{
		TPagedSparseArray<FCachedMeshDrawCommand> Commands;
	};

	class FStateBucketMap
	{
	public:
		auto Acquire(FCachedMeshDrawCommand&& Draw) -> int32;
		auto Release(int32 Id) -> void;
		auto Find(int32 Id) const -> const FCachedMeshDrawCommand*;
		auto Reset() -> void;

	private:
		struct FStateBucket
		{
			FCachedMeshDrawCommand Draw;
			uint32 Hash;
			uint32 Num;
		};
		TPagedSparseArray<FStateBucket> Buckets;
		std::unordered_multimap<uint32, int32> Lookup;
	};

	struct FSelectedStaticCommand
	{
		FCachedMeshDrawCommandInfo Source;
		const FMeshDrawCommand* Command = nullptr;
	};
}
