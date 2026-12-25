#pragma once

#include "CoreMinimal.h"
#include "Renderers/MeshPipelineDescription.h"

namespace Durin::RendererPrivate
{
	// A destination is local to a scene and pass. It cannot establish source membership.
	struct FCachedMeshDrawCommandInfo
	{
		int32 CommandIndex = INDEX_NONE;
		int32 StateBucketId = INDEX_NONE;
		EMeshPipelinePass MeshPass = EMeshPipelinePass::Num;

		explicit operator bool() const
		{
			return MeshPass < EMeshPipelinePass::Num
				&& ((CommandIndex >= 0 && StateBucketId == INDEX_NONE)
					|| (StateBucketId >= 0 && CommandIndex == INDEX_NONE));
		}
		auto operator==(const FCachedMeshDrawCommandInfo&) const -> bool = default;
	};
}
