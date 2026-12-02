#pragma once

#include "CoreMinimal.h"
#include "Viewport/CombinedTransformGizmo.h"

namespace Durin::LevelEditor
{
	inline constexpr float TransformGizmoPixels = 112.0f;

	class FTransformHandleBehavior : public IGizmoInputBehavior
	{
	public:
		virtual bool BeginDrag(const FSceneView& View, const FVector2f& Position) = 0;
		virtual auto Drag(const FSceneView& View, const FVector2f& Position, const FTransform& Initial,
			const FTransformGizmoSnapSettings& Snap) const -> std::optional<FTransform> = 0;
		virtual void Draw(FSceneView& View, const FTransformGizmoHandleFrame& Display, bool bHovered, bool bActive) const = 0;
	};

	auto MakeTransformHandleBehaviors(ETransformGizmoMode Mode, const FTransformGizmoHandleFrame& Frame)
		-> std::vector<std::unique_ptr<FTransformHandleBehavior>>;
}
