#pragma once

#include "CoreMinimal.h"
#include "CoreGlobals.h"

namespace Durin::RendererPrivate
{
	struct FMeshWorkSample
	{
		uint64 Frame;
		size_t UncachedStaticMeshes;
		size_t StaticHits, DynamicBuilds, ShaderSelections, Bindings, Pipelines, MaterialChecks;
	};

	// Read on the render thread immediately after a measured family.
	RENDERER_API auto GetLastMeshWorkSample() -> const FMeshWorkSample*;

	// Opt-in work counts for a completed family. Layout addresses identify
	// shader-owned objects only for the duration of this observation.
	struct FMeshWorkCounts
	{
		std::atomic<size_t> UncachedStaticMeshes{}, InputChecks{}, MaterialChecks{};
		std::atomic<size_t> StaticHits{}, DynamicBuilds{}, ShaderSelections{}, Bindings{}, Pipelines{};
		FMeshWorkSample Last{};
		std::mutex Mutex;
		std::unordered_set<const void*> VertexLayouts;

		void RecordBinding(const void* Layout)
		{
			std::lock_guard Lock(Mutex);
			++Bindings;
			VertexLayouts.insert(Layout);
		}

		void Report()
		{
			std::lock_guard Lock(Mutex);
			Last = {GRenderFrameCounterRenderThread, UncachedStaticMeshes.exchange(0),
				StaticHits.exchange(0), DynamicBuilds.exchange(0), ShaderSelections.exchange(0),
				Bindings.exchange(0), Pipelines.exchange(0), MaterialChecks.exchange(0)};
			DURIN_INFO("MeshWork frame={} uncached_static_meshes={} input_checks={} hits={} builds={} shaders={} bindings={} layouts={}"
				" pipelines={} material_checks={}", Last.Frame, Last.UncachedStaticMeshes, InputChecks.exchange(0),
				Last.StaticHits, Last.DynamicBuilds, Last.ShaderSelections, Last.Bindings, VertexLayouts.size(),
				Last.Pipelines, Last.MaterialChecks);
			VertexLayouts.clear();
		}
	};

	inline auto GetMeshWorkCounts() -> FMeshWorkCounts*
	{
#if DURIN_BUILD_SHIPPING
		return nullptr;
#else
		static auto* Counts = []() -> FMeshWorkCounts* {
			const auto* Value = std::getenv("DURIN_MESH_WORK_COUNTS");
			if (!Value || std::string_view(Value) != "1") return nullptr;
			static FMeshWorkCounts Instance;
			return &Instance;
		}();
		return Counts;
#endif
	}
}
