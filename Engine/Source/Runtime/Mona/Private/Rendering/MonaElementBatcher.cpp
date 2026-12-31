#include "Rendering/MonaElementBatcher.h"
#include "Rendering/MonaArtworkAtlas.h"

namespace Durin::Mona
{
	struct FMonaCachedFastPathRenderingData
	{
		struct FViewportRange
		{
			size_t BeforeBatch;
			size_t ElementIndex;
			FMonaRenderBatch Range;
		};

		FVector2f Logical, Pixels;
		std::vector<FMonaQuadInstance> Quads;
		std::vector<FMonaRenderBatch> StaticBatches;
		std::vector<FMonaBatchResource> Resources;
		std::vector<FViewportRange> Viewports;
	};

	// Filtering each glyph separately changes coverage at touching edges. Compose
	// in raster pixels before filtering or applying a translucent tint.
	static auto ComposeCoverage(const FMonaTextLayout& Run) -> std::shared_ptr<const FMonaTextMask>
	{
		auto Mask = std::make_shared<FMonaTextMask>();
		Mask->Width = uint32(Run.PixelSize.x);
		Mask->Height = uint32(Run.PixelSize.y);
		Mask->Pixels.resize(Mask->Width * Mask->Height);
		for (const auto& Span : Run.PageRuns)
		{
			const auto& Page = *Span.Page;
			for (const auto& Glyph : Span.Glyphs)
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
			auto Source = Element.GetViewport()->lock();
			if (!Source) return false;
			const auto X = Element.Transform.X * Scale, Y = Element.Transform.Y * Scale;
			Source->PrepareDisplay((Element.Bounds.Max - Element.Bounds.Min) * FVector2f{std::hypot(X.x, X.y), std::hypot(Y.x, Y.y)});
			auto [Texture, Receipt] = Source->AcquireDisplayResource();
			if (!Texture) return false;
			const auto It = std::ranges::find_if(Frame.Resources, [&](const FMonaBatchResource& Bound) {
				return Bound.Texture && Bound.Texture->Matches(*Texture);
			});
			Range.Image = static_cast<uint32>(It - Frame.Resources.begin());
			if (It == Frame.Resources.end()) Frame.Resources.push_back({std::move(Texture)});
			if (Receipt)
			{
				auto& Receipts = Frame.Receipts;
				const auto Found = std::ranges::find(Receipts, Receipt);
				Range.ReceiptIndex = static_cast<uint32>(Found - Receipts.begin());
				if (Found == Receipts.end()) Receipts.push_back(std::move(Receipt));
			}
			Source->OnDisplaySubmitted();
			return true;
		}

		// Intersect in the primitive's parameter space. Text, rounded corners and
		// artwork retain their original coordinates when an edge is introduced.
		template<class FSurface, class FWrite>
		auto EmitPolygon(const FMonaDrawElement& Box, std::array<FVector2f, 4> Points,
			FSurface Surface, FWrite Write) -> void
		{
			if (!Box.ClipZone) return Write(Points[0], Points[1], Points[2], Points[3]);
			std::vector<FVector2f> Polygon(Points.begin(), Points.end()), Next;
			for (auto* Zone = Box.ClipZone.get(); Zone; Zone = Zone->Parent.get())
			{
				for (int Edge = 0; Edge < 4; ++Edge)
				{
					auto Distance = [&](FVector2f F) {
						const auto P = Zone->Inverse.Point(Surface(F) - Box.ClipOffset);
						const auto& R = Zone->Bounds;
						switch (Edge)
						{
						case 0: return P.x - R.Min.x;
						case 1: return R.Max.x - P.x;
						case 2: return P.y - R.Min.y;
						default: return R.Max.y - P.y;
						}
					};
					Next.clear();
					auto Previous = Polygon.back();
					float From = Distance(Previous);
					for (auto Current : Polygon)
					{
						const float To = Distance(Current);
						if ((From < 0) != (To < 0))
							Next.push_back(Previous + (Current - Previous) * (From / (From - To)));
						if (To >= 0) Next.push_back(Current);
						Previous = Current;
						From = To;
					}
					Polygon.swap(Next);
					if (Polygon.size() < 3) return;
				}
			}
			if (Polygon.size() == 4) return Write(Polygon[0], Polygon[1], Polygon[2], Polygon[3]);
			for (size_t I = 2; I < Polygon.size(); ++I)
				Write(Polygon.front(), Polygon[I - 1], Polygon[I], Polygon[I]);
		}

		auto ApplyEffect(uint32 Color, EMonaDrawEffect Effect) -> uint32
		{
			if (Effect == EMonaDrawEffect::None) return Color;
			const uint32 Gray = (54 * (Color & 255) + 183 * ((Color >> 8) & 255) + 19 * ((Color >> 16) & 255)) >> 8;
			return (Color & 0xff000000) | Gray * 0x010101;
		}

		auto EmitLines(std::vector<FMonaQuadInstance>& Quads, const FMonaDrawElement& Element, FVector2f Logical) -> void
		{
			auto Surface = [&](FVector2f P) { return Element.Transform.Point(P); };
			auto Ndc = [&](FVector2f P) { return Surface(P) / Logical * 2.f - 1.f; };
			const auto Color = ApplyEffect(Element.Color, Element.Effect);
			auto Write = [&](FVector2f A, FVector2f B, FVector2f C, FVector2f D) {
				Quads.push_back({{Ndc(A), Ndc(C)}, {}, Color, FMonaQuadInstance::Solid, {}, {}, {Ndc(B), Ndc(D)}});
			};
			// Direct elements and draw-context recordings meet here before any geometry is emitted.
			auto Finite = [](FVector2f P) { return std::isfinite(P.x) && std::isfinite(P.y); };
			const auto& Lines = std::get<FMonaDrawElement::FLines>(Element.Payload);
			if (!Lines || !(Lines->Thickness > 0) || !std::isfinite(Lines->Thickness)
				|| Lines->Points.size() < 2 || !std::ranges::all_of(Lines->Points, Finite)) return;
			// Share a bounded miter at adjacent endpoints. Avoid overblending translucent joins.
			const float Half = Lines->Thickness * .5f;
			auto A = Lines->Points.front(), B = A;
			FVector2f Previous{}, Start{};
			bool Pending = false;
			auto Segment = [&](FVector2f End) {
				EmitPolygon(Element, {A - Start, B - End, B + End, A + Start}, Surface, Write);
			};
			for (auto P : Lines->Points)
			{
				const auto Delta = P - B;
				const float Length = std::hypot(Delta.x, Delta.y);
				if (Length <= 1.e-5f) continue;
				const FVector2f Normal{-Delta.y / Length, Delta.x / Length};
				if (Pending)
				{
					const float Dot = Normal.x * Previous.x + Normal.y * Previous.y;
					const auto Join = (Normal + Previous) * (Half / std::max(.125f, 1 + Dot));
					Segment(Join);
					Start = Join;
				}
				else Start = Normal * Half;
				Previous = Normal;
				A = B;
				B = P;
				Pending = true;
			}
			if (Pending) Segment(Previous * Half);
		}

		auto EmitInstances(std::vector<FMonaQuadInstance>& Quads, const FMonaDrawElement& Box, FVector2f Logical,
			FVector2f Pixels, FVector2f Half, const FMonaBoxShape& Shape, FMonaRect ImageUV, auto&& Finish) -> void
		{
			const bool HasGlyphs = Box.GetText() && !Box.GetText()->PageRuns.empty();
			const auto Start = Box.Bounds.Min;
			const bool DeviceSize = Box.GetText() && Box.GetText()->PixelSize != Box.GetText()->Size;
			const float Dpi = DeviceSize ? Box.GetText()->Scale : 1.f;
			// Snap the run once. DirectWrite already accounted for fractional glyph advances.
			const auto Origin = DeviceSize ? FVector2f{std::round(Start.x * Dpi), std::round(Start.y * Dpi)} : Start;
			const bool Direct = HasGlyphs && Logical == Pixels / Dpi && (Box.Color >> 24) == 255
				&& Origin.x == std::floor(Origin.x) && Origin.y == std::floor(Origin.y);

			const float Source = Box.GetText() ? FMonaQuadInstance::Mask :
				(Box.GetArtwork() || Box.GetViewport() ? FMonaQuadInstance::Image : FMonaQuadInstance::Solid);
			auto Emit = [&](FMonaRect Bounds, FMonaRect UV) {
				auto Surface = [&](FVector2f F) {
					return Box.Transform.Point(Bounds.Min * (FVector2f{1, 1} - F) + Bounds.Max * F);
				};
				auto Write = [&](FVector2f A, FVector2f B, FVector2f C, FVector2f D) {
					auto Ndc = [&](FVector2f P) { return Surface(P) / Logical * 2.f - 1.f; };
					Quads.push_back({{Ndc(A), Ndc(C)}, UV, ApplyEffect(Box.Color, Box.Effect), Source, Half, Shape, {Ndc(B), Ndc(D)}, {A, C}, {B, D}});
				};
				EmitPolygon(Box, {{{0, 0}, {1, 0}, {1, 1}, {0, 1}}}, Surface, Write);
			};
			if (Direct)
			{
				for (const auto& Span : Box.GetText()->PageRuns)
				{
					for (const auto& Glyph : Span.Glyphs)
						Emit({(Origin + Glyph.Bounds.Min) / Dpi, (Origin + Glyph.Bounds.Max) / Dpi}, Glyph.UV);
					Finish(Span.Page);
				}
				return;
			}
			if (DeviceSize)
				Emit({Origin / Dpi, (Origin + Box.GetText()->PixelSize) / Dpi}, Box.UV);
			else Emit(Box.Bounds, ImageUV);
			if (HasGlyphs) Finish(ComposeCoverage(*Box.GetText()));
			else Finish(Box.GetText() ? Box.GetText()->Mask : nullptr);
		}

		// Merge adjacent compatible draws only. Translucent peers retain their recording order.
		auto AppendRange(std::vector<FMonaRenderBatch>& Batches, FMonaRenderBatch Next) -> void
		{
			if (!Batches.empty())
			{
				auto& Last = Batches.back();
				const auto Compatible = [](uint32 A, uint32 B) {
					return A == FMonaRenderBatch::Unbound || B == FMonaRenderBatch::Unbound || A == B;
				};
				if (Last.First + Last.Count == Next.First && Last.LayerId == Next.LayerId && Last.Scissor == Next.Scissor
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

		auto CompileElement(FMonaCachedFastPathRenderingData& Data, const FMonaDrawElement& Box,
			FMonaRect UV, FMonaRenderBatch& Range, auto&& Finish) -> void
		{
			if (!Box.Transform.IsFinite()) return;
			if (std::holds_alternative<FMonaDrawElement::FText>(Box.Payload) && (!Box.GetText() || !Box.GetText()->HasInk())) return;
			if (std::holds_alternative<FMonaDrawElement::FArtwork>(Box.Payload) && !Box.GetArtwork()) return;
			const auto Half = (Box.Bounds.Max - Box.Bounds.Min) * 0.5f;
			auto Shape = Box.Shape;
			Shape.OutlineColor = ApplyEffect(Shape.OutlineColor, Box.Effect);
			if (!Shape.IsPlain())
			{
				if (Box.GetText() || Box.GetArtwork() || !Shape.IsValid()
					|| !std::isfinite(Half.x) || !std::isfinite(Half.y) || Half.x <= 0 || Half.y <= 0) return;
				const float Limit = std::min(Half.x, Half.y);
				Shape.Radius = std::min(Shape.Radius, Limit);
				Shape.OutlineWidth = std::min(Shape.OutlineWidth, Limit);
			}
			Range.Scissor = PixelScissor(Box.Clip, Data.Pixels / Data.Logical, Data.Pixels);
			if (Range.Scissor[2] <= 0 || Range.Scissor[3] <= 0) return;
			if (std::holds_alternative<FMonaDrawElement::FLines>(Box.Payload))
			{
				EmitLines(Data.Quads, Box, Data.Logical);
				Finish(nullptr);
			}
			else EmitInstances(Data.Quads, Box, Data.Logical, Data.Pixels, Half, Shape, UV, Finish);
		}

		auto Compile(const FMonaWindowElementList& Paint, FVector2f Logical, FVector2f Pixels, FArtworkAtlas* Atlas)
			-> std::shared_ptr<const FMonaCachedFastPathRenderingData>
		{
			auto Result = std::make_shared<FMonaCachedFastPathRenderingData>();
			auto& Data = *Result;
			Data.Logical = Logical;
			Data.Pixels = Pixels;
			if (Logical.x <= 0 || Logical.y <= 0 || Pixels.x <= 0 || Pixels.y <= 0) return Result;
			if (Atlas) Atlas->Update(Paint);
			std::unordered_map<const void*, uint32> Slots;
			Data.Quads.reserve(Paint.size());
			auto AddRange = [&](size_t I, FMonaRenderBatch Range, const std::shared_ptr<const FMonaTextMask>& Text,
				const FMonaDrawElement::FArtwork& Artwork) {
				if (Text || Artwork)
				{
					const void* Key = Text ? static_cast<const void*>(Text.get()) : Artwork.get();
					const auto [It, Added] = Slots.try_emplace(Key, static_cast<uint32>(Data.Resources.size()));
					if (Added) Data.Resources.push_back({{}, Text, Artwork});
					(Text ? Range.Mask : Range.Image) = It->second;
				}
				// Viewport instances leave a gap between static ranges, preventing merges across them.
				if (Paint[I].GetViewport()) Data.Viewports.push_back({Data.StaticBatches.size(), I, Range});
				else AppendRange(Data.StaticBatches, Range);
			};
			auto AddElement = [&](size_t I, const FMonaDrawElement& Box) {
				auto UV = Box.UV;
				const auto& Artwork = Atlas && Box.GetArtwork() ? Atlas->Resolve(Box, UV) : Box.GetArtwork();
				FMonaRenderBatch Range{static_cast<uint32>(Data.Quads.size()), 0, {}};
				Range.LayerId = Box.LayerId;
				CompileElement(Data, Box, UV, Range, [&](const std::shared_ptr<const FMonaTextMask>& Text) {
					const auto End = static_cast<uint32>(Data.Quads.size());
					Range.Count = End - Range.First;
					if (Range.Count) AddRange(I, Range, Text, Artwork);
					Range.First = End;
				});
			};
			FMonaWindowElementList Regions;
			auto Add = [&](size_t I) {
				const auto& Element = Paint[I];
				if (!Element.GetShapedText()) return AddElement(I, Element);
				Regions.clear();
				FMonaElementBatcher::ResolveShapedText(Element, Regions);
				for (const auto& Tile : Regions) AddElement(I, Tile);
			};

			// Sort within each paint phase. Viewport bindings use the original element indices.
			std::vector<size_t> Order;
			for (size_t Begin = 0; Begin < Paint.size();)
			{
				size_t Stop = Begin + 1;
				bool Sorted = true;
				while (Stop < Paint.size() && !Paint[Stop].bStartsLayerGroup)
				{
					Sorted &= Paint[Stop - 1].LayerId <= Paint[Stop].LayerId;
					++Stop;
				}
				if (Sorted)
				{
					for (size_t I = Begin; I < Stop; ++I) Add(I);
				}
				else
				{
					Order.clear();
					for (size_t I = Begin; I < Stop; ++I) Order.push_back(I);
					std::stable_sort(Order.begin(), Order.end(), [&](size_t A, size_t B) {
						return Paint[A].LayerId < Paint[B].LayerId;
					});
					for (auto I : Order) Add(I);
				}
				Begin = Stop;
			}
			return Result;
		}

		auto Assemble(const FMonaWindowElementList& Paint,
			const std::shared_ptr<const FMonaCachedFastPathRenderingData>& Compiled) -> FMonaSurfaceSubmission
		{
			const auto& Data = *Compiled;
			FMonaSurfaceSubmission Frame{Data.Pixels};
			auto& Output = Frame.BatchData;
			Output.Instances = {Compiled, &Data.Quads};
			Frame.Resources = Data.Resources;
			Output.Batches.reserve(Data.StaticBatches.size() + Data.Viewports.size());
			auto Begin = Data.StaticBatches.begin();
			for (const auto& Viewport : Data.Viewports)
			{
				const auto End = Data.StaticBatches.begin() + Viewport.BeforeBatch;
				Output.Batches.insert(Output.Batches.end(), Begin, End);
				Begin = End;
				auto Range = Viewport.Range;
				if (BindViewport(Frame, Paint[Viewport.ElementIndex], Data.Pixels / Data.Logical, Range))
					Output.Batches.push_back(Range);
			}
			Output.Batches.insert(Output.Batches.end(), Begin, Data.StaticBatches.end());
			return Frame;
		}
	}

	auto FMonaElementBatcher::AddElements(const FMonaWindowElementList& Paint, FVector2f Logical, FVector2f Pixels,
		FArtworkAtlas* Atlas) -> FMonaSurfaceSubmission
	{
		return Assemble(Paint, Compile(Paint, Logical, Pixels, Atlas));
	}

	auto FMonaElementBatcher::AddCachedElements(const std::shared_ptr<const FMonaWindowElementList>& Paint,
		FVector2f Logical, FVector2f Pixels) -> FMonaSurfaceSubmission
	{
		if (!Paint) return {};
		// Style, DPI, clipping, glyph placement and page replacement publish a new list.
		// Atlas placements change only inside Compile. Appending rows to the same
		// mask preserves UVs and is handled by the rendering policy on every draw.
		if (!Cached || Cached->Logical != Logical || Cached->Pixels != Pixels || Publication.lock() != Paint)
		{
			Cached = Compile(*Paint, Logical, Pixels, &Atlas);
			Publication = Paint;
		}
		return Assemble(*Paint, Cached);
	}
}
