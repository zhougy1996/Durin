#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "SceneViewStateOwner.h"

namespace Durin
{
	class DMaterialInstanceDynamic;
	class DMaterialInterface;
	class DWorld;
	class IRendererModule;

	// Renderer implements the game-thread side of a logical view. Only the ID travels with draws.
	class FSceneViewStateInterface
	{
	public:
		virtual ~FSceneViewStateInterface() = default;
		virtual auto GetId() const -> FSceneViewStateId = 0;
		virtual auto OnStartPostProcessing(const DWorld* World) -> void = 0;
		virtual auto GetReusableMID(DMaterialInterface& Source) -> DMaterialInstanceDynamic* = 0;
		virtual auto ClearMIDPool() -> void = 0;
	};

	class FSceneViewStateReference
	{
	public:
		ENGINE_API auto Allocate(IRendererModule& Renderer) -> void;
		auto GetReference() const -> FSceneViewStateInterface* { return Reference.get(); }
		auto GetId() const -> FSceneViewStateId { return Reference ? Reference->GetId() : FSceneViewStateId{}; }
		auto Destroy() -> void { Reference.reset(); }
	private:
		std::unique_ptr<FSceneViewStateInterface> Reference;
	};
}
