#pragma once

#include "CoreMinimal.h"
#include "Containers/ArrayView.h"

#include "MonaRHIRendererAPI.h"
#include "RHIResources.h"
#include "Rendering/MonaRenderer.h"

namespace Durin
{
	class MWindow;
	class FShaderMapBase;
	class FShaderType;
}

namespace Durin::Mona
{
	struct FMonaViewportInfo;
	class FSurfaceResources;
	struct FSurfaceBuffers;
	using FPrepareSurfaceShaders = bool (*)(FShaderMapBase&, std::span<const FShaderType* const>);

	// Owns and lazily resizes the RHI viewports backing Mona windows.
	class FMonaRHIRenderer : public FMonaRenderer
	{
	public:
		explicit FMonaRHIRenderer(FPrepareSurfaceShaders InPrepare = nullptr) : Prepare(InPrepare) {}
		FMonaRHIRenderer(const FMonaRHIRenderer&) = delete;
		auto operator=(const FMonaRHIRenderer&) -> FMonaRHIRenderer& = delete;
		MONARHIRENDERER_API ~FMonaRHIRenderer() override;

		MONARHIRENDERER_API auto CreateSurfaceViewport(const std::shared_ptr<MWindow>& Window) -> bool override;
		auto SupportsNativePopups() const -> bool override { return true; }
		MONARHIRENDERER_API auto DrawWindows(TArrayView<FMonaWindowDraw> Draws) -> void override;
		MONARHIRENDERER_API auto CreateViewport(const std::shared_ptr<MWindow>& Window) -> bool override;
		auto HasViewport(const MWindow& Window) const -> bool override { return WindowToViewportInfoMap.contains(&Window); }
		MONARHIRENDERER_API auto RequestResize(const std::shared_ptr<MWindow>& Window, uint32 Width, uint32 Height) -> void override;
		MONARHIRENDERER_API auto OnWindowDestroyed(const std::shared_ptr<MWindow>& Window) -> void override;

		MONARHIRENDERER_API auto FinishWindowDestruction(size_t WindowCount) -> void override;

		MONARHIRENDERER_API auto IsOutputPresented(const MWindow& Window, const FViewportOutputReceipt& Receipt, uint64 Generation) const -> bool override;
		MONARHIRENDERER_API auto IsWindowPresented(const MWindow& Window) const -> bool override;
		MONARHIRENDERER_API auto GetViewportResource(const MWindow& Window) -> FMonaResourceHandle override;
		MONARHIRENDERER_API auto FlushCommands() -> void override;
		MONARHIRENDERER_API auto GetViewportPresentMode(const MWindow& Window) const -> EViewportPresentMode override;

	private:
		friend struct FMonaViewportTestAccess;
		FPrepareSurfaceShaders Prepare;
		MONARHIRENDERER_API auto RegisterViewport(const MWindow& Window, FViewportRHIRef Target, FIntPoint Extent,
			bool bFullscreen, EViewportPresentationPolicy Policy) -> void;

		// Erasure revokes lookup immediately. RenderCore owns the ordered release and cleanup.
		std::unordered_map<const MWindow*, std::shared_ptr<FMonaViewportInfo>> WindowToViewportInfoMap;
		auto PrepareViewportForDraw(const MWindow& Window, FMonaViewportInfo& Info) -> TRefCountPtr<FRHIViewport>;
		std::shared_ptr<FSurfaceResources> SurfaceResources;
	};
}
