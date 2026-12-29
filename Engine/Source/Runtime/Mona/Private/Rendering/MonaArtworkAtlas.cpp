#include "Rendering/MonaArtworkAtlas.h"

namespace Durin::Mona
{
	namespace
	{
		constexpr uint32 Cell = FArtworkAtlas::MaxImageSide + 2;
		constexpr uint32 Columns = FArtworkAtlas::Side / Cell;
		constexpr uint32 Capacity = Columns * Columns;

		auto Eligible(const FMonaDrawElement& Box) -> bool
		{
			return Box.GetArtwork() && Box.Shape.IsPlain()
				&& Box.GetArtwork()->Width <= FArtworkAtlas::MaxImageSide && Box.GetArtwork()->Height <= FArtworkAtlas::MaxImageSide
				&& Box.UV.Min.x >= 0 && Box.UV.Min.y >= 0 && Box.UV.Max.x <= 1 && Box.UV.Max.y <= 1
				&& Box.UV.Min.x < Box.UV.Max.x && Box.UV.Min.y < Box.UV.Max.y;
		}

		// Extend the full RGBA edge including corners. Sampling the interior
		// with linear filtering then matches a standalone clamp sampler.
		auto Blit(std::vector<uint8>& Pixels, uint32 X, uint32 Y, const FMonaImageData& Image) -> void
		{
			for (uint32 Row = 0; Row < Image.Height + 2; ++Row)
			{
				const auto SourceY = std::clamp(Row, 1u, Image.Height) - 1;
				const auto* Src = Image.Pixels.data() + SourceY * Image.Width * 4;
				auto* Dst = Pixels.data() + ((Y + Row) * FArtworkAtlas::Side + X) * 4;
				std::memcpy(Dst, Src, 4);
				std::memcpy(Dst + 4, Src, Image.Width * 4);
				std::memcpy(Dst + (Image.Width + 1) * 4, Src + (Image.Width - 1) * 4, 4);
			}
		}
	}

	auto FArtworkAtlas::FPage::Find(const FMonaImageData* Image) const -> const FSlot*
	{
		const auto It = Slots.find(Image);
		// A replacement source can reuse an expired allocation's address.
		return It != Slots.end() && !It->second.Source.expired() ? &It->second : nullptr;
	}

	auto FArtworkAtlas::Update(const FMonaWindowElementList& Paint) -> void
	{
		// Keep visible pages stable across paint order, hover and subset changes.
		std::array<bool, MaxPages> Used{};
		std::vector<const FMonaDrawElement*> Missing;
		for (const auto& Box : Paint)
		{
			if (!Eligible(Box)) continue;
			size_t Index = 0;
			while (Index < Pages.size() && !Pages[Index].Find(Box.GetArtwork().get())) ++Index;
			if (Index < Pages.size()) Used[Index] = true;
			else if (Missing.size() < Capacity * MaxPages &&
				!std::ranges::contains(Missing, Box.GetArtwork(), &FMonaDrawElement::GetArtwork))
				Missing.push_back(&Box);
		}
		for (size_t I = Pages.size(); I > 0; --I)
			if (!Used[I - 1]) Pages.erase(Pages.begin() + (I - 1));

		size_t Next = 0;
		while (Pages.size() < MaxPages && Missing.size() - Next >= 2)
		{
			FPage Page;
			std::vector<uint8> Pixels(Side * Side * 4);
			for (uint32 I = 0; I < Capacity && Next < Missing.size(); ++I)
			{
				const auto& Image = Missing[Next++]->GetArtwork();
				const uint32 X = I % Columns * Cell, Y = I / Columns * Cell;
				Blit(Pixels, X, Y, *Image);
				Page.Slots.emplace(Image.get(), FSlot{Image, {float(X + 1), float(Y + 1)}});
			}
			Page.Pixels = FMonaImageData::Create(Side, Side, Pixels);
			Pages.push_back(std::move(Page));
		}
	}

	auto FArtworkAtlas::Resolve(const FMonaDrawElement& Box, FMonaRect& UV) const -> const std::shared_ptr<const FMonaImageData>&
	{
		if (Eligible(Box))
			for (const auto& Page : Pages)
				if (const auto* Slot = Page.Find(Box.GetArtwork().get()))
				{
					const FVector2f Extent{float(Box.GetArtwork()->Width), float(Box.GetArtwork()->Height)};
					UV = {(Slot->Origin + Box.UV.Min * Extent) / float(Side),
						(Slot->Origin + Box.UV.Max * Extent) / float(Side)};
					return Page.Pixels;
				}
		return Box.GetArtwork();
	}
}
