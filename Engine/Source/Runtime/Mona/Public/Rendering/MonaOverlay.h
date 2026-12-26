#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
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
		MONA_API FOverlayRenderer();
		MONA_API ~FOverlayRenderer();
		DURIN_NONCOPYABLE(FOverlayRenderer)
		auto IsReady() const -> bool { return Resources != nullptr; }
		MONA_API auto Prepare(FMonaSurfaceSubmission Submission) -> FOverlayDraw;
		MONA_API auto Retire() -> void;

	private:
		std::shared_ptr<FSurfaceResources> Resources;
		std::shared_ptr<FSurfaceBuffers> Buffers;
		std::shared_ptr<std::atomic_bool> Live;
	};
}
