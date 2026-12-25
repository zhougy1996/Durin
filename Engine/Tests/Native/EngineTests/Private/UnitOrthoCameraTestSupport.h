#pragma once

#include "CoreMinimal.h"
#include "SceneView.h"

namespace Durin::Tests
{
	// Preserve the fixture's unit clip volume while giving receivers positive
	// camera-space X depths from 1 to 2. World +Z points toward the camera.
	inline void SetUnitOrthoCamera(FSceneViewInitOptions& View, FVector3 Origin = FVector3(0.0))
	{
		View.ViewLocation = Origin + FVector3(0.0, 0.0, 2.0);
		View.ViewMatrix = FMatrix(0.0);
		View.ViewMatrix[2][0] = -1.0;
		View.ViewMatrix[0][1] = 1.0;
		View.ViewMatrix[1][2] = -1.0;
		View.ViewMatrix[3] = FVector4(View.ViewLocation.z, -Origin.x, Origin.y, 1.0);
		View.ProjectionMatrix = FMatrix(0.0);
		View.ProjectionMatrix[1][0] = 1.0;
		View.ProjectionMatrix[2][1] = -1.0;
		View.ProjectionMatrix[0][2] = -1.0;
		View.ProjectionMatrix[3][2] = 2.0;
		View.ProjectionMatrix[3][3] = 1.0;
	}
}
