#pragma once

#include "CoreMinimal.h"

#include "MonaAPI.h"
#include "Rendering/ViewportDisplaySource.h"
#include "Widgets/MonaWidgetRoot.h"

namespace Durin::Mona
{
	// One instance per quad. The vertex shader chooses endpoints by vertex ID.
	struct FSurfaceQuad
	{
		FMonaRect Position;
		FMonaRect UV;
		uint32 Color;
		float IsText;
		FVector2f HalfExtent;
		FMonaBoxShape Shape;
	};

	struct FSurfaceBatch
	{
		uint32 First;
		uint32 Count;
		std::array<int32, 4> Scissor;
		FTextureRHIRef Texture;
		std::shared_ptr<FViewportOutputReceipt> Receipt;
		std::shared_ptr<const FMonaTextMask> Text{};
		std::shared_ptr<const FMonaImageData> Artwork{};
	};

	// Only resolved resources and values cross the render command boundary.
	struct FSurfacePacket
	{
		FVector2f Pixels;
		std::vector<FSurfaceQuad> Quads;
		std::vector<FSurfaceBatch> Batches;
		std::optional<uint32> WindowBackground;
		// Optional diagnostics copied with the packet across thread boundaries.
		uint64 SurfaceId = 0, Generation = 0;
		double PrepareMilliseconds = 0;
		bool Reused = false;
		uint64 PaintItems = 0, ClipRuns = 0;
	};

	// One cache per surface. An older packet can resolve again after eviction.
	class FSurfaceImageCache
	{
	public:
		auto GetPixelBytes() const -> uint64
		{
			uint64 Bytes = 0;
			for (const auto& [Image, Entry] : Images)
				if (Entry.Texture) Bytes += Image->Pixels.size();
			return Bytes;
		}

		template<typename FUpload>
		auto Resolve(FSurfacePacket& Packet, FUpload Upload) -> void
		{
			for (auto& Batch : Packet.Batches)
			{
				if (!Batch.Artwork) continue;
				auto& Entry = Images[Batch.Artwork];
				if (!Entry.Texture) Entry.Texture = Upload(*Batch.Artwork);
				Entry.Visible = true;
				Batch.Texture = Entry.Texture;
			}
			std::erase_if(Images, [](const auto& Pair) { return !Pair.second.Visible; });
			for (auto& Pair : Images) Pair.second.Visible = false;
		}

	private:
		struct FEntry
		{
			FTextureRHIRef Texture;
			bool Visible = false;
		};
		std::unordered_map<std::shared_ptr<const FMonaImageData>, FEntry> Images;
	};

	MONA_API auto PrepareSurfacePacket(const FMonaPaintList& Paint, FVector2f Logical, FVector2f Pixels) -> FSurfacePacket;
}
