#pragma once

#include "CoreMinimal.h"

#include "SceneInfo.h"
#include "LightSceneInfo.h"

namespace Durin
{
	// Owns scene lights and assigns dense render-thread indices.
	class FLightSceneRegistry final
	{
	public:
		auto Add(std::shared_ptr<FLightSceneProxy> Proxy) -> void;
		auto Remove(FLightSceneProxy* Proxy) -> void;
		auto Clear() -> void;
		auto Num() const -> size_t { return InfosByProxy.size(); }

		auto GetLights() const -> const std::vector<FLightSceneInfo*>& { return Lights; }

	private:
		std::unordered_map<FLightSceneProxy*, std::unique_ptr<FLightSceneInfo>> InfosByProxy;
		std::vector<FLightSceneInfo*> Lights;
	};

	// Owns global cloud candidates and resolves the active eligible publication.
	class FVolumetricCloudSceneRegistry final
	{
	public:
		auto Add(std::shared_ptr<FVolumetricCloudSceneProxy> Proxy) -> void;
		auto Remove(FVolumetricCloudSceneProxy* Proxy) -> void;
		auto Clear() -> void;
		auto GetActive() const -> const FVolumetricCloudSceneInfo*;
		auto Num() const -> size_t { return SceneInfos.size(); }

	private:
		std::unordered_map<FVolumetricCloudSceneProxy*, std::unique_ptr<FVolumetricCloudSceneInfo>> InfosByProxy;
		std::vector<FVolumetricCloudSceneInfo*> SceneInfos;
	};
} // namespace Durin
