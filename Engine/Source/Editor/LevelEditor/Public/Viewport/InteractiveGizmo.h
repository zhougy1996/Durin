#pragma once

#include "CoreMinimal.h"
#include "DObject/Object.h"
#include "Math/Vector.h"
#include "LevelEditorAPI.h"
#include "InteractiveGizmo.gen.h"

namespace Durin
{
	struct FSceneView;

	struct FGizmoInputHit
	{
		float Distance;
		int32 Priority = 0;
	};

	class IGizmoInputBehavior
	{
	public:
		virtual ~IGizmoInputBehavior() = default;
		virtual auto HitTest(const FSceneView& View, const FVector2f& Position) const
			-> std::optional<FGizmoInputHit> = 0;
	};

	DCLASS(Abstract, NoClassDefaultObject)
	class DInteractiveGizmo : public DObject
	{
		GENERATED_BODY()
	public:
		explicit DInteractiveGizmo(const FObjectInitializer& Initializer) : Super(Initializer) {}
		virtual void Setup() = 0;
		virtual void Shutdown() = 0;
		virtual void AppendOverlayPrimitives(FSceneView& View) const = 0;

	protected:
		void AddInputBehavior(std::unique_ptr<IGizmoInputBehavior> Behavior) { Behaviors.push_back(std::move(Behavior)); }
		void ClearInputBehaviors() { Behaviors.clear(); }
		auto GetInputBehaviors() const { return std::span(Behaviors); }
		auto HitTestInputBehaviors(const FSceneView& View, const FVector2f& Position) const -> IGizmoInputBehavior*
		{
			IGizmoInputBehavior* Selected = nullptr;
			std::optional<FGizmoInputHit> Best;
			for (const auto& Behavior : Behaviors)
			{
				const auto Hit = Behavior->HitTest(View, Position);
				if (Hit && (!Best || Hit->Priority > Best->Priority ||
					(Hit->Priority == Best->Priority && Hit->Distance < Best->Distance)))
				{
					Best = Hit;
					Selected = Behavior.get();
				}
			}
			return Selected;
		}

	private:
		std::vector<std::unique_ptr<IGizmoInputBehavior>> Behaviors;
	};
}
