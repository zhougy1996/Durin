#pragma once

#include "CoreMinimal.h"

#include "Renderers/EditorAssistance/EditorAssistanceRenderer.h"

namespace Durin
{
	class FRHICommandList;

	class FGizmoRenderer final
	{
	public:
		FGizmoRenderer();
		~FGizmoRenderer();

		FGizmoRenderer(const FGizmoRenderer&) = delete;
		auto operator=(const FGizmoRenderer&) -> FGizmoRenderer& = delete;

		auto Prepare_RenderThread(
			FRHICommandListImmediate& CommandList,
			const RendererEditorAssistance::FRequest& Request,
			RendererEditorAssistance::FPrepared& Prepared) -> void;
		static auto Record(
			FRHICommandList& CommandList,
			const FSceneView& View,
			const RendererEditorAssistance::FPrepared& Prepared,
			RendererEditorAssistance::EDepthMode DepthMode) -> void;
		auto ReleaseResources_RenderThread() -> void;

	private:
		std::shared_ptr<const FGizmoGeometry> Geometry;
	};
} // namespace Durin
