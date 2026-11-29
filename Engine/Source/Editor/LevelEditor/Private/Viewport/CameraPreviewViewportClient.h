#pragma once

#include "CoreMinimal.h"

#include "Client/ViewportClient.h"
#include "DObject/ObjectPtr.h"

namespace Durin
{
	class DCameraComponent;
}

namespace Durin::LevelEditor
{

	// Builds a preview scene view from one reflected camera component.
	class FCameraPreviewViewportClient final : public FViewportClient
	{
	public:
		auto CalcSceneViewInitOptions(uint32 Width, uint32 Height, FSceneViewInitOptions& OutView) const -> bool override;
		auto SetCamera(DCameraComponent* InCamera) -> void { Camera = InCamera; }
		auto GetCamera() const -> DCameraComponent* { return Camera.Get(); }

	private:
		TObjectPtr<DCameraComponent> Camera;
	};
}
