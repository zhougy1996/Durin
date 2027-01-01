#include "gtest/gtest.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaButtonStyle.h"
#include "Styling/MonaIconStyle.h"
#include "Styling/MonaTextStyle.h"
#include "../MonaTextChecks.h"

#include "Application/MonaHeadlessApplication.h"
#include "Rendering/MonaDrawElements.h"
#include "Rendering/MonaElementBatcher.h"
#include "Rendering/MonaFontContext.h"
#include "Rendering/MonaNullRenderer.h"
#include "Styling/MonaComboStyle.h"
#include "Styling/MonaCoreStyle.h"
#include "Styling/MonaDockStyle.h"
#include "Styling/MonaNamedStyleSet.h"
#include "Styling/MonaStyleRegistry.h"
#include "Styling/MonaWindowStyle.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MEditableText.h"
#include "Widgets/MLabel.h"
#include "Widgets/MViewport.h"
#include "Widgets/MWindow.h"

TEST(FMonaHeadlessTests, CoreStylePublishesTypedDefaultsWithoutAnApplication)
{
	using namespace Durin;
	const auto Core = MonaCoreStyle::Get();
	ASSERT_TRUE(Core);
	EXPECT_EQ(MonaStyleRegistry::Find("CoreStyle"), Core);
	EXPECT_TRUE(Core->GetFallbackKeys().IsEmpty());
	const auto* Window = Core->FindWidgetStyle<FMonaWindowStyle>("Window");
	ASSERT_NE(Window, nullptr);
	EXPECT_FALSE(Window->Background);
	const auto* Tree = Core->FindWidgetStyle<FMonaIconStyle>("TreeExpander");
	ASSERT_NE(Tree, nullptr);
	EXPECT_EQ(*Tree, FMonaIconStyle::TreeArrow());
	const auto* Dock = Core->FindWidgetStyle<FMonaDockStyle>("Dock");
	ASSERT_NE(Dock, nullptr);
	EXPECT_TRUE(std::ranges::contains(Core->GetResources(), Dock->Close.Image));

	FMonaStyleSetBuilder Builder("Test.Application", Core);
	auto Primary = Core->GetWidgetStyle<FMonaButtonStyle>("Primary");
	Primary.Label.Padding += 4;
	ASSERT_TRUE(Builder.Add("Primary", Primary));
	const auto Theme = Builder.Build();
	ASSERT_TRUE(Theme);
	EXPECT_EQ(Theme->GetWidgetStyle<FMonaButtonStyle>("Primary"), Primary);
	EXPECT_NE(Core->GetWidgetStyle<FMonaButtonStyle>("Primary"), Primary);
	EXPECT_EQ(Theme->GetWidgetStyle<FMonaBrush>("SuccessMark"), FMonaBrush::Solid(0xff58b73a));
	EXPECT_EQ(Theme->GetWidgetStyle<FMonaBrush>("RunningOutline").Draw, EMonaBrushDraw::None);
}

TEST(FMonaHeadlessTests, NamedStylesValidateBrushPayloadsAndEnumerateNestedArtwork)
{
	using namespace Durin;
	const auto ImagePixels = std::array<uint8, 4>{1, 2, 3, 255};
	const auto Image = FMonaImageData::Create(1, 1, ImagePixels);
	FMonaBrush Missing{.Draw = EMonaBrushDraw::Image, .Size = {16, 16}};
	EXPECT_TRUE(Missing.HasValidGeometry());
	FMonaComboStyle Combo;
	Combo.Option.Highlight = Missing;
	FMonaStyleSetBuilder Builder("Test.Mona");
	ASSERT_TRUE(Builder.Add("InvalidCombo", Combo));
	ASSERT_TRUE(Builder.Add("InvalidBrush", Missing));
	Combo.Option.Highlight.Image = Image;
	Combo.PopupShadow = Combo.Option.Highlight;
	ASSERT_TRUE(Builder.Add("Popup", Combo));
	ASSERT_TRUE(Builder.Add("Hidden", FMonaBrush{}));
	const auto Set = Builder.Build();
	ASSERT_TRUE(Set);
	EXPECT_TRUE(std::ranges::contains(Set->GetFallbackKeys(), FName("InvalidCombo")));
	EXPECT_TRUE(std::ranges::contains(Set->GetFallbackKeys(), FName("InvalidBrush")));
	EXPECT_TRUE(Set->GetWidgetStyle<FMonaBrush>("InvalidBrush").IsValid());
	EXPECT_FALSE(std::ranges::contains(Set->GetFallbackKeys(), FName("Hidden")));
	EXPECT_EQ(Set->GetWidgetStyle<FMonaComboStyle>("Popup").Option.Highlight.Image, Image);
	const auto Images = Set->GetResources();
	EXPECT_EQ(std::ranges::count(Images, Image), 1);
	EXPECT_TRUE(std::ranges::contains(Images, Combo.Arrow.Normal.Image));
}

TEST(FMonaHeadlessTests, RetainedViewportSamplesTheCurrentProducerAndLeasesOnlySubmittedResources)
{
	using namespace Durin;
	struct FSource final : IViewportDisplaySource
	{
		auto PrepareDisplay(const FVector2f& Extent) -> void override { Size = Extent; }
		auto AcquireDisplayResource() const -> FMonaDisplayResource override { return Current; }
		FVector2f Size{};
		FMonaDisplayResource Current;
	};

	FMonaHeadlessApplication Application;
	FMonaWidgetRoot Root(Application);
	Mona::FMonaNullRenderer Renderer;
	auto Window = MNew<MWindow>({});
	ASSERT_TRUE(Renderer.CreateSurfaceViewport(Window));
	EXPECT_FALSE(Renderer.GetViewportResource(*Window));

	auto View = MNew<MViewport>({});
	auto Source = std::make_shared<FSource>();
	View->SetDisplaySource(Source);
	ASSERT_TRUE(Root.SetContent(View));
	const FVector2f Size(80, 40);
	ASSERT_TRUE(Root.SetSurface(Size, 1));
	auto Publication = Root.Update();
	Mona::FMonaElementBatcher Batcher;
	auto Submit = [&](FVector2f Pixels) { return Batcher.AddCachedElements(Publication, Size, Pixels); };
	EXPECT_TRUE(Submit(Size).BatchData.Batches.empty());

	Source->Current = {std::make_shared<IMonaRenderResource>(), std::make_shared<FViewportOutputReceipt>()};
	std::weak_ptr<const IMonaRenderResource> Original = Source->Current.Texture;
	auto First = Submit(Size);
	ASSERT_EQ(First.Resources.size(), 1u);
	EXPECT_EQ(First.Resources.front().Texture, Original.lock());
	Source->Current = {std::make_shared<IMonaRenderResource>(), std::make_shared<FViewportOutputReceipt>()};
	auto Second = Submit({160, 80});
	EXPECT_EQ(Source->Size, FVector2f(160, 80));
	ASSERT_EQ(Second.Resources.size(), 1u);
	EXPECT_EQ(Second.Resources.front().Texture, Source->Current.Texture);
	ASSERT_EQ(Second.Receipts.size(), 1u);
	EXPECT_EQ(Second.Receipts.front(), Source->Current.Receipt);
	ASSERT_EQ(First.Receipts.size(), 1u);
	EXPECT_NE(First.Receipts.front(), Second.Receipts.front());
	EXPECT_FALSE(Original.expired());
	First = {};
	EXPECT_TRUE(Original.expired());
	Source.reset();
	EXPECT_TRUE(Submit(Size).BatchData.Batches.empty());
	Renderer.OnWindowDestroyed(Window);
	Renderer.FinishWindowDestruction(1);
}

TEST(FMonaHeadlessTests, StableLayersSurviveLateViewportBindingAndMissingProducers)
{
	using namespace Durin;
	struct FSource final : IViewportDisplaySource
	{
		auto PrepareDisplay(const FVector2f&) -> void override {}
		auto AcquireDisplayResource() const -> FMonaDisplayResource override { return Current; }
		FMonaDisplayResource Current;
	};
	const FVector2f Size{32, 32};
	const FMonaRect Rect{{}, Size};
	auto A = std::make_shared<FSource>(), B = std::make_shared<FSource>();
	A->Current = {std::make_shared<IMonaRenderResource>(), std::make_shared<FViewportOutputReceipt>()};
	B->Current = {std::make_shared<IMonaRenderResource>(), std::make_shared<FViewportOutputReceipt>()};
	auto Paint = std::make_shared<FMonaWindowElementList>();
	Paint->Reset(Rect);
	Paint->push_back({Rect, Rect, 0x80ffffff, A});
	Paint->back().LayerId = 4;
	FMonaDrawElement::MakeBox(*Paint, 0, {Rect}, 0x80112233);
	Paint->push_back({Rect, Rect, 0x80ffffff, B});
	FMonaDrawElement::MakeBox(*Paint, 0, {Rect}, 0x80445566);
	Mona::FMonaElementBatcher Batcher;
	using FDraws = std::vector<std::pair<uint32, std::shared_ptr<FViewportOutputReceipt>>>;
	auto Draws = [&] {
		const auto Frame = Batcher.AddCachedElements(Paint, Size, Size);
		FDraws Result;
		for (const auto& Batch : Frame.BatchData.Batches)
			for (uint32 I = Batch.First; I < Batch.First + Batch.Count; ++I)
				Result.emplace_back(Frame.BatchData.GetQuads().at(I).Color, Frame.ReceiptFor(Batch));
		return Result;
	};
	EXPECT_EQ(Draws(), (FDraws{
		{0x80112233u, nullptr}, {0x80ffffffu, B->Current.Receipt},
		{0x80445566u, nullptr}, {0x80ffffffu, A->Current.Receipt}}));
	B.reset();
	EXPECT_EQ(Draws(), (FDraws{
		{0x80112233u, nullptr}, {0x80445566u, nullptr}, {0x80ffffffu, A->Current.Receipt}}));
}

TEST(FMonaHeadlessTests, InvalidGeometryDoesNotHideAdjacentLayers)
{
	using namespace Durin;
	const FVector2f Size{32, 32};
	const FMonaRect Rect{{}, Size};
	FMonaWindowElementList Paint;
	Paint.Reset(Rect);
	FMonaDrawElement::MakeBox(Paint, 1, {Rect}, 0xff0000ff);
	const auto Infinity = std::numeric_limits<float>::infinity();
	FMonaDrawElement::MakeLines(Paint, 0, {}, {{0, 0}, {8, 8}, {Infinity, 4}}, 0xffffffff);
	FMonaDrawElement::MakeLines(Paint, 0, {}, {{0, 0}, {8, 8}}, 0xffffffff, -1);
	FMonaDrawElement::MakeBox(Paint, -1, {Rect}, 0xff00ff00);

	const auto Frame = Mona::FMonaElementBatcher::AddElements(Paint, Size, Size);
	const auto& Quads = Frame.BatchData.GetQuads();
	ASSERT_EQ(Quads.size(), 2u);
	EXPECT_EQ(Quads.front().Color, 0xff00ff00u);
	EXPECT_EQ(Quads.back().Color, 0xff0000ffu);
}

TEST(FMonaHeadlessTests, NestedClipAndWidgetTransformSurviveSkippedPublications)
{
	using namespace Durin;
	struct MDiagram final : MLeafWidget
	{
		float Limit = 22;
		auto Change(float Width) -> void { Limit = Width; Invalidate(EMonaInvalidateWidgetReason::Paint); }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			Out.PushClip({{90, 90}, {120, 120}});
			FMonaDrawElement::MakeBox(Out, -2, {Bounds}, 0xffff00ff);
			Out.PopClip();
			Out.PushClip({{}, {Limit, 32}});
			Out.PushClip({{}, {12, 24}}, {{1, 0}, {.5f, 1}, {2, 0}});
			FMonaPaintGeometry Geometry;
			Geometry.Transform.Translation = {0, 4};
			FMonaDrawElement::MakeLines(Out, 2, Geometry, {{0, 8}, {0, 8}, {32, 8}}, 0xff0000ff, 4);
			Geometry.Bounds = {{}, {32, 32}};
			FMonaDrawElement::MakeBox(Out, -1, Geometry, 0xff00ff00);
			Out.PopClip();
			Out.PopClip();
			Geometry.Bounds = Bounds;
			FMonaDrawElement::MakeBox(Out, 3, Geometry, 0x800000ff, {}, EMonaDrawEffect::DisabledEffect);
		}
	};
	FMonaWidgetRoot Root;
	auto Diagram = std::make_shared<MDiagram>();
	ASSERT_TRUE(Diagram->SetRenderTransform({.Translation = {4, 0}}));
	const FVector2f Size{64, 64};
	ASSERT_TRUE(Root.SetSurface(Size, 1));
	ASSERT_TRUE(Root.SetContent(Diagram));
	Mona::FMonaElementBatcher Batcher;
	auto Old = Batcher.AddCachedElements(Root.Update(), Size, Size);
	Diagram->Change(8);
	Root.Update();
	Diagram->Change(18);
	auto Live = Batcher.AddCachedElements(Root.Update(), Size, Size);
	const auto& Quads = Live.BatchData.GetQuads();
	ASSERT_GE(Quads.size(), 3u);
	EXPECT_EQ(Quads.front().Color, 0xff00ff00u);
	const auto Tint = Quads.back().Color;
	EXPECT_EQ(Tint >> 24, 128u);
	EXPECT_GT(Tint & 255, 0u);
	EXPECT_EQ(Tint & 255, (Tint >> 8) & 255);
	EXPECT_EQ(Tint & 255, (Tint >> 16) & 255);
	// The inner clip starts at x=2, with a further four pixels of widget translation.
	EXPECT_EQ(Old.BatchData.Batches.front().Scissor, (Mona::FMonaScissorRect{6, 0, 20, 24}));
	EXPECT_EQ(Live.BatchData.Batches.front().Scissor, (Mona::FMonaScissorRect{6, 0, 16, 24}));
	EXPECT_EQ(Live.BatchData.Batches.back().Scissor[2], 64);
	for (size_t I = 0; I + 1 < Quads.size(); ++I)
	{
		const auto& Q = Quads[I];
		for (auto P : {Q.Position.Min, Q.Position.Max, Q.Sides.Min, Q.Sides.Max})
		{
			P = (P + FVector2f(1, 1)) * 32.f - FVector2f(4, 0);
			EXPECT_GE(P.x - .5f * P.y, 1.999f);
			EXPECT_LE(P.x - .5f * P.y, 14.001f);
			if (Q.Color == 0xff0000ffu) EXPECT_NEAR(std::abs(P.y - 12.f), 2.f, .001f);
		}
	}
}

TEST(FMonaHeadlessTests, LayersSortWithinEachWidgetPaintPhase)
{
	using namespace Durin;
	struct MLayer final : MLeafWidget
	{
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			FMonaDrawElement::MakeBox(Out, 7, {Bounds}, 0x800000ff);
			FMonaDrawElement::MakeBox(Out, -2, {Bounds}, 0x80ff0000);
		}
	};
	const FVector2f Size{32, 32};
	auto Stack = MNew<MOverlay>({});
	auto Front = MNew<MBox>({.Size = Size, .Color = 0x8000ff00});
	ASSERT_TRUE(Stack->AddSlot({.Content = std::make_shared<MLayer>(), .Placement = 0}));
	ASSERT_TRUE(Stack->AddSlot({.Content = Front, .Placement = 1}));
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface(Size, 1));
	ASSERT_TRUE(Root.SetContent(Stack));
	auto Live = Mona::FMonaElementBatcher::AddElements(*Root.Update(), Size, Size);
	const auto& Quads = Live.BatchData.GetQuads();
	ASSERT_EQ(Quads.size(), 3u);
	EXPECT_EQ(Quads[0].Color, 0x80ff0000u);
	EXPECT_EQ(Quads[1].Color, 0x800000ffu);
	EXPECT_EQ(Quads[2].Color, 0x8000ff00u);
}

TEST(FMonaHeadlessTests, PreeditReplacesTheSelectionWithoutPublishingUntilAccepted)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	int Changes = 0, Commits = 0;
	auto Field = MNew<MEditableText>({.Text = "A😀B", .OnCommit = [&](const std::string& Text, auto) {
		EXPECT_EQ(Text, "A中文B");
		++Commits;
		return true;
	}});
	Field->SetOnTextChanged([&](auto) { ++Changes; });
	ASSERT_TRUE(Root.SetSurface({240, 40}, 1) && Root.SetContent(Field));
	ASSERT_TRUE(Root.SetFocus(Field));
	Root.Update();
	Field->SetMarkedText("zhong", {5}, FTextInputRange{1, 2});
	EXPECT_EQ(Field->GetInputText(), "AzhongB");
	EXPECT_EQ(Field->GetCurrentText(), "A😀B");
	Field->SetMarkedText("中文", {1, 1});
	Root.Update();
	ASSERT_TRUE(Field->GetMarkedRange());
	EXPECT_EQ(Field->GetMarkedRange()->Length, 2u);
	EXPECT_EQ(Field->GetSelectionRange().Start, 2u);
	for (auto Key : {EKey::C, EKey::X, EKey::V})
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, Key, 0, EKeyModFlags::Control}));
	EXPECT_EQ(Field->GetInputText(), "A中文B");
	EXPECT_EQ(Changes, 0);
	const auto Bounds = Field->GetTextBounds({2});
	EXPECT_EQ(Field->GetCharacterIndex(Bounds.X, Bounds.Y), 2u);
	ASSERT_TRUE(Root.SetSurface({240, 40}, 2));
	Root.Update();
	EXPECT_NEAR(Field->GetTextBounds({2}).X, Bounds.X * 2, 1);
	Field->CancelComposition();
	EXPECT_EQ(Field->GetInputText(), "A😀B");
	EXPECT_EQ(Field->GetSelectionRange().Start, 4u);
	EXPECT_EQ(Field->GetSelectionRange().Length, 0u);
	EXPECT_EQ(Changes, 0);
	Field->SetMarkedText("zh", {2}, FTextInputRange{1, 2});
	Field->CommitText("中文");
	Field->CommitText("\b");
	Field->CommitText("\x7f");
	Field->CancelComposition();
	EXPECT_EQ(Field->GetCurrentText(), "A中文B");
	EXPECT_EQ(Changes, 1);
	EXPECT_EQ(Commits, 0);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Z, 0, EKeyModFlags::Control}));
	EXPECT_EQ(Field->GetDraft(), "A😀B");
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Y, 0, EKeyModFlags::Control}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	EXPECT_EQ(Commits, 1);
	EXPECT_EQ(Field->GetText(), "A中文B");
}

TEST(FMonaHeadlessTests, SubmittedTextSurvivesFontSessionShutdown)
{
	using namespace Durin;
	std::weak_ptr<Mona::FMonaFontContext> Lifetime;
	Mona::FMonaSurfaceSubmission Packet;
	const FVector2f Size{320, 80};
	{
		auto First = std::make_unique<FMonaWidgetRoot>();
		ASSERT_TRUE(First->SetSurface(Size, 1));
		ASSERT_TRUE(First->SetContent(MNew<MLabel>({.Text = "First"})));
		Packet = Mona::FMonaElementBatcher::AddElements(*First->Update(), Size, Size);
		Lifetime = Mona::FMonaFontContext::Current();
		ASSERT_FALSE(Lifetime.expired());

		FMonaHeadlessApplication Host;
		FMonaWidgetRoot Second(Host);
		First.reset();
		ASSERT_FALSE(Lifetime.expired());
		ASSERT_TRUE(Second.SetSurface(Size, 1.5f));
		ASSERT_TRUE(Second.SetContent(MNew<MLabel>({.Text = "Second"})));
		ASSERT_FALSE(Second.Update()->empty());
	}
	EXPECT_TRUE(Lifetime.expired());
	ASSERT_FALSE(Packet.BatchData.Batches.empty());
	const auto& Mask = Packet.ResourceFor(Packet.BatchData.Batches.front().Mask).Text;
	ASSERT_TRUE(Mask);
	EXPECT_TRUE(std::ranges::any_of(Mask->Pixels, [](uint8 Pixel) { return Pixel != 0; }));
}

TEST(FMonaHeadlessTests, TextLayoutKeepsVisualRunsAndGraphemesAcrossHardAndSoftBreaks)
{
	using namespace Durin;
	FMonaHeadlessApplication Host;
	Mona::FTextLayout Layout;
	const std::string Emoji = "👩‍💻";
	const std::string Text = "A中文\r\n" + Emoji + "é";
	Layout.Reflow(Text, FMonaTextStyle{});
	ASSERT_EQ(Layout.Lines.size(), 2u);
	const auto& Second = Layout.Lines[1];
	EXPECT_EQ(Layout.HitTest({0, Second.Top + 1}).Byte, Text.find(Emoji));
	const auto End = Text.size() - Second.Begin;
	EXPECT_FALSE(Second.Run->GetMeasuredWidth(1, End));
	EXPECT_FALSE(Second.Run->GetMeasuredWidth(0, Emoji.size() + 1));
	const auto EmojiWidth = Second.Run->GetMeasuredWidth(0, Emoji.size());
	const auto AccentWidth = Second.Run->GetMeasuredWidth(Emoji.size(), End);
	ASSERT_TRUE(EmojiWidth && AccentWidth);
	EXPECT_NEAR(*EmojiWidth + *AccentWidth, Second.Run->Advance, .01f);
	Layout.Reflow(Text, FMonaTextStyle{}, 1);
	ASSERT_EQ(Layout.Lines.size(), 5u);
	for (const auto& Row : Layout.Lines)
	{
		auto Position = Layout.HitTest({0, Row.Top + 1});
		EXPECT_EQ(Position.Byte, Row.Begin);
		EXPECT_EQ(Layout.GetLocationAt(Position).y, Row.Top);
	}
	const auto Mixed = Mona::ShapeText("a אבג b", FMonaTextStyle{});
	ASSERT_TRUE(Mixed);
	EXPECT_GT(Mixed->Caret({4}), Mixed->Caret({6}));
	EXPECT_EQ(Mixed->HitTest(Mixed->Caret({4})).Byte, 4u);
	EXPECT_EQ(Mixed->MoveVisual({4}, false).Byte, 6u);
	EXPECT_EQ(Mixed->SelectionSpans(0, 4).size(), 2u);
	const float Right = Mixed->Caret({2, true});
	EXPECT_GT(Right, Mixed->Caret({2}));
	const auto Edge = Mixed->HitTest(Right - .1f);
	EXPECT_EQ(Edge.Byte, 2u);
	EXPECT_NEAR(Mixed->Caret(Edge), Right, .01f);
	EXPECT_EQ(Mixed->MoveVisual(Edge, false).Byte, 4u);
}

TEST(FMonaHeadlessTests, ScrolledTextInputTracksPaintAcrossDisplayScales)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	const auto Text = "A" + std::string(1200, ' ') + "W";
	auto Field = MNew<MEditableText>({.Text = Text});
	ASSERT_TRUE(Root.SetSurface({96, 40}, 1));
	ASSERT_TRUE(Root.SetContent(Field));
	ASSERT_TRUE(Root.SetFocus(Field));
	for (float Scale : {1.f, 1.5f, 2.f})
	{
		Root.SetSurface({96, 40}, Scale);
		auto Paint = Root.Update();
		const auto Origin = Field->GetTextBounds({0});
		EXPECT_LT(Origin.X, -4096 * Scale);
		EXPECT_GT(Field->GetCachedDesiredSize().x, 4096);
		const auto Tail = Tests::TextCoverage(*Paint);
		EXPECT_TRUE(std::ranges::any_of(Tail->Pixels, [](uint8 Pixel) { return Pixel != 0; }));
		const auto End = Field->GetTextBounds({Text.size()});
		EXPECT_GT(End.X, 0);
		EXPECT_LE(End.X, 96 * Scale);
		EXPECT_EQ(Field->GetCharacterIndex(End.X, End.Y), Text.size());
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Home}));
		const auto Start = Tests::TextCoverage(*Root.Update());
		EXPECT_NE(Start->Pixels, Tail->Pixels);
		const auto First = Field->GetTextBounds({0});
		EXPECT_GE(First.X, 0);
		EXPECT_EQ(Field->GetCharacterIndex(First.X, First.Y), 0u);
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::End}));
		EXPECT_EQ(Tests::TextCoverage(*Root.Update())->Pixels, Tail->Pixels);
	}
}

TEST(FMonaHeadlessTests, TallTextKeepsItsLastLineWhenClippedAndTranslated)
{
	using namespace Durin;
	FMonaHeadlessApplication Host;
	const auto Run = Mona::ShapeText(std::string(100, '\n') + "Last", FMonaTextStyle{});
	ASSERT_TRUE(Run);
	ASSERT_GT(Run->Size.y, 1024);
	FMonaWindowElementList Paint;
	auto DrawLastLine = [&](FMonaWindowElementList& Out, float Scale) {
		Out.Reset({{}, {100, 40}});
		FMonaPaintGeometry Geometry{{{}, Run->Size}, Scale};
		Geometry.Transform.Translation.y = 40 - Run->Size.y;
		FMonaDrawElement::MakeShapedText(Out, 0, Geometry, Run, EMonaDrawEffect::None, 0xffffffff);
	};
	DrawLastLine(Paint, 1.5f);
	FMonaWindowElementList Other;
	DrawLastLine(Other, 2.f);
	uint32 PreviousHeight = 0;
	for (const auto* Frame : {&Paint, &Other})
	{
		ASSERT_FALSE(Frame->empty());
		const auto Ink = Tests::TextCoverage(*Frame);
		ASSERT_TRUE(Ink);
		EXPECT_GT(Ink->Height, PreviousHeight);
		PreviousHeight = Ink->Height;
		EXPECT_TRUE(std::ranges::any_of(Ink->Pixels, [](uint8 Pixel) { return Pixel != 0; }));
	}
	const auto Packet = Mona::FMonaElementBatcher::AddElements(Paint, {100, 40}, {150, 60});
	EXPECT_FALSE(Packet.BatchData.Batches.empty());
}
