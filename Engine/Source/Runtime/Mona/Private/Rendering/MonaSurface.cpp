#include "Rendering/MonaSurface.h"
#include "Rendering/MonaArtworkAtlas.h"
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

	namespace
	{
		auto PixelScissor(FMonaRect Rect, FVector2f Scale, FVector2f Pixels) -> FSurfaceScissor
		{
			const auto Edge = [](float Value, float Limit) {
				return static_cast<int32>(std::round(std::clamp(Value, 0.f, Limit)));
			};
			const auto Min = Rect.Min * Scale;
			const auto Max = Rect.Max * Scale;
			const auto X = Edge(Min.x, Pixels.x), Y = Edge(Min.y, Pixels.y);
			return {X, Y, Edge(Max.x, Pixels.x) - X, Edge(Max.y, Pixels.y) - Y};
		}

		// Resource identity is independent of clip and producer. The packet
		// retains every key's source until after recording.
		class FPacketResources
		{
		public:
			explicit FPacketResources(std::vector<FSurfaceResource>& InEntries) : Entries(InEntries) {}

			auto Add(const FTextureRHIRef& Texture, const std::shared_ptr<const FMonaTextMask>& Text,
				const std::shared_ptr<const FMonaImageData>& Artwork) -> uint32
			{
				if (!Texture && !Text && !Artwork) return FSurfaceBatch::Unbound;
				if (Text && CurrentMask && Entries[*CurrentMask].Text == Text) return *CurrentMask;

				FKey Key = Texture.GetReference();
				if (Text) Key = Text.get();
				else if (Artwork) Key = Artwork.get();
				const auto [It, Added] = Indices.try_emplace(Key, static_cast<uint32>(Entries.size()));
				if (Added) Entries.push_back({Texture, Text, Artwork});
				if (Text) CurrentMask = It->second;
				return It->second;
			}

		private:
			using FKey = std::variant<const FRHITexture*, const FMonaTextMask*, const FMonaImageData*>;
			std::vector<FSurfaceResource>& Entries;
			std::unordered_map<FKey, uint32> Indices;
			std::optional<uint32> CurrentMask;
		};

		auto EmitInstances(std::vector<FSurfaceQuad>& Quads, const FMonaBox& Box, FVector2f Logical,
			FVector2f Pixels, FVector2f Half, const FMonaBoxShape& Shape, FMonaRect ImageUV) -> std::shared_ptr<const FMonaTextMask>
		{
			const bool HasGlyphs = Box.Text && !Box.Text->Glyphs.empty();
			const auto Start = Box.Bounds.Min;
			const bool DeviceSize = Box.Text && Box.Text->PixelSize != Box.Text->Size;
			const float Dpi = DeviceSize ? Box.Text->Scale : 1.f;
			// Snap the run once. DirectWrite already accounted for fractional glyph advances.
			const auto Origin = DeviceSize ? FVector2f{std::round(Start.x * Dpi), std::round(Start.y * Dpi)} : Start;
			const bool Direct = HasGlyphs && Logical == Pixels / Dpi && (Box.Color >> 24) == 255
				&& Origin.x == std::floor(Origin.x) && Origin.y == std::floor(Origin.y);

			const float Source = Box.Text ? FSurfaceQuad::Mask :
				(Box.Artwork || Box.Image ? FSurfaceQuad::Image : FSurfaceQuad::Solid);
			auto Emit = [&](FMonaRect Bounds, FMonaRect UV) {
				const auto A = Bounds.Min / Logical * 2.f - 1.f;
				const auto B = Bounds.Max / Logical * 2.f - 1.f;
				Quads.push_back({{A, B}, UV, Box.Color, Source, Half, Shape});
			};
			if (Direct)
			{
				for (const auto& Glyph : Box.Text->Glyphs)
					Emit({(Origin + Glyph.Bounds.Min) / Dpi, (Origin + Glyph.Bounds.Max) / Dpi}, Glyph.UV);
			}
			else if (DeviceSize)
				Emit({Origin / Dpi, (Origin + Box.Text->PixelSize) / Dpi}, Box.UV);
			else Emit(Box.Bounds, ImageUV);
			if (HasGlyphs && !Direct) return ComposeCoverage(*Box.Text);
			return Box.Text ? Box.Text->Mask : nullptr;
		}

		// Pipeline, sampler and target are fixed for the entire packet. There
		// are no independent layers that permit searching past another batch.
		auto AppendRange(std::vector<FSurfaceBatch>& Batches, FSurfaceBatch Next) -> void
		{
			if (!Batches.empty())
			{
				auto& Last = Batches.back();
				const auto Compatible = [](uint32 A, uint32 B) {
					return A == FSurfaceBatch::Unbound || B == FSurfaceBatch::Unbound || A == B;
				};
				if (Last.First + Last.Count == Next.First && Last.Scissor == Next.Scissor
					&& Last.External == Next.External && Last.Receipt == Next.Receipt
					&& Compatible(Last.Mask, Next.Mask) && Compatible(Last.Image, Next.Image))
				{
					if (Last.Mask == FSurfaceBatch::Unbound) Last.Mask = Next.Mask;
					if (Last.Image == FSurfaceBatch::Unbound) Last.Image = Next.Image;
					Last.Count += Next.Count;
					return;
				}
			}
			Batches.push_back(std::move(Next));
		}
	}

	auto PrepareSurfacePacket(const FMonaPaintList& Paint, FVector2f Logical, FVector2f Pixels,
		FArtworkAtlas* Atlas) -> FSurfacePacket
	{
		FSurfacePacket Packet{Pixels};
		Packet.PaintItems = Paint.size();
		if (Review::CapturePasses)
			for (size_t I = 0; I < Paint.size(); ++I)
				Packet.ClipRuns += I == 0 || Paint[I].Clip != Paint[I - 1].Clip;
		if (Logical.x <= 0 || Logical.y <= 0 || Pixels.x <= 0 || Pixels.y <= 0) return Packet;
		const FVector2f Scale = Pixels / Logical;
		if (Atlas) Atlas->Update(Paint);
		FPacketResources Resources(Packet.Resources);
		Packet.Batches.reserve(Paint.size());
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
			const auto Clip = PixelScissor(Box.Clip, Scale, Pixels);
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

			const auto First = static_cast<uint32>(Packet.Quads.size());
			auto UV = Box.UV;
			const auto& Artwork = Atlas && Box.Artwork ? Atlas->Resolve(Box, UV) : Box.Artwork;
			const auto Text = EmitInstances(Packet.Quads, Box, Logical, Pixels, Half, Shape, UV);
			const auto Index = Resources.Add(Texture, Text, Artwork);
			const auto Count = static_cast<uint32>(Packet.Quads.size()) - First;
			FSurfaceBatch Range{First, Count, Clip};
			if (Text) Range.Mask = Index;
			else Range.Image = Index;
			Range.External = Box.Image.has_value();
			Range.Receipt = std::move(Receipt);
			AppendRange(Packet.Batches, std::move(Range));
		}
		return Packet;
	}
}
