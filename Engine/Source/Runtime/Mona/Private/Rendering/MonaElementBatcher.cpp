#include "Rendering/MonaElementBatcher.h"
#include "Rendering/MonaArtworkAtlas.h"
#include "Rendering/MonaReview.h"

namespace Durin::Mona
{
	// No producer, receipt or live texture is retained. An external range names
	// an element in the publication and is never merged until frame assembly.
	struct FMonaCachedFastPathRenderingData
	{
		FVector2f Logical, Pixels;
		std::vector<FMonaQuadInstance> Quads;
		std::vector<FMonaRenderBatch> Ranges;
		std::vector<FMonaBatchResource> Resources;
		std::vector<size_t> ViewportElements;
		uint64 ClipRuns = 0;

		auto GetBytes() const -> uint64
		{
			return sizeof(*this) + Quads.capacity() * sizeof(FMonaQuadInstance)
				+ Ranges.capacity() * sizeof(FMonaRenderBatch) + Resources.capacity() * sizeof(FMonaBatchResource)
				+ ViewportElements.capacity() * sizeof(size_t);
		}
	};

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
		auto PixelScissor(FMonaRect Rect, FVector2f Scale, FVector2f Pixels) -> FMonaScissorRect
		{
			const auto Edge = [](float Value, float Limit) {
				return static_cast<int32>(std::round(std::clamp(Value, 0.f, Limit)));
			};
			const auto Min = Rect.Min * Scale;
			const auto Max = Rect.Max * Scale;
			const auto X = Edge(Min.x, Pixels.x), Y = Edge(Min.y, Pixels.y);
			return {X, Y, Edge(Max.x, Pixels.x) - X, Edge(Max.y, Pixels.y) - Y};
		}

		// Each visible producer is queried once per occurrence, even on a clean frame.
		auto BindViewport(FMonaSurfaceSubmission& Frame, const FMonaDrawElement& Element,
			FVector2f Scale, FMonaRenderBatch& Range) -> bool
		{
			auto Source = Element.Image->lock();
			if (!Source) return false;
			Source->PrepareDisplay((Element.Bounds.Max - Element.Bounds.Min) * Scale);
			const auto Texture = Source->GetDisplayTexture();
			if (!Texture) return false;
			const auto It = std::ranges::find(Frame.Resources, Texture, &FMonaBatchResource::Texture);
			Range.Image = static_cast<uint32>(It - Frame.Resources.begin());
			if (It == Frame.Resources.end()) Frame.Resources.push_back({Texture});
			if (auto Receipt = Source->GetOutputReceipt())
			{
				auto& Receipts = Frame.Receipts;
				const auto Found = std::ranges::find(Receipts, Receipt);
				Range.ReceiptIndex = static_cast<uint32>(Found - Receipts.begin());
				if (Found == Receipts.end()) Receipts.push_back(std::move(Receipt));
			}
			Source->OnDisplaySubmitted();
			return true;
		}

		auto EmitInstances(std::vector<FMonaQuadInstance>& Quads, const FMonaDrawElement& Box, FVector2f Logical,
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

			const float Source = Box.Text ? FMonaQuadInstance::Mask :
				(Box.Artwork || Box.Image ? FMonaQuadInstance::Image : FMonaQuadInstance::Solid);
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

		// Pipeline, sampler and target are fixed for the entire submission. There
		// are no independent layers that permit searching past another batch.
		auto AppendRange(std::vector<FMonaRenderBatch>& Batches, FMonaRenderBatch Next) -> void
		{
			if (!Batches.empty())
			{
				auto& Last = Batches.back();
				const auto Compatible = [](uint32 A, uint32 B) {
					return A == FMonaRenderBatch::Unbound || B == FMonaRenderBatch::Unbound || A == B;
				};
				if (Last.First + Last.Count == Next.First && Last.Scissor == Next.Scissor
					&& Last.External == Next.External && Last.ReceiptIndex == Next.ReceiptIndex
					&& Compatible(Last.Mask, Next.Mask) && Compatible(Last.Image, Next.Image))
				{
					if (Last.Mask == FMonaRenderBatch::Unbound) Last.Mask = Next.Mask;
					if (Last.Image == FMonaRenderBatch::Unbound) Last.Image = Next.Image;
					Last.Count += Next.Count;
					return;
				}
			}
			Batches.push_back(std::move(Next));
		}

		auto Compile(const FMonaWindowElementList& Paint, FVector2f Logical, FVector2f Pixels, FArtworkAtlas* Atlas)
			-> std::shared_ptr<const FMonaCachedFastPathRenderingData>
		{
			auto Result = std::make_shared<FMonaCachedFastPathRenderingData>();
			auto& Data = *Result;
			Data.Logical = Logical;
			Data.Pixels = Pixels;
			if (Logical.x <= 0 || Logical.y <= 0 || Pixels.x <= 0 || Pixels.y <= 0) return Result;
			const FVector2f Scale = Pixels / Logical;
			if (Atlas) Atlas->Update(Paint);
			std::unordered_map<const void*, uint32> Slots;
			Data.Quads.reserve(Paint.size());
			for (size_t I = 0; I < Paint.size(); ++I)
			{
				const auto& Box = Paint[I];
				if (Review::CapturePasses) Data.ClipRuns += I == 0 || Box.Clip != Paint[I - 1].Clip;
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

				FMonaRenderBatch Range{static_cast<uint32>(Data.Quads.size()), 0, Clip};
				auto UV = Box.UV;
				const auto& Artwork = Atlas && Box.Artwork ? Atlas->Resolve(Box, UV) : Box.Artwork;
				const auto Text = EmitInstances(Data.Quads, Box, Logical, Pixels, Half, Shape, UV);
				Range.Count = static_cast<uint32>(Data.Quads.size()) - Range.First;
				if (Box.Image)
				{
					Range.External = true;
					Data.ViewportElements.push_back(I);
					Data.Ranges.push_back(Range);
					continue;
				}
				if (Text || Artwork)
				{
					const void* Key = Text ? static_cast<const void*>(Text.get()) : Artwork.get();
					const auto [It, Added] = Slots.try_emplace(Key, static_cast<uint32>(Data.Resources.size()));
					if (Added) Data.Resources.push_back({{}, Text, Artwork});
					(Text ? Range.Mask : Range.Image) = It->second;
				}
				// A missing viewport may expose a preceding batch. Greedy merging is
				// not associative (e.g. image A, absent viewport, solid, image B).
				if (Data.ViewportElements.empty()) AppendRange(Data.Ranges, Range);
				else Data.Ranges.push_back(Range);
			}
			return Result;
		}

		auto Assemble(const FMonaWindowElementList& Paint,
			const std::shared_ptr<const FMonaCachedFastPathRenderingData>& Compiled) -> FMonaSurfaceSubmission
		{
			const auto& Data = *Compiled;
			FMonaSurfaceSubmission Frame{Data.Pixels};
			Frame.PaintItems = Paint.size();
			Frame.ClipRuns = Data.ClipRuns;
			Frame.ElementBytes = Paint.capacity() * sizeof(FMonaDrawElement);
			auto& Output = Frame.BatchData;
			Output.Instances = {Compiled, &Data.Quads};
			if (Data.ViewportElements.empty())
			{
				Frame.Resources = Data.Resources;
				Output.Batches = Data.Ranges;
				return Frame;
			}

			// Static slots follow first use. Insert live textures in paint order,
			// preserving the original slot order even for a combined mask/image draw.
			Frame.Resources.reserve(Data.Resources.size() + Data.ViewportElements.size());
			Output.Batches.reserve(Data.Ranges.size());
			std::vector<uint32> Slots;
			Slots.reserve(Data.Resources.size());
			auto Remap = [&](uint32& Slot) {
				if (Slot == FMonaRenderBatch::Unbound) return;
				while (Slots.size() <= Slot)
				{
					Slots.push_back(static_cast<uint32>(Frame.Resources.size()));
					Frame.Resources.push_back(Data.Resources[Slots.size() - 1]);
				}
				Slot = Slots[Slot];
			};
			size_t NextViewport = 0;
			std::shared_ptr<std::vector<FMonaQuadInstance>> Compact;
			for (auto Range : Data.Ranges)
			{
				if (Range.External)
				{
					const auto& Element = Paint[Data.ViewportElements[NextViewport++]];
					if (!BindViewport(Frame, Element, Data.Pixels / Data.Logical, Range))
					{
						// Missing producers leave no gap in upload or ordered merging.
						if (!Compact) Compact = std::make_shared<std::vector<FMonaQuadInstance>>(
							Data.Quads.begin(), Data.Quads.begin() + Range.First);
						continue;
					}
				}
				else
				{
					Remap(Range.Image);
					Remap(Range.Mask);
				}
				if (Compact)
				{
					const auto Begin = Data.Quads.begin() + Range.First;
					Range.First = static_cast<uint32>(Compact->size());
					Compact->insert(Compact->end(), Begin, Begin + Range.Count);
				}
				AppendRange(Output.Batches, Range);
			}
			if (Compact) Output.Instances = std::move(Compact);
			return Frame;
		}
	}

	auto FMonaElementBatcher::AddElements(const FMonaWindowElementList& Paint, FVector2f Logical, FVector2f Pixels,
		FArtworkAtlas* Atlas) -> FMonaSurfaceSubmission
	{
		const double Start = Review::Now();
		auto Data = Compile(Paint, Logical, Pixels, Atlas);
		auto Frame = Assemble(Paint, Data);
		Frame.CompiledInstances = Data->Quads.size();
		Frame.BatchMilliseconds = Review::Now() - Start;
		return Frame;
	}

	auto FMonaElementBatcher::AddCachedElements(const std::shared_ptr<const FMonaWindowElementList>& Paint,
		FVector2f Logical, FVector2f Pixels) -> FMonaSurfaceSubmission
	{
		if (!Paint) return {};
#if !DURIN_BUILD_SHIPPING
		static const bool ForceRebatch = std::getenv("DURIN_MONA_FORCE_REBATCH") != nullptr;
		if (ForceRebatch) return AddElements(*Paint, Logical, Pixels, &Atlas);
#endif
		const double Start = Review::Now();
		// Style, DPI, clipping, glyph placement and page replacement publish a new list.
		// Atlas placements change only inside Compile. Appending rows to the same
		// mask preserves UVs and is handled by the rendering policy on every draw.
		const bool Hit = Cached && Publication.lock() == Paint && Cached->Logical == Logical && Cached->Pixels == Pixels;
		if (!Hit)
		{
			Cached = Compile(*Paint, Logical, Pixels, &Atlas);
			Publication = Paint;
		}
		auto Frame = Assemble(*Paint, Cached);
		if (Hit) Frame.ReusedRanges = Cached->Ranges.size();
		else Frame.CompiledInstances = Cached->Quads.size();
		Frame.CachedBytes = Cached->GetBytes();
		Frame.BatchMilliseconds = Review::Now() - Start;
		return Frame;
	}
}
