#pragma once

#include "CoreMinimal.h"
#include "Rendering/MonaNullRenderer.h"
#include "Containers/ArrayView.h"
#include "Rendering/MonaSurfaceSubmission.h"

namespace Durin::Tests
{
	// Captures the same window packets that the RHI renderer would consume.
	class FMonaTestRenderer : public Mona::FMonaNullRenderer
	{
	public:
		using FCapture = std::function<void(Mona::FMonaSurfaceSubmission)>;
		explicit FMonaTestRenderer(FCapture InCapture) : Capture(std::move(InCapture)) {}

		auto DrawWindows(TArrayView<Mona::FMonaWindowDraw> Draws) -> void override
		{
			for (auto& Draw : Draws) Capture(std::move(Draw.Submission));
		}

	private:
		FCapture Capture;
	};
}
