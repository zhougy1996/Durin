#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "RDG/RDGDefinitions.h"

namespace Durin
{
	class FRDGBuilder;
	class FSceneViewport;
	struct FSceneViewFamily;
	struct FSceneView;
	struct FSceneViewRenderOptions;
	struct FGBufferGraphOutput;

	// Game thread only. Non-viewport submissions have no viewport.
	struct FSceneViewExtensionContext
	{
		const FSceneViewFamily& Family;
		const FSceneViewport* Viewport = nullptr;
	};

	struct FPreDisplayInputs final
	{
		const FSceneView& View;
		FRDGTextureRef Depth;
		// Scene-linear color, or the base-pass visualization when selected.
		FRDGTextureRef SceneColor;
		// The actual input sampled by the final display pass.
		FRDGTextureRef DisplayInput;
		// Available only when this view produced the isolated lighting diagnostic.
		FRDGTextureRef IsolatedLighting;
	};

	class ISceneViewExtension
	{
	public:
		virtual ~ISceneViewExtension() = default;

		// Selection and setup run on the game thread before the family is sealed.
		virtual auto IsActiveThisFrame(const FSceneViewExtensionContext&) const -> bool { return true; }
		virtual auto GetPriority() const -> int32 { return 0; }
		virtual void SetupViewFamily(FSceneViewRenderOptions&) {}
		virtual void SetupView(const FSceneViewFamily&, FSceneView&) {}

		// Graph authoring can overlap setup for later submissions. Keep per-view state in the submission.
		virtual void PreRenderViewFamily_RenderThread(FRDGBuilder&, const FSceneViewFamily&) {}
		virtual void PreRenderView_RenderThread(FRDGBuilder&, const FSceneView&) {}
		virtual void PostRenderBasePass_RenderThread(FRDGBuilder&, const FSceneView&, const FGBufferGraphOutput&) {}
		// Return a compatible scene-linear texture for the next extension and post processing.
		virtual auto PrePostProcessPass_RenderThread(FRDGBuilder&, const FSceneView&,
			FRDGTextureRef SceneColor, FRDGTextureRef SceneDepth) -> FRDGTextureRef { return SceneColor; }
		// After material, bloom and debug input selection. Return a pass to order before display.
		virtual auto PreDisplay_RenderThread(FRDGBuilder&, const FPreDisplayInputs&) -> FRDGPassHandle { return {}; }
		virtual void PostRenderView_RenderThread(FRDGBuilder&, const FSceneView&, FRDGTextureRef Output) {}
		virtual void PostRenderViewFamily_RenderThread(FRDGBuilder&, const FSceneViewFamily&, FRDGTextureRef Output) {}
	};

	using FSceneViewExtensionRef = std::shared_ptr<ISceneViewExtension>;

	// The engine keeps weak registrations. Retain the returned owner while the extension is wanted.
	class ENGINE_API FSceneViewExtensions final
	{
	public:
		template<typename T, typename... Args>
		static auto NewExtension(Args&&... Arguments) -> std::shared_ptr<T>
		{
			auto Extension = std::make_shared<T>(std::forward<Args>(Arguments)...);
			RegisterExtension(Extension);
			return Extension;
		}

		static void RegisterExtension(const FSceneViewExtensionRef& Extension);
		static void UnregisterExtension(const FSceneViewExtensionRef& Extension);
		// Automatic for BeginRenderingViewFamily. Call once on a fresh family before direct submission.
		static void SetupViewExtensions(FSceneViewFamily& Family, const FSceneViewport* Viewport = nullptr);
	};
}
