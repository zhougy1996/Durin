#pragma once

#include "CoreMinimal.h"
#include "MonaRHIRendererAPI.h"
#include "Rendering/MonaSurfaceSubmission.h"
#include "Rendering/ViewportPresentation.h"

namespace Durin::Mona
{
	struct FSurfaceBuffers;
	class FSurfaceResources;
	using FOverlayDraw = std::function<bool(FRHICommandListImmediate&, FRHITexture*, FConsumedViewportOutputs&)>;

	// Prepared on the application thread. The scene owns acquisition and presentation.
	class FOverlayRenderer
	{
	public:
		MONARHIRENDERER_API FOverlayRenderer();
		MONARHIRENDERER_API ~FOverlayRenderer();
		DURIN_NONCOPYABLE(FOverlayRenderer)
		auto IsReady() const -> bool { return Resources != nullptr; }
		MONARHIRENDERER_API auto Prepare(FMonaSurfaceSubmission Submission) -> FOverlayDraw;
		MONARHIRENDERER_API auto Retire() -> void;

	private:
		std::shared_ptr<FSurfaceResources> Resources;
		std::shared_ptr<FSurfaceBuffers> Buffers;
		std::shared_ptr<std::atomic_bool> Live;
	};
}
