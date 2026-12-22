#include "Viewport/CameraPreviewViewportClient.h"

#include "Components/CameraComponent.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "SceneView.h"

namespace Durin::LevelEditor
{
	auto FCameraPreviewViewportClient::CalcSceneViewInitOptions(uint32 Width, uint32 Height, FSceneViewInitOptions& OutView) const -> bool
	{
		const DCameraComponent* CameraComponent = Camera.Get();
		if (CameraComponent == nullptr || Width == 0 || Height == 0) return false;

		CameraComponent->GetCameraView().ApplyTo(OutView, Width, Height);
		const auto* Owner = CameraComponent->GetOwner();
		const auto* Level = Owner ? Owner->GetLevel() : nullptr;
		OutView.PostProcessWorld = Level ? Level->GetWorld() : nullptr;
		return true;
	}
}
