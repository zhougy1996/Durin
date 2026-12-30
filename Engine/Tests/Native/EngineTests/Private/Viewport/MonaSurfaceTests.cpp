#include "gtest/gtest.h"
#include "Rendering/MonaElementBatcher.h"
#include "Rendering/MonaResourceBindings.h"
#include "Rendering/MonaArtworkAtlas.h"
#include "Widgets/MControls.h"
#include "Widgets/MViewport.h"
#include "Widgets/MonaWidgetRoot.h"

namespace
{
	class FTestTexture final : public Durin::FRHITexture
	{
	public:
		~FTestTexture() override = default;
	};

	class FTestDisplaySource final : public Durin::IViewportDisplaySource
	{
	public:
		auto PrepareDisplay(const Durin::FVector2f& DesiredSize) -> void override
		{
			Events.emplace_back("prepare");
			LastDesiredSize = DesiredSize;
		}

		auto AcquireDisplayResource() const -> Durin::FMonaDisplayResource override
		{
			Events.emplace_back("get");
			return {Durin::MakeMonaResource(Texture.GetReference()), Receipt};
		}

		Durin::FTextureRHIRef Texture;
		std::shared_ptr<Durin::FViewportOutputReceipt> Receipt;
		auto OnDisplaySubmitted() -> void override { ++SubmittedCount; }
		uint32 SubmittedCount = 0;
		Durin::FVector2f LastDesiredSize = {};
		mutable std::vector<std::string> Events;
	};

}

TEST(FMonaControls, ThemeSwapsRetireAllButCurrentAndInFlightArtwork)
{
	using namespace Durin;
	std::weak_ptr<const FMonaImageData> First, Last;
	Mona::FMonaSurfaceSubmission InFlight{};
	FTextureRHIRef HeldTexture;
	{
		Mona::FSurfaceImageCache Cache;
		FMonaWidgetRoot Root;
		const FVector2f Size{80, 40};
		ASSERT_TRUE(Root.SetSurface(Size, 1));
		ASSERT_TRUE(Root.SetContent(MNew<MBorder>({})));
		int Uploads = 0;
		auto Upload = [&](const FMonaImageData&) -> FTextureRHIRef {
			++Uploads;
			return new FTestTexture();
		};
		std::weak_ptr<const FMonaStyleSet> Previous;
		for (int I = 0; I < 128; ++I)
		{
			FMonaStyles Values;
			Values.Border.Background = {EMonaBrushDraw::Box, 0xffffffff,
				FMonaImageData::Create(2, 2, std::array<uint8, 16>{uint8(I)}), {16, 16},
				{{0, 0}, {1, 1}}, {0.25f, 0.25f, 0.25f, 0.25f}};
			auto Set = FMonaStyleSet::Create(std::move(Values));
			Root.SetStyleSet(Set);
			const auto Snapshot = Root.Update();
			EXPECT_TRUE(Previous.expired());
			Previous = Set;
			ASSERT_EQ(Snapshot->size(), 9u);
			auto Packet = Mona::FMonaElementBatcher::AddElements(*Snapshot, Size, Size);
			ASSERT_FALSE(Packet.BatchData.Batches.empty());
			const auto Bindings = Cache.Resolve(Packet, Upload);
			if (I > 1) EXPECT_TRUE(Last.expired());
			Last = Packet.ResourceFor(Packet.BatchData.Batches.front().Image).Artwork;
			if (!I)
			{
				First = Last;
				InFlight = Packet;
				HeldTexture = Bindings.Textures[Packet.BatchData.Batches.front().Image];
			}
			auto Repeat = Mona::FMonaElementBatcher::AddElements(*Root.Update(), Size, Size);
			const auto Again = Cache.Resolve(Repeat, Upload);
			EXPECT_EQ(Again.Textures[Repeat.BatchData.Batches.front().Image], Bindings.Textures[Packet.BatchData.Batches.front().Image]);
			EXPECT_EQ(Uploads, I + 1);
		}
		Root.SetStyleSet({});
		auto Plain = Mona::FMonaElementBatcher::AddElements(*Root.Update(), Size, Size);
		Cache.Resolve(Plain, Upload);
		EXPECT_TRUE(Previous.expired());
		EXPECT_TRUE(Last.expired());
	}
	ASSERT_FALSE(First.expired());
	EXPECT_TRUE(HeldTexture);
	EXPECT_EQ(InFlight.ResourceFor(InFlight.BatchData.Batches.front().Image).Artwork->Pixels[0], 0);
	InFlight = {};
	EXPECT_TRUE(First.expired());
}

TEST(FMonaControls, StaticArtworkBatchesByIdentityAndRetiresAfterLastPacket)
{
	using namespace Durin;
	const FMonaRect Bounds{{0, 0}, {30, 20}};
	const std::array<uint8, 4> Bytes{11, 22, 33, 44};
	auto Source = std::make_shared<FTestDisplaySource>();
	Source->Texture = new FTestTexture();
	FMonaDrawElement Art{.Bounds = Bounds, .Clip = Bounds, .Color = 0xffffffff, .Payload = FMonaImageData::Create(1, 1, Bytes)};
	auto Other = Art;
	Other.Payload = FMonaImageData::Create(1, 1, Bytes);
	auto Inset = Art;
	Inset.Clip.Min.x = 1;
	auto Prepare = [](FMonaWindowElementList List) { return Mona::FMonaElementBatcher::AddElements(List, {30, 20}, {30, 20}); };
	auto First = Prepare({Art, Art, Other, Inset});
	EXPECT_TRUE(std::ranges::contains(First.Resources, Other.GetArtwork(), &Mona::FMonaBatchResource::Artwork));
	EXPECT_TRUE(Source->Events.empty());
	for (const auto& Batch : First.BatchData.Batches)
	{
		EXPECT_FALSE(Durin::ResolveMonaResource<Durin::FRHITexture>(First.ResourceFor(Batch.Image).Texture));
		EXPECT_FALSE(First.ReceiptFor(Batch));
		EXPECT_FALSE(First.ResourceFor(Batch.Mask).Text);
	}
	auto Text = std::make_shared<FMonaTextLayout>();
	Text->Mask = std::make_shared<FMonaTextMask>();
	auto Mixed = Prepare({Art, {Bounds, Bounds, 0xffffffff}, Art,
		{.Bounds = Bounds, .Clip = Bounds, .Color = 0xffffffff, .Payload = Text},
		{Bounds, Bounds, 0xffffffff, Source}, Art});
	EXPECT_TRUE(std::ranges::contains(Mixed.Resources, Text->Mask, &Mona::FMonaBatchResource::Text));
	EXPECT_TRUE(std::ranges::any_of(Mixed.Resources, [&](const auto& Resource) {
		return ResolveMonaResource<FRHITexture>(Resource.Texture) == Source->Texture;
	}));
	EXPECT_EQ(Source->SubmittedCount, 1u);
	EXPECT_EQ(Mixed.BatchData.GetQuads().at(3).Source, Mona::FMonaQuadInstance::Mask);
	EXPECT_EQ(Mixed.BatchData.GetQuads().at(5).Source, Mona::FMonaQuadInstance::Image);

	Mona::FSurfaceImageCache Cache;
	int Uploads = 0;
	auto Upload = [&](const FMonaImageData& Data) -> FTextureRHIRef {
		++Uploads;
		EXPECT_EQ(Data.Pixels[2], 33);
		return new FTestTexture();
	};
	const auto FirstBindings = Cache.Resolve(First, Upload);
	EXPECT_EQ(Uploads, 2);
	EXPECT_EQ(FirstBindings.Textures[First.BatchData.Batches.front().Image], FirstBindings.Textures[First.BatchData.Batches.back().Image]);
	std::weak_ptr<const FMonaImageData> Old = Other.GetArtwork();
	Other.Payload = {};
	const auto MixedBindings = Cache.Resolve(Mixed, Upload);
	EXPECT_EQ(Uploads, 2);
	EXPECT_EQ(MixedBindings.Textures[Mixed.BatchData.Batches.front().Image], FirstBindings.Textures[First.BatchData.Batches.front().Image]);
	EXPECT_FALSE(Old.expired());
	First = {};
	EXPECT_TRUE(Old.expired());
	Mona::FMonaSurfaceSubmission Empty{};
	Cache.Resolve(Empty, Upload);
	EXPECT_TRUE(MixedBindings.Textures[Mixed.BatchData.Batches.front().Image]);
	Cache.Resolve(Mixed, Upload);
	EXPECT_EQ(Uploads, 3);
}

TEST(FMonaSurfaceTests, MultiScaleIconsRemainBoundedAcrossWindowsAndRevisions)
{
	using namespace Durin;
	const FVector2f Size{16, 16};
	Mona::FMonaSurfaceSubmission Held;
	std::weak_ptr<const FMonaImageData> Old;
	{
		std::array<uint8, 8 + (16 + 25 + 36 + 64) * 4> Bytes{};
		Bytes[7] = 1;
		auto Load = [&](uint64 Revision, std::span<const uint8> Data) {
			return FMonaBrush::Icon(FMonaIconResource::Load("Search", Revision, 4, Data), 0xff112233);
		};
		auto Brush = Load(1, Bytes);
		FMonaWidgetRoot A, B;
		auto Icon = MNew<MImage>({.Brush = Brush});
		ASSERT_TRUE(A.SetContent(Icon));
		ASSERT_TRUE(B.SetContent(MNew<MImage>({.Brush = Brush})));
		int Uploads = 0;
		auto Upload = [&](const FMonaImageData&) -> FTextureRHIRef {
			++Uploads;
			return new FTestTexture();
		};
		Mona::FSurfaceImageCache Cache;
		for (float Scale : {1.f, 1.25f, 1.5f, 2.f, 1.5f, 2.f, 1.f})
		{
			A.SetSurface(Size, Scale);
			B.SetSurface(Size, Scale);
			auto Snapshot = A.Update();
			ASSERT_EQ(Snapshot->size(), 1u);
			ASSERT_EQ(B.Update()->size(), 1u);
			const auto& Artwork = Snapshot->front().GetArtwork();
			ASSERT_TRUE(Artwork);
			EXPECT_EQ(Artwork, B.GetSnapshot()->front().GetArtwork());
			EXPECT_EQ(Artwork, Brush.IconSource->Resolve(Scale));
			EXPECT_EQ(Artwork->Width, 4 * Scale);
			EXPECT_EQ(Icon->GetCachedDesiredSize(), FVector2f(4.f));
			const int Before = Uploads;
			for (int Frame = 0; Frame < 10; ++Frame)
			{
				EXPECT_EQ(A.Update(), Snapshot);
				auto Packet = Mona::FMonaElementBatcher::AddElements(*Snapshot, Size, Size * Scale);
				Cache.Resolve(Packet, Upload);
				EXPECT_EQ(Uploads, Before + 1);
				Held = std::move(Packet);
			}
		}
		Old = Held.ResourceFor(Held.BatchData.Batches.front().Image).Artwork;
		for (auto Invalid : {Load(2, Bytes), Load(1, {}), Load(1, std::span(Bytes).first(90))})
		{
			Icon->SetBrush(Invalid);
			EXPECT_TRUE(A.Update()->empty());
			EXPECT_EQ(Icon->GetAccessibleText(), "Search");
			EXPECT_EQ(Icon->GetCachedDesiredSize(), FVector2f(4.f));
		}
		Bytes[7] = 2;
		Icon->SetBrush(Load(2, Bytes));
		ASSERT_EQ(A.Update()->size(), 1u);
		EXPECT_NE(A.GetSnapshot()->front().GetArtwork(), Old.lock());
	}
	EXPECT_FALSE(Old.expired());
	Held = {};
	EXPECT_TRUE(Old.expired());
}

TEST(FMonaSurfaceTests, RoundedShapesRemainIndependentOfClipResizeAndRetirement)
{
	using namespace Durin;
	const FMonaRect Bounds{{0, 0}, {40, 20}}, Clip{{10, 4}, {28, 16}};
	FMonaWindowElementList Paint;
	FMonaBrush::Rounded(0, 5, 1.5f, 0xff123456).Paint(Paint, Bounds, Clip);
	FMonaBrush::Rounded(0xffabcdef, 99, 99, 0xff222222).Paint(Paint, {{11, 5}, {11.5f, 9}}, Clip);
	FMonaBrush::Rounded(0xff112233, 0).Paint(Paint, Bounds, Clip);
	FMonaBrush::Rounded(0, 3).Paint(Paint, Bounds, Clip);
	FMonaBrush::Rounded(0xffffffff, -1).Paint(Paint, Bounds, Clip);
	FMonaBrush::Rounded(0xffffffff, 2, std::numeric_limits<float>::infinity()).Paint(Paint, Bounds, Clip);
	ASSERT_EQ(Paint.size(), 3u);
	const auto Packet = Mona::FMonaElementBatcher::AddElements(Paint, {40, 20}, {50, 25});
	ASSERT_FALSE(Packet.BatchData.Batches.empty());
	EXPECT_EQ(Packet.BatchData.Batches.front().Scissor, (std::array<int32, 4>{13, 5, 22, 15}));
	ASSERT_EQ(Packet.BatchData.GetQuads().size(), 3u);
	EXPECT_EQ(Packet.BatchData.GetQuads()[0].HalfExtent, FVector2f(20, 10));
	EXPECT_EQ(Packet.BatchData.GetQuads()[0].Shape, Paint[0].Shape);
	EXPECT_EQ(Packet.BatchData.GetQuads()[1].Shape.Radius, 0.25f);
	EXPECT_EQ(Packet.BatchData.GetQuads()[1].Shape.OutlineWidth, 0.25f);
	EXPECT_TRUE(Packet.BatchData.GetQuads()[2].Shape.IsPlain());
	EXPECT_FALSE(Packet.ResourceFor(Packet.BatchData.Batches.front().Image).Artwork);
	EXPECT_FALSE(Durin::ResolveMonaResource<Durin::FRHITexture>(Packet.ResourceFor(Packet.BatchData.Batches.front().Image).Texture));
	EXPECT_LT(sizeof(Mona::FMonaQuadInstance), 6u * 24u);

	std::shared_ptr<const FMonaWindowElementList> Held;
	Mona::FMonaSurfaceSubmission InFlight;
	{
		FMonaWidgetRoot Root;
		auto Border = MNew<MBorder>({});
		Root.SetSurface({40, 20}, 1.25f);
		ASSERT_TRUE(Root.SetContent(Border));
		FMonaFrameStyle Frame;
		Frame.Background = FMonaBrush::Rounded(0xffabcdef, 8, 1, 0xff000000);
		Border->SetFrameStyle(Frame);
		Held = Root.Update();
		EXPECT_EQ(Root.Update(), Held);
		InFlight = Mona::FMonaElementBatcher::AddElements(*Held, {40, 20}, {50, 25});
		Root.SetSurface({8, 4}, 1.5f);
		auto Small = Mona::FMonaElementBatcher::AddElements(*Root.Update(), {8, 4}, {12, 6});
		ASSERT_EQ(Small.BatchData.GetQuads().size(), 1u);
		EXPECT_EQ(Small.BatchData.GetQuads().front().Shape.Radius, 2);
		Border->ClearFrameStyle();
		EXPECT_TRUE(Root.Update()->front().Shape.IsPlain());
	}
	ASSERT_EQ(Held->size(), 1u);
	EXPECT_EQ(Held->front().Shape.Radius, 8);
	Held.reset();
	ASSERT_EQ(InFlight.BatchData.GetQuads().size(), 1u);
	EXPECT_EQ(InFlight.BatchData.GetQuads().front().Shape.Radius, 8);
}

TEST(FMonaSurfaceTests, FrozenViewportMatchesIndependentFullRebuild)
{
	using namespace Durin;
	for (const float Scale : {1.f, 1.25f, 1.5f, 2.f})
	{
		const FVector2f Size{40, 20};
		auto Replay = [&](bool Force) {
			FMonaWidgetRoot Root;
			auto Source = std::make_shared<FTestDisplaySource>();
			Source->Texture = new FTestTexture();
			Source->Receipt = std::make_shared<FViewportOutputReceipt>();
			Source->Receipt->RecordProduced(7);
			auto Widget = MNew<MViewport>({});
			Widget->SetDisplaySource(Source);
			Root.SetContent(Widget);
			Root.SetSurface(Size, Scale);
			const auto First = Root.Update(0);
			Mona::FMonaElementBatcher Batcher;
			const auto Cold = Batcher.AddCachedElements(First, Size, Size * Scale);
			if (Force) Root.RequestFullRebuild();
			const auto Next = Root.Update(0);
			EXPECT_EQ(Root.Pick(Size * (Scale / 2)), Widget);
			auto Result = Force ? Mona::FMonaElementBatcher::AddElements(*Next, Size, Size * Scale)
				: Batcher.AddCachedElements(Next, Size, Size * Scale);
			EXPECT_EQ(Result.BatchData.GetQuads().size(), Cold.BatchData.GetQuads().size());
			EXPECT_EQ(Source->SubmittedCount, 2u);
			EXPECT_EQ(Source->LastDesiredSize, Size * Scale);
			return Result;
		};
		const auto Actual = Replay(false);
		const auto Full = Replay(true);
		for (const auto* Result : {&Actual, &Full})
		{
			ASSERT_EQ(Result->BatchData.GetQuads().size(), 1u);
			ASSERT_EQ(Result->BatchData.Batches.size(), 1u);
			const auto& Batch = Result->BatchData.Batches.front();
			EXPECT_EQ(Batch.Scissor, (Mona::FMonaScissorRect{0, 0, int32(40 * Scale), int32(20 * Scale)}));
			ASSERT_TRUE(Result->ReceiptFor(Batch));
			EXPECT_EQ(Result->ReceiptFor(Batch)->GetProduced(), 7u);
		}
		EXPECT_EQ(Actual.BatchData.GetQuads().front().Position, Full.BatchData.GetQuads().front().Position);
		EXPECT_EQ(Actual.BatchData.GetQuads().front().UV, Full.BatchData.GetQuads().front().UV);
		EXPECT_NE(Actual.ReceiptFor(Actual.BatchData.Batches.front()), Full.ReceiptFor(Full.BatchData.Batches.front()));
		EXPECT_NE(Durin::ResolveMonaResource<Durin::FRHITexture>(Actual.Resources.front().Texture), Durin::ResolveMonaResource<Durin::FRHITexture>(Full.Resources.front().Texture));
	}
}

TEST(FMonaSurfaceTests, ArtworkAtlasDilatesEdgesRemapsSubrectsAndKeepsPublishedPagesImmutable)
{
	using namespace Durin;
	const FVector2f Size{32, 32};
	const FMonaRect Rect{{}, Size};
	const std::array<uint8, 16> Pixels{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
	FMonaDrawElement A{.Bounds = Rect, .Clip = Rect, .Color = 0xffffffff,
		.Payload = FMonaImageData::Create(2, 2, Pixels), .UV = {{.25f, .5f}, {1, 1}}};
	auto B = A;
	B.Payload = FMonaImageData::Create(2, 2, Pixels);
	Mona::FArtworkAtlas Atlas;
	auto Build = [&](const FMonaWindowElementList& Paint) { return Mona::FMonaElementBatcher::AddElements(Paint, Size, Size, &Atlas); };
	auto Packet = Build({A, B, A});
	ASSERT_EQ(Packet.Resources.size(), 1u);
	const auto& Page = Packet.Resources.front().Artwork;
	ASSERT_TRUE(Page);
	ASSERT_EQ(Page->Width, Mona::FArtworkAtlas::Side);
	for (uint32 Y = 0; Y < 4; ++Y)
		for (uint32 X = 0; X < 4; ++X)
			for (uint32 C = 0; C < 4; ++C)
				EXPECT_EQ(Page->Pixels[(Y * Page->Width + X) * 4 + C], Pixels[((Y / 2) * 2 + X / 2) * 4 + C]);
	const auto& UV = Packet.BatchData.GetQuads().front().UV;
	EXPECT_EQ(UV.Min, FVector2f(1.5f, 2) / float(Page->Width));
	EXPECT_EQ(UV.Max, FVector2f(3, 3) / float(Page->Width));
	EXPECT_EQ(UV, Packet.BatchData.GetQuads().back().UV);
	EXPECT_NE(UV, Packet.BatchData.GetQuads()[1].UV);
	auto Repeat = Build({B, A});
	EXPECT_EQ(Repeat.Resources.front().Artwork, Page);
	EXPECT_EQ(Repeat.BatchData.GetQuads().back().UV, UV);
	auto Tiled = B;
	Tiled.UV.Max.x = 2;
	auto Large = B;
	Large.Payload = FMonaImageData::Create(33, 1, std::array<uint8, 132>{});
	auto Fallback = Build({A, B, Tiled, Large});
	EXPECT_TRUE(std::ranges::contains(Fallback.Resources, B.GetArtwork(), &Mona::FMonaBatchResource::Artwork));
	EXPECT_EQ(Fallback.BatchData.GetQuads()[2].UV, Tiled.UV);
	EXPECT_TRUE(std::ranges::contains(Fallback.Resources, Large.GetArtwork(), &Mona::FMonaBatchResource::Artwork));
	Build({});
	EXPECT_EQ(Build({B}).Resources.front().Artwork, B.GetArtwork());
	EXPECT_NE(Build({B, A}).Resources.front().Artwork, Page);
	EXPECT_EQ(Page->Pixels[0], 1);
}

TEST(FMonaSurfaceTests, AtlasBoundsResidencyAcrossOverflowWindowsDpiAndStyleChanges)
{
	using namespace Durin;
	using FAtlas = Mona::FArtworkAtlas;
	const FVector2f Size{64, 64};
	const FMonaRect Rect{{}, Size};
	std::weak_ptr<const FMonaImageData> Retired;
	for (int Window = 0; Window < 3; ++Window)
	{
		FAtlas Atlas;
		Mona::FSurfaceImageCache Cache;
		int Uploads = 0;
		auto Upload = [&](const FMonaImageData&) -> FTextureRHIRef { ++Uploads; return new FTestTexture(); };
		for (uint32 Side : {16u, 20u, 24u, 32u, 16u})
		{
			FMonaWindowElementList Paint;
			for (uint8 I = 0; I < 51; ++I)
				Paint.push_back({.Bounds = Rect, .Clip = Rect, .Color = 0xffffffff,
					.Payload = FMonaImageData::Create(Side, Side, std::vector<uint8>(Side * Side * 4, I))});
			auto Packet = Mona::FMonaElementBatcher::AddElements(Paint, Size, Size, &Atlas);
			Cache.Resolve(Packet, Upload);
			EXPECT_TRUE(Retired.expired());
			ASSERT_FALSE(Packet.Resources.empty());
			size_t Bytes = 0;
			for (const auto& Resource : Packet.Resources)
				if (Resource.Artwork) Bytes += Resource.Artwork->Pixels.size();
			EXPECT_LE(Bytes, FAtlas::MaxPages * FAtlas::Side * FAtlas::Side * 4 + Side * Side * 4);
			const int Before = Uploads;
			auto Repeat = Mona::FMonaElementBatcher::AddElements(Paint, Size, Size, &Atlas);
			Cache.Resolve(Repeat, Upload);
			EXPECT_EQ(Uploads, Before);
			Retired = Packet.Resources.front().Artwork;
		}
	}
	EXPECT_TRUE(Retired.expired());
}

TEST(FMonaSurfaceTests, ResourceTableReusesNonAdjacentPagesAndRetriesFailedArtworkOncePerPacket)
{
	using namespace Durin;
	const FMonaRect Rect{{}, {16, 16}};
	const std::array<uint8, 4> Pixel{1, 2, 3, 4};
	FMonaDrawElement Icon{.Bounds = Rect, .Clip = Rect, .Color = 0xffffffff, .Payload = FMonaImageData::Create(1, 1, Pixel)};
	auto Label = [&] {
		auto Run = std::make_shared<FMonaTextLayout>();
		Run->Mask = std::make_shared<FMonaTextMask>();
		return FMonaDrawElement{.Bounds = Rect, .Clip = Rect, .Color = 0xffffffff, .Payload = Run};
	};
	const auto A = Label(), B = Label();
	auto Packet = Mona::FMonaElementBatcher::AddElements({A, Icon, A, B, Icon, A}, {16, 16}, {16, 16});
	const auto Image = std::ranges::find(Packet.Resources, Icon.GetArtwork(), &Mona::FMonaBatchResource::Artwork);
	ASSERT_NE(Image, Packet.Resources.end());
	const auto Slot = Image - Packet.Resources.begin();
	Mona::FSurfaceImageCache Cache;
	int Attempts = 0;
	auto Upload = [&](const FMonaImageData&) -> FTextureRHIRef {
		if (++Attempts == 1) return {};
		return new FTestTexture();
	};
	auto Resolved = Cache.Resolve(Packet, Upload);
	EXPECT_EQ(Attempts, 1);
	EXPECT_FALSE(Resolved.Textures.at(Slot));
	Resolved = Cache.Resolve(Packet, Upload);
	EXPECT_EQ(Attempts, 2);
	EXPECT_TRUE(Resolved.Textures.at(Slot));
}

TEST(FMonaSurfaceTests, SparseWidgetPhasesPreservePaintOrderAcrossSkippedFrames)
{
	using namespace Durin;
	struct MFrame final : MPanel
	{
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			Out.push_back({Bounds, Clip, 0x80000011});
		}
		auto OnPaintAfterChildren(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			EXPECT_TRUE(Out.empty());
			Out.push_back({Bounds, Clip, 0x80000044});
		}
	};
	struct MOverflow final : MLeafWidget
	{
		bool Visible = false;
		auto Toggle() -> void
		{
			Visible = !Visible;
			Invalidate(EMonaInvalidateWidgetReason::Paint);
		}
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			if (!Visible) return;
			Bounds.Max.x += 5;
			Clip.Max.y -= 2;
			Out.push_back({Bounds, Clip, 0x80000022});
		}
	};
	const FVector2f Logical{80, 40};
	const auto Pixels = Logical * 1.25f;
	auto Frame = std::make_shared<MFrame>();
	auto Overlay = MNew<MOverlay>({});
	auto Changing = std::make_shared<MOverflow>();
	auto Sibling = MNew<MBox>({.Size = Logical, .Color = 0x80000033});
	ASSERT_TRUE(Overlay->AddSlot({.Content = Changing, .Placement = 0, .Layout = {.Padding = {0, 0, 10, 0}}}));
	ASSERT_TRUE(Overlay->AddSlot({.Content = Sibling, .Placement = 1, .Layout = {.Padding = {0, 0, 10, 0}}}));
	ASSERT_TRUE(Frame->AddSlot({.Content = Overlay}));
	FMonaWidgetRoot Root;
	Root.SetSurface(Logical, 1.25f);
	Root.SetContent(Frame);
	Mona::FMonaElementBatcher Batcher;
	auto Submit = [&] { return Batcher.AddCachedElements(Root.Update(), Logical, Pixels, &Root); };
	const auto Initial = Submit();
	EXPECT_EQ(Initial.BatchData.GetQuads().size(), 3u);
	const auto Old = Root.GetSnapshot();
	Changing->Toggle();
	const auto Split = Submit();
	const auto& Quads = Split.BatchData.GetQuads();
	ASSERT_EQ(Quads.size(), 4u);
	EXPECT_EQ(Quads[0].Color, 0x80000011u);
	EXPECT_EQ(Quads[1].Color, 0x80000022u);
	EXPECT_EQ(Quads[2].Color, 0x80000033u);
	EXPECT_EQ(Quads[3].Color, 0x80000044u);
	EXPECT_EQ(Root.GetSnapshot()->at(1).Bounds.Max.x, 75.f);
	EXPECT_EQ(Root.Pick({72 * 1.25f, 5}), Overlay);
	Changing->Toggle();
	Root.Update();
	Changing->Toggle();
	const auto Restored = Submit();
	EXPECT_EQ(Restored.BatchData.GetQuads().size(), Split.BatchData.GetQuads().size());
	Changing->Toggle();
	const auto Merged = Submit();
	ASSERT_EQ(Merged.BatchData.GetQuads().size(), 3u);
	EXPECT_EQ(Merged.BatchData.GetQuads().back().Color, 0x80000044u);
	EXPECT_EQ(Old->size(), 3u);
}

TEST(FMonaSurfaceTests, WidgetRangesSurviveMultipleEditsSkippedPublicationsAndChangingElementCounts)
{
	using namespace Durin;
	struct MStrip final : MLeafWidget
	{
		uint32 Count = 1;
		auto SetCount(uint32 Value) -> void { Count = Value; Invalidate(EMonaInvalidateWidgetReason::Paint); }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			for (uint32 I = 0; I < Count; ++I) Out.push_back({Bounds, Clip, 0xff000010 + I});
		}
	};
	const FVector2f Size{100, 50};
	auto Stack = MNew<MOverlay>({});
	auto Strip = std::make_shared<MStrip>();
	auto Middle = MNew<MBox>({.Size = Size, .Color = 0xff000020});
	auto Last = MNew<MBox>({.Size = Size, .Color = 0xff000030});
	ASSERT_TRUE(Stack->AddSlot({.Content = Strip, .Placement = 0}));
	ASSERT_TRUE(Stack->AddSlot({.Content = Middle, .Placement = 1}));
	ASSERT_TRUE(Stack->AddSlot({.Content = Last, .Placement = 2}));
	FMonaWidgetRoot Root;
	Root.SetSurface(Size, 1);
	Root.SetContent(Stack);
	Mona::FMonaElementBatcher Batcher;
	auto Submit = [&] { return Batcher.AddCachedElements(Root.Update(0), Size, Size, &Root); };
	const auto First = Submit();
	ASSERT_EQ(First.BatchData.GetQuads().size(), 3u);
	Strip->SetCount(3);
	Last->SetColor(0xff000031);
	const auto Next = Submit();
	ASSERT_EQ(Next.BatchData.GetQuads().size(), 5u);
	EXPECT_EQ(Next.BatchData.GetQuads()[3].Color, 0xff000020);
	EXPECT_EQ(Next.BatchData.GetQuads()[4].Color, 0xff000031);
	EXPECT_EQ(First.BatchData.GetQuads().back().Color, 0xff000030);
	Middle->SetColor(0xff000021);
	Root.Update(0);
	Strip->SetCount(0);
	const auto Reduced = Submit();
	ASSERT_EQ(Reduced.BatchData.GetQuads().size(), 2u);
	EXPECT_EQ(Reduced.BatchData.GetQuads().front().Color, 0xff000021);
	EXPECT_EQ(Reduced.BatchData.GetQuads().back().Color, 0xff000031);
	const auto Scaled = Batcher.AddCachedElements(Root.GetSnapshot(), Size, Size * 2.f, &Root);
	const auto Reference = Mona::FMonaElementBatcher::AddElements(*Root.GetSnapshot(), Size, Size * 2.f);
	ASSERT_EQ(Scaled.BatchData.GetQuads().size(), 2u);
	ASSERT_EQ(Reference.BatchData.GetQuads().size(), 2u);
	EXPECT_EQ(Scaled.BatchData.GetQuads().front().Position, Reference.BatchData.GetQuads().front().Position);
	Root.RequestFullRebuild();
	const auto Full = Submit();
	ASSERT_EQ(Full.BatchData.GetQuads().size(), 2u);
	EXPECT_EQ(Full.BatchData.GetQuads().back().Color, Reduced.BatchData.GetQuads().back().Color);
}

TEST(FMonaSurfaceTests, DisabledStateOnlyAffectsDescendants)
{
	using namespace Durin;
	struct MIndicator final : MLeafWidget
	{
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			Out.push_back({Bounds, Clip, IsEffectivelyEnabled() ? 0xffffffffu : 0xff000000u});
		}
	};
	auto Group = MNew<MOverlay>({});
	auto Stack = MNew<MOverlay>({});
	ASSERT_TRUE(Group->AddSlot({.Content = std::make_shared<MIndicator>(), .Placement = 0}));
	ASSERT_TRUE(Group->AddSlot({.Content = std::make_shared<MIndicator>(), .Placement = 1}));
	ASSERT_TRUE(Stack->AddSlot({.Content = Group, .Placement = 0}));
	ASSERT_TRUE(Stack->AddSlot({.Content = std::make_shared<MIndicator>(), .Placement = 1}));
	FMonaWidgetRoot Root;
	const FVector2f Size{40, 20};
	Root.SetSurface(Size, 1);
	Root.SetContent(Stack);
	Mona::FMonaElementBatcher Batcher;
	auto Submit = [&] { return Batcher.AddCachedElements(Root.Update(0), Size, Size, &Root); };
	ASSERT_EQ(Submit().BatchData.GetQuads().size(), 3u);
	Group->SetEnabled(false);
	const auto Dimmed = Submit();
	ASSERT_EQ(Dimmed.BatchData.GetQuads().size(), 3u);
	EXPECT_EQ(Dimmed.BatchData.GetQuads()[0].Color, 0xff000000u);
	EXPECT_EQ(Dimmed.BatchData.GetQuads()[1].Color, 0xff000000u);
	EXPECT_EQ(Dimmed.BatchData.GetQuads()[2].Color, 0xffffffffu);
}

TEST(FMonaSurfaceTests, UnchangedWidgetFollowsArtworkPromotionToAnAtlas)
{
	using namespace Durin;
	struct MIcon final : MLeafWidget
	{
		std::shared_ptr<const FMonaImageData> Image;
		auto Show(uint8 Color) -> void
		{
			Image = FMonaImageData::Create(1, 1, std::array<uint8, 4>{Color, 0, 0, 255});
			Invalidate(EMonaInvalidateWidgetReason::Paint);
		}
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			if (Image) Out.push_back({.Bounds = Bounds, .Clip = Clip, .Color = 0xffffffff, .Payload = Image});
		}
	};
	const FVector2f Size{40, 20};
	auto Stack = MNew<MOverlay>({});
	auto A = std::make_shared<MIcon>(), B = std::make_shared<MIcon>();
	A->Show(10);
	ASSERT_TRUE(Stack->AddSlot({.Content = A, .Placement = 0}));
	ASSERT_TRUE(Stack->AddSlot({.Content = B, .Placement = 1}));
	FMonaWidgetRoot Root;
	Root.SetSurface(Size, 1);
	Root.SetContent(Stack);
	Mona::FMonaElementBatcher Batcher;
	auto Submit = [&] { return Batcher.AddCachedElements(Root.Update(0), Size, Size, &Root); };
	const auto Single = Submit();
	ASSERT_EQ(Single.Resources.size(), 1u);
	EXPECT_EQ(Single.Resources.front().Artwork, A->Image);
	B->Show(20);
	const auto Pair = Submit();
	ASSERT_EQ(Pair.Resources.size(), 1u);
	EXPECT_NE(Pair.Resources.front().Artwork, A->Image);
	Mona::FArtworkAtlas Atlas;
	const auto Full = Mona::FMonaElementBatcher::AddElements(*Root.GetSnapshot(), Size, Size, &Atlas);
	ASSERT_EQ(Pair.BatchData.GetQuads().size(), 2u);
	EXPECT_EQ(Pair.BatchData.GetQuads()[0].UV, Full.BatchData.GetQuads()[0].UV);
	EXPECT_EQ(Pair.BatchData.GetQuads()[1].UV, Full.BatchData.GetQuads()[1].UV);
}

TEST(FMonaSurfaceTests, CachedRangesRebindSharedTexturesAndCompactMissingProducersInOrder)
{
	using namespace Durin;
	const FVector2f Size{40, 20};
	const FMonaRect Rect{{}, Size};
	auto A = std::make_shared<FTestDisplaySource>();
	auto B = std::make_shared<FTestDisplaySource>();
	A->Texture = new FTestTexture();
	B->Texture = A->Texture;
	A->Receipt = B->Receipt = std::make_shared<FViewportOutputReceipt>();
	const FMonaDrawElement Solid{Rect, Rect, 0xffffffff};
	auto Icon = [&](uint8 Color) {
		return FMonaDrawElement{.Bounds = Rect, .Clip = Rect, .Color = 0xffffffff,
			.Payload = FMonaImageData::Create(1, 1, std::array<uint8, 4>{Color, 0, 0, 255})};
	};
	const auto Left = Icon(1), Right = Icon(2);
	auto Images = std::make_shared<const FMonaWindowElementList>(FMonaWindowElementList{
		{Rect, Rect, 0xffffffff, A}, {Rect, Rect, 0xffffffff, B}});
	Mona::FMonaElementBatcher Batcher;
	auto Submit = [&] { return Batcher.AddCachedElements(Images, Size, Size); };
	const auto Shared = Submit();
	EXPECT_EQ(Shared.BatchData.GetQuads().size(), 2u);
	B->Receipt = std::make_shared<FViewportOutputReceipt>();
	const auto Split = Submit();
	EXPECT_EQ(Split.Resources.size(), 1u);
	EXPECT_EQ(Split.Receipts.size(), 2u);
	B->Texture = new FTestTexture();
	const auto Changed = Submit();
	EXPECT_EQ(Changed.Resources.size(), 2u);
	EXPECT_EQ(A->SubmittedCount, 3u);
	EXPECT_EQ(B->SubmittedCount, 3u);
	// Tiled UVs require standalone images, keeping the two image slots incompatible.
	auto First = Left, Last = Right;
	First.UV.Max.x = Last.UV.Max.x = 2;
	Images = std::make_shared<const FMonaWindowElementList>(FMonaWindowElementList{
		First, Images->front(), Images->back(), Solid, Last});
	const auto Live = Submit();
	auto CheckBindings = [&](const Mona::FMonaSurfaceSubmission& Frame,
		std::initializer_list<std::shared_ptr<FTestDisplaySource>> Sources) {
		auto Next = Sources.begin();
		std::vector<std::shared_ptr<const FMonaImageData>> Artwork;
		for (const auto& Batch : Frame.BatchData.Batches)
		{
			const auto& Resource = Frame.ResourceFor(Batch.Image);
			for (uint32 I = Batch.First; I < Batch.First + Batch.Count; ++I)
			{
				if (Frame.BatchData.GetQuads().at(I).Source != Mona::FMonaQuadInstance::Image) continue;
				if (Resource.Artwork) Artwork.push_back(Resource.Artwork);
				else
				{
					ASSERT_NE(Next, Sources.end());
					EXPECT_EQ(ResolveMonaResource<FRHITexture>(Resource.Texture), (*Next)->Texture);
					EXPECT_EQ(Frame.ReceiptFor(Batch), (*Next)->Receipt);
					++Next;
				}
			}
		}
		EXPECT_EQ(Next, Sources.end());
		EXPECT_EQ(Artwork, (std::vector{First.GetArtwork(), Last.GetArtwork()}));
	};
	CheckBindings(Live, {A, B});
	A->Texture = nullptr;
	B.reset();
	const auto Absent = Submit();
	EXPECT_TRUE(Absent.Receipts.empty());
	CheckBindings(Absent, {});
	A->Texture = new FTestTexture();
	const auto Restored = Submit();
	CheckBindings(Restored, {A});
	EXPECT_EQ(A->SubmittedCount, 5u);
	EXPECT_EQ(Live.BatchData.GetQuads().size(), 5u);
}

TEST(FMonaSurfaceTests, FontReplacementInvalidatesGeometryAtConstantExtent)
{
	using namespace Durin;
	const FVector2f Size{320, 64};
	FMonaWidgetRoot Root;
	FMonaLabelStyle Style;
	Style.Text.FontSize = 12;
	auto Label = MNew<MLabel>({.Text = "Camera", .Style = Style});
	ASSERT_TRUE(Root.SetContent(Label));
	ASSERT_TRUE(Root.SetSurface(Size, 1));
	Mona::FMonaElementBatcher Batcher;
	auto Submit = [&] { return Batcher.AddCachedElements(Root.Update(0), Size, Size); };
	const auto Small = Submit();
	ASSERT_FALSE(Small.BatchData.GetQuads().empty());
	Style.Text.FontSize = 24;
	Label->SetStyle(Style);
	const auto Large = Submit();
	ASSERT_FALSE(Large.BatchData.GetQuads().empty());
	EXPECT_NE(Small.BatchData.GetQuads().front().Position, Large.BatchData.GetQuads().front().Position);
	const auto Hit = Submit();
	Root.RequestFullRebuild();
	const auto Full = Mona::FMonaElementBatcher::AddElements(*Root.Update(0), Size, Size);
	ASSERT_EQ(Hit.BatchData.GetQuads().size(), Full.BatchData.GetQuads().size());
	ASSERT_FALSE(Hit.BatchData.GetQuads().empty());
	EXPECT_EQ(Hit.BatchData.GetQuads().front().Position, Full.BatchData.GetQuads().front().Position);
	EXPECT_EQ(Hit.Resources.at(0).Text->Pixels, Full.Resources.at(0).Text->Pixels);
}

TEST(FMonaSurfaceTests, CachedGeometryFollowsPublicationExtentAtlasEvictionAndSurfaceLifetime)
{
	using namespace Durin;
	Mona::FMonaElementBatcher Batcher;
	const FVector2f Size{40, 20};
	const FMonaRect Rect{{}, Size};
	auto Make = [&](uint8 Value) {
		FMonaWindowElementList Paint;
		for (uint8 I = 0; I < 2; ++I)
			Paint.push_back({.Bounds = Rect, .Clip = Rect, .Color = 0xffffffff,
				.Payload = FMonaImageData::Create(1, 1, std::array<uint8, 4>{Value, I, 0, 255})});
		return std::make_shared<const FMonaWindowElementList>(std::move(Paint));
	};
	auto List = Make(1);
	auto First = Batcher.AddCachedElements(List, Size, Size);
	std::weak_ptr<const FMonaImageData> OldPage = First.Resources.at(0).Artwork;
	std::weak_ptr<const std::vector<Mona::FMonaQuadInstance>> OldInstances = First.BatchData.Instances;
	auto Check = [&](FVector2f Logical, FVector2f Pixels) {
		const auto Cold = Batcher.AddCachedElements(List, Logical, Pixels);
		const auto Warm = Batcher.AddCachedElements(List, Logical, Pixels);
		EXPECT_EQ(Warm.BatchData.GetQuads().size(), Cold.BatchData.GetQuads().size());
		Mona::FArtworkAtlas Atlas;
		const auto Full = Mona::FMonaElementBatcher::AddElements(*List, Logical, Pixels, &Atlas);
		ASSERT_FALSE(Warm.BatchData.Batches.empty());
		EXPECT_EQ(Warm.BatchData.Batches.front().Scissor, Full.BatchData.Batches.front().Scissor);
		EXPECT_EQ(Warm.BatchData.GetQuads().front().Position, Full.BatchData.GetQuads().front().Position);
		EXPECT_EQ(Warm.BatchData.GetQuads().back().UV, Full.BatchData.GetQuads().back().UV);
		EXPECT_EQ(Warm.Resources.at(0).Artwork->Pixels, Full.Resources.at(0).Artwork->Pixels);
	};
	Check(Size, Size * 1.25f);
	Check(Size * 2.f, Size * 1.25f);
	List = Make(2);
	Check(Size * 2.f, Size * 1.25f);
	Batcher = {};
	EXPECT_FALSE(OldPage.expired());
	EXPECT_FALSE(OldInstances.expired());
	First = {};
	EXPECT_TRUE(OldPage.expired());
	EXPECT_TRUE(OldInstances.expired());
	Check(Size * 2.f, Size * 1.25f);
}

TEST(FMonaSurfaceTests, InFlightSubmissionKeepsItsOwnGenerationAfterProducerReplacement)
{
	using namespace Durin;
	auto Source = std::make_shared<FTestDisplaySource>();
	Source->Texture = new FTestTexture();
	const FVector2f Size{32, 16};
	const FMonaRect Bounds{{}, Size};
	const FMonaWindowElementList Elements{{Bounds, Bounds, 0xffffffff, Source}};
	auto Prepare = [&] {
		Source->Receipt = std::make_shared<FViewportOutputReceipt>();
		return Mona::FMonaElementBatcher::AddElements(Elements, Size, Size);
	};
	const auto Old = Prepare();
	const auto New = Prepare();
	Source.reset();
	ASSERT_EQ(Old.Receipts.size(), 1u);
	ASSERT_EQ(New.Receipts.size(), 1u);
	ASSERT_EQ(Old.Resources.size(), 1u);
	ASSERT_EQ(New.Resources.size(), 1u);
	EXPECT_EQ(Durin::ResolveMonaResource<Durin::FRHITexture>(Old.Resources.front().Texture), Durin::ResolveMonaResource<Durin::FRHITexture>(New.Resources.front().Texture));
	EXPECT_NE(Old.Receipts.front(), New.Receipts.front());
	auto Target = std::make_shared<FViewportPresentationIdentity>();
	New.Receipts.front()->RecordProduced(9);
	New.Receipts.front()->RecordPresented(9, Target);
	Old.Receipts.front()->RecordProduced(7);
	Old.Receipts.front()->RecordPresented(7, Target);
	EXPECT_TRUE(New.Receipts.front()->IsPresented(9, Target));
	EXPECT_FALSE(New.Receipts.front()->IsPresented(7, Target));
	EXPECT_TRUE(Old.Receipts.front()->IsPresented(7, Target));
	EXPECT_TRUE(Mona::FMonaElementBatcher::AddElements(Elements, Size, Size).BatchData.Batches.empty());
}

TEST(FMonaSurfaceTests, CachedImageRenewsDemandAndRetainsOnlySubmittedTextures)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto Stack = MNew<MVerticalBox>({});
	auto View = MNew<MViewport>({});
	auto Source = std::make_shared<FTestDisplaySource>();
	View->SetDisplaySource(Source);
	View->SetDesiredSize({80, 60});
	ASSERT_TRUE(Stack->AddSlot({.Content = View}));
	ASSERT_TRUE(Root.SetContent(Stack));
	ASSERT_TRUE(Root.SetSurface({80, 40}, 1));
	auto Paint = Root.Update();
	auto Prepare = [&] {
		const auto Work = Root.GetWakeSchedule(0);
		auto Current = Work.NeedsUpdate() ? Root.Update() : Root.GetSnapshot();
		return Mona::FMonaElementBatcher::AddElements(*Current, {80, 40}, {120, 80});
	};
	EXPECT_TRUE(Prepare().BatchData.Batches.empty());
	EXPECT_EQ(Source->SubmittedCount, 0u);
	Source->Texture = new FTestTexture();
	auto First = Prepare();
	ASSERT_EQ(First.BatchData.Batches.size(), 1u);
	EXPECT_EQ(Durin::ResolveMonaResource<Durin::FRHITexture>(First.ResourceFor(First.BatchData.Batches[0].Image).Texture), Source->Texture);
	EXPECT_EQ(Source->LastDesiredSize, FVector2f(120, 120));
	EXPECT_EQ(First.BatchData.Batches[0].Scissor, (std::array<int32, 4>{0, 0, 120, 80}));
	for (int Frame = 0; Frame < 120; ++Frame)
	{
		Source->Texture = new FTestTexture();
		EXPECT_TRUE(Root.GetWakeSchedule(0).Has(EMonaWakeReason::Viewport));
		EXPECT_FALSE(Root.GetWakeSchedule(0).NeedsUpdate());
		auto Packet = Prepare();
		ASSERT_EQ(Packet.BatchData.Batches.size(), 1u);
		EXPECT_EQ(Durin::ResolveMonaResource<Durin::FRHITexture>(Packet.ResourceFor(Packet.BatchData.Batches[0].Image).Texture), Source->Texture);
		EXPECT_NE(Durin::ResolveMonaResource<Durin::FRHITexture>(First.ResourceFor(First.BatchData.Batches[0].Image).Texture), Source->Texture);
		EXPECT_EQ(Root.GetSnapshot(), Paint);
	}
	EXPECT_EQ(Source->SubmittedCount, 121u);
	auto Clipped = Paint->front();
	Clipped.Clip.Max = Clipped.Clip.Min;
	EXPECT_TRUE(Mona::FMonaElementBatcher::AddElements({Clipped}, {80, 40}, {120, 80}).BatchData.Batches.empty());
	EXPECT_EQ(Source->SubmittedCount, 121u);
	View->SetCollapsed(true);
	EXPECT_TRUE(Prepare().BatchData.Batches.empty());
	EXPECT_EQ(Source->SubmittedCount, 121u);
	View->SetCollapsed(false);
	Source.reset();
	EXPECT_TRUE(Prepare().BatchData.Batches.empty());
}

TEST(FViewportDisplaySourceTests, RebindingAndDensityChangesUseTheCurrentRetainedSource)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto View = MNew<MViewport>({});
	auto A = std::make_shared<FTestDisplaySource>();
	auto B = std::make_shared<FTestDisplaySource>();
	A->Texture = new FTestTexture();
	B->Texture = new FTestTexture();
	const FVector2f Logical{320, 180};
	View->SetDesiredSize(Logical);
	View->SetDisplaySource(A);
	ASSERT_TRUE(Root.SetSurface(Logical, 1));
	ASSERT_TRUE(Root.SetContent(View));
	auto Prepare = [&](FVector2f Pixels) {
		return Mona::FMonaElementBatcher::AddElements(*Root.Update(), Logical, Pixels);
	};
	auto First = Prepare({640, 360});
	ASSERT_EQ(First.BatchData.Batches.size(), 1u);
	EXPECT_EQ(A->Events, (std::vector<std::string>{"prepare", "get"}));
	EXPECT_EQ(A->LastDesiredSize, FVector2f(640, 360));
	auto Snapshot = Root.GetSnapshot();
	Prepare({480, 360});
	EXPECT_EQ(Root.GetSnapshot(), Snapshot);
	EXPECT_EQ(A->LastDesiredSize, FVector2f(480, 360));
	EXPECT_EQ(A->SubmittedCount, 2u);

	View->SetDisplaySource(B);
	auto Second = Prepare(Logical);
	ASSERT_EQ(Second.BatchData.Batches.size(), 1u);
	EXPECT_EQ(B->LastDesiredSize, Logical);
	EXPECT_EQ(Durin::ResolveMonaResource<Durin::FRHITexture>(First.ResourceFor(First.BatchData.Batches[0].Image).Texture), A->Texture);
	EXPECT_EQ(Durin::ResolveMonaResource<Durin::FRHITexture>(Second.ResourceFor(Second.BatchData.Batches[0].Image).Texture), B->Texture);
	EXPECT_EQ(A->SubmittedCount, 2u);
	View->SetDisplaySource({});
	EXPECT_TRUE(Prepare(Logical).BatchData.Batches.empty());
	EXPECT_EQ(B->SubmittedCount, 1u);
	View->SetDisplaySource(A);
	A.reset();
	EXPECT_FALSE(View->GetDisplaySource());
	EXPECT_TRUE(Prepare(Logical).BatchData.Batches.empty());
}
