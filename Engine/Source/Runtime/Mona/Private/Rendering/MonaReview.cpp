#include "Rendering/MonaReview.h"
#include "Rendering/MonaRHIRenderingPolicy.h"
#include "Logging/LogMacros.h"
#include "RHICommandList.h"

namespace Durin::Mona::Review
{
	namespace
	{
#if DURIN_BUILD_SHIPPING
		const std::string Path;
#else
		const std::string Path = [] {
			const auto* Value = std::getenv("DURIN_MONA_REVIEW");
			return Value ? Value : "";
		}();
#endif
		std::mutex Lock;
		std::vector<FSample> Samples;
		std::vector<std::weak_ptr<FSurfaceBuffers>> Storage;
		double PanelMilliseconds = 0, DetailsMilliseconds = 0;
		constexpr size_t Limit = 65536;
	}

#if DURIN_BUILD_SHIPPING
	const bool ForceRebuild = false;
#else
	const bool ForceRebuild = std::getenv("DURIN_MONA_FORCE_REBUILD") != nullptr;
#endif
	const bool CaptureFrames = !Path.empty();
	const bool CaptureSurfaces = CaptureFrames && !std::getenv("DURIN_MONA_FRAMES_ONLY");

	const bool CapturePasses = CaptureSurfaces && std::getenv("DURIN_MONA_REVIEW_PASSES");

	auto MeasureBatches(const FMonaSurfaceSubmission& Submission, const FMonaResourceBindings& Bindings) -> FBatchStats
	{
		FBatchStats Stats;
		Stats.ClipRuns = Submission.ClipRuns;
		for (const auto& Resource : Submission.Resources)
		{
			if (Resource.Text) ++Stats.MaskPages;
			if (Resource.Artwork) ++Stats.ArtPages;
		}
		const FMonaRenderBatch* Previous = nullptr;
		for (const auto& Batch : Submission.BatchData.Batches)
		{
			if (Submission.ReceiptFor(Batch)) ++Stats.ReceiptBatches;
			const bool Clip = !Previous || Batch.Scissor != Previous->Scissor;
			if (Clip) ++Stats.ScissorRuns;
			if (Previous)
			{
				const bool Texture = Bindings.TextureFor(Batch.Image) != Bindings.TextureFor(Previous->Image)
					|| Bindings.TextureFor(Batch.Mask) != Bindings.TextureFor(Previous->Mask);
				if (Clip && Texture) ++Stats.Both;
				else if (Clip) ++Stats.ClipOnly;
				else if (Texture) ++Stats.TextureOnly;
				else ++Stats.Neither;
				if (Batch.ReceiptIndex != Previous->ReceiptIndex) ++Stats.ReceiptChanges;
			}
			Previous = &Batch;
		}
		return Stats;
	}

	auto BeginPass(FRHICommandListImmediate& Cmd) -> std::shared_ptr<FPass>
	{
		auto Pass = std::make_shared<FPass>();
		Pass->RecordedDraws = Cmd.TryGetNumRecordedDrawCommands();
		Cmd.EnqueueLambda([Pass] { Pass->ReplayStart = Now(); }, sizeof(FPass));
		return Pass;
	}

	auto EndPass(FRHICommandListImmediate& Cmd, const std::shared_ptr<FPass>& Pass,
		FConsumedViewportOutputs& Outputs) -> void
	{
		Cmd.EnqueueLambda([Pass] { Pass->ReplayMilliseconds = Now() - Pass->ReplayStart; }, 0);
		const auto After = Cmd.TryGetNumRecordedDrawCommands();
		if (After && Pass->RecordedDraws && *After >= *Pass->RecordedDraws)
			Pass->RecordedDraws = *After - *Pass->RecordedDraws;
		else Pass->RecordedDraws.reset();
		Outputs.PresentationSerial = std::shared_ptr<uint64>(Pass, &Pass->PresentationSerial);
	}

	FPanelScope::~FPanelScope()
	{
		if (!CaptureSurfaces) return;
		const double Elapsed = Now() - Start;
		PanelMilliseconds += Elapsed;
		if (Panel == EPanel::Details) DetailsMilliseconds += Elapsed;
	}

	auto Append(FSample Sample) -> void
	{
		if (std::string_view(Sample.Kind) == "frame")
		{
			Sample.PanelMilliseconds = std::exchange(PanelMilliseconds, 0.);
			Sample.DetailsMilliseconds = std::exchange(DetailsMilliseconds, 0.);
		}
		std::lock_guard Guard(Lock);
		if (Samples.empty()) Samples.reserve(Limit);
		if (Samples.size() < Limit) Samples.push_back(Sample);
	}

	// Serialize after render thread shutdown. Never perform file I/O in a measured frame.
	auto Save() -> void
	{
		if (!CaptureFrames) return;
		if (CaptureSurfaces)
		{
			std::erase_if(Storage, [](const auto& Entry) { return Entry.expired(); });
			DURIN_INFO("Mona review live surface buffers after shutdown: {}", Storage.size());
		}
		if (Samples.size() == Limit) DURIN_WARN("Mona review reached its sample limit. Reject this run.");
		std::ofstream Out(Path, std::ios::out | std::ios::noreplace);
		Out << "frame,kind,surface,generation,width,height,raw_interval,build,scene,submit,sync,focused,prepare,copy,record,uploaded,resident,draws,reused,"
			"panel,paint_items,batches,glyph_bytes,artwork_bytes";
		if (CapturePasses)
			Out << ",clip_runs,scissor_runs,clip_only,texture_only,both,neither,receipt_changes,receipt_batches,"
				"mask_pages,art_pages,texture_upload,scissor_sets,parameter_sets,skipped,recorded_draws,rhi_ms,present_serial,"
				"batch_ms,full_updates,partial_updates,paint_visited,painted,compiled_instances,reused_ranges,element_bytes,batch_bytes,texture_bytes,cached_bytes";
		else Out << ",batch_ms";
		Out << ",details_ms";
		Out << '\n';
		for (const auto& S : Samples)
		{
			Out << S.Frame << ',' << S.Kind << ',' << S.Surface << ',' << S.Generation << ','
				<< S.Width << ',' << S.Height << ',' << S.Interval << ',' << S.Build << ',' << S.Scene << ','
				<< S.Submit << ',' << S.Sync << ',' << S.Focused << ',' << S.Prepare << ',' << S.Copy << ',' << S.Record << ','
				<< S.Uploaded << ',' << S.Resident << ',' << S.Draws << ',' << S.Reused << ','
				<< S.PanelMilliseconds << ',' << S.PaintItems << ',' << S.Batches << ',' << S.GlyphBytes << ',' << S.ArtworkBytes;
			if (CapturePasses)
			{
				if (S.Pass)
				{
					const auto& P = *S.Pass;
					const auto& B = P.Batches;
					Out << ',' << B.ClipRuns << ',' << B.ScissorRuns << ',' << B.ClipOnly << ',' << B.TextureOnly
						<< ',' << B.Both << ',' << B.Neither << ',' << B.ReceiptChanges << ',' << B.ReceiptBatches
						<< ',' << B.MaskPages << ',' << B.ArtPages << ',' << P.TextureUpload << ',' << P.Scissors
						<< ',' << P.Parameters << ',' << S.Batches - S.Draws << ',';
					if (P.RecordedDraws) Out << *P.RecordedDraws;
					Out << ',' << P.ReplayMilliseconds << ',' << P.PresentationSerial
						<< ',' << S.BatchMilliseconds << ',' << P.FullUpdates << ',' << P.PartialUpdates << ',' << P.Visited
						<< ',' << P.Painted << ',' << P.CompiledInstances << ',' << P.ReusedRanges << ',' << P.ElementBytes
						<< ',' << P.BatchBytes << ',' << P.TextureBytes << ',' << P.CachedBytes;
				}
				else Out << ",,,,,,,,,,,,,,,,,,,,,,,,,,,,";
			}
			else Out << ',' << S.BatchMilliseconds;
			Out << ',' << S.DetailsMilliseconds;
			Out << '\n';
		}
		Out.close();
		if (!Out) DURIN_ERROR("Failed to save Mona review to {}", Path);
	}
}

namespace Durin::Mona
{
	auto CreateSurfaceBuffers() -> std::shared_ptr<FSurfaceBuffers>
	{
		auto Buffers = std::make_shared<FSurfaceBuffers>();
		if (Review::CaptureSurfaces)
		{
			std::lock_guard Guard(Review::Lock);
			std::erase_if(Review::Storage, [](const auto& Entry) { return Entry.expired(); });
			Review::Storage.emplace_back(Buffers);
		}
		return Buffers;
	}
}
