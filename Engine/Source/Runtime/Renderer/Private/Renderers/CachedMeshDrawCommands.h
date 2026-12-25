#pragma once

#include "Containers/PagedSparseArray.h"
#include "Renderers/CachedMeshDrawCommandInfo.h"
#include "Renderers/GraphicsMinimalPipelineState.h"
#include "Renderers/MeshDrawCommand.h"

namespace Durin::RendererPrivate
{
	struct FCachedPassMeshDrawList
	{
		TPagedSparseArray<FMeshDrawCommand> Commands;
	};

	class FStateBucketMap
	{
	public:
		auto Acquire(FMeshDrawCommand&& Draw, FXxHash64 FactoryKey, FXxHash64 LayoutKey) -> int32;
		auto Release(int32 Id) -> FGraphicsMinimalPipelineStateId;
		auto Find(int32 Id) const -> const FMeshDrawCommand*;
		auto Reset() -> void;

	private:
		struct FStateBucket
		{
			FMeshDrawCommand Draw;
			FXxHash64 FactoryKey, LayoutKey;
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
