#include "Rendering/MonaElementBatcher.h"
#include "Rendering/MonaArtworkAtlas.h"
#include "Rendering/MonaReview.h"
#include "Widgets/MonaWidgetRoot.h"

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
		// Widget ranges index the unmerged batches. Both views share one immutable quad array.
		std::vector<FMonaCachedElementList> Widgets;
		std::vector<FMonaRenderBatch> Elements;
		uint64 ClipRuns = 0, CompiledInstances = 0, ReusedRanges = 0, LatestRevision = 0;

		auto GetBytes() const -> uint64
		{
			return sizeof(*this) + Quads.capacity() * sizeof(FMonaQuadInstance)
				+ Ranges.capacity() * sizeof(FMonaRenderBatch) + Resources.capacity() * sizeof(FMonaBatchResource)
				+ Widgets.capacity() * sizeof(FMonaCachedElementList) + Elements.capacity() * sizeof(FMonaRenderBatch)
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
			const auto X = Element.Transform.X * Scale, Y = Element.Transform.Y * Scale;
			Source->PrepareDisplay((Element.Bounds.Max - Element.Bounds.Min) * FVector2f{std::hypot(X.x, X.y), std::hypot(Y.x, Y.y)});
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
				auto Surface = [&](FVector2f F) {
					return Box.Transform.Point(Bounds.Min * (FVector2f{1, 1} - F) + Bounds.Max * F);
				};
				auto Write = [&](FVector2f A, FVector2f B, FVector2f C, FVector2f D) {
					auto Ndc = [&](FVector2f P) { return Surface(P) / Logical * 2.f - 1.f; };
					Quads.push_back({{Ndc(A), Ndc(C)}, UV, Box.Color, Source, Half, Shape, {Ndc(B), Ndc(D)}, {A, C}, {B, D}});
				};
				if (!Box.ClipZone) return Write({0, 0}, {1, 0}, {1, 1}, {0, 1});

				// Intersect convex zones in unit-quad space so UVs and rounded-box distances survive clipping.
				std::vector<FVector2f> Polygon{{0, 0}, {1, 0}, {1, 1}, {0, 1}}, Next;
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

		auto CompileElement(FMonaCachedFastPathRenderingData& Data, const FMonaDrawElement& Box,
			FMonaRect UV, FMonaRenderBatch& Range) -> std::shared_ptr<const FMonaTextMask>
		{
			if ((Box.Image && (Box.Text || Box.Artwork)) || (Box.Text && (!Box.Text->Mask || Box.Artwork))) return {};
			const auto Half = (Box.Bounds.Max - Box.Bounds.Min) * 0.5f;
			auto Shape = Box.Shape;
			if (!Shape.IsPlain())
			{
				if (Box.Text || Box.Artwork || !Shape.IsValid()
					|| !std::isfinite(Half.x) || !std::isfinite(Half.y) || Half.x <= 0 || Half.y <= 0) return {};
				const float Limit = std::min(Half.x, Half.y);
				Shape.Radius = std::min(Shape.Radius, Limit);
				Shape.OutlineWidth = std::min(Shape.OutlineWidth, Limit);
			}
			Range.Scissor = PixelScissor(Box.Clip, Data.Pixels / Data.Logical, Data.Pixels);
			if (Range.Scissor[2] <= 0 || Range.Scissor[3] <= 0) return {};
			const auto Text = EmitInstances(Data.Quads, Box, Data.Logical, Data.Pixels, Half, Shape, UV);
			Range.Count = static_cast<uint32>(Data.Quads.size()) - Range.First;
			Data.CompiledInstances += Range.Count;
			return Text;
		}

		auto Compile(const FMonaWindowElementList& Paint, FVector2f Logical, FVector2f Pixels, FArtworkAtlas* Atlas,
			std::span<const FMonaCachedElementList> Widgets = {}, const FMonaCachedFastPathRenderingData* Previous = nullptr)
			-> std::shared_ptr<const FMonaCachedFastPathRenderingData>
		{
			auto Result = std::make_shared<FMonaCachedFastPathRenderingData>();
			auto& Data = *Result;
			Data.Logical = Logical;
			Data.Pixels = Pixels;
			if (Logical.x <= 0 || Logical.y <= 0 || Pixels.x <= 0 || Pixels.y <= 0) return Result;
			if (Atlas) Atlas->Update(Paint);
			std::unordered_map<const void*, uint32> Slots;
			Data.Quads.reserve(Previous ? Previous->Quads.size() : Paint.size());
			Data.Ranges.reserve(Paint.size());
			Data.Widgets.assign(Widgets.begin(), Widgets.end());
			if (!Widgets.empty()) Data.Elements.resize(Paint.size());

			// Adjacent cached draws share one copy, even across resource and scissor changes.
			uint32 CopyFirst = 0, CopyCount = 0;
			auto FlushCopy = [&] {
				if (!CopyCount) return;
				const auto Begin = Previous->Quads.begin() + CopyFirst;
				Data.Quads.insert(Data.Quads.end(), Begin, Begin + CopyCount);
				CopyCount = 0;
			};
			auto AddElement = [&](size_t I, const FMonaRenderBatch* Old) {
				const auto& Box = Paint[I];
				if (Review::CapturePasses) Data.ClipRuns += I == 0 || Box.Clip != Paint[I - 1].Clip;
				auto UV = Box.UV;
				const auto& Artwork = Atlas && Box.Artwork ? Atlas->Resolve(Box, UV) : Box.Artwork;
				FMonaRenderBatch Range{static_cast<uint32>(Data.Quads.size()) + CopyCount, 0, {}};
				std::shared_ptr<const FMonaTextMask> Text;
				// Immutable atlas pages keep UVs stable. A previously standalone image can gain a page.
				if (Old && Old->Count && (!Artwork || Previous->Resources[Old->Image].Artwork == Artwork))
				{
					if (CopyFirst + CopyCount != Old->First) FlushCopy();
					if (!CopyCount) CopyFirst = Old->First;
					CopyCount += Old->Count;
					Range.Count = Old->Count;
					Range.Scissor = Old->Scissor;
					if (Box.Text) Text = Previous->Resources[Old->Mask].Text;
					++Data.ReusedRanges;
				}
				else
				{
					FlushCopy();
					Text = CompileElement(Data, Box, UV, Range);
					if (!Range.Count) return;
				}

				// Resource slots and viewport indices belong to this publication, even on cache hits.
				if (Box.Image)
				{
					Range.External = true;
					Data.ViewportElements.push_back(I);
				}
				else if (Text || Artwork)
				{
					const void* Key = Text ? static_cast<const void*>(Text.get()) : Artwork.get();
					const auto [It, Added] = Slots.try_emplace(Key, static_cast<uint32>(Data.Resources.size()));
					if (Added) Data.Resources.push_back({{}, Text, Artwork});
					(Text ? Range.Mask : Range.Image) = It->second;
				}
				if (!Widgets.empty()) Data.Elements[I] = Range;
				// A missing viewport may expose a preceding batch. Greedy merging is
				// not associative (e.g. image A, absent viewport, solid, image B).
				if (Data.ViewportElements.empty()) AppendRange(Data.Ranges, Range);
				else Data.Ranges.push_back(Range);
			};
			if (Widgets.empty())
				for (size_t I = 0; I < Paint.size(); ++I) AddElement(I, nullptr);
			// Retained lists keep their relative order across scroll and skipped submissions.
			// New revisions must not consume a clean neighbor from the previous stream.
			std::span<const FMonaCachedElementList> Remaining;
			if (Previous) Remaining = Previous->Widgets;
			for (const auto& List : Widgets)
			{
				Data.LatestRevision = std::max(Data.LatestRevision, List.Handle.Revision);
				const FMonaCachedElementList* Old = nullptr;
				if (Previous && List.Handle.Revision <= Previous->LatestRevision)
				{
					while (!Remaining.empty() && Remaining.front().Handle != List.Handle)
						Remaining = Remaining.subspan(1);
					if (!Remaining.empty())
					{
						Old = Remaining.data();
						Remaining = Remaining.subspan(1);
					}
				}
				for (size_t J = 0; J < List.Count; ++J)
					AddElement(List.First + J, Old ? &Previous->Elements[Old->First + J] : nullptr);
			}
			FlushCopy();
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
		FVector2f Logical, FVector2f Pixels, const FMonaWidgetRoot* Root) -> FMonaSurfaceSubmission
	{
		if (!Paint) return {};
#if !DURIN_BUILD_SHIPPING
		static const bool ForceRebatch = std::getenv("DURIN_MONA_FORCE_REBATCH") != nullptr;
		if (Review::ForceRebuild || ForceRebatch) return AddElements(*Paint, Logical, Pixels, &Atlas);
#endif
		const double Start = Review::Now();
		// Style, DPI, clipping, glyph placement and page replacement publish a new list.
		// Atlas placements change only inside Compile. Appending rows to the same
		// mask preserves UVs and is handled by the rendering policy on every draw.
		const bool SameExtent = Cached && Cached->Logical == Logical && Cached->Pixels == Pixels;
		const bool Hit = SameExtent && Publication.lock() == Paint;
		if (!Hit)
		{
			const auto Widgets = Root ? Root->GetCachedElementLists(*Paint) : std::span<const FMonaCachedElementList>{};
			Cached = Compile(*Paint, Logical, Pixels, &Atlas, Widgets, SameExtent ? Cached.get() : nullptr);
			Publication = Paint;
		}
		auto Frame = Assemble(*Paint, Cached);
		Frame.ReusedRanges = Hit ? Cached->Ranges.size() : Cached->ReusedRanges;
		Frame.CompiledInstances = Hit ? 0 : Cached->CompiledInstances;
		Frame.CachedBytes = Cached->GetBytes();
		Frame.BatchMilliseconds = Review::Now() - Start;
		return Frame;
	}
}
