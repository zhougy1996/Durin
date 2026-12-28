#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Misc/Time.h"

namespace Durin
{
	class FRHICommandListImmediate;
	struct FConsumedViewportOutputs;
	namespace Mona { struct FMonaSurfaceSubmission; struct FMonaResourceBindings; }
}

namespace Durin::Mona::Review
{
	// Scope to one application-thread operation. Glyph insertion is part of total shaping time.
	struct FTextProbe
	{
		MONA_API FTextProbe();
		MONA_API ~FTextProbe();
		FTextProbe(const FTextProbe&) = delete;
		FTextProbe& operator=(const FTextProbe&) = delete;

		uint64 Shapes = 0, GlyphMisses = 0;
		double ShapeSeconds = 0, GlyphSeconds = 0;

	private:
		FTextProbe* Previous;
	};

	// Counts boundaries between logical batches after resource resolution.
	// Receipt changes overlap either axis, including neither (receipt alone).
	struct FBatchStats
	{
		uint64 ClipRuns = 0, ScissorRuns = 0;
		uint64 ClipOnly = 0, TextureOnly = 0, Both = 0, Neither = 0;
		uint64 ReceiptChanges = 0, ReceiptBatches = 0;
		uint64 MaskPages = 0, ArtPages = 0;
	};
	MONA_API auto MeasureBatches(const FMonaSurfaceSubmission& Submission, const FMonaResourceBindings& Bindings) -> FBatchStats;

	// Recorded on the render thread. Replay fills disjoint timing and presentation
	// fields in command order. Save reads them only after both threads drain.
	struct FPass
	{
		FBatchStats Batches;
		uint64 FullUpdates = 0, PartialUpdates = 0, Visited = 0, Painted = 0;
		uint64 CompiledInstances = 0, ReusedRanges = 0, CachedBytes = 0, ElementBytes = 0, BatchBytes = 0, TextureBytes = 0;
		uint64 Parameters = 0, Scissors = 0, TextureUpload = 0;
		std::optional<uint64> RecordedDraws;
		double ReplayStart = 0, ReplayMilliseconds = 0;
		uint64 PresentationSerial = 0;
	};
	MONA_API auto BeginPass(FRHICommandListImmediate& Cmd) -> std::shared_ptr<FPass>;
	MONA_API auto EndPass(FRHICommandListImmediate& Cmd, const std::shared_ptr<FPass>& Pass,
		FConsumedViewportOutputs& Outputs) -> void;

	// Frame and surface rows share the render frame number. Durations are milliseconds.
	struct FSample
	{
		uint64 Frame;
		const char* Kind;
		uint64 Surface = 0;
		uint64 Generation = 0;
		int Width = 0, Height = 0;
		double Interval = 0, Build = 0, Scene = 0, Submit = 0, Sync = 0;
		bool Focused = false;
		double Prepare = 0, Copy = 0, Record = 0;
		uint64 Uploaded = 0, Resident = 0, Draws = 0;
		bool Reused = false;
		double PanelMilliseconds = 0, DetailsMilliseconds = 0, BatchMilliseconds = 0;
		uint64 PaintItems = 0, Batches = 0, GlyphBytes = 0, ArtworkBytes = 0;
		std::shared_ptr<FPass> Pass;
	};

	MONA_API extern const bool CaptureFrames;
	MONA_API extern const bool CaptureSurfaces;
	// Apply once before host paint, even when popup preparation queries the root again.
	MONA_API extern const bool ForceRebuild;
	MONA_API extern const bool CapturePasses;
	MONA_API auto Append(FSample Sample) -> void;
	MONA_API auto Save() -> void;

	inline auto Now() -> double { return CaptureSurfaces ? FTime::Seconds() * 1000.0 : 0; }

	// Game thread only. Panel ticks contribute to the current frame across surfaces.
	class FPanelScope
	{
	public:
		enum class EPanel { General, Details };
		explicit FPanelScope(EPanel InPanel = EPanel::General) : Panel(InPanel) {}
		DURIN_NONCOPYABLE(FPanelScope)
		MONA_API ~FPanelScope();

	private:
		const EPanel Panel;
		const double Start = Now();
	};
}
