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
		// Matches the non-interpolated selector in MonaSurface.slang.
		static constexpr float Solid = 0, Mask = 1, Image = 2;
		float Source;
		FVector2f HalfExtent;
		FMonaBoxShape Shape;
	};

	// The packet owns each source once. Text and artwork gain an RHI binding
	// during upload. Solid instances require no resource.
	struct FSurfaceResource
	{
		FTextureRHIRef Texture;
		std::shared_ptr<const FMonaTextMask> Text;
		std::shared_ptr<const FMonaImageData> Artwork;
	};

	using FSurfaceScissor = std::array<int32, 4>;

	struct FSurfaceBatch
	{
		uint32 First;
		uint32 Count;
		FSurfaceScissor Scissor;
		static constexpr uint32 Unbound = UINT32_MAX;
		uint32 Mask = Unbound, Image = Unbound;
		bool External = false;
		std::shared_ptr<FViewportOutputReceipt> Receipt;
	};

	// Only resolved resources and values cross the render command boundary.
	struct FSurfacePacket
	{
		FVector2f Pixels;
		std::vector<FSurfaceQuad> Quads;
		std::vector<FSurfaceBatch> Batches;
		std::vector<FSurfaceResource> Resources;

		auto ResourceFor(uint32 Index) const -> const FSurfaceResource&
		{
			static const FSurfaceResource Empty;
			return Index == FSurfaceBatch::Unbound ? Empty : Resources[Index];
		}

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
			for (auto& Resource : Packet.Resources)
			{
				if (!Resource.Artwork) continue;
				auto& Entry = Images[Resource.Artwork];
				if (!Entry.Texture) Entry.Texture = Upload(*Resource.Artwork);
				Entry.Visible = true;
				Resource.Texture = Entry.Texture;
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

	class FArtworkAtlas;
	MONA_API auto PrepareSurfacePacket(const FMonaPaintList& Paint, FVector2f Logical, FVector2f Pixels,
		FArtworkAtlas* Atlas = nullptr) -> FSurfacePacket;
}
