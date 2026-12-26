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

		static auto Store(FPrimitiveSceneInfo& Owner, FGraphicsMinimalPipelineStateRef Pipeline,
			FMeshDrawCommand Command, EMeshPipelinePass Pass = EMeshPipelinePass::Forward)
		{
			return FCachedPassMeshDrawListContextDeferred::StoreCommand(Owner, 0,
				std::move(Pipeline), Pass, std::move(Command));
		}
	};
}
