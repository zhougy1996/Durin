#pragma once

#include "CoreMinimal.h"

#include "LevelEditorAPI.h"
#include "Math/MathFwd.h"
#include "Viewport/EditorVisualization.h"
#include "PropertyEditor/PropertyView.h"
#include "Viewport/ViewportTransformDelta.h"

namespace Durin
{
	class AActor;
	class DActorComponent;
	class DClass;
	class DLevel;
	class DObject;
	class FViewportClient;
}

namespace Durin::LevelEditor
{
	class ILevelEditor;
	struct FTransformGizmoTargetSet;
	struct FLevelEditorViewportInput;

	enum class EVisualizerCommand : uint8 { Insert, Duplicate, Delete };
	enum class EVisualizerTrackingEnd : uint8 { Committed, CanceledWithReplay, CanceledWithoutReplay };

	// Optional editing behavior for picked component elements. Selection belongs to the editor.
	class IComponentVisualizerInteraction
	{
	public:
		virtual ~IComponentVisualizerInteraction() = default;
		virtual auto HandleElementClick(ILevelEditor& Editor, DActorComponent& Component,
			const FEditorSubElementSelection& Element, const FSceneView& View, const FLevelEditorViewportInput& Input) const -> void = 0;
		virtual auto GetGizmoTargets(const ILevelEditor& Editor) const -> FTransformGizmoTargetSet = 0;
		// Return true when the component owns the command, including edits disallowed by its selection rules.
		virtual auto HandleCommand(ILevelEditor&, EVisualizerCommand) const -> bool { return false; }
		// Called once inside the gesture transaction, before the first delta.
		virtual void TrackingStarted(ILevelEditor&, const FViewportClient&, const FTransformGizmoTargetSet&,
			const FTransform& Initial, bool bAlt) const {}
		virtual bool MatchesTrackingSelection(const FViewportClient&, const FTransformGizmoTargetSet&, bool bMatchesProxy) const { return bMatchesProxy; }
		// Consume this step, or adjust it and return false for the default gizmo write.
		virtual bool HandleInputDelta(const FViewportClient&, FViewportTransformDelta& Delta) const { return false; }
		virtual void TrackingStopped(const FViewportClient&, EVisualizerTrackingEnd) const {}
	};

	// Defines a component-specific producer of editor viewport overlays.
	class IComponentEditorVisualizer
	{
	public:
		virtual ~IComponentEditorVisualizer() = default;
		virtual auto IsElementValid(const DActorComponent&, const FEditorSubElementSelection& Element) const -> bool { return Element.IsValid(); }
		virtual auto GetInteraction() const -> const IComponentVisualizerInteraction* { return nullptr; }
		virtual auto DrawVisualization(DActorComponent* Component, const FEditorVisualizationContext& Context, FEditorVisualizationCollector& Collector) const -> void = 0;
	};

	// Defines an actor-specific producer of editor viewport overlays.
	class IActorEditorVisualizer
	{
	public:
		virtual ~IActorEditorVisualizer() = default;
		virtual auto DrawVisualization(AActor* Actor, const FEditorVisualizationContext& Context,
			FEditorVisualizationCollector& Collector) const -> void = 0;
	};

	// Distinguishes viewport visualizers from object-details customizations.
	enum class ELevelEditorCustomizationKind : uint8
	{
		ActorVisualizer,
		ComponentVisualizer,
	};

	// Identifies one registered editor customization for later removal.
	struct FLevelEditorCustomizationHandle
	{
		uint64 Id = 0;
		ELevelEditorCustomizationKind Kind = ELevelEditorCustomizationKind::ComponentVisualizer;
		explicit operator bool() const { return Id != 0; }
	};

	// Resolves inherited component and details customizations by reflected class.
	class FLevelEditorCustomizationRegistry
	{
	public:
		LEVELEDITOR_API static auto Get() -> FLevelEditorCustomizationRegistry&;
		LEVELEDITOR_API auto RegisterActorVisualizer(DClass* Class, std::shared_ptr<IActorEditorVisualizer> Visualizer) -> FLevelEditorCustomizationHandle;
		LEVELEDITOR_API auto RegisterComponentVisualizer(DClass* Class, std::shared_ptr<IComponentEditorVisualizer> Visualizer) -> FLevelEditorCustomizationHandle;
		LEVELEDITOR_API auto Unregister(FLevelEditorCustomizationHandle Handle) -> bool;
		LEVELEDITOR_API auto FindActorVisualizer(const DClass* Class) const -> std::shared_ptr<IActorEditorVisualizer>;
		LEVELEDITOR_API auto FindComponentVisualizer(const DClass* Class) const -> std::shared_ptr<IComponentEditorVisualizer>;

	private:
		template<typename T>
		// Couples a registration identifier with its shared customization instance.
		struct TEntry
		{
			uint64 HandleId = 0;
			std::shared_ptr<T> Customization;
		};

		uint64 NextHandleId = 1;
		std::unordered_map<DClass*, TEntry<IActorEditorVisualizer>> ActorVisualizers;
		std::unordered_map<DClass*, TEntry<IComponentEditorVisualizer>> ComponentVisualizers;
	};
} // namespace Durin::LevelEditor
