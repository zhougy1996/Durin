#pragma once

#include "LevelEditorAPI.h"
#include "EdMode.h"
#include "DObject/WeakObjectPtr.h"
#include "SplineEdMode.gen.h"

namespace Durin { class DSplineComponent; }

namespace Durin::LevelEditor
{
	DCLASS()
	class DSplineEdMode final : public DEdMode
	{
		GENERATED_BODY()
	public:
		explicit DSplineEdMode(const FObjectInitializer& Initializer) : Super(Initializer, {"Spline", "Spline", 100}) {}
		bool CanActivate(const ILevelEditor& Editor) const override;
		auto Enter(ILevelEditor& Editor) -> void override;
		auto Exit(ILevelEditor& Editor, bool) -> void override;
		auto Tick(ILevelEditor& Editor, FLevelEditorViewportClient& Client, const FSceneView& View,
			FLevelEditorViewportInput& Input, DTransactor* Transactions) -> bool override;
		auto ShouldExit() const -> bool override { return bExitRequested; }
		auto GetGizmoTargets(const ILevelEditor& Editor) const -> FTransformGizmoTargetSet override;

	private:
		TWeakObjectPtr<DSplineComponent> LastSpline;
		bool bExitRequested = false;
	};
}
