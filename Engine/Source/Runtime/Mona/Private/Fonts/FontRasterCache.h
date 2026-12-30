#pragma once

#include "CoreMinimal.h"
#include "Fonts/MonaTextMetrics.h"
#include "Rendering/MonaDrawElements.h"

namespace Durin::Mona
{
	// Cache standalone masks on both platforms. Atlas spans use the glyph index
	// instead, so retaining a raster result here cannot keep retired pages alive.
	class FFontRasterCache
	{
		using FKey = std::tuple<const FShapedGlyphSequence*, float, float, float, float, float>;
		struct FEntry
		{
			std::weak_ptr<const FShapedGlyphSequence> Owner;
			std::shared_ptr<const FMonaTextLayout> Layout;
			std::list<FKey>::iterator Position;
		};
		std::map<FKey, FEntry> Entries;
		std::list<FKey> Recent;
		size_t Bytes = 0;

		auto Remove(std::map<FKey, FEntry>::iterator It) -> void
		{
			Bytes -= It->second.Layout->Mask->Pixels.size();
			Recent.erase(It->second.Position);
			Entries.erase(It);
		}

	public:
		FFontRasterCache() = default;
		DURIN_NONCOPYABLE(FFontRasterCache)

		auto Resolve(const FShapedGlyphSequencePtr& Sequence, float Scale, FVector2f Offset, FVector2f Pixels,
			FVector2f Extent, auto&& Rasterize) -> std::shared_ptr<const FMonaTextLayout>
		{
			const FKey Key{Sequence.get(), Scale, Offset.x, Offset.y, Pixels.x, Pixels.y};
			if (auto It = Entries.find(Key); It != Entries.end())
			{
				// A new sequence may reuse an expired layout's address.
				if (!It->second.Owner.expired())
				{
					Recent.splice(Recent.begin(), Recent, It->second.Position);
					return It->second.Layout;
				}
				Remove(It);
			}

			auto Layout = std::make_shared<FMonaTextLayout>();
			Layout->Size = Extent;
			Layout->Scale = Scale;
			Layout->PixelSize = Pixels;
			if (!Rasterize(*Layout)) return {};
			if (!Layout->Mask) return Layout;

			constexpr size_t Budget = 2 * 1024 * 1024;
			const size_t Cost = Layout->Mask->Pixels.size();
			if (Cost > Budget / 4) return Layout;
			while (Bytes + Cost > Budget || Entries.size() >= 128)
				Remove(Entries.find(Recent.back()));
			Recent.push_front(Key);
			Entries.emplace(Key, FEntry{Sequence, Layout, Recent.begin()});
			Bytes += Cost;
			return Layout;
		}
	};
}
