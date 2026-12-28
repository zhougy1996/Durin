#pragma once

#include "Math/Operations.h"
#include "SceneViewProjection.h"
#include <gtest/gtest.h>

namespace Durin::Tests
{
	inline auto MakeSceneQualificationView(uint32 Width, uint32 Height) -> FSceneViewInitOptions
	{
		FSceneViewInitOptions View;
		View.ViewLocation = {0.0, 0.0, 2500.0};
		const auto Forward = Math::Normalize(FVector3{1.0, 0.0, 0.1});
		const auto Right = Math::Normalize(Math::Cross(FVectorConstants::Up, Forward));
		const auto Up = Math::Normalize(Math::Cross(Forward, Right));
		const std::array Axes{Forward, Right, Up};
		View.ViewMatrix = FMatrix(1.0);
		for (int Axis = 0; Axis < 3; ++Axis)
		{
			const auto& Direction = Axes[Axis];
			View.ViewMatrix[0][Axis] = Direction.x;
			View.ViewMatrix[1][Axis] = Direction.y;
			View.ViewMatrix[2][Axis] = Direction.z;
			View.ViewMatrix[3][Axis] = -Math::Dot(Direction, View.ViewLocation);
		}
		EXPECT_TRUE(SceneViewProjection::BuildPerspectiveProjection(
			60.0, static_cast<double>(Width) / Height, 0.1, 500000.0,
			View.ProjectionMatrix
		));
		View.UnconstrainedViewRect.Width = Width;
		View.UnconstrainedViewRect.Height = Height;
		View.ClearColor = {0.05f, 0.08f, 0.12f, 1.0f};
		return View;
	}
}
