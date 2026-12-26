#include "Rendering/MonaSurface.h"
#include "Rendering/MonaReview.h"

namespace Durin::Mona
{
	// Filtering each glyph separately changes coverage at touching edges. Compose
	// in raster pixels before filtering or applying a translucent tint.
	static auto ComposeCoverage(const FMonaTextLayout& Run) -> std::shared_ptr<const FMonaTextMask>
	{
		auto Mask = std::make_shared<FMonaTextMask>();
		Mask->Width = uint32(Run.PixelSize.x);
		Mask->Height = uint32(Run.PixelSize.y);
		Mask->Pixels.resize(Mask->Width * Mask->Height);
		const auto& Page = *Run.Mask;
		for (const auto& Glyph : Run.Glyphs)
		{
			const uint32 U = uint32(Glyph.UV.Min.x * Page.Width), V = uint32(Glyph.UV.Min.y * Page.Height);
			const auto Size = Glyph.Bounds.Max - Glyph.Bounds.Min;
			for (uint32 Y = 0; Y < Size.y; ++Y)
				for (uint32 X = 0; X < Size.x; ++X)
				{
					const auto Alpha = Page.Pixels[(V + Y) * Page.Width + U + X];
					auto& Pixel = Mask->Pixels[(uint32(Glyph.Bounds.Min.y) + Y) * Mask->Width + uint32(Glyph.Bounds.Min.x) + X];
					Pixel = uint8(Alpha + (Pixel * (255 - Alpha) + 127) / 255);
				}
		}
		return Mask;
	}

	auto PrepareSurfacePacket(const FMonaPaintList& Paint, FVector2f Logical, FVector2f Pixels) -> FSurfacePacket
	{
		FSurfacePacket Packet{Pixels};
		Packet.PaintItems = Paint.size();
		if (Review::CapturePasses)
			for (size_t I = 0; I < Paint.size(); ++I)
				Packet.ClipRuns += I == 0 || Paint[I].Clip != Paint[I - 1].Clip;
		if (Logical.x <= 0 || Logical.y <= 0 || Pixels.x <= 0 || Pixels.y <= 0) return Packet;
		const FVector2f Scale = Pixels / Logical;
		auto Edge = [](float Value, float Limit) {
			return static_cast<int32>(std::round(std::clamp(Value, 0.f, Limit)));
		};
		Packet.Quads.reserve(Paint.size());
		for (const auto& Box : Paint)
		{
			if ((Box.Image && (Box.Text || Box.Artwork)) || (Box.Text && (!Box.Text->Mask || Box.Artwork))) continue;
			const auto Half = (Box.Bounds.Max - Box.Bounds.Min) * 0.5f;
			auto Shape = Box.Shape;
			if (!Shape.IsPlain())
			{
				if (Box.Image || Box.Text || Box.Artwork || !Shape.IsValid()
					|| !std::isfinite(Half.x) || !std::isfinite(Half.y) || Half.x <= 0 || Half.y <= 0) continue;
				const float Limit = std::min(Half.x, Half.y);
				Shape.Radius = std::min(Shape.Radius, Limit);
				Shape.OutlineWidth = std::min(Shape.OutlineWidth, Limit);
			}
			const auto Min = Box.Clip.Min * Scale;
			const auto Max = Box.Clip.Max * Scale;
			const auto X = Edge(Min.x, Pixels.x), Y = Edge(Min.y, Pixels.y);
			const std::array Clip{X, Y, Edge(Max.x, Pixels.x) - X, Edge(Max.y, Pixels.y) - Y};
			if (Clip[2] <= 0 || Clip[3] <= 0) continue;

			FTextureRHIRef Texture;
			std::shared_ptr<FViewportOutputReceipt> Receipt;
			if (Box.Image)
			{
				auto Source = Box.Image->lock();
				if (!Source) continue;
				Source->PrepareDisplay((Box.Bounds.Max - Box.Bounds.Min) * Scale);
				Texture = Source->GetDisplayTexture();
				if (!Texture) continue;
				Receipt = Source->GetOutputReceipt();
				Source->OnDisplaySubmitted();
			}

			auto Text = Box.Text ? Box.Text->Mask : nullptr;
			const bool HasGlyphs = Box.Text && !Box.Text->Glyphs.empty();
			const auto Start = Box.Bounds.Min;
			const bool DeviceSize = Box.Text && Box.Text->PixelSize != Box.Text->Size;
			const float Dpi = DeviceSize ? Box.Text->Scale : 1.f;
			// Snap the run once. DirectWrite already accounted for fractional glyph advances.
			const auto Origin = DeviceSize ? FVector2f{std::round(Start.x * Dpi), std::round(Start.y * Dpi)} : Start;
			const bool Direct = HasGlyphs && Logical == Pixels / Dpi && (Box.Color >> 24) == 255
				&& Origin.x == std::floor(Origin.x) && Origin.y == std::floor(Origin.y);
			if (HasGlyphs && !Direct) Text = ComposeCoverage(*Box.Text);

			if (Packet.Batches.empty() || Packet.Batches.back().Scissor != Clip
				|| Packet.Batches.back().Texture != Texture || Packet.Batches.back().Receipt != Receipt
				|| Packet.Batches.back().Text != Text || Packet.Batches.back().Artwork != Box.Artwork)
			{
				Packet.Batches.push_back({static_cast<uint32>(Packet.Quads.size()), 0, Clip, Texture, Receipt, Text, Box.Artwork});
			}
			auto Emit = [&](FMonaRect Bounds, FMonaRect UV) {
				++Packet.Batches.back().Count;
				const auto A = Bounds.Min / Logical * 2.f - 1.f;
				const auto B = Bounds.Max / Logical * 2.f - 1.f;
				Packet.Quads.push_back({{A, B}, UV, Box.Color, Text ? 1.f : 0.f, Half, Shape});
			};
			if (Direct)
			{
				for (const auto& Glyph : Box.Text->Glyphs)
					Emit({(Origin + Glyph.Bounds.Min) / Dpi, (Origin + Glyph.Bounds.Max) / Dpi}, Glyph.UV);
			}
			else if (DeviceSize)
				Emit({Origin / Dpi, (Origin + Box.Text->PixelSize) / Dpi}, Box.UV);
			else Emit(Box.Bounds, Box.UV);
		}
		return Packet;
	}
}
