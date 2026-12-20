#pragma once

#include "CoreMinimal.h"

#include "Scene.h"
#include "Resources/RendererResources.h"
#include "SceneOwnership.h"
#include "Math/Operations.h"
#include "RenderingThread.h"

namespace Durin
{
	// Keeps renderer proxy mutation available to contract tests without widening
	// the production component-level scene boundary.
	class FSceneInterfaceTestAccess final
	{
	public:
		static auto GetCollectionSnapshot_RenderThread(const FScene& Scene, FGuid Id)
			-> std::shared_ptr<const FMaterialParameterCollectionSnapshot>
		{
			check(IsInRenderingThread());
			const auto It = Scene.MaterialParameterCollections.find(Id);
			return It == Scene.MaterialParameterCollections.end() ? nullptr : It->second.Snapshot;
		}

		static auto FindViewState_RenderThread(FScene& Scene, FSceneViewStateId Id) -> FSceneViewState*
		{
			check(IsInRenderingThread());
			return Scene.GetRendererResources().ViewStates.Find(Id);
		}

		static auto FlushPrimitiveUpdates(FScene& Scene) -> void
		{
			EnqueueRenderCommand("UpdateTestScene", [&Scene](FRHICommandListImmediate&) {
				Scene.UpdateAllPrimitiveSceneInfos();
			});
			FlushRenderingCommands();
		}

		static auto CreateScene() -> FScenePtr
		{
			return FScenePtr(new FScene(), FSceneDeleter(&FScene::DestroyScene));
		}

		static auto ReleaseScene(FScenePtr& Scene) -> void
		{
			if (!Scene) return;
			Scene->Release();
			Scene.reset();
		}

		static auto AddPrimitiveProxy(FScene& Scene, FPrimitiveComponentId Id, std::unique_ptr<FPrimitiveSceneProxy> Proxy, const FMatrix& Transform, bool bVisible = true) -> void
		{
			Scene.AddPrimitiveProxy(
				Id, std::move(Proxy), Transform, bVisible
			);
		}

		static auto ReplacePrimitiveProxy(FScene& Scene, FPrimitiveComponentId Id,
			std::unique_ptr<FPrimitiveSceneProxy> Proxy,
			const FMatrix& Transform, bool bVisible = true) -> bool
		{
			if (Id == InvalidPrimitiveComponentId || Proxy == nullptr
				|| !Math::IsFinite(Transform)) return false;
			Scene.RemovePrimitiveProxy(Id);
			Scene.AddPrimitiveProxy(
				Id, std::move(Proxy), Transform, bVisible);
			return true;
		}

		static auto RemovePrimitiveProxy(
			FScene& Scene, FPrimitiveComponentId Id
		) -> void
		{
			Scene.RemovePrimitiveProxy(Id);
		}

		static auto TryAddLightProxy(FScene& Scene, std::unique_ptr<FLightSceneProxy> Proxy) -> bool
		{
			return Scene.TryAddLightProxy(std::move(Proxy));
		}

		static auto TryRemoveLightProxy(
			FScene& Scene, FLightSceneProxy* Proxy
		) -> bool
		{
			return Scene.TryRemoveLightProxy(Proxy);
		}

		static auto AddSkyLightProxy(FScene& Scene, std::shared_ptr<const FSkyLightSceneProxy> Proxy) -> void
		{
			EnqueueRenderCommand("AddTestSkyLight", [&Scene, Proxy = std::move(Proxy)](FRHICommandListImmediate&) {
				Scene.SkyLights.emplace(Proxy.get(), Proxy);
			});
		}

		static auto TryAddVolumetricCloudProxy(FScene& Scene, std::unique_ptr<FVolumetricCloudSceneProxy> Proxy) -> bool
		{
			return Scene.TryAddVolumetricCloudProxy(std::move(Proxy));
		}

		static auto TryRemoveVolumetricCloudProxy(FScene& Scene, FVolumetricCloudSceneProxy* Proxy) -> bool
		{
			return Scene.TryRemoveVolumetricCloudProxy(Proxy);
		}
	};

	class FSceneTestOwner final
	{
	public:
		FSceneTestOwner()
			: Scene(FSceneInterfaceTestAccess::CreateScene())
		{
		}
		~FSceneTestOwner()
		{
			FSceneInterfaceTestAccess::ReleaseScene(Scene);
		}

		FSceneTestOwner(const FSceneTestOwner&) = delete;
		auto operator=(const FSceneTestOwner&) -> FSceneTestOwner& = delete;

		auto Get() const -> FScene*
		{
			return static_cast<FScene*>(Scene.get());
		}
		auto operator*() const -> FScene& { return *Get(); }
		auto operator->() const -> FScene* { return Get(); }
		auto TakeScene() -> FScenePtr { return std::move(Scene); }
		auto Reset() -> void
		{
			FSceneInterfaceTestAccess::ReleaseScene(Scene);
		}

	private:
		FScenePtr Scene;
	};
} // namespace Durin
