#pragma once

#include "CoreMinimal.h"
#include "RendererAPI.h"
#include "Rendering/LightSceneProxy.h"

namespace Durin
{
	struct FViewInfo;

	// Owns one light proxy plus Renderer-derived family membership and bounds.
	class FLightSceneInfo final
	{
	public:
		RENDERER_API explicit FLightSceneInfo(
			std::shared_ptr<FLightSceneProxy> InProxy, uint32 InSceneIndex);
		RENDERER_API ~FLightSceneInfo();

		auto GetSceneIndex() const -> uint32 { return SceneIndex; }
		RENDERER_API auto ShouldRenderLight(const FViewInfo& View) const -> bool;
		auto GetId() const -> FLightComponentId { return Proxy->GetDesc().Id; }
		auto GetKind() const -> ELightSceneProxyKind { return Kind; }
		auto GetBoundingSphere() const -> const FVector4& { return BoundingSphere; }
		auto GetSpotCone() const -> const FVector4f& { return SpotCone; }
		auto GetProxy() const -> const FLightSceneProxy& { return *Proxy; }
		RENDERER_API auto GetDirectionalProxy() const -> const FDirectionalLightSceneProxy&;
		RENDERER_API auto GetPointProxy() const -> const FPointLightSceneProxy&;
		RENDERER_API auto GetSpotProxy() const -> const FSpotLightSceneProxy&;

	private:
		friend class FLightSceneRegistry;
		// Valid for the current scene layout. Component identity survives swap removal.
		uint32 SceneIndex;
		std::shared_ptr<FLightSceneProxy> Proxy;
		ELightSceneProxyKind Kind = ELightSceneProxyKind::Directional;
		FVector4 BoundingSphere{0}; // World-space center and radius.
		FVector4f SpotCone{0};
	};
} // namespace Durin
