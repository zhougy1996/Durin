#pragma once

#include "CoreMinimal.h"

#include "Math/Box.h"
#include "Math/Transform.h"
#include "StaticMeshEditorAPI.h"
#include "Thumbnail/ThumbnailRenderTypes.h"

namespace Durin::StaticMeshEditor
{
	// Supplies card-size-independent inputs for deterministic StaticMesh framing.
	struct FStaticMeshThumbnailRendererViewInput
	{
		FBox LocalBounds;
		double OutputAspectRatio = 1.0;
		double VerticalFieldOfViewDegrees = 42.0;
		FVector3 CameraDirection{2.4, -3.2, 2.4};
		double ImageMargin = 0.04;
	};

	// Centers the mesh and describes the complete view derived from its local bounds.
	struct FStaticMeshThumbnailRendererView
	{
		FTransform MeshTransform;
		FThumbnailPreviewView View;
	};

	// Fits all finite, valid bounds corners, including zero-thickness bounds, inside the image margin.
	STATICMESHEDITOR_API auto CalculateStaticMeshThumbnailRendererView(
		const FStaticMeshThumbnailRendererViewInput& Input)
		-> std::expected<FStaticMeshThumbnailRendererView, std::string>;
} // namespace Durin::StaticMeshEditor
