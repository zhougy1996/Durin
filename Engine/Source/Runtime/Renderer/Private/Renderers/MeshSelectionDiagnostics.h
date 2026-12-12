#pragma once

#include "CoreMinimal.h"
#include "CoreGlobals.h"
#include "Renderers/MeshPipelineDescription.h"

namespace Durin::RendererPrivate
{
	// Temporary work-count probe. Never enable it for timing runs. The resolved
	// view address correlates events within one submission, not across frames.
	inline auto IsMeshSelectionTraceEnabled() -> bool
	{
#if DURIN_BUILD_SHIPPING
		return false;
#else
		static const bool Enabled = [] {
			const char* Value = std::getenv("DURIN_MESH_SELECTION_TRACE");
			return Value && std::string_view(Value) == "1";
		}();
		return Enabled;
#endif
	}

	inline void TraceMeshSelection(const void* View, EMeshPipelinePass Pass, const char* Event, size_t Count = 1)
	{
		if (IsMeshSelectionTraceEnabled())
			DURIN_INFO("MeshSelection frame={} view={} pass={} event={} count={}",
				GRenderFrameCounterRenderThread, View, static_cast<uint32>(Pass), Event, Count);
	}

	inline void TraceMeshView(const void* View, const char* Event, size_t Count = 1)
	{
		if (IsMeshSelectionTraceEnabled())
			DURIN_INFO("MeshSelection frame={} view={} pass=all event={} count={}",
				GRenderFrameCounterRenderThread, View, Event, Count);
	}
}
