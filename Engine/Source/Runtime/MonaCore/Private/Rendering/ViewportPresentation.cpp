#include "Rendering/ViewportPresentation.h"
#include "RHICommandList.h"

namespace Durin
{
	auto EndDrawingViewportWithReceipts(FRHICommandListImmediate& Commands,
		const FViewportRHIRef& Viewport, bool bPresent, FConsumedViewportOutputs Outputs) -> void
	{
		if (!bPresent || (Outputs.Receipts.empty() && !Outputs.PresentationSerial)) return Commands.EndDrawingViewport(Viewport, bPresent, false);
		struct FObservation
		{
			uint64 Before = 0;
			FConsumedViewportOutputs Outputs;
		};
		auto Observation = std::make_shared<FObservation>();
		Observation->Outputs = std::move(Outputs);
		const size_t PayloadBytes = sizeof(FObservation) + Observation->Outputs.Receipts.capacity() * sizeof(decltype(Outputs.Receipts)::value_type);
		Commands.EnqueueLambda([Observation, Viewport] { Observation->Before = Viewport->GetPresentationSerial(); }, PayloadBytes);
		Commands.EndDrawingViewport(Viewport, true, false);
		Commands.EnqueueLambda([Observation, Viewport] {
			const auto Serial = Viewport->GetPresentationSerial();
			if (Serial <= Observation->Before) return;
			if (Observation->Outputs.PresentationSerial) *Observation->Outputs.PresentationSerial = Serial;
			for (const auto& [Receipt, Generation] : Observation->Outputs.Receipts)
				Receipt->RecordPresented(Generation, Viewport);
		}, 0);
	}
}
