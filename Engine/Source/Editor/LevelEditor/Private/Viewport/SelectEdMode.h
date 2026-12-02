#pragma once

#include "LevelEditorAPI.h"
#include "EdMode.h"
#include "SelectEdMode.gen.h"

namespace Durin::LevelEditor
{
	struct FViewportPickResult;

	DCLASS()
	class DSelectEdMode final : public DEdMode
	{
		GENERATED_BODY()
	public:
		explicit DSelectEdMode(const FObjectInitializer& Initializer) : Super(Initializer, {"Select", "Select", std::numeric_limits<int32>::min()}) {}
		bool CanActivate(const ILevelEditor& Editor) const override;
		auto Tick(ILevelEditor& Host, FLevelEditorViewportClient& Client, const FSceneView& View,
			FLevelEditorViewportInput& Input, DTransactor* Transactions) -> bool override;
		auto GetGizmoTargets(const ILevelEditor& Host) const -> FTransformGizmoTargetSet override;

	private:
		static auto ApplyResult(ILevelEditor& Host, const FViewportPickResult& Result, bool bCtrl) -> bool;
	};
}
