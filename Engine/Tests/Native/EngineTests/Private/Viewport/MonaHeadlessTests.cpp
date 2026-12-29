#include "gtest/gtest.h"

#include "Application/MonaHeadlessApplication.h"
#include "Rendering/MonaDrawContext.h"
#include "Rendering/MonaElementBatcher.h"
#include "Rendering/MonaNullRenderer.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MControls.h"
#include "Widgets/MViewport.h"
#include "Widgets/MWindow.h"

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
	auto Window = std::make_shared<MWindow>();
	ASSERT_TRUE(Renderer.CreateSurfaceViewport(Window));
	EXPECT_FALSE(Renderer.GetViewportResource(*Window));

	auto View = std::make_shared<MViewport>();
	auto Source = std::make_shared<FSource>();
	View->SetDisplaySource(Source);
	ASSERT_TRUE(Root.SetContent(View));
	const FVector2f Size(80, 40);
	ASSERT_TRUE(Root.SetSurface(Size, 1));
	auto Publication = Root.Update();
	Mona::FMonaElementBatcher Batcher;
	auto Submit = [&](FVector2f Pixels) { return Batcher.AddCachedElements(Publication, Size, Pixels, &Root); };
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
	FMonaDrawContext Draw(*Paint, Rect);
	Paint->push_back({Rect, Rect, 0x80ffffff, A});
	Paint->back().LayerId = 4;
	Draw.MakeBox(0, Rect, 0x80112233);
	Paint->push_back({Rect, Rect, 0x80ffffff, B});
	Draw.MakeBox(0, Rect, 0x80445566);
	Mona::FMonaElementBatcher Batcher;
	auto First = Batcher.AddCachedElements(Paint, Size, Size);
	ASSERT_EQ(First.BatchData.GetQuads().size(), 4u);
	EXPECT_EQ(First.BatchData.GetQuads()[0].Color, 0x80112233u);
	EXPECT_EQ(First.BatchData.GetQuads()[2].Color, 0x80445566u);
	ASSERT_EQ(First.Receipts.size(), 2u);
	EXPECT_EQ(First.Receipts.front(), B->Current.Receipt);
	EXPECT_EQ(First.Receipts.back(), A->Current.Receipt);
	B.reset();
	auto Next = Batcher.AddCachedElements(Paint, Size, Size);
	ASSERT_EQ(Next.BatchData.GetQuads().size(), 3u);
	EXPECT_EQ(Next.BatchData.GetQuads()[1].Color, 0x80445566u);
	ASSERT_EQ(Next.Receipts.size(), 1u);
	EXPECT_EQ(Next.Receipts.front(), A->Current.Receipt);
	EXPECT_EQ(Next.BatchData.Batches.back().LayerId, 4);
}

TEST(FMonaHeadlessTests, InvalidGeometryDoesNotHideAdjacentLayers)
{
	using namespace Durin;
	const FVector2f Size{32, 32};
	const FMonaRect Rect{{}, Size};
	FMonaWindowElementList Paint;
	FMonaDrawContext Draw(Paint, Rect);
	Draw.MakeBox(1, Rect, 0xff0000ff);
	const auto Infinity = std::numeric_limits<float>::infinity();
	Draw.MakeLines(0, {{0, 0}, {8, 8}, {Infinity, 4}}, 0xffffffff);
	Draw.MakeLines(0, {{0, 0}, {8, 8}}, 0xffffffff, -1);
	Draw.MakeCustomVerts(0, {{0, 0}, {8, 0}, {0, 8}}, {0, 1, 2, 0, 2, 3}, 0xffffffff);
	Draw.MakeCustomVerts(0, {{0, 0}, {8, 0}, {0, 8}}, {0, 1, 2, 0}, 0xffffffff);
	Draw.MakeBox(-1, Rect, 0xff00ff00);

	const auto Frame = Mona::FMonaElementBatcher::AddElements(Paint, Size, Size);
	const auto& Quads = Frame.BatchData.GetQuads();
	ASSERT_EQ(Quads.size(), 2u);
	EXPECT_EQ(Quads.front().Color, 0xff00ff00u);
	EXPECT_EQ(Quads.back().Color, 0xff0000ffu);
}

TEST(FMonaHeadlessTests, NestedClipAndWidgetTransformMatchRebuiltGeometryAfterSkippedPublications)
{
	using namespace Durin;
	struct MDiagram final : MLeafWidget
	{
		float Limit = 22;
		auto Change(float Width) -> void { Limit = Width; Invalidate(EMonaInvalidateWidgetReason::Paint); }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			FMonaDrawContext Draw(Out, Clip);
			Draw.PushClip({{90, 90}, {120, 120}});
			Draw.MakeBox(-2, Bounds, 0xffff00ff);
			Draw.PopClip();
			Draw.PushClip({{}, {Limit, 32}});
			Draw.PushClip({{}, {12, 24}}, {{1, 0}, {.5f, 1}, {2, 0}});
			Draw.Transform.Translation = {0, 4};
			Draw.MakeLines(2, {{0, 8}, {0, 8}, {32, 8}}, 0xff0000ff, 4);
			Draw.MakeCustomVerts(-1, {{0, 0}, {32, 0}, {0, 32}}, {0, 1, 2}, 0xff00ff00);
			Draw.PopClip();
			Draw.PopClip();
			Draw.Effect = EMonaDrawEffect::DisabledEffect;
			Draw.MakeBox(3, Bounds, 0x800000ff);
		}
	};
	FMonaWidgetRoot Root;
	auto Diagram = std::make_shared<MDiagram>();
	ASSERT_TRUE(Diagram->SetRenderTransform({.Translation = {4, 0}}));
	const FVector2f Size{64, 64};
	ASSERT_TRUE(Root.SetSurface(Size, 1));
	ASSERT_TRUE(Root.SetContent(Diagram));
	Mona::FMonaElementBatcher Batcher;
	auto Old = Batcher.AddCachedElements(Root.Update(), Size, Size, &Root);
	Diagram->Change(8);
	Root.Update();
	Diagram->Change(18);
	auto Paint = Root.Update();
	auto Live = Batcher.AddCachedElements(Paint, Size, Size, &Root);
	auto Full = Mona::FMonaElementBatcher::AddElements(*Paint, Size, Size);
	const auto& Quads = Live.BatchData.GetQuads();
	ASSERT_GE(Quads.size(), 3u);
	ASSERT_EQ(Quads.size(), Full.BatchData.GetQuads().size());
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
		EXPECT_EQ(Q.Position, Full.BatchData.GetQuads()[I].Position);
		EXPECT_EQ(Q.Sides, Full.BatchData.GetQuads()[I].Sides);
		for (auto P : {Q.Position.Min, Q.Position.Max, Q.Sides.Min, Q.Sides.Max})
		{
			P = (P + FVector2f(1, 1)) * 32.f - FVector2f(4, 0);
			EXPECT_GE(P.x - .5f * P.y, 1.999f);
			EXPECT_LE(P.x - .5f * P.y, 14.001f);
			if (Q.Color == 0xff0000ffu) EXPECT_NEAR(std::abs(P.y - 12.f), 2.f, .001f);
		}
	}
}

TEST(FMonaHeadlessTests, AReusedLayerGroupCannotReorderAcrossItsSibling)
{
	using namespace Durin;
	struct MLayer final : MLeafWidget
	{
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			FMonaDrawContext Draw(Out, Clip);
			Draw.MakeBox(7, Bounds, 0x800000ff);
			Draw.MakeBox(-2, Bounds, 0x80ff0000);
		}
	};
	const FVector2f Size{32, 32};
	auto Stack = std::make_shared<MOverlay>();
	auto Front = std::make_shared<MBox>(Size, 0x8000ff00);
	ASSERT_TRUE(Stack->AddChild(std::make_shared<MLayer>(), 0));
	ASSERT_TRUE(Stack->AddChild(Front, 1));
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface(Size, 1));
	ASSERT_TRUE(Root.SetContent(Stack));
	Mona::FMonaElementBatcher Batcher;
	Batcher.AddCachedElements(Root.Update(), Size, Size, &Root);
	Front->SetColor(0x80808080);
	auto Paint = Root.Update();
	auto Live = Batcher.AddCachedElements(Paint, Size, Size, &Root);
	auto Full = Mona::FMonaElementBatcher::AddElements(*Paint, Size, Size);
	const auto& Quads = Live.BatchData.GetQuads();
	ASSERT_EQ(Quads.size(), 3u);
	ASSERT_EQ(Full.BatchData.GetQuads().size(), 3u);
	EXPECT_EQ(Quads[0].Color, 0x80ff0000u);
	EXPECT_EQ(Quads[1].Color, 0x800000ffu);
	EXPECT_EQ(Quads[2].Color, 0x80808080u);
	for (size_t I = 0; I < Quads.size(); ++I) EXPECT_EQ(Quads[I].Color, Full.BatchData.GetQuads()[I].Color);
}

TEST(FMonaHeadlessTests, PreeditReplacesTheSelectionWithoutPublishingUntilAccepted)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	int Changes = 0, Commits = 0;
	auto Field = std::make_shared<MEditableText>("A😀B", [&](const std::string& Text, auto) {
		EXPECT_EQ(Text, "A中文B");
		++Commits;
		return true;
	});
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

TEST(FMonaHeadlessTests, TextLayoutKeepsVisualRunsAndGraphemesAcrossHardAndSoftBreaks)
{
	using namespace Durin;
	Mona::FTextLayout Layout;
	const std::string Emoji = "👩‍💻";
	const std::string Text = "A中文\r\n" + Emoji + "é";
	Layout.Reflow(Text, FMonaTextStyle{}, 1);
	ASSERT_EQ(Layout.Lines.size(), 2u);
	const auto& Second = Layout.Lines[1];
	EXPECT_EQ(Layout.HitTest({0, Second.Top + 1}).Byte, Text.find(Emoji));
	EXPECT_EQ(Second.Stop(1)->Byte, Emoji.size());
	EXPECT_EQ(Second.Stop(Emoji.size() + 1)->Byte, Second.Stops.back().Byte);
	Layout.Reflow(Text, FMonaTextStyle{}, 1, 1);
	ASSERT_EQ(Layout.Lines.size(), 5u);
	for (const auto& Row : Layout.Lines)
	{
		auto Position = Layout.HitTest({0, Row.Top + 1});
		EXPECT_EQ(Position.Byte, Row.Begin);
		EXPECT_EQ(Layout.GetLocationAt(Position).y, Row.Top);
	}
	Mona::FTextLine Mixed;
	Mixed.Shape("a אבג b", FMonaTextStyle{}, 1);
	EXPECT_GT(Mixed.Caret({4}), Mixed.Caret({6}));
	EXPECT_EQ(Mixed.HitTest(Mixed.Caret({4})).Byte, 4u);
	EXPECT_EQ(Mixed.MoveVisual({4}, false).Byte, 6u);
	EXPECT_EQ(Mona::SelectionSpans(Mixed.Stops, 0, 4).size(), 2u);
	const float Right = Mixed.Caret({2, true});
	EXPECT_GT(Right, Mixed.Caret({2}));
	const auto Edge = Mixed.HitTest(Right - .1f);
	EXPECT_EQ(Edge.Byte, 2u);
	EXPECT_NEAR(Mixed.Caret(Edge), Right, .01f);
	EXPECT_EQ(Mixed.MoveVisual(Edge, false).Byte, 4u);
}
