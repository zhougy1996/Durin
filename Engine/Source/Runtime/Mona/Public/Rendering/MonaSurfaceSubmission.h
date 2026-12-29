#pragma once

#include "CoreMinimal.h"

#include "Rendering/ViewportDisplaySource.h"
#include "Rendering/MonaRenderBatch.h"

namespace Durin { class MWindow; }

namespace Durin::Mona
{
	// The submission owns each source once. Text and artwork gain an RHI binding
	// during upload. Solid instances require no resource.
	struct FMonaBatchResource
	{
		FTextureRHIRef Texture;
		std::shared_ptr<const FMonaTextMask> Text;
		std::shared_ptr<const FMonaImageData> Artwork;
	};

	// Only resolved resources and values cross the render command boundary.
	struct FMonaSurfaceSubmission
	{
		FVector2f Pixels;
		FMonaBatchData BatchData;
		std::vector<FMonaBatchResource> Resources;
		std::vector<std::shared_ptr<FViewportOutputReceipt>> Receipts;

		auto ReceiptFor(const FMonaRenderBatch& Batch) const -> const std::shared_ptr<FViewportOutputReceipt>&
		{
			static const std::shared_ptr<FViewportOutputReceipt> Empty;
			return Batch.ReceiptIndex == FMonaRenderBatch::Unbound ? Empty : Receipts[Batch.ReceiptIndex];
		}

		auto ResourceFor(uint32 Index) const -> const FMonaBatchResource&
		{
			static const FMonaBatchResource Empty;
			return Index == FMonaRenderBatch::Unbound ? Empty : Resources[Index];
		}

		std::optional<uint32> WindowBackground;
		// Optional diagnostics copied with the submission across thread boundaries.
		uint64 SurfaceId = 0, Generation = 0;
		double PrepareMilliseconds = 0, BatchMilliseconds = 0;
		FMonaPaintStats PaintStats;
		uint32 WakeCauses = 0;
		uint64 ElementBytes = 0, CompiledInstances = 0, ReusedRanges = 0, CachedBytes = 0;
		uint64 PaintItems = 0, ClipRuns = 0;
	};

	// The window is only used on the application thread. Render commands own the packet.
	struct FMonaWindowDraw
	{
		std::shared_ptr<MWindow> Window;
		FMonaSurfaceSubmission Submission;
	};
}
