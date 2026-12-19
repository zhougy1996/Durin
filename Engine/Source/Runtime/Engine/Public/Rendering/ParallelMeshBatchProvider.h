#pragma once

#include "Rendering/PrimitiveSceneProxy.h"

namespace Durin
{
	// Opt in only for immutable providers. Collection and default instance data
	// can run concurrently for different views. Mutable proxies stay on RenderThread.
	class FParallelMeshBatchProvider : public FPrimitiveSceneProxy
	{
	public:
		virtual auto GetParallelLODs() const -> std::span<const FMeshLODSelectionEntry> { return {}; }
	};
}
