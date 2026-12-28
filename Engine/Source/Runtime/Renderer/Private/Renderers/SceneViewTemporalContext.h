#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	// Explains why committed metadata cannot be consumed as valid history.
	enum class ESceneViewDiscontinuity : uint16
	{
		None = 0,
		MissingState = 1 << 0,
		FirstUse = 1 << 1,
		ExplicitCameraCut = 1 << 2,
		SceneChange = 1 << 3,
		OutputExtentChange = 1 << 4,
		ViewportRectChange = 1 << 5,
		ProjectionChange = 1 << 6,
		InactiveGapExpiry = 1 << 8,
		ManualInvalidation = 1 << 10,
		DuplicateSubmission = 1 << 11,
	};

	constexpr auto operator|(
		ESceneViewDiscontinuity Left,
		ESceneViewDiscontinuity Right
	) -> ESceneViewDiscontinuity
	{
		return static_cast<ESceneViewDiscontinuity>(
			static_cast<uint16>(Left) | static_cast<uint16>(Right)
		);
	}

	constexpr auto operator|=(
		ESceneViewDiscontinuity& Left,
		ESceneViewDiscontinuity Right
	) -> ESceneViewDiscontinuity&
	{
		Left = Left | Right;
		return Left;
	}

	constexpr auto HasAnyViewDiscontinuity(
		ESceneViewDiscontinuity Value,
		ESceneViewDiscontinuity Mask
	) -> bool
	{
		return (static_cast<uint16>(Value) & static_cast<uint16>(Mask)) != 0;
	}

	// Immutable cloud reconstruction context paired with the published history.
	struct FSceneViewTemporalContext
	{
		FMatrix PreviousViewProjectionMatrix{1.0};
		uint32 OutputWidth = 0;
		uint32 OutputHeight = 0;
		uint64 RenderFrame = 0;
		uint64 PreviousRenderFrame = 0;
		uint64 SuccessfulSequence = 0;
		uint64 FrameGap = 0;
		ESceneViewDiscontinuity Discontinuities =
			ESceneViewDiscontinuity::None;
		bool bHistoryValid = false;
	};
} // namespace Durin
