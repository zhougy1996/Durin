#pragma once

#include "CoreMinimal.h"
#include "CoreGlobals.h"
#include "Renderers/MeshPipelineDescription.h"

namespace Durin::RendererPrivate
{
	struct FMeshWorkSample
	{
		uint64 Frame;
		size_t ReceiverCaptures, ReceiverSectionArrays, ReceiverMaterialSelections;
		size_t StaticHits, DynamicBuilds, ShaderSelections, Bindings, Pipelines, FactHits, MaterialChecks;
	};

	// Read on the render thread immediately after a measured family.
	RENDERER_API auto GetLastMeshWorkSample() -> const FMeshWorkSample*;

	// Opt-in work counts for a completed family. Layout addresses identify
	// shader-owned objects only for the duration of this observation.
	struct FMeshWorkCounts
	{
		std::atomic<size_t> Captures{}, Validations{}, InputChecks{}, FactHits{}, Sections{}, MaterialChecks{};
		// Static receiver work before pass admission. Count arrays once even when
		// multiple passes or primitives subsequently share the resolved sections.
		std::atomic<size_t> ReceiverCaptures{}, ReceiverSectionArrays{}, ReceiverMaterialSelections{};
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
			Last = {GRenderFrameCounterRenderThread, ReceiverCaptures.exchange(0), ReceiverSectionArrays.exchange(0),
				ReceiverMaterialSelections.exchange(0), StaticHits.exchange(0), DynamicBuilds.exchange(0),
				ShaderSelections.exchange(0), Bindings.exchange(0), Pipelines.exchange(0), FactHits.exchange(0), MaterialChecks.exchange(0)};
			DURIN_INFO("MeshWork frame={} captures={} validations={} input_checks={} facts={} sections={} hits={} builds={} shaders={} bindings={} layouts={}"
				" receiver_captures={} receiver_section_arrays={} receiver_material_selections={} pipelines={} material_checks={}",
				GRenderFrameCounterRenderThread, Captures.exchange(0), Validations.exchange(0), InputChecks.exchange(0),
				Last.FactHits, Sections.exchange(0), Last.StaticHits, Last.DynamicBuilds, Last.ShaderSelections,
				Last.Bindings, VertexLayouts.size(), Last.ReceiverCaptures, Last.ReceiverSectionArrays, Last.ReceiverMaterialSelections,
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
