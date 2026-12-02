#pragma once

#include "DurinEdAPI.h"
#include "DObject/Object.h"
#include "Viewport/TransformGizmoTypes.h"
#include "SceneView.h"
#include "EdMode.gen.h"

namespace Durin
{
	class DTransactor;
}

namespace Durin::LevelEditor
{
	class FLevelEditorViewportClient;
	class ILevelEditor;
	struct FLevelEditorViewportInput;

	struct FEditorModeInfo
	{
		std::string Id;
		std::string DisplayName;
		int32 Priority = 0;
	};

	DCLASS(Abstract)
	class DEdMode : public DObject
	{
		GENERATED_BODY()
	public:
		const FEditorModeInfo& GetModeInfo() const { return Info; }
		virtual bool CanActivate(const ILevelEditor&) const { return true; }
		virtual auto Enter(ILevelEditor&) -> void {}
		virtual auto Exit(ILevelEditor&, bool) -> void {}
		virtual auto Tick(ILevelEditor&, FLevelEditorViewportClient&, const FSceneView&, FLevelEditorViewportInput&, DTransactor*) -> bool = 0;
		virtual auto GetGizmoTargets(const ILevelEditor&) const -> FTransformGizmoTargetSet { return {}; }
		// Defers self-requested mode switches until Tick has returned to the manager.
		virtual auto ShouldExit() const -> bool { return false; }
	protected:
		DEdMode(const FObjectInitializer& Initializer, FEditorModeInfo InInfo)
			: Super(Initializer), Info(std::move(InInfo)) {}

	private:
		FEditorModeInfo Info;
	};
}
