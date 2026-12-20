#include "Rendering/SceneInterface.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Threading/RunnableThread.h"
#include "DynamicRHI.h"
#include "Materials/MaterialTypes.h"
#include "RHICapabilities.h"

namespace Durin
{
	auto FSceneInterface::SendAllEndOfFrameUpdates() -> void
	{
		CheckGameThread();
		for (auto* Component : PendingInstanceUpdates) Component->SendRenderInstanceData();
		PendingInstanceUpdates.clear();
	}

	auto FSceneInterface::GetMaterialQuality() const -> EMaterialQualityLevel
	{
		return MaterialQualityOverride.value_or(GetMaterialQualityLevel());
	}

	auto FSceneInterface::GetDefaultFeatureLevel() -> ERHIFeatureLevel
	{
		const auto* Caps = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
		return Caps ? Caps->FeatureLevel : ERHIFeatureLevel::SM5;
	}
	FSceneInterface::FSceneInterface() : FSceneInterface(GetDefaultFeatureLevel()) {}
	FSceneInterface::FSceneInterface(ERHIFeatureLevel InFeatureLevel) : FeatureLevel(InFeatureLevel)
	{
		requiref(InFeatureLevel <= GetDefaultFeatureLevel(), "Scene feature level exceeds the active RHI capability.");
	}
}
