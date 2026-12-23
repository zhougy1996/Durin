#include "gtest/gtest.h"

#include "ApplicationCoreGlobals.h"
#include "DynamicRHI.h"
#include "MonaCore.h"
#include "Widgets/MonaWidgetRoot.h"

namespace
{
	class FMonaRetainedTests : public testing::Test
	{
	protected:
		static void CheckHeadless()
		{
			EXPECT_EQ(Durin::GApp, nullptr);
			EXPECT_EQ(Durin::GDynamicRHI, nullptr);
			EXPECT_EQ(Durin::Mona::GetActiveUIBackend(), nullptr);
		}

		void SetUp() override { CheckHeadless(); }
		void TearDown() override { CheckHeadless(); }
	};
}

TEST_F(FMonaRetainedTests, StaticPixelsAreValidatedAndOwnedWithoutRuntimeServices)
{
	using namespace Durin;
	std::array<uint8, 8> Bytes{1, 2, 3, 4, 5, 6, 7, 8};
	EXPECT_FALSE(FMonaImageData::Create(0, 0, {}));
	EXPECT_FALSE(FMonaImageData::Create(1, 1, Bytes));
	EXPECT_FALSE(FMonaImageData::Create(2, 2, Bytes));
	EXPECT_FALSE(FMonaImageData::Create(UINT32_MAX, UINT32_MAX, Bytes));
	const auto Image = FMonaImageData::Create(1, 2, Bytes);
	ASSERT_TRUE(Image);
	Bytes.fill(0);
	EXPECT_EQ(Image->Pixels, (std::vector<uint8>{1, 2, 3, 4, 5, 6, 7, 8}));
}

TEST_F(FMonaRetainedTests, ConstructsWidgetWithoutRuntimeServices)
{
	auto Widget = std::make_shared<Durin::MWidget>();
	EXPECT_EQ(Widget->AsWidget(), Widget);
	EXPECT_EQ(Widget->GetParent(), nullptr);
}

namespace
{
	using namespace Durin;

	class FCountingBox final : public MBox
	{
	public:
		using MBox::MBox;
		mutable int Measures = 0;
		mutable int Arrangements = 0;
		mutable int Paints = 0;
		auto Remeasure() -> void { Invalidate(EMonaDirty::MeasureLeaf); }

		auto ComputeDesiredSize() const -> FVector2f override
		{
			++Measures;
			return MBox::ComputeDesiredSize();
		}
		auto OnArrangeChildren(FMonaRect, const FArrangeChild&) const -> void override { ++Arrangements; }
		auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			++Paints;
			MBox::OnPaint(Out, Bounds, Clip);
		}
	};
}

TEST_F(FMonaRetainedTests, BoxSlotsShareMeasurementAlignmentAndClipping)
{
	FMonaWidgetRoot Root;
	auto Row = std::make_shared<MHorizontalBox>();
	auto A = std::make_shared<FCountingBox>(FVector2f{16, 8}, 1);
	auto B = std::make_shared<FCountingBox>(FVector2f{10, 10}, 2);
	auto C = std::make_shared<FCountingBox>(FVector2f{6, 6}, 3);
	EXPECT_FALSE(Row->AddChild(A, {.Padding = {-1}}));
	EXPECT_FALSE(Row->AddChild(A, {.FillWeight = 0.f}));
	EXPECT_FALSE(Row->AddChild(A, {.FillWeight = std::numeric_limits<float>::infinity()}));
	ASSERT_TRUE(Row->AddChild(A, {.Padding = {2, 1, 2, 1}, .Vertical = EMonaAlign::Center}));
	ASSERT_TRUE(Row->AddChild(B, {.FillWeight = 1.f}));
	ASSERT_TRUE(Row->AddChild(C, {.FillWeight = 3.f}));
	ASSERT_TRUE(Root.SetSurface({100, 20}, 1.5f));
	ASSERT_TRUE(Root.SetContent(Row));
	auto Paint = Root.Update();
	ASSERT_EQ(Paint->size(), 3u);
	EXPECT_EQ(Row->GetCachedDesiredSize(), FVector2f(36, 10));
	EXPECT_EQ(Paint->front().Bounds.Min, FVector2f(2, 6));
	EXPECT_EQ(Paint->at(1).Bounds.Max, FVector2f(40, 20));
	EXPECT_EQ(Root.Pick({59, 9}), B);
	EXPECT_EQ(Root.Pick({60, 9}), C);
	ASSERT_TRUE(Row->SetSlot(B, {.FillWeight = 1.f}));
	EXPECT_EQ(Root.Update(), Paint);
	ASSERT_TRUE(Row->SetSlot(B, {.Horizontal = EMonaAlign::End, .FillWeight = 1.f}));
	EXPECT_EQ(Root.Update()->at(1).Bounds.Min.x, 30);
	EXPECT_EQ(B->Measures, 1);
	ASSERT_TRUE(A->SetCollapsed(true));
	EXPECT_EQ(Root.Update()->back().Bounds.Min.x, 25);
	EXPECT_EQ(Row->GetCachedDesiredSize(), FVector2f(16, 10));
	A->SetCollapsed(false);
	Root.SetSurface({8, 20}, 1);
	ASSERT_EQ(Root.Update()->size(), 1u);
	EXPECT_EQ(Root.Update()->front().Clip.Max.x, 8);
	EXPECT_FALSE(Root.Pick({8, 9}));
	Root.SetSurface({}, 1);
	EXPECT_TRUE(Root.Update()->empty());
	ASSERT_TRUE(Row->RemoveChild(A));
	EXPECT_FALSE(Row->SetSlot(A, {}));
	auto Column = std::make_shared<MVerticalBox>();
	ASSERT_TRUE(Column->AddChild(A, {.Horizontal = EMonaAlign::Start, .FillWeight = 1.f}));
	Root.SetContent(Column);
	Root.SetSurface({40, 30}, 1);
	EXPECT_EQ(Root.Update()->front().Bounds.Max, FVector2f(16, 30));
}

TEST_F(FMonaRetainedTests, QueuedCompoundReplacementKeepsTheWinningSlot)
{
	struct FFrame : MCompoundWidget
	{
		using MCompoundWidget::ReplaceContent;
		std::function<void()> OnPress;
		auto OnInput(const FMonaInput&) -> FMonaReply override
		{
			OnPress();
			return {.bHandled = true};
		}
	};
	FMonaWidgetRoot Root;
	auto Frame = std::make_shared<FFrame>();
	auto Other = std::make_shared<MPanel>();
	auto Busy = std::make_shared<MBox>(FVector2f{10, 10}, 1);
	auto Child = std::make_shared<MBox>(FVector2f{10, 10}, 2);
	Other->AddChild(Busy);
	Root.SetSurface({40, 30}, 1);
	Root.SetContent(Frame);
	Frame->OnPress = [&] {
		ASSERT_TRUE(Frame->ReplaceContent(Child, {.Padding = {1, 2, 3, 4}, .Horizontal = EMonaAlign::End}));
		ASSERT_TRUE(Frame->ReplaceContent(Busy, {.Padding = {9}}));
		EXPECT_FALSE(Child->GetParent());
	};
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {1, 1}}));
	ASSERT_EQ(Child->GetParent(), Frame);
	EXPECT_EQ(Busy->GetParent(), Other);
	EXPECT_EQ(Root.Update()->front().Bounds.Min, FVector2f(27, 2));
	EXPECT_EQ(Frame->GetCachedDesiredSize(), FVector2f(14, 16));
	Child->SetCollapsed(true);
	EXPECT_TRUE(Root.Update()->empty());
	EXPECT_EQ(Frame->GetCachedDesiredSize(), FVector2f(0, 0));
}

TEST_F(FMonaRetainedTests, RejectsCyclesAndMultipleOwnersBeforeChangingEitherTree)
{
	FMonaWidgetRoot A, B;
	auto Parent = std::make_shared<MPanel>();
	auto Child = std::make_shared<MPanel>();
	auto Other = std::make_shared<MPanel>();
	ASSERT_TRUE(Parent->AddChild(Child));
	EXPECT_FALSE(Child->AddChild(Parent));
	EXPECT_FALSE(Parent->AddChild(Child));
	EXPECT_FALSE(Parent->AddChild(Parent));
	ASSERT_TRUE(A.SetContent(Parent));
	ASSERT_TRUE(B.SetContent(Other));
	EXPECT_FALSE(Other->AddChild(Parent));
	EXPECT_FALSE(B.SetContent(Parent));
	EXPECT_FALSE(B.SetContent(Child));
	EXPECT_FALSE(A.SetContent(Other));
	EXPECT_EQ(Child->GetParent(), Parent);
	auto Snapshot = A.Update();
	EXPECT_TRUE(A.SetContent(Parent));
	EXPECT_EQ(A.Update(), Snapshot);
	ASSERT_TRUE(A.SetContent(nullptr));
	ASSERT_TRUE(B.SetContent(Parent));
	EXPECT_EQ(Child->GetParent(), Parent);
	std::weak_ptr<MPanel> Old = Parent;
	Parent.reset();
	ASSERT_TRUE(B.SetContent(nullptr));
	EXPECT_TRUE(Old.expired());
	EXPECT_EQ(Child->GetParent(), nullptr);
	EXPECT_TRUE(Other->AddChild(Child));
}

TEST_F(FMonaRetainedTests, NestedClipAndPickingShareLogicalEdges)
{
	FMonaWidgetRoot Root;
	auto Stack = std::make_shared<MVerticalBox>();
	auto First = std::make_shared<MBox>(FVector2f{60, 25}, 1);
	auto Second = std::make_shared<MBox>(FVector2f{40, 25}, 2);
	auto Nested = std::make_shared<MPanel>();
	ASSERT_TRUE(Nested->AddChild(Second));
	ASSERT_TRUE(Stack->AddChild(First));
	ASSERT_TRUE(Stack->AddChild(Nested));
	ASSERT_TRUE(Root.SetContent(Stack));
	ASSERT_TRUE(Root.SetSurface({100, 40}, 2));
	auto List = Root.Update();
	ASSERT_EQ(List->size(), 2u);
	EXPECT_EQ(Stack->GetCachedDesiredSize(), FVector2f(60, 50));
	EXPECT_EQ(List->at(1).Bounds.Max, FVector2f(100, 50));
	EXPECT_EQ(List->at(1).Clip.Min, FVector2f(0, 25));
	EXPECT_EQ(List->at(1).Clip.Max, FVector2f(100, 40));
	EXPECT_EQ(Root.Pick({0, 49}), First);
	EXPECT_EQ(Root.Pick({0, 50}), Second);
	EXPECT_FALSE(Root.Pick({0, 80}));
	EXPECT_FALSE(Root.Pick({200, 1}));
	ASSERT_TRUE(First->SetCollapsed(true));
	EXPECT_EQ(Root.Pick({0, 0}), Second);
	EXPECT_EQ(Stack->GetCachedDesiredSize(), FVector2f(40, 25));
	EXPECT_EQ(Root.Update()->size(), 1u);
	EXPECT_FALSE(Root.SetSurface({1, 1}, 0));
	ASSERT_TRUE(Root.SetSurface({}, 1));
	EXPECT_TRUE(Root.Update()->empty());
	EXPECT_FALSE(Root.Pick({0, 0}));
}

TEST_F(FMonaRetainedTests, UnchangedLeafSizeReusesArrangementAndTreeEditsDiscardPendingWork)
{
	FMonaWidgetRoot Root;
	auto Stack = std::make_shared<MVerticalBox>();
	auto A = std::make_shared<FCountingBox>(FVector2f{30, 20}, 1);
	auto B = std::make_shared<FCountingBox>(FVector2f{30, 20}, 2);
	Stack->AddChild(A);
	Stack->AddChild(B);
	Root.SetContent(Stack);
	Root.SetSurface({30, 40}, 1);
	Root.Update();
	A->Remeasure();
	A->Remeasure();
	Root.Update();
	EXPECT_EQ(A->Measures, 2);
	EXPECT_EQ(B->Measures, 1);
	EXPECT_EQ(A->Arrangements, 1);
	EXPECT_EQ(A->Paints, 2);
	A->Remeasure();
	ASSERT_TRUE(Stack->RemoveChild(A));
	A.reset();
	EXPECT_EQ(Root.Pick({5, 5}), B);
	B->Remeasure();
	Root.SetContent(nullptr);
	EXPECT_TRUE(Root.Update()->empty());
}

TEST_F(FMonaRetainedTests, IdleAndPaintOnlyChangesReuseLayout)
{
	FMonaWidgetRoot Root, Other;
	auto Box = std::make_shared<FCountingBox>(FVector2f{30, 20}, 1);
	auto Stack = std::make_shared<MVerticalBox>();
	ASSERT_TRUE(Stack->AddChild(Box));
	ASSERT_TRUE(Root.SetContent(Stack));
	ASSERT_TRUE(Root.SetSurface({80, 80}, 1));
	auto First = Root.Update();
	auto Independent = Other.Update();
	ASSERT_EQ(First->size(), 1u);
	Box->SetSize({30, 20});
	Box->SetColor(1);
	for (int Frame = 0; Frame < 120; ++Frame) EXPECT_EQ(Root.Update(), First);
	EXPECT_EQ(Box->Measures, 1);
	EXPECT_EQ(Box->Arrangements, 1);
	EXPECT_EQ(Box->Paints, 1);
	Box->SetColor(2);
	Box->SetColor(3);
	EXPECT_EQ(Root.GetSnapshot(), First);
	EXPECT_EQ(Root.Update()->at(0).Color, 3u);
	EXPECT_EQ(First->at(0).Color, 1u);
	EXPECT_EQ(Box->Measures, 1);
	EXPECT_EQ(Box->Arrangements, 1);
	EXPECT_EQ(Box->Paints, 2);
	Box->SetSize({30, 40});
	EXPECT_EQ(Root.Pick({10, 30}), Box);
	EXPECT_EQ(Root.Update()->at(0).Bounds.Max.y, 40);
	EXPECT_EQ(Box->Measures, 2);
	EXPECT_EQ(Box->Arrangements, 2);
	EXPECT_EQ(Box->Paints, 3);
	EXPECT_TRUE(Root.SetSurface({80, 80}, 2));
	EXPECT_EQ(Root.Pick({10, 60}), Box);
	EXPECT_EQ(Box->Measures, 3);
	EXPECT_EQ(Other.Update(), Independent);
}

namespace
{
	enum class EEditEvent { Begin, Preview, Commit, Cancel, Unchanged };

	class FDragBox final : public MBox
	{
	public:
		FDragBox() : MBox({40, 40}, 1) {}
		std::vector<EEditEvent> Trace;
		std::function<void()> OnBegin;
		std::function<void()> OnMove;
		std::function<void()> OnCancel;
		float Value = 5;

		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::Down && !Original)
			{
				Original = Value;
				Trace.push_back(EEditEvent::Begin);
				if (OnBegin) OnBegin();
				return {.bHandled = true, .bFocus = true, .bCapture = true};
			}
			if (!Original) return {};
			if (Event.Type == EMonaInput::Move)
			{
				Value = Event.Position.x;
				Trace.push_back(EEditEvent::Preview);
				if (OnMove) OnMove();
				return {.bHandled = true};
			}
			if (Event.Type == EMonaInput::Up)
			{
				Trace.push_back(Value == *Original ? EEditEvent::Unchanged : EEditEvent::Commit);
				Original.reset();
				return {.bHandled = true};
			}
			if (Event.Type == EMonaInput::CaptureLost || Event.Type == EMonaInput::FocusLost
				|| (Event.Type == EMonaInput::KeyDown && Event.Key == EKey::Escape))
			{
				Value = *Original;
				Original.reset();
				Trace.push_back(EEditEvent::Cancel);
				if (OnCancel) OnCancel();
				return {.bHandled = true, .bRelease = true};
			}
			return {};
		}

	private:
		std::optional<float> Original;
	};

	class FBubblePanel final : public MPanel
	{
	public:
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			return {.bHandled = Event.Type == EMonaInput::Move};
		}
	};
}

TEST_F(FMonaRetainedTests, DisabledBranchesOccludeAndLoseOwnershipWithoutRemeasure)
{
	struct FTarget : MBox
	{
		FTarget() : MBox({40, 40}, 1) {}
		int Presses = 0, Losses = 0;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::CaptureLost) ++Losses;
			if (Event.Type != EMonaInput::Down) return {};
			++Presses;
			return {.bHandled = true, .bFocus = true, .bCapture = true};
		}
	};
	FMonaWidgetRoot Root;
	auto Layers = std::make_shared<MPanel>();
	auto Back = std::make_shared<FTarget>();
	auto Front = std::make_shared<MPanel>();
	auto Child = std::make_shared<FTarget>();
	auto Counter = std::make_shared<FCountingBox>(FVector2f{10, 10}, 1);
	Layers->AddChild(Counter);
	Layers->AddChild(Back);
	Layers->AddChild(Front);
	Front->AddChild(Child);
	Root.SetSurface({40, 40}, 1);
	Root.SetContent(Layers);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {4, 4}}));
	EXPECT_TRUE(Child->HasCapture() && Child->HasFocus());
	EXPECT_TRUE(Front->HasFocusWithin());
	EXPECT_FALSE(Front->HasFocus());
	EXPECT_EQ(Root.GetFocusCause(), EMonaFocusCause::Pointer);
	Front->SetEnabled(false);
	EXPECT_FALSE(Child->IsEffectivelyEnabled());
	EXPECT_TRUE(Child->IsEnabled());
	EXPECT_FALSE(Child->IsHovered());
	EXPECT_FALSE(Front->HasFocusWithin());
	EXPECT_FALSE(Root.SetFocus(Child));
	EXPECT_EQ(Child->Losses, 1);
	EXPECT_EQ(Root.Pick({4, 4}), Child);
	Root.Dispatch({EMonaInput::Down, {4, 4}});
	EXPECT_EQ(Back->Presses, 0);
	EXPECT_EQ(Child->Presses, 1);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
	EXPECT_EQ(Root.GetFocus(), Back);
	Child->SetEnabled(false);
	Front->SetEnabled(true);
	EXPECT_FALSE(Child->IsEffectivelyEnabled());
	Child->SetEnabled(true);
	const auto Snapshot = Root.Update();
	EXPECT_TRUE(Child->IsHovered());
	EXPECT_FALSE(Child->HasCapture());
	EXPECT_EQ(Root.GetFocus(), Back);
	Child->SetEnabled(true);
	EXPECT_EQ(Root.Update(), Snapshot);
	EXPECT_EQ(Counter->Measures, 1);
	EXPECT_EQ(Counter->Arrangements, 1);
}

TEST_F(FMonaRetainedTests, HoverTracksClippedPathsAndCaptureIndependently)
{
	struct FStack : MVerticalBox
	{
		int Changes = 0;
		auto OnHoverChanged(bool) -> void override { ++Changes; }
	};
	FMonaWidgetRoot Root;
	auto Stack = std::make_shared<FStack>();
	auto First = std::make_shared<FDragBox>();
	auto Second = std::make_shared<FDragBox>();
	Stack->AddChild(First);
	Stack->AddChild(Second);
	Root.SetSurface({40, 80}, 1);
	Root.SetContent(Stack);
	Root.Update();
	EXPECT_FALSE(Stack->IsHovered());
	Root.Dispatch({EMonaInput::Move, {10, 60}});
	EXPECT_TRUE(Second->IsHovered());
	Root.SetSurface({40, 80}, 2);
	const auto Snapshot = Root.Update();
	EXPECT_TRUE(First->IsHovered());
	EXPECT_FALSE(Second->IsHovered());
	Root.Dispatch({EMonaInput::Move, {11, 60}});
	EXPECT_EQ(Root.Update(), Snapshot);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {11, 60}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {12, 100}}));
	EXPECT_FALSE(First->IsHovered() || Second->IsHovered());
	EXPECT_TRUE(Stack->IsHovered());
	EXPECT_EQ(Stack->Changes, 1);
	Root.PointerLeave();
	EXPECT_FALSE(Stack->IsHovered());
	EXPECT_TRUE(First->HasCapture());
	Root.Dispatch({EMonaInput::Move, {12, 60}});
	EXPECT_TRUE(First->IsHovered());
	Root.LoseCapture();
	Root.LoseCapture();
	EXPECT_TRUE(First->HasFocus());
	EXPECT_FALSE(First->HasCapture());
	EXPECT_EQ(std::ranges::count(First->Trace, EEditEvent::Cancel), 1);
	First->SetCollapsed(true);
	Root.Update();
	EXPECT_FALSE(First->IsHovered());
	EXPECT_TRUE(Second->IsHovered());
	Root.CancelInteraction();
	Root.Update();
	EXPECT_FALSE(Second->IsHovered());
	EXPECT_EQ(Stack->Changes, 4);
}

TEST_F(FMonaRetainedTests, TopmostCapturesOutsideBoundsAndCommitsOnce)
{
	using enum EEditEvent;
	FMonaWidgetRoot Root;
	auto Overlay = std::make_shared<FBubblePanel>();
	auto Bottom = std::make_shared<FDragBox>();
	auto Top = std::make_shared<FDragBox>();
	ASSERT_TRUE(Overlay->AddChild(Bottom));
	ASSERT_TRUE(Overlay->AddChild(Top));
	ASSERT_TRUE(Root.SetSurface({40, 40}, 2));
	ASSERT_TRUE(Root.SetContent(Overlay));
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Move}));
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Down}));
	EXPECT_EQ(Root.GetCapture(), Top);
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Move, {20, 0}}));
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Move, {120, 0}}));
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Up, {120, 0}}));
	EXPECT_EQ(Top->Value, 60);
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_EQ(Root.GetFocus(), Top);
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Down}));
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Up}));
	EXPECT_TRUE(Bottom->Trace.empty());
	EXPECT_EQ(Top->Trace, (std::vector{Begin, Preview, Preview, Commit, Begin, Unchanged}));
}

TEST_F(FMonaRetainedTests, CancellationIsTerminalEvenDuringRemovalAndShutdown)
{
	using enum EEditEvent;
	FMonaWidgetRoot Other;
	auto Independent = std::make_shared<FDragBox>();
	ASSERT_TRUE(Other.SetSurface({10, 10}, 1));
	ASSERT_TRUE(Other.SetContent(Independent));
	ASSERT_TRUE(Other.Dispatch({EMonaInput::Down}));

	enum class EStop { Escape, Lost, Remove, Collapse, Shutdown, Replace };
	for (auto Stop : {EStop::Escape, EStop::Lost, EStop::Remove, EStop::Collapse, EStop::Shutdown, EStop::Replace})
	{
		SCOPED_TRACE(static_cast<int>(Stop));
		auto Box = std::make_shared<FDragBox>();
		auto Parent = std::make_shared<MPanel>();
		auto Tree = std::make_shared<MPanel>();
		auto Root = std::make_unique<FMonaWidgetRoot>();
		ASSERT_TRUE(Parent->AddChild(Box));
		ASSERT_TRUE(Tree->AddChild(Parent));
		ASSERT_TRUE(Root->SetSurface({40, 40}, 1));
		ASSERT_TRUE(Root->SetContent(Tree));
		ASSERT_TRUE(Root->Dispatch({EMonaInput::Down}));
		if (Stop == EStop::Remove)
		{
			Box->OnMove = [&] {
				EXPECT_TRUE(Tree->RemoveChild(Parent));
				EXPECT_EQ(Parent->GetParent(), Tree);
			};
			Box->OnCancel = [&] { Tree->RemoveChild(Parent); };
		}
		ASSERT_TRUE(Root->Dispatch({EMonaInput::Move, {20, 0}}));
		switch (Stop)
		{
		case EStop::Escape: EXPECT_TRUE(Root->Dispatch({EMonaInput::KeyDown, {}, EKey::Escape})); break;
		case EStop::Lost: Root->CancelInteraction(); break;
		case EStop::Remove: EXPECT_FALSE(Parent->GetParent()); break;
		case EStop::Collapse: EXPECT_TRUE(Parent->SetCollapsed(true)); break;
		case EStop::Shutdown: Root.reset(); break;
		case EStop::Replace: EXPECT_TRUE(Root->SetContent(nullptr)); break;
		}
		if (Root)
		{
			EXPECT_FALSE(Root->GetCapture());
			EXPECT_EQ(Root->GetFocus(), Stop == EStop::Escape ? Box : nullptr);
			EXPECT_FALSE(Root->Dispatch({EMonaInput::Up}));
			Root->CancelInteraction();
		}
		EXPECT_EQ(Box->Value, 5);
		EXPECT_EQ(Box->Trace, (std::vector{Begin, Preview, Cancel}));
		EXPECT_EQ(Other.GetFocus(), Independent);
		EXPECT_EQ(Other.GetCapture(), Independent);
	}
}

TEST_F(FMonaRetainedTests, LossCallbackCannotStealIncomingRootOrChild)
{
	struct FSlot final : MCompoundWidget
	{
		using MCompoundWidget::ReplaceContent;
	};
	for (bool bReplaceRoot : {false, true})
	{
		FMonaWidgetRoot Root, Other;
		auto Slot = std::make_shared<FSlot>();
		auto Drag = std::make_shared<FDragBox>();
		auto Incoming = std::make_shared<MBox>(FVector2f{10, 10}, 1);
		ASSERT_TRUE(Slot->ReplaceContent(Drag));
		ASSERT_TRUE(Root.SetContent(Slot));
		ASSERT_TRUE(Root.SetSurface({20, 20}, 1));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Down}));
		Drag->OnCancel = [&] { EXPECT_FALSE(Other.SetContent(Incoming)); };
		if (bReplaceRoot) EXPECT_TRUE(Root.SetContent(Incoming));
		else EXPECT_TRUE(Slot->ReplaceContent(Incoming));
		EXPECT_EQ(Root.Pick({1, 1}), Incoming);
		EXPECT_EQ(Drag->Trace, (std::vector{EEditEvent::Begin, EEditEvent::Cancel}));
		EXPECT_FALSE(Root.GetFocus());
		EXPECT_FALSE(Root.GetCapture());
	}
}

TEST_F(FMonaRetainedTests, RemovedRequesterDoesNotTakeFocus)
{
	struct FRemoveOnDown final : MWidget
	{
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type != EMonaInput::Down) return {};
			std::static_pointer_cast<MPanel>(GetParent())->RemoveChild(AsWidget());
			return {.bHandled = true, .bFocus = true, .bCapture = true};
		}
	};

	FMonaWidgetRoot Root;
	auto Overlay = std::make_shared<MPanel>();
	auto First = std::make_shared<FDragBox>();
	ASSERT_TRUE(Overlay->AddChild(First));
	ASSERT_TRUE(Root.SetContent(Overlay));
	ASSERT_TRUE(Root.SetSurface({20, 20}, 1));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up}));
	ASSERT_TRUE(Overlay->AddChild(std::make_shared<FRemoveOnDown>()));
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Down}));
	EXPECT_EQ(Root.GetFocus(), First);
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_EQ(Root.Pick({0, 0}), First);
}

TEST_F(FMonaRetainedTests, HoverRemovalReconcilesBeforeDeliveryAndCaptureCanTransfer)
{
	struct FProbe final : MBox
	{
		FProbe() : MBox({40, 40}, 1) {}
		std::function<void()> Enter;
		int Changes = 0, Losses = 0;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnHoverChanged(bool Inside) -> void override
		{
			++Changes;
			if (Inside && Enter) Enter();
		}
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::CaptureLost)
			{
				EXPECT_FALSE(HasCapture());
				++Losses;
			}
			const bool Capture = Event.Type == EMonaInput::Down || Event.Type == EMonaInput::KeyDown;
			return {.bHandled = Capture, .bCapture = Capture};
		}
	};
	FMonaWidgetRoot Root;
	auto Layers = std::make_shared<MPanel>();
	auto A = std::make_shared<FProbe>();
	auto B = std::make_shared<FProbe>();
	auto Overlay = std::make_shared<FProbe>();
	Layers->AddChild(A);
	Layers->AddChild(B);
	Layers->AddChild(Overlay);
	Root.SetSurface({40, 40}, 1);
	Root.SetContent(Layers);
	Overlay->Enter = [&] { Layers->RemoveChild(Overlay); };
	Root.Dispatch({EMonaInput::Move, {4, 4}});
	EXPECT_EQ(Overlay->Changes, 2);
	EXPECT_FALSE(Overlay->IsHovered());
	EXPECT_TRUE(B->IsHovered());
	ASSERT_TRUE(Root.SetFocus(A));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {4, 4}}));
	ASSERT_TRUE(B->HasCapture());
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	Root.Update();
	EXPECT_EQ(B->Losses, 1);
	EXPECT_TRUE(A->HasCapture());
	EXPECT_FALSE(B->IsHovered());
	EXPECT_TRUE(Layers->IsHovered());
	Root.LoseCapture();
	Root.Update();
	EXPECT_TRUE(B->IsHovered());
	EXPECT_EQ(A->Losses, 1);
}

TEST_F(FMonaRetainedTests, FocusRoutesCharactersIndependentlyAndRevalidatesTransfers)
{
	struct FField final : MBox
	{
		FField() : MBox({60, 24}, 1) {}
		using MWidget::RequestFocus;
		std::vector<FMonaInput> Events;
		std::function<void()> Lost;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			Events.push_back(Event);
			if (Event.Type == EMonaInput::FocusLost && Lost) Lost();
			return {.bHandled = true, .bFocus = Event.Type == EMonaInput::Down};
		}
	};
	FMonaWidgetRoot Root, Other;
	auto Stack = std::make_shared<MVerticalBox>();
	auto A = std::make_shared<FField>();
	auto B = std::make_shared<FField>();
	Stack->AddChild(A);
	Stack->AddChild(B);
	ASSERT_TRUE(Root.SetSurface({120, 80}, 1));
	ASSERT_TRUE(Root.SetContent(Stack));
	ASSERT_FALSE(Other.SetFocus(A));
	ASSERT_TRUE(Root.SetFocus(A));
	EXPECT_EQ(A->Events.back().Type, EMonaInput::FocusReceived);
	const auto Clean = Root.Update();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::A, 0, EKeyModFlags::Control, true}));
	EXPECT_TRUE(A->Events.back().Has(EKeyModFlags::Control));
	EXPECT_TRUE(A->Events.back().bRepeat);
	for (uint32 Code : {0x4e2du, 0x1f680u})
	{
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = Code}));
		EXPECT_EQ(A->Events.back().Codepoint, Code);
		EXPECT_FALSE(Other.Dispatch({.Type = EMonaInput::Character, .Codepoint = Code}));
	}
	EXPECT_FALSE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 0xd800}));
	EXPECT_FALSE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 0x110000}));
	EXPECT_EQ(A->Events.size(), 4u);
	EXPECT_EQ(Root.Update(), Clean);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {4, 28}}));
	EXPECT_EQ(A->Events.back().FocusCause, EMonaFocusCause::Pointer);
	EXPECT_EQ(Root.GetFocus(), B);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab, 0, EKeyModFlags::Shift}));
	EXPECT_EQ(A->Events.back().FocusCause, EMonaFocusCause::Navigation);
	// B -> C -> B supersedes the first pending receipt for B.
	auto C = std::make_shared<FField>();
	Stack->AddChild(C);
	B->Events.clear();
	A->Lost = [&] { C->RequestFocus(); B->RequestFocus(); };
	ASSERT_TRUE(Root.SetFocus(B));
	EXPECT_EQ(std::ranges::count(B->Events, EMonaInput::FocusReceived, &FMonaInput::Type), 1);
	EXPECT_EQ(std::ranges::count(C->Events, EMonaInput::FocusReceived, &FMonaInput::Type), 0);
	ASSERT_TRUE(Root.SetFocus(A));
	A->Lost = [&] { Stack->RemoveChild(B); };
	EXPECT_FALSE(Root.SetFocus(B));
	EXPECT_FALSE(Root.GetFocus());
	EXPECT_EQ(B->Events.back().FocusCause, EMonaFocusCause::Cancel);
	EXPECT_FALSE(Root.SetFocus(B));
	ASSERT_TRUE(Stack->SetCollapsed(true));
	EXPECT_FALSE(Root.SetFocus(A));
}

TEST_F(FMonaRetainedTests, HostCancellationDuringDownInvalidatesPendingReply)
{
	FMonaWidgetRoot Root;
	auto Box = std::make_shared<FDragBox>();
	Box->OnBegin = [&] { Root.CancelInteraction(); };
	ASSERT_TRUE(Root.SetSurface({20, 20}, 1));
	ASSERT_TRUE(Root.SetContent(Box));
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Down}));
	EXPECT_FALSE(Root.GetFocus());
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_EQ(Box->Trace, (std::vector{EEditEvent::Begin, EEditEvent::Cancel}));
}
