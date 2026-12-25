#pragma once

#include "Renderers/MeshPassProcessor.h"
#include "SceneInfo.h"

namespace Durin::RendererPrivate
{
	// Synthetic one-mesh fixtures exercise bucket collisions and resource lifetimes.
	struct FCachedCommandTestAccess
	{
		static void Prepare(FPrimitiveSceneInfo& Owner, uint64 Mask)
		{
			Owner.PrepareStaticMeshCommandInfos({{.CommandInfosMask = Mask}});
		}

		static auto Store(FPrimitiveSceneInfo& Owner, FMeshDrawPipelineKey Pipeline, FMeshDrawCommand Command,
			const FVertexFactoryInputBinding* Input = nullptr, FMeshMaterialUniforms Material = {})
		{
			return FCachedPassMeshDrawListContextDeferred::StoreCommand(Owner, 0,
				std::move(Pipeline), std::move(Command), Input, std::move(Material));
		}
	};
}
