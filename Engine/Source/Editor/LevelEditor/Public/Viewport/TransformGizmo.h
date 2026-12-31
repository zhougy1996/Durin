#pragma once

#include "CoreMinimal.h"
#include "LevelEditorAPI.h"
#include "Math/Transform.h"

namespace Durin { struct FSceneView; }

namespace Durin::LevelEditor
{
	class FLevelEditorViewportClient;

	// Selects translation, rotation, or scale manipulation.
	enum class ETransformGizmoMode : uint8 { Translate, Rotate, Scale };
	// Selects the basis used by translation and rotation handles.
	enum class ETransformGizmoSpace : uint8 { World, Local, Parent };

	enum class ETransformHandle : uint8 { None = 0, X = 1, Y = 2, Z = 4, XY = 3, XZ = 5, YZ = 6, Uniform = 7 };

	struct FTransformGizmoHandleFrame
	{
		FVector3 Pivot{0.0};
		FQuat Basis = FQuatConstants::Identity;
		float WorldScale = 0.0f;
	};

	// Defines translation, rotation-degree, and scale increments for snapping.
	struct FTransformGizmoSnapSettings
	{
		bool bEnabled = false;
		float Translation = 0.5f;
		float RotationDegrees = 15.0f;
		float Scale = 0.1f;
	};

	class FTransformGizmo
	{
	public:
		LEVELEDITOR_API void AppendOverlayPrimitives(FSceneView& View) const;
		bool IsDragging() const { return Active.has_value(); }
		bool IsHovered() const { return Hovered != ETransformHandle::None; }
		ETransformGizmoMode GetMode() const { return Mode; }
		void SetMode(ETransformGizmoMode Value)
		{
			if (!Active && Mode != Value)
			{
				Mode = Value;
				Hovered = ETransformHandle::None;
			}
		}
		ETransformGizmoSpace GetSpace() const { return Space; }
		ETransformGizmoSpace GetEffectiveSpace() const
		{
			return Mode == ETransformGizmoMode::Scale ? ETransformGizmoSpace::Local : Space;
		}
		void SetSpace(ETransformGizmoSpace Value) { if (!Active) Space = Value; }
		auto& GetSnapSettings() { return SnapSettings; }
		const auto& GetSnapSettings() const { return SnapSettings; }

	private:
		friend class FLevelEditorViewportClient;
		struct FConstraint
		{
			ETransformHandle Handle;
			FVector3 Normal{0.0};
			FVector3 Start{0.0};
			float StartY = 0;
		};
		struct FDrag
		{
			FConstraint Constraint;
			FTransform Initial;
			FTransform Current;
		};
		void HideHandles() { Display.reset(); Hovered = ETransformHandle::None; }
		void SetFrame(const FSceneView& View, const FTransform& Frame, const FQuat& ParentRotation);
		std::optional<FConstraint> HitTest(const FSceneView& View, const FVector2f& Mouse) const;
		bool Drag(const FSceneView& View, const FVector2f& Mouse, bool bSnap);
		void EndDrag(bool bCancel)
		{
			Active.reset();
			Hovered = ETransformHandle::None;
			if (bCancel) Display.reset();
		}
		const FTransform& GetDragStart() const { return Active->Initial; }
		const FTransform& GetDragFrame() const { return Active->Current; }

		ETransformGizmoMode Mode = ETransformGizmoMode::Translate;
		ETransformGizmoSpace Space = ETransformGizmoSpace::World;
		FTransformGizmoSnapSettings SnapSettings;
		std::optional<FTransformGizmoHandleFrame> Display;
		ETransformHandle Hovered = ETransformHandle::None;
		std::optional<FDrag> Active;
	};
}
