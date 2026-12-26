#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Widgets/MWidget.h"

namespace Durin::Mona
{
	// Application-thread state for one surface. Packets retain immutable page
	// pixels, never the atlas or a pointer into its placement table.
	class FArtworkAtlas
	{
	public:
		static constexpr uint32 Side = 192;
		static constexpr uint32 MaxImageSide = 32;
		static constexpr uint32 MaxPages = 2;

		MONA_API auto Update(const FMonaPaintList& Paint) -> void;
		MONA_API auto Resolve(const FMonaBox& Box, FMonaRect& UV) const -> const std::shared_ptr<const FMonaImageData>&;

	private:
		struct FSlot
		{
			std::weak_ptr<const FMonaImageData> Source;
			FVector2f Origin;
		};
		struct FPage
		{
			std::shared_ptr<const FMonaImageData> Pixels;
			std::unordered_map<const FMonaImageData*, FSlot> Slots;

			auto Find(const FMonaImageData* Image) const -> const FSlot*;
		};
		std::vector<FPage> Pages;
	};
}
