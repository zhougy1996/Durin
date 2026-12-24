#pragma once

#include "CoreMinimal.h"
#include "Renderers/MeshPipelineDescription.h"
#include "RHIResources.h"

namespace Durin
{
	class FVertexFactoryInputBinding;

	struct FMeshMaterialUniforms
	{
		FRHIUniformBufferRange Uniform;
		std::vector<FRHIUniformBufferRange> CollectionUniforms;
	};

	namespace RendererPrivate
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

		// Each primitive retains its own material owners even when the draw is shared.
		struct FCachedMeshDrawCommandSource
		{
			FCachedMeshDrawCommandInfo Info;
			std::array<uint64, 2> Bindings{};
			const FVertexFactoryInputBinding* Input = nullptr;
			FMeshMaterialUniforms Material;
		};
	}
}
