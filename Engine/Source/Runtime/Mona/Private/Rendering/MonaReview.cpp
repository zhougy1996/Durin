#include "Rendering/MonaReview.h"
#include "Rendering/MonaSurfaceRenderer.h"
#include "Logging/LogMacros.h"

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
		double PanelMilliseconds = 0;
		constexpr size_t Limit = 65536;
	}

	const bool CaptureFrames = !Path.empty();
	const bool CaptureSurfaces = CaptureFrames && !std::getenv("DURIN_MONA_FRAMES_ONLY");

	auto AddPanelTime(double Milliseconds) -> void
	{
		PanelMilliseconds += Milliseconds;
	}

	auto Append(FSample Sample) -> void
	{
		if (std::string_view(Sample.Kind) == "frame")
			Sample.PanelMilliseconds = std::exchange(PanelMilliseconds, 0.);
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
			"panel,paint_items,batches,glyph_bytes,artwork_bytes\n";
		for (const auto& S : Samples)
		{
			Out << S.Frame << ',' << S.Kind << ',' << S.Surface << ',' << S.Generation << ','
				<< S.Width << ',' << S.Height << ',' << S.Interval << ',' << S.Build << ',' << S.Scene << ','
				<< S.Submit << ',' << S.Sync << ',' << S.Focused << ',' << S.Prepare << ',' << S.Copy << ',' << S.Record << ','
				<< S.Uploaded << ',' << S.Resident << ',' << S.Draws << ',' << S.Reused << ','
				<< S.PanelMilliseconds << ',' << S.PaintItems << ',' << S.Batches << ',' << S.GlyphBytes << ',' << S.ArtworkBytes << '\n';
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
