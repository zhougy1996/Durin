#include "SceneView.h"
#include "PostProcessSettings.h"

namespace Durin
{
	FSceneView::FSceneView(FSceneViewInitOptions InitOptions)
		: FSceneViewParameters(std::move(InitOptions)), ViewStateId(InitOptions.ViewState),
		  ViewProjectionMatrix(InitOptions.ViewProjectionMatrixOverride
			  ? *InitOptions.ViewProjectionMatrixOverride : ProjectionMatrix * ViewMatrix),
		  UnconstrainedViewRect(InitOptions.UnconstrainedViewRect)
	{
		if (InitOptions.CameraPostProcessSettings)
			OverridePostProcessSettings(*InitOptions.CameraPostProcessSettings);
	}

	auto FSceneView::SetViewRectangle(FSceneViewRect OutputRect) -> void
	{
		UnconstrainedViewRect = ViewRect = OutputRect;
		if (!OutputRect.Width || !OutputRect.Height || !(AspectRatioConstraint > 0.f)) return;

		if (double(OutputRect.Width) > double(OutputRect.Height) * AspectRatioConstraint)
		{
			ViewRect.Width = std::max(1u, uint32(std::round(double(OutputRect.Height) * AspectRatioConstraint)));
			ViewRect.X += (OutputRect.Width - ViewRect.Width) / 2;
		}
		else
		{
			ViewRect.Height = std::max(1u, uint32(std::round(double(OutputRect.Width) / AspectRatioConstraint)));
			ViewRect.Y += (OutputRect.Height - ViewRect.Height) / 2;
		}
	}
} // namespace Durin
