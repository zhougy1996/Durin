#include "SceneView.h"

namespace Durin
{
	FSceneViewInitOptions::FSceneViewInitOptions(FSceneViewFamily& Family, FSceneView Snapshot)
		: FSceneViewParameters(std::move(Snapshot)), ViewFamily(Family),
		  ViewState(Snapshot.ViewStateId), UnconstrainedViewRect(Snapshot.UnconstrainedViewRect)
	{
		if (Snapshot.ViewProjectionMatrix != ProjectionMatrix * ViewMatrix)
			ViewProjectionMatrixOverride = Snapshot.ViewProjectionMatrix;
	}

	FSceneView::FSceneView(FSceneViewInitOptions InitOptions)
		: FSceneViewParameters(std::move(InitOptions)), ViewStateId(InitOptions.ViewState),
		  ViewProjectionMatrix(InitOptions.ViewProjectionMatrixOverride
			  ? *InitOptions.ViewProjectionMatrixOverride : ProjectionMatrix * ViewMatrix),
		  UnconstrainedViewRect(InitOptions.UnconstrainedViewRect)
	{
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
