#pragma once

#include "CoreMinimal.h"
#include "Viewport/InteractiveGizmo.h"
#include "Viewport/TransformGizmoTypes.h"

#include "DObject/StrongObjectPtr.h"
#include "SceneView.h"
#include "LevelEditorAPI.h"
#include "Viewport/LevelEditorViewportInput.h"
#include "CombinedTransformGizmo.gen.h"

namespace Durin
{
	class FViewportClient;
	class DTransactor;
	class DTransformGizmoStateTarget;
	class DTransformProxy;
}

namespace Durin::LevelEditor
{
	class IComponentVisualizerInteraction;
	class ILevelEditor;

	// Selects translation, rotation, or scale manipulation.
	enum class ETransformGizmoMode : uint8 { Translate, Rotate, Scale };
	// Selects the basis used by translation and rotation handles.
	enum class ETransformGizmoSpace : uint8 { World, Local, Parent };
	class FTransformHandleBehavior;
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

}

namespace Durin
{
	// Composes the transform handles around one proxy and gesture state target.
	DCLASS(NoClassDefaultObject)
	class DCombinedTransformGizmo final : public DInteractiveGizmo
	{
		GENERATED_BODY()
	public:
		explicit DCombinedTransformGizmo(const FObjectInitializer& Initializer) : Super(Initializer) {}
		LEVELEDITOR_API void Setup() override;
		LEVELEDITOR_API void Shutdown() override;
		LEVELEDITOR_API void SetActiveTarget(DTransformProxy* Target, DTransactor* Transactions = nullptr);
		LEVELEDITOR_API bool Update(const FSceneView& View, const LevelEditor::FLevelEditorViewportInput& Input);
		LEVELEDITOR_API auto Update(const LevelEditor::FTransformGizmoTargetSet& Targets, const FSceneView& View, const LevelEditor::FLevelEditorViewportInput& Input, DTransactor* Transactions,
			std::shared_ptr<const LevelEditor::IComponentVisualizerInteraction> Interaction = {}, LevelEditor::ILevelEditor* Editor = nullptr, const FViewportClient* Viewport = nullptr) -> bool;
		LEVELEDITOR_API auto AppendOverlayPrimitives(FSceneView& View) const -> void override;
		// Returns false if committing the edit failed. Cancellation may defer releasing the drag.
		LEVELEDITOR_API bool EndDrag(const LevelEditor::FTransformGizmoTargetSet& Targets);
		// Cancellation stays pending while another edit owns the recording.
		LEVELEDITOR_API auto CancelUpdate() -> void;
		LEVELEDITOR_API ~DCombinedTransformGizmo() override;
		LEVELEDITOR_API auto GetActiveTarget() const -> DTransformProxy*;
		auto IsDragging() const -> bool { return ActiveHandle != nullptr; }
		auto IsHovered() const -> bool { return HoveredHandle != nullptr; }
		auto GetMode() const -> LevelEditor::ETransformGizmoMode { return Mode; }
		LEVELEDITOR_API auto SetMode(LevelEditor::ETransformGizmoMode InMode) -> void;
		auto GetSpace() const -> LevelEditor::ETransformGizmoSpace { return Space; }
		// Scale remains local-only without changing the space preference used by move and rotate.
		auto GetEffectiveSpace() const -> LevelEditor::ETransformGizmoSpace { return Mode == LevelEditor::ETransformGizmoMode::Scale ? LevelEditor::ETransformGizmoSpace::Local : Space; }
		auto SetSpace(LevelEditor::ETransformGizmoSpace InSpace) -> void { if (!IsDragging()) Space = InSpace; }
		auto GetSnapSettings() -> LevelEditor::FTransformGizmoSnapSettings& { return SnapSettings; }
		auto GetSnapSettings() const -> const LevelEditor::FTransformGizmoSnapSettings& { return SnapSettings; }

	private:
		auto RebuildState(const LevelEditor::FTransformGizmoTargetSet& Targets, const FSceneView& View, DTransactor* Transactions) -> bool;
		auto BeginDrag(const LevelEditor::FTransformGizmoTargetSet& Targets, const FSceneView& View, const LevelEditor::FLevelEditorViewportInput& Input, DTransactor* Transactions,
			std::shared_ptr<const LevelEditor::IComponentVisualizerInteraction> Interaction, LevelEditor::ILevelEditor* Editor, const FViewportClient* Viewport) -> bool;
		bool UpdateDrag(const LevelEditor::FTransformGizmoTargetSet& Targets, const FSceneView& View,
			const LevelEditor::FLevelEditorViewportInput& Input, DTransactor* Transactions);
		bool CanContinueDrag(const LevelEditor::FTransformGizmoTargetSet& Targets, DTransactor* Transactions);
		auto ClearDrag() -> void;

		LevelEditor::ETransformGizmoMode Mode = LevelEditor::ETransformGizmoMode::Translate;
		LevelEditor::ETransformGizmoSpace Space = LevelEditor::ETransformGizmoSpace::World;
		LevelEditor::FTransformHandleBehavior* HoveredHandle = nullptr;
		LevelEditor::FTransformHandleBehavior* ActiveHandle = nullptr;
		LevelEditor::FTransformGizmoSnapSettings SnapSettings;
		LevelEditor::FTransformGizmoHandleFrame HandleFrame;
		// Proxies for the same selection can reactivate their frame on history replay.
		std::shared_ptr<TStrongObjectPtr<DTransformProxy>> ActiveTarget;
		TStrongObjectPtr<DTransformGizmoStateTarget> StateTarget;
		TWeakObjectPtr<DTransactor> Transactor;
		bool bUpdating = false;
		bool bVisualizerMovedTargets = false;
		FTransform DragStartFrame;
		FTransform PreviousHandleFrame;
	};
}
