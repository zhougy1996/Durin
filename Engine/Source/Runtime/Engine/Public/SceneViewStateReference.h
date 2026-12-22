#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"

namespace Durin
{
	class DMaterialInstanceDynamic;
	class DMaterialInterface;
	class DWorld;
	class IRendererModule;

	class FSceneViewState;
	class FSceneViewStateReference;

	class FSceneViewStateInterface
	{
	public:
		virtual auto Destroy() -> void = 0;
		virtual auto GetConcreteViewState() -> FSceneViewState* = 0;
		virtual auto OnStartPostProcessing(const DWorld* World) -> void = 0;
		virtual auto GetReusableMID(DMaterialInterface& Source) -> DMaterialInstanceDynamic* = 0;
		virtual auto ClearMIDPool() -> void = 0;

	protected:
		FSceneViewStateInterface() = default;
		FSceneViewStateInterface(const FSceneViewStateInterface&) = delete;
		auto operator=(const FSceneViewStateInterface&) -> FSceneViewStateInterface& = delete;
		virtual ~FSceneViewStateInterface() = default;
		ENGINE_API void DetachOwner();

	private:
		friend class FSceneViewStateReference;
		// Game thread only. Renderer shutdown detaches an outstanding owner before unloading.
		FSceneViewStateReference* Owner = nullptr;
	};

	class FSceneViewStateReference
	{
	public:
		FSceneViewStateReference() = default;
		explicit FSceneViewStateReference(FSceneViewStateInterface& State) : Reference(&State)
		{
			require(!State.Owner);
			State.Owner = this;
		}
		FSceneViewStateReference(FSceneViewStateReference&& Other) noexcept { *this = std::move(Other); }
		auto operator=(FSceneViewStateReference&& Other) noexcept -> FSceneViewStateReference&
		{
			if (this != &Other)
			{
				Destroy();
				Reference = std::exchange(Other.Reference, nullptr);
				if (Reference) Reference->Owner = this;
			}
			return *this;
		}
		~FSceneViewStateReference() { Destroy(); }
		ENGINE_API auto Allocate(IRendererModule& Renderer) -> void;
		auto GetReference() const -> FSceneViewStateInterface* { return Reference; }
		void Destroy() { if (Reference) Reference->Destroy(); }

	private:
		friend class FSceneViewStateInterface;
		FSceneViewStateInterface* Reference = nullptr;
	};
}
