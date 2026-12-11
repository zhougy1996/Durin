#pragma once

#include "CoreMinimal.h"

#include "Rendering/LightSceneProxy.h"
#include "SceneTestAccess.h"

template<typename TProxy, typename TData>
auto PublishLightForTest(
	Durin::FScene& Scene,
	Durin::FLightComponentId Id,
	TData Data, uint8 ViewLightingChannelMask = 1) -> TProxy*
{
	auto Proxy = std::make_unique<TProxy>(Durin::FLightSceneProxyDesc{Id, ViewLightingChannelMask}, std::move(Data));
	TProxy* Token = Proxy.get();
	return Durin::FSceneInterfaceTestAccess::TryAddLightProxy(Scene, std::move(Proxy)) ? Token : nullptr;
}
