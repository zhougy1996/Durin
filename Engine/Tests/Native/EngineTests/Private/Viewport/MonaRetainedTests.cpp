#include "Application/MonaHeadlessApplication.h"
#include "../MonaTestDrag.h"
#include "gtest/gtest.h"

#include "ApplicationCoreGlobals.h"
#include "DynamicRHI.h"
#include "MonaCore.h"
#include "Application/MonaUICommandList.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MTreeView.h"

namespace
{
	class FMonaRetainedTests : public testing::Test
	{
	protected:
		static void CheckHeadless()
		{
			EXPECT_EQ(Durin::GApp, nullptr);
			EXPECT_EQ(Durin::GDynamicRHI, nullptr);
		}

		void SetUp() override { CheckHeadless(); }
		void TearDown() override { CheckHeadless(); }
	};
}

TEST_F(FMonaRetainedTests, FocusIsPerUserAndCaptureIsPerPhysicalPointerAcrossSurfaces)
{
	using namespace Durin;
	struct MTarget final : MBox
	{
		using MBox::MBox;
		std::vector<FMonaInputId> Releases, Lost, Text;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::Down) return {.bHandled = true, .bFocus = true, .bCapture = true};
			if (Event.Type == EMonaInput::Up) Releases.push_back(Event.Id);
			if (Event.Type == EMonaInput::CaptureLost) Lost.push_back(Event.Id);
			if (Event.Type == EMonaInput::Character) Text.push_back(Event.Id);
			return {true};
		}
	};
	FMonaHeadlessApplication Manager;
	FMonaWidgetRoot A(Manager), B(Manager);
	auto Left = std::make_shared<MTarget>(FVector2f{40, 20}, 1);
	auto Right = std::make_shared<MTarget>(FVector2f{40, 20}, 2);
	ASSERT_TRUE(A.SetSurface({40, 20}, 1.25f));
	ASSERT_TRUE(B.SetSurface({40, 20}, 1.5f));
	ASSERT_TRUE(A.SetContent(Left));
	ASSERT_TRUE(B.SetContent(Right));
	const FMonaInputId Pen{1, 3, 0}, Touch{1, 3, 1}, Mouse{2, 4, 0};
	const FMonaPointerEvent Down{EMonaInput::Down, {10, 10}};
	ASSERT_TRUE(A.DispatchInput(Pen, Down));
	ASSERT_TRUE(A.DispatchInput(Touch, Down));
	ASSERT_TRUE(B.DispatchInput(Mouse, Down));
	EXPECT_EQ(Manager.FocusRoot(1), &A);
	EXPECT_EQ(Manager.FocusRoot(2), &B);
	EXPECT_EQ(Manager.GetUserFocusedWidget(1), Left);
	EXPECT_FALSE(A.GetFocus());
	EXPECT_EQ(A.GetPointerCapture(Pen), Left);
	EXPECT_EQ(A.GetPointerCapture(Touch), Left);
	ASSERT_TRUE(A.DispatchInput({1, 7}, FMonaTextEvent{'a'}));
	EXPECT_EQ(Left->Text, (std::vector<FMonaInputId>{{1, 7}}));
	ASSERT_TRUE(A.DispatchInput(Pen, FMonaPointerEvent{EMonaInput::Up, {200, 300}}));
	EXPECT_EQ(Left->Releases, std::vector{Pen});
	EXPECT_FALSE(Manager.CaptureRoot(Pen));
	EXPECT_EQ(Manager.CaptureRoot(Touch), &A);
	ASSERT_TRUE(B.DispatchInput(Touch, Down));
	EXPECT_EQ(Left->Lost, std::vector{Touch});
	EXPECT_EQ(Manager.FocusRoot(1), &B);
	EXPECT_FALSE(A.GetUserFocus(1));
	EXPECT_EQ(B.GetUserFocus(2), Right);
	EXPECT_EQ(Manager.CaptureRoot(Touch), &B);
	B.CancelInteraction();
	EXPECT_FALSE(Manager.FocusRoot(1));
	EXPECT_FALSE(Manager.FocusRoot(2));
	EXPECT_FALSE(Manager.CaptureRoot(Mouse));
	EXPECT_FALSE(Manager.CaptureRoot(Touch));
	EXPECT_EQ(Right->Lost.size(), 2u);
}

TEST_F(FMonaRetainedTests, PreviewAndPreprocessorsCanConsumeBeforeBubbleAndRedirectReplies)
{
	using namespace Durin;
	struct MTarget final : MBox
	{
		using MBox::MBox;
		int Presses = 0;
		std::function<FMonaReply()> Handle;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type != EMonaInput::Down) return {};
			++Presses;
			return Handle ? Handle() : FMonaReply{};
		}
	};
	struct MScope final : MHorizontalBox
	{
		bool Block = false;
		int Bubbles = 0;
		auto OnPreviewInput(const FMonaInput&) -> FMonaReply override { return {Block}; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type != EMonaInput::Down) return {};
			++Bubbles;
			return {true};
		}
	};
	FMonaWidgetRoot Root;
	auto Panel = std::make_shared<MScope>();
	auto A = std::make_shared<MTarget>(FVector2f{40, 20}, 1);
	auto B = std::make_shared<MTarget>(FVector2f{40, 20}, 2);
	ASSERT_TRUE(Panel->AddChild(A));
	ASSERT_TRUE(Panel->AddChild(B));
	ASSERT_TRUE(Root.SetSurface({80, 20}, 1));
	ASSERT_TRUE(Root.SetContent(Panel));
	auto& Manager = Root.GetApplication();
	int Late = 0;
	Manager.AddPreprocessor(10, [&](const FMonaInput&) { ++Late; return false; });
	const auto First = Manager.AddPreprocessor(0, [](const FMonaInput&) { return true; });
	const FMonaInput Press{EMonaInput::Down, {4, 4}};
	EXPECT_TRUE(Root.Dispatch(Press));
	EXPECT_EQ(Late, 0);
	Manager.RemovePreprocessor(First);
	Panel->Block = true;
	EXPECT_TRUE(Root.Dispatch(Press));
	EXPECT_EQ(Late, 1);
	EXPECT_EQ(A->Presses, 0);
	Panel->Block = false;
	EXPECT_TRUE(Root.Dispatch(Press));
	EXPECT_EQ(A->Presses, 1);
	EXPECT_EQ(Panel->Bubbles, 1);
	A->Handle = [&] { return FMonaReply{.bHandled = true, .FocusTarget = B, .CaptureTarget = B}; };
	EXPECT_TRUE(Root.Dispatch(Press));
	EXPECT_EQ(Root.GetFocus(), B);
	EXPECT_EQ(Root.GetCapture(), B);
	Root.LoseCapture();
	ASSERT_TRUE(Root.SetFocus(A));
	EXPECT_TRUE(Root.DispatchInput({}, FMonaNavigationEvent{EMonaNavigation::Next}));
	EXPECT_EQ(Root.GetFocus(), B);
	ASSERT_TRUE(Root.SetFocus(A));
	A->Handle = [&] {
		B->RequestFocus();
		return FMonaReply{.bHandled = true, .bFocus = true};
	};
	EXPECT_TRUE(Root.Dispatch(Press));
	EXPECT_EQ(Root.GetFocus(), B);
	A->Handle = [&] {
		EXPECT_TRUE(Panel->RemoveChild(B));
		EXPECT_TRUE(Panel->AddChild(B));
		return FMonaReply{.bHandled = true, .FocusTarget = B, .CaptureTarget = B};
	};
	EXPECT_TRUE(Root.Dispatch(Press));
	EXPECT_EQ(B->GetParent(), Panel);
	EXPECT_FALSE(Root.GetFocus());
	EXPECT_FALSE(Root.GetCapture());
	A->Handle = [&] {
		Root.CancelInteraction();
		return FMonaReply{.bHandled = true, .bFocus = true, .bCapture = true};
	};
	EXPECT_TRUE(Root.Dispatch(Press));
	EXPECT_FALSE(Root.GetFocus());
	EXPECT_FALSE(Root.GetCapture());
}

TEST_F(FMonaRetainedTests, VisibilitySeparatesAllocationPointerAccessAndFocus)
{
	using namespace Durin;
	struct MTarget final : MBox
	{
		using MBox::MBox;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::Down) return {.bHandled = true, .bFocus = true, .bCapture = true};
			return {};
		}
	};
	FMonaWidgetRoot Root;
	auto Row = std::make_shared<MHorizontalBox>();
	auto A = std::make_shared<MTarget>(FVector2f{30, 20}, 1);
	auto B = std::make_shared<MTarget>(FVector2f{20, 20}, 2);
	ASSERT_TRUE(Row->AddChild(A));
	ASSERT_TRUE(Row->AddChild(B));
	ASSERT_TRUE(Root.SetSurface({90, 20}, 1));
	ASSERT_TRUE(Root.SetContent(Row));
	Row->SetVisibility(EMonaVisibility::SelfHitTestInvisible);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {4, 4}}));
	ASSERT_EQ(Root.GetFocus(), A);
	ASSERT_EQ(Root.GetCapture(), A);
	Row->SetVisibility(EMonaVisibility::HitTestInvisible);
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_EQ(Root.GetFocus(), A);
	EXPECT_FALSE(Root.Pick({4, 4}));
	Row->SetVisibility(EMonaVisibility::Visible);
	A->SetVisibility(EMonaVisibility::Hidden);
	EXPECT_FALSE(Root.GetFocus());
	ASSERT_EQ(Root.Update()->size(), 1u);
	EXPECT_EQ(Root.Pick({35, 4}), B);
	EXPECT_NE(Root.Pick({4, 4}), A);
	A->SetVisibility(EMonaVisibility::Collapsed);
	EXPECT_EQ(Root.Pick({4, 4}), B);
	A->SetVisibility(EMonaVisibility::Visible);
	A->SetEnabled(false);
	EXPECT_EQ(Root.Pick({4, 4}), A);
	EXPECT_FALSE(Root.Dispatch({EMonaInput::Down, {4, 4}}));
}

TEST_F(FMonaRetainedTests, LocalReflowMatchesFullLayoutAndLeavesUnrelatedRowsAlone)
{
	using namespace Durin;
	struct MRow final : MHorizontalBox
	{
		mutable int Measures = 0, Arrangements = 0;
		auto ComputeDesiredSize() const -> FVector2f override
		{
			++Measures;
			return {300, 20};
		}
		auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override
		{
			++Arrangements;
			MHorizontalBox::OnArrangeChildren(Bounds, Arrange);
		}
	};
	FMonaWidgetRoot Root;
	auto List = std::make_shared<MVerticalBox>();
	std::vector<std::shared_ptr<MRow>> Rows;
	std::vector<std::shared_ptr<MBox>> Boxes;
	for (uint32 I = 0; I < 128; ++I)
	{
		auto Row = std::make_shared<MRow>();
		auto Box = std::make_shared<MBox>(FVector2f{60, 20}, I + 1);
		ASSERT_TRUE(Row->AddChild(Box));
		ASSERT_TRUE(Row->AddChild(std::make_shared<MBox>(FVector2f{80, 20}, I + 129)));
		ASSERT_TRUE(List->AddChild(Row));
		Rows.push_back(Row);
		Boxes.push_back(Box);
	}
	ASSERT_TRUE(Root.SetSurface({300, 2560}, 1.25f));
	ASSERT_TRUE(Root.SetContent(List));
	Root.Update();
	for (auto& Row : Rows) Row->Measures = Row->Arrangements = 0;
	Boxes[17]->SetSize({155, 20});
	EXPECT_EQ(Root.Pick(FVector2f{145, 350} * 1.25f), Boxes[17]);
	Root.Update();
	int Work = 0;
	for (auto& Row : Rows) Work += Row->Measures + Row->Arrangements;
	EXPECT_LT(Work, 10);

	uint32 Seed = 1234567;
	auto Next = [&] { Seed = Seed * 1664525u + 1013904223u; return Seed >> 8; };
	for (int Step = 0; Step < 120; ++Step)
	{
		SCOPED_TRACE(Step);
		const auto I = Next() % Rows.size();
		auto& Box = Boxes[I];
		switch (Next() % 5)
		{
		case 0: Box->SetSize({float(10 + Next() % 165), 20}); break;
		case 1: Box->SetLayoutScale(.75f + .25f * (Next() % 4)); break;
		case 2: Box->SetVisibility(static_cast<EMonaVisibility>(Next() % 5)); break;
		case 3: Box->SetRenderTransform({{1, .1f}, {-.25f, 1}, {float(Next() % 90), 0}}); break;
		default: Box->SetColor(Next()); break;
		}
		const FVector2f Point = FVector2f{float(Next() % 240), float(I * 20 + 10)} * 1.25f;
		auto Hit = Root.Pick(Point);
		auto Incremental = Root.Update();
		Root.RequestFullRebuild();
		auto Full = Root.Update();
		EXPECT_EQ(Hit, Root.Pick(Point));
		ASSERT_EQ(Incremental->size(), Full->size());
		for (size_t J = 0; J < Full->size(); ++J)
		{
			const auto& A = (*Incremental)[J];
			const auto& B = (*Full)[J];
			EXPECT_EQ(A.Bounds, B.Bounds);
			EXPECT_EQ(A.Clip, B.Clip);
			EXPECT_EQ(A.Transform, B.Transform);
			EXPECT_EQ(A.Color, B.Color);
		}
	}
}

TEST_F(FMonaRetainedTests, ActiveTimersSkipMissedPulsesAndRetireWithTheMount)
{
	using namespace Durin;
	struct MProbe final : MSizeBox { using MWidget::RegisterActiveTimer; };
	double Now = 1;
	FMonaWidgetRoot Root([&] { return Now; });
	auto Widget = std::make_shared<MProbe>();
	ASSERT_TRUE(Root.SetSurface({90, 30}, 1));
	ASSERT_TRUE(Root.SetContent(Widget));
	Root.Update();
	EXPECT_FALSE(Root.GetWakeSchedule(Now).NeedsUpdate());
	int Calls = 0;
	float Delta = 0;
	auto Timer = Widget->RegisterActiveTimer(.5, [&](double Time, float Elapsed) {
		++Calls;
		EXPECT_EQ(Time, Now);
		Delta = Elapsed;
		Root.Update();
		return EMonaActiveTimerReturn::Continue;
	});
	EXPECT_TRUE(Timer.IsActive());
	EXPECT_EQ(Root.GetWakeSchedule(Now).Deadline, 1.5);
	Now = 1.49;
	Root.Update();
	EXPECT_EQ(Calls, 0);
	Now = 1.5;
	EXPECT_TRUE(Root.GetWakeSchedule(Now).Has(EMonaWakeReason::Timer));
	Root.PumpActiveTimers(Now);
	EXPECT_EQ(Calls, 1);
	Root.Update();
	EXPECT_EQ(Calls, 1);
	EXPECT_EQ(Delta, .5f);
	Now = 3.75;
	Root.Update();
	EXPECT_EQ(Calls, 2);
	EXPECT_EQ(Delta, 2.25f);
	EXPECT_EQ(Root.GetWakeSchedule(Now).Deadline, 4.);
	Widget->SetVisibility(EMonaVisibility::Hidden);
	Now = 4.25;
	Root.Update();
	EXPECT_FALSE(Root.GetWakeSchedule(Now).Deadline);
	EXPECT_EQ(Calls, 2);
	Widget->SetVisibility(EMonaVisibility::Visible);
	Root.Update();
	EXPECT_EQ(Calls, 3);
	ASSERT_TRUE(Root.SetContent(nullptr));
	EXPECT_FALSE(Timer.IsActive());
	ASSERT_TRUE(Root.SetContent(Widget));
	Now = 5.;
	Root.Update();
	EXPECT_EQ(Calls, 3);
	EXPECT_FALSE(Root.GetWakeSchedule(Now).Deadline);
}

TEST_F(FMonaRetainedTests, ZeroPeriodRunsOncePerUpdateAndCanReplaceAndCancelTimers)
{
	using namespace Durin;
	struct MProbe final : MSizeBox { using MWidget::RegisterActiveTimer; };
	FMonaWidgetRoot Root;
	auto Widget = std::make_shared<MProbe>();
	ASSERT_TRUE(Root.SetSurface({90, 30}, 1));
	ASSERT_TRUE(Root.SetContent(Widget));
	int Calls = 0;
	FMonaActiveTimerHandle First, Other;
	First = Widget->RegisterActiveTimer(0, [&](double Now, float) {
		++Calls;
		First.Cancel();
		Other.Cancel();
		Root.ScheduleOnce(*Widget, Now, [&](double) { ++Calls; });
		return EMonaActiveTimerReturn::Continue;
	});
	Other = Widget->RegisterActiveTimer(0, [&](double, float) {
		ADD_FAILURE();
		return EMonaActiveTimerReturn::Continue;
	});
	Root.PumpActiveTimers(Root.GetCurrentTime());
	EXPECT_EQ(Calls, 0);
	Root.Update();
	EXPECT_EQ(Calls, 1);
	EXPECT_FALSE(First.IsActive());
	EXPECT_FALSE(Other.IsActive());
	Root.Update();
	Root.Update();
	EXPECT_EQ(Calls, 2);
}

TEST_F(FMonaRetainedTests, WindowScheduleMergesDeadlinesAndDistinguishesDiscreteWork)
{
	using namespace Durin;
	FMonaWidgetRoot A, B;
	auto One = std::make_shared<MSizeBox>();
	auto Two = std::make_shared<MSizeBox>();
	for (auto* Root : {&A, &B}) ASSERT_TRUE(Root->SetSurface({90, 30}, 1));
	ASSERT_TRUE(A.SetContent(One));
	ASSERT_TRUE(B.SetContent(Two));
	A.Update();
	B.Update();
	int Calls = 0;
	A.ScheduleOnce(*One, 8, [&](double) { ++Calls; });
	B.ScheduleOnce(*Two, 4, [&](double) { ++Calls; });
	auto Work = A.GetWakeSchedule(3);
	Work.Merge(B.GetWakeSchedule(3));
	EXPECT_EQ(Work.LimitWait(3, 10), 1.);
	EXPECT_EQ(Work.LimitWait(3, .01), .01);
	B.SetWindowVisible(false);
	B.Update(0, 5);
	EXPECT_EQ(Calls, 0);
	EXPECT_FALSE(B.GetWakeSchedule(5).Deadline);
	B.SetWindowVisible(true);
	B.Update(0, 5);
	EXPECT_EQ(Calls, 1);
	EXPECT_FALSE(B.GetWakeSchedule(5).NeedsUpdate());
	B.Dispatch({EMonaInput::Move, {1, 1}});
	EXPECT_TRUE(B.GetWakeSchedule(5).Has(EMonaWakeReason::Input));
	B.Update();
	B.SetSurface({90, 30}, 2);
	EXPECT_TRUE(B.GetWakeSchedule(5).Has(EMonaWakeReason::Geometry));
	FMonaAttributeSignal Changed;
	Two->SetEnabled(TAttribute<bool>::CreateSignaled(Changed, [] { return true; }));
	B.Update();
	EXPECT_FALSE(B.GetWakeSchedule(5).NeedsUpdate());
	Changed.Notify();
	EXPECT_TRUE(B.GetWakeSchedule(5).Has(EMonaWakeReason::Signal));
	Two->SetEnabled(TAttribute<bool>::CreateLambda([] { return true; }));
	EXPECT_TRUE(B.GetWakeSchedule(5).Has(EMonaWakeReason::Sample));
}

TEST_F(FMonaRetainedTests, BoundStateReusesUnchangedPaintAndLiteralAssignmentReplacesTheGetter)
{
	using namespace Durin;
	bool Enabled = true;
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({200, 100}, 1));
	auto Widget = std::make_shared<MBox>(FVector2f{32, 20}, 1);
	Widget->SetEnabled(TAttribute<bool>::CreateLambda([&] { return Enabled; }));
	ASSERT_TRUE(Root.SetContent(Widget));
	const auto Initial = Root.Update();
	EXPECT_EQ(Root.Update(), Initial);
	Enabled = false;
	Root.Update();
	EXPECT_FALSE(Widget->IsEnabled());
	Widget->SetEnabled(false);
	Enabled = true;
	Root.Update();
	EXPECT_FALSE(Widget->IsEnabled());
}

TEST_F(FMonaRetainedTests, VisibilityPrerequisitesRestoreTheSameSnapshotBeforeContent)
{
	using namespace Durin;
	struct MProbe final : MSizeBox
	{
		TMonaAttribute<int> Model, Caption;
		TMonaAttribute<bool> Hidden;

		auto GetAttributeDescriptor() const -> const FMonaAttributeDescriptor& override
		{
			using F = FMonaAttributeDescriptor;
			static const F Descriptor(MSizeBox::GetAttributeDescriptor(), {
				F::Member<&MProbe::Caption>({"Caption", "Hidden"}),
				F::Member<&MProbe::Hidden>({.Name = "Hidden", .Prerequisite = "Model", .AffectsVisibility = true,
					.OnChanged = [](MWidget& Owner) {
						auto& Probe = static_cast<MProbe&>(Owner);
						Probe.SetCollapsed(Probe.Hidden.Get());
					}}),
				F::Member<&MProbe::Model>({"Model"})
			});
			return Descriptor;
		}
	};

	auto Probe = std::make_shared<MProbe>();
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({120, 40}, 1));
	ASSERT_TRUE(Root.SetContent(Probe));
	int Reads = 0, Captions = 0, Model = -1;
	FMonaAttributeSignal Changed;
	Probe->Caption.Assign(*Probe, TAttribute<int>::CreateLambda([&] {
		++Captions;
		return Probe->Model.Get();
	}));
	Probe->Hidden.Assign(*Probe, TAttribute<bool>::CreateLambda([&] { return Probe->Model.Get() < 0; }));
	Probe->Model.Assign(*Probe, TAttribute<int>::CreateSignaled(Changed, [&] {
		++Reads;
		return Model;
	}));
	Root.Update();
	EXPECT_TRUE(Probe->IsCollapsed());
	EXPECT_EQ(Captions, 0);
	Model = 8;
	Changed.Notify();
	Model = 9;
	Changed.Notify();
	Root.Update();
	EXPECT_FALSE(Probe->IsCollapsed());
	EXPECT_EQ(Probe->Caption.Get(), 9);
	EXPECT_EQ(Captions, 1);
	Root.Update();
	EXPECT_EQ(Reads, 2);
}

TEST_F(FMonaRetainedTests, InvalidPrerequisitesIdentifyTheBrokenDependency)
{
	using namespace Durin;
	const FMonaAttributeDescriptor Cycle{{"First", "Second"}, {"Second", "First"}};
	EXPECT_NE(Cycle.GetError().find("First"), std::string::npos);
	const FMonaAttributeDescriptor Missing{{"Child", "Absent"}};
	EXPECT_NE(Missing.GetError().find("Absent"), std::string::npos);
}

TEST_F(FMonaRetainedTests, GetterCannotOverwriteItsReplacementOrAChangedMount)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({120, 40}, 1));
	auto Widget = std::make_shared<MSizeBox>();
	ASSERT_TRUE(Root.SetContent(Widget));
	Widget->SetEnabled(TAttribute<bool>::CreateLambda([&] {
		Widget->SetEnabled(true);
		return false;
	}));
	Root.Update();
	EXPECT_TRUE(Widget->IsEnabled());
	Widget->SetEnabled(TAttribute<bool>::CreateLambda([&] {
		EXPECT_TRUE(Root.SetContent(nullptr));
		EXPECT_TRUE(Root.SetContent(Widget));
		return false;
	}));
	Root.Update();
	EXPECT_TRUE(Widget->IsEnabled());
	auto Model = std::make_shared<bool>(true);
	Widget->SetEnabled(TAttribute<bool>::CreateWeak(std::weak_ptr(Model), [](bool Value) { return Value; }, false));
	Root.Update();
	EXPECT_TRUE(Widget->IsEnabled());
	Model.reset();
	Root.Update();
	EXPECT_FALSE(Widget->IsEnabled());
}

TEST_F(FMonaRetainedTests, SignaledSubscribersRememberHiddenChangesAndNotificationsDuringRead)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({120, 40}, 1));
	auto Parent = std::make_shared<MSizeBox>();
	auto Child = std::make_shared<MSizeBox>();
	ASSERT_TRUE(Parent->SetContent(Child));
	ASSERT_TRUE(Root.SetContent(Parent));
	FMonaAttributeSignal Signal;
	int Samples = 0;
	bool Enabled = true;
	Child->SetEnabled(TAttribute<bool>::CreateSignaled(Signal, [&] {
		if (++Samples == 1) Signal.Notify();
		return Enabled;
	}));
	Root.Update();
	Root.Update();
	EXPECT_EQ(Samples, 2);
	Parent->SetCollapsed(true);
	Enabled = false;
	Signal.Notify();
	Root.Update();
	EXPECT_TRUE(Child->IsEnabled());
	Parent->SetCollapsed(false);
	Root.Update();
	EXPECT_FALSE(Child->IsEnabled());
	Child->SetEnabled(false);
	Enabled = true;
	Signal.Notify();
	Root.Update();
	EXPECT_FALSE(Child->IsEnabled());
}

TEST_F(FMonaRetainedTests, BindingsFollowVisibleParentsAndCanRestoreTheirOwnVisibility)
{
	using namespace Durin;
	bool Hidden = true;
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({200, 100}, 1));
	auto Parent = std::make_shared<MSizeBox>();
	auto Child = std::make_shared<MBox>(FVector2f{32, 20}, 1);
	Child->SetCollapsed(TAttribute<bool>::CreateLambda([&] { return Hidden; }));
	ASSERT_TRUE(Parent->SetContent(Child));
	ASSERT_TRUE(Root.SetContent(Parent));
	Root.Update();
	EXPECT_TRUE(Child->IsCollapsed());
	Parent->SetCollapsed(true);
	Hidden = false;
	Root.Update();
	EXPECT_TRUE(Child->IsCollapsed());
	Parent->SetCollapsed(false);
	Root.Update();
	EXPECT_FALSE(Child->IsCollapsed());
	ASSERT_TRUE(Parent->SetContent(nullptr));
	Hidden = true;
	Root.Update();
	EXPECT_FALSE(Child->IsCollapsed());
	ASSERT_TRUE(Parent->SetContent(Child));
	Root.Update();
	EXPECT_TRUE(Child->IsCollapsed());
}

TEST_F(FMonaRetainedTests, LateParentBindingControlsChildEvaluationInTheSameUpdate)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({200, 100}, 1));
	auto Parent = std::make_shared<MSizeBox>();
	auto Child = std::make_shared<MBox>(FVector2f{32, 20}, 1);
	bool Hidden = true;
	Child->SetEnabled(TAttribute<bool>::CreateLambda([] { return false; }));
	ASSERT_TRUE(Parent->SetContent(Child));
	ASSERT_TRUE(Root.SetContent(Parent));
	Parent->SetCollapsed(TAttribute<bool>::CreateLambda([&] { return Hidden; }));
	Root.Update();
	EXPECT_TRUE(Child->IsEnabled());
	Hidden = false;
	Root.Update();
	EXPECT_FALSE(Child->IsEnabled());
}

TEST_F(FMonaRetainedTests, AttributeChangesCanRetireBoundChildrenDuringEvaluation)
{
	using namespace Durin;
	struct MHost final : MSizeBox
	{
		TMonaAttribute<bool, EMonaInvalidateWidgetReason::None> Remove;
	};
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({200, 100}, 1));
	auto Host = std::make_shared<MHost>();
	auto Child = std::make_shared<MBox>(FVector2f{32, 20}, 1);
	Child->SetEnabled(TAttribute<bool>::CreateLambda([] { return false; }));
	ASSERT_TRUE(Host->SetContent(Child));
	Host->Remove.Assign(*Host, TAttribute<bool>::CreateLambda([] { return true; }),
		[Box = Host.get()](bool) { Box->SetContent(nullptr); });
	ASSERT_TRUE(Root.SetContent(Host));
	Root.Update();
	EXPECT_FALSE(Child->IsMounted());
	EXPECT_TRUE(Child->IsEnabled());
}

TEST_F(FMonaRetainedTests, ToolTipTargetsFollowPhysicalHitsWithoutEnablingDisabledInput)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	Root.SetSurface({200, 100}, 2);
	auto Parent = std::make_shared<MSizeBox>();
	auto Child = std::make_shared<MBox>(FVector2f{32, 20}, 1);
	Parent->SetToolTipText("Parent");
	Child->SetEnabled(false);
	ASSERT_TRUE(Parent->SetContent(Child));
	ASSERT_TRUE(Root.SetContent(Parent));
	Root.Update();
	const FMonaInput Move{EMonaInput::Move, {100, 80}};
	Root.Dispatch(Move);
	ASSERT_TRUE(Root.GetToolTipTarget());
	EXPECT_EQ(Root.GetToolTipTarget()->Position, FVector2f(50, 40));
	EXPECT_EQ(Root.GetToolTipTarget()->Widget, Parent);
	const auto Paint = Root.Update();
	Child->SetToolTipText("Unavailable", "Ctrl+S");
	EXPECT_EQ(Root.Update(), Paint);
	ASSERT_TRUE(Root.GetToolTipTarget());
	EXPECT_EQ(Root.GetToolTipTarget()->Widget, Child);
	EXPECT_FALSE(Child->IsHovered());
	EXPECT_EQ(Child->GetToolTip()->Shortcut, "Ctrl+S");
	Child->SetToolTipText("  ");
	Root.Update();
	ASSERT_TRUE(Root.GetToolTipTarget());
	EXPECT_EQ(Root.GetToolTipTarget()->Widget, Parent);
	Root.Dispatch({EMonaInput::Down, Move.Position});
	Root.Dispatch(Move);
	EXPECT_FALSE(Root.GetToolTipTarget());
	Root.Dispatch({EMonaInput::Up, Move.Position});
	Root.Dispatch(Move);
	ASSERT_TRUE(Root.GetToolTipTarget());
	Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape});
	EXPECT_FALSE(Root.GetToolTipTarget());
	Root.Dispatch(Move);
	ASSERT_TRUE(Root.GetToolTipTarget());
	Root.PointerLeave();
	EXPECT_FALSE(Root.GetToolTipTarget());
	Root.Dispatch(Move);
	Root.CancelInteraction();
	EXPECT_FALSE(Root.GetToolTipTarget());
	Root.Dispatch(Move);
	ASSERT_TRUE(Root.SetContent(nullptr));
	EXPECT_FALSE(Root.GetToolTipTarget());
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

namespace
{
	using namespace Durin;

	class FMeasureLeaf final : public MBox
	{
	public:
		using MBox::MBox;
		auto Remeasure() -> void { Invalidate(EMonaInvalidateWidgetReason::MeasureLeaf); }
	};

	struct FTestDrag final : FMonaDragDropOperation
	{
		std::vector<EMonaDropResult> Results;
		bool bHandled = false;
		FMonaListItemId Item;
		auto OnDragged(const FMonaInput&, bool Handled) -> void override { bHandled = Handled; }
		auto OnDrop(EMonaDropResult Result, const FMonaInput&) -> void override { Results.push_back(Result); }
		auto OnPaint(FMonaWindowElementList& Out, FVector2f Position, FMonaRect Clip) const -> void override
		{
			Out.push_back({{Position, Position + FVector2f{2, 2}}, Clip, 0xff123456});
		}
	};

	struct FDragSource final : MBox
	{
		FDragSource() : MBox({40, 20}, 1) {}
		std::shared_ptr<FTestDrag> Operation;
		int Lost = 0, Releases = 0;
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::Down) return {.bHandled = true, .bDetectDrag = true};
			if (Event.Type == EMonaInput::DragDetected)
			{
				Operation = std::make_shared<FTestDrag>();
				return {.bHandled = true, .DragDrop = Operation};
			}
			if (Event.Type == EMonaInput::CaptureLost) ++Lost;
			if (Event.Type == EMonaInput::Up) ++Releases;
			return {true};
		}
	};

	struct FDropTarget final : MCompoundWidget
	{
		using MCompoundWidget::ReplaceContent;
		int Enters = 0, Leaves = 0, Overs = 0, Drops = 0;
		bool bAccept = true;
		std::function<void()> DropAction;
		auto OnDragEnter(const FMonaDragDropEvent& Event) -> void override
		{
			EXPECT_TRUE(Event.GetOperationAs<FTestDrag>());
			++Enters;
		}
		auto OnDragLeave(const FMonaDragDropEvent&) -> void override { ++Leaves; }
		std::optional<FVector2f> LocalOver, LocalDrop;
		auto OnDragOver(const FMonaDragDropEvent& Event) -> bool override
		{
			LocalOver = Event.Pointer.GetLocalPosition();
			++Overs;
			return bAccept;
		}
		auto OnDrop(const FMonaDragDropEvent& Event) -> bool override
		{
			LocalDrop = Event.Pointer.GetLocalPosition();
			++Drops;
			if (DropAction) DropAction();
			return bAccept;
		}
	};
}

TEST_F(FMonaRetainedTests, RealizingRowsPreservesSiblingGeometryDuringTheSameLayoutPass)
{
	struct FList final : MListView
	{
		FList() : MListView(20.f, [](int32, std::shared_ptr<MWidget>) {
			return std::make_shared<MBox>(FVector2f{20, 20}, 1);
		}) {}
		auto UpdateChildrenAfterLayout() -> void override
		{
			EXPECT_TRUE(GetArrangedGeometry().IsArranged());
			MListView::UpdateChildrenAfterLayout();
		}
	};
	FMonaWidgetRoot Root;
	auto Row = std::make_shared<MHorizontalBox>();
	auto Left = std::make_shared<FList>();
	auto Right = std::make_shared<FList>();
	ASSERT_TRUE(Left->RefreshItems(8));
	ASSERT_TRUE(Right->RefreshItems(8));
	ASSERT_TRUE(Row->AddChild(Left, FMonaBoxSize::Fill()));
	ASSERT_TRUE(Row->AddChild(Right, FMonaBoxSize::Fill()));
	ASSERT_TRUE(Root.SetSurface({120, 40}, 1));
	ASSERT_TRUE(Root.SetContent(Row));
	Root.Update();
	EXPECT_TRUE(Left->GetVisibleRow(1));
	EXPECT_TRUE(Right->GetVisibleRow(1));
	EXPECT_EQ(Right->GetArrangedGeometry().Bounds.Min, FVector2f(60, 0));
}

TEST_F(FMonaRetainedTests, DecorativeViewportTextPassesThroughBothHitPaths)
{
	struct MDecoration final : MBox
	{
		MDecoration() : MBox({100, 100}, 1) {}
		auto IsSelfHitTestVisible() const -> bool override { return false; }
	};
	FMonaWidgetRoot Root;
	auto Panel = std::make_shared<MOverlay>();
	auto Viewport = std::make_shared<MBox>(FVector2f{100, 100}, 1);
	ASSERT_TRUE(Panel->AddChild(Viewport));
	ASSERT_TRUE(Root.SetSurface({100, 100}, 1));
	ASSERT_TRUE(Root.SetContent(Panel));
	for (int Count : {1, 40})
	{
		for (int I = 0; I < Count; ++I) ASSERT_TRUE(Panel->AddChild(std::make_shared<MDecoration>(), 1));
		Root.Update();
		EXPECT_EQ(Root.Pick({5, 5}), Viewport);
	}
}

TEST_F(FMonaRetainedTests, HitGridPreservesClipStackingAndEligiblePathsAcrossRearrangement)
{
	struct FGrid final : MPanel
	{
		auto OnArrangeChildren(FMonaRect, const FArrangeChild& Arrange) const -> void override
		{
			for (size_t I = 0; I < GetChildren().size(); ++I)
			{
				const FVector2f Start{float(I % 8) * 64, float(I / 8) * 64};
				Arrange(*GetChildren()[I], {Start, Start + FVector2f{72, 72}});
			}
		}
	};
	FMonaWidgetRoot Root;
	auto Grid = std::make_shared<FGrid>();
	std::vector<std::shared_ptr<MBox>> Boxes;
	for (int I = 0; I < 48; ++I)
	{
		Boxes.push_back(std::make_shared<MBox>(FVector2f{72, 72}, 1));
		ASSERT_TRUE(Grid->AddChild(Boxes.back()));
	}
	ASSERT_TRUE(Root.SetSurface({500, 370}, 2));
	ASSERT_TRUE(Root.SetContent(Grid));
	EXPECT_EQ(Root.Pick({255, 255}), Boxes[9]);
	EXPECT_EQ(Root.Pick({256, 256}), Boxes[18]);
	EXPECT_EQ(Root.Pick({999, 739}), Boxes[47]);
	EXPECT_FALSE(Root.Pick({1000, 739}));
	Boxes[18]->SetEnabled(false);
	auto Path = Root.GetBubblePath({256, 256});
	ASSERT_EQ(Path.size(), 1u);
	EXPECT_EQ(Path.front().Widget, Grid);
	EXPECT_EQ(Root.Pick({256, 256}), Boxes[18]);
	Boxes[18]->SetCollapsed(true);
	EXPECT_EQ(Root.Pick({256, 256}), Boxes[17]);
	ASSERT_TRUE(Root.SetSurface({100, 100}, 1));
	EXPECT_FALSE(Root.Pick({128, 128}));
	EXPECT_EQ(Root.Pick({99, 99}), Boxes[9]);
}

TEST_F(FMonaRetainedTests, GeometryFollowsClippedPathsAndSurvivesInvalidationDuringBubble)
{
	struct FHost final : MPanel
	{
		std::optional<FVector2f> Local;
		auto OnArrangeChildren(FMonaRect, const FArrangeChild& Arrange) const -> void override
		{
			Arrange(*GetChildren()[0], {{-8, 4}, {32, 28}});
			Arrange(*GetChildren()[1], {{32, 0}, {40, 20}});
		}
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type != EMonaInput::Move) return {};
			Local = Event.GetLocalPosition();
			return {true};
		}
	};
	struct FLeaf final : MBox
	{
		FLeaf() : MBox({40, 24}, 1) {}
		std::optional<FVector2f> Local;
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			Local = Event.GetLocalPosition();
			if (Event.Type == EMonaInput::Move) Invalidate(EMonaInvalidateWidgetReason::Layout);
			return {.bHandled = Event.Type == EMonaInput::Down, .bCapture = Event.Type == EMonaInput::Down};
		}
	};
	FMonaWidgetRoot Root;
	auto Host = std::make_shared<FHost>();
	auto Leaf = std::make_shared<FLeaf>();
	auto Sibling = std::make_shared<FLeaf>();
	ASSERT_TRUE(Host->AddChild(Leaf));
	ASSERT_TRUE(Host->AddChild(Sibling));
	ASSERT_TRUE(Root.SetContent(Host));
	ASSERT_TRUE(Root.SetSurface({40, 20}, 2));
	EXPECT_EQ(Root.Pick({0, 8}), Leaf);
	EXPECT_EQ(Root.Pick({64, 8}), Sibling);
	EXPECT_FALSE(Root.Pick({-1, 8}));
	const auto Geometry = Leaf->GetArrangedGeometry();
	EXPECT_EQ(Geometry.GetLocalSize(), FVector2f(40, 24));
	EXPECT_EQ(Geometry.Clip.Min, FVector2f(0, 4));
	EXPECT_EQ(Geometry.Clip.Max, FVector2f(32, 20));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {6, 12}}));
	ASSERT_TRUE(Leaf->Local);
	EXPECT_EQ(*Leaf->Local, FVector2f(11, 2));
	EXPECT_EQ(Geometry.SurfaceToPixels(Geometry.LocalToSurface(*Leaf->Local)), FVector2f(6, 12));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {96, 60}}));
	EXPECT_EQ(Leaf->Local, FVector2f(56, 26));
	EXPECT_EQ(Host->Local, FVector2f(48, 30));
	Root.LoseCapture();
	Leaf->SetCollapsed(true);
	EXPECT_EQ(Root.Pick({64, 8}), Sibling);
	EXPECT_FALSE(Leaf->GetArrangedGeometry().IsArranged());
	EXPECT_TRUE(Sibling->GetArrangedGeometry().IsArranged());
}

TEST_F(FMonaRetainedTests, WidgetTickFollowsMountedBranchAndDoesNotRunDuringLayout)
{
	struct FCounter final : MBox
	{
		using MBox::MBox;
		int Frames = 0;
		auto CanTick() const -> bool override { return true; }
		auto Tick(const FMonaGeometry&, double, float) -> void override { SetColor(++Frames); }
	};
	FMonaWidgetRoot Root, Other;
	auto Branch = std::make_shared<MVerticalBox>();
	auto Counter = std::make_shared<FCounter>(FVector2f{20, 20}, 0);
	ASSERT_TRUE(Branch->AddChild(Counter));
	ASSERT_TRUE(Root.SetSurface({40, 40}, 1));
	ASSERT_TRUE(Root.SetContent(Branch));
	Root.TickWidgets();
	const auto First = Root.Update();
	ASSERT_EQ(First->size(), 1u);
	EXPECT_EQ(First->front().Color, 1u);
	Root.RequestFullRebuild();
	Root.Update();
	Branch->SetVisibility(EMonaVisibility::Hidden);
	Root.TickWidgets();
	EXPECT_EQ(Counter->Frames, 1);
	Branch->SetCollapsed(true);
	Root.TickWidgets();
	EXPECT_EQ(Counter->Frames, 1);
	ASSERT_TRUE(Root.SetContent(nullptr));
	ASSERT_TRUE(Other.SetContent(Branch));
	Branch->SetCollapsed(false);
	Root.TickWidgets();
	EXPECT_EQ(Counter->Frames, 1);
	Other.TickWidgets();
	EXPECT_EQ(Counter->Frames, 2);
}

TEST_F(FMonaRetainedTests, RemountRevokesPendingWorkEvenOnTheSameSurface)
{
	using namespace Durin;
	struct FProbe final : MPanel
	{
		using MWidget::RequestWidgetUpdate;
		std::function<void()> Advance;
		int Updates = 0;
		int Ticks = 0;
		auto CanTick() const -> bool override { return true; }
		auto Tick(const FMonaGeometry&, double, float) -> void override
		{
			++Ticks;
			if (Advance) Advance();
		}
		auto OnWidgetUpdate() -> void override { ++Updates; }
	};
	FMonaWidgetRoot Root;
	auto Parent = std::make_shared<FProbe>();
	auto Child = std::make_shared<FProbe>();
	ASSERT_TRUE(Parent->AddChild(Child));
	ASSERT_TRUE(Root.SetContent(Parent));
	Parent->Advance = [&] {
		ASSERT_TRUE(Parent->RemoveChild(Child));
		ASSERT_TRUE(Parent->AddChild(Child));
	};
	Child->RequestWidgetUpdate();
	EXPECT_TRUE(Root.GetWakeSchedule(0).Has(EMonaWakeReason::Request));
	Root.TickWidgets();
	Root.Update();
	EXPECT_EQ(Child->Ticks, 0);
	EXPECT_EQ(Child->Updates, 0);
	Parent->Advance = {};
	Child->RequestWidgetUpdate();
	EXPECT_TRUE(Root.GetWakeSchedule(0).Has(EMonaWakeReason::Request));
	Root.TickWidgets();
	Root.Update();
	EXPECT_EQ(Child->Ticks, 1);
	EXPECT_EQ(Child->Updates, 1);
}

#if !DURIN_BUILD_SHIPPING
TEST_F(FMonaRetainedTests, InspectionTracksLiveOwnershipWithoutKeepingWidgetsAlive)
{
	using namespace Durin;
	struct FProbe final : MBox
	{
		FProbe() : MBox({30, 20}, 42) {}
		using MWidget::RequestWidgetUpdate;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::Down) return {.bHandled = true, .bFocus = true, .bCapture = true};
			return {};
		}
	};
	FMonaWidgetRoot Root, Other;
	auto Parent = std::make_shared<MPanel>();
	auto Child = std::make_shared<FProbe>();
	Child->SetName(FName("Probe"));
	ASSERT_TRUE(Parent->AddChild(Child));
	ASSERT_TRUE(Root.SetSurface({30, 20}, 2));
	ASSERT_TRUE(Root.SetContent(Parent));
	const auto Before = Root.Update();
	ASSERT_FALSE(Before->empty());
	Root.EnableTracing(true);
	Other.EnableTracing(true);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {4, 4}}));
	const auto Path = Root.Inspect({4, 4});
	ASSERT_EQ(Path.size(), 2u);
	EXPECT_TRUE(Path.front().Captured);
	EXPECT_TRUE(Path.front().Focused);
	EXPECT_EQ(Path.back().Geometry.Clip, (FMonaRect{{0, 0}, {30, 20}}));
	const auto& Identity = Path.front().Widget;
	EXPECT_EQ(Identity.Name, Child->GetName());
	EXPECT_FALSE(Identity.CreatedAt.empty());
	EXPECT_FALSE(Identity.Type.empty());
	Child->RequestWidgetUpdate();
	Child->SetCollapsed(true);
	Root.Update();
	const auto Trace = Root.TakeTrace();
	for (auto Cause : {EMonaTraceEvent::Wake, EMonaTraceEvent::StructuralChange})
		EXPECT_TRUE(std::ranges::any_of(Trace, [&](const auto& Entry) {
			return Entry.Event == Cause && Entry.Widget.Id == Identity.Id;
		}));
	EXPECT_TRUE(Other.TakeTrace().empty());
	Child->SetCollapsed(false);
	Root.Update();
	Root.EnableTracing(false);
	Root.RequestFullRebuild();
	const auto After = Root.Update();
	ASSERT_EQ(After->size(), Before->size());
	EXPECT_EQ(After->front().Bounds, Before->front().Bounds);
	EXPECT_EQ(After->front().Color, Before->front().Color);
	EXPECT_TRUE(Root.TakeTrace().empty());
	std::weak_ptr<MWidget> Lifetime = Child;
	ASSERT_TRUE(Root.SetContent(nullptr));
	Parent.reset();
	Child.reset();
	EXPECT_TRUE(Lifetime.expired());
}
#endif

TEST_F(FMonaRetainedTests, WidgetTickCanReplaceContentWithoutTickingRetiredChildren)
{
	struct FTickPanel final : MPanel
	{
		std::function<void()> Advance;
		auto CanTick() const -> bool override { return true; }
		auto Tick(const FMonaGeometry&, double, float) -> void override { Advance(); }
	};
	FMonaWidgetRoot Root;
	auto Parent = std::make_shared<FTickPanel>();
	auto Child = std::make_shared<FTickPanel>();
	auto Next = std::make_shared<FTickPanel>();
	int Frames = 0;
	Parent->Advance = [&] {
		ASSERT_TRUE(Root.SetContent(Next));
		Root.TickWidgets();
	};
	Child->Advance = [] { ADD_FAILURE(); };
	Next->Advance = [&] { ++Frames; };
	ASSERT_TRUE(Parent->AddChild(Child));
	ASSERT_TRUE(Root.SetContent(Parent));
	Root.TickWidgets();
	EXPECT_EQ(Frames, 0);
	Root.TickWidgets();
	EXPECT_EQ(Frames, 1);
}

TEST_F(FMonaRetainedTests, VolatilePaintTracksVisibilityAndPreservesChildContent)
{
	struct FPulse final : MPanel
	{
		using MWidget::SetVolatilePaint;
		int Samples = 0;
		auto UpdateVolatilePaint(double Time) -> bool override
		{
			++Samples;
			return true;
		}
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			Out.push_back({Bounds, Clip, uint32(Samples)});
		}
	};
	auto Pulse = std::make_shared<FPulse>();
	auto Label = std::make_shared<MBox>(FVector2f{20, 20}, 0xff123456);
	ASSERT_TRUE(Pulse->AddChild(Label));
	FMonaWidgetRoot Root;
	Root.SetSurface({80, 40}, 1);
	Root.SetContent(Pulse);
	Root.Update();
	Pulse->SetVolatilePaint(true);
	for (int I = 1; I <= 3; ++I)
	{
		const auto Frame = Root.Update(0, I);
		ASSERT_EQ(Frame->size(), 2u);
		EXPECT_EQ(Frame->front().Color, uint32(I));
		EXPECT_EQ(Frame->back().Color, 0xff123456u);
	}
	Pulse->SetCollapsed(true);
	EXPECT_TRUE(Root.Update()->empty());
	Root.Update();
	EXPECT_EQ(Pulse->Samples, 3);
	Pulse->SetCollapsed(false);
	EXPECT_EQ(Root.Update()->front().Color, 4u);
	Root.SetContent(nullptr);
	Root.Update();
	EXPECT_EQ(Pulse->Samples, 4);
	Root.SetContent(Pulse);
	EXPECT_EQ(Root.Update()->front().Color, 5u);
	Pulse->SetVolatilePaint(false);
	const auto Static = Root.Update();
	EXPECT_EQ(Root.Update(), Static);
	EXPECT_EQ(Pulse->Samples, 5);
}

TEST_F(FMonaRetainedTests, RecycledRowsSubscribeOnlyForTheirCurrentItem)
{
	struct FRow final : MWidget
	{
		using MWidget::SetVolatilePaint;
		int Samples = 0;
		auto UpdateVolatilePaint(double) -> bool override { ++Samples; return true; }
	};
	auto List = std::make_shared<MListView>(20.f, [](int32 Index, std::shared_ptr<MWidget> Recycled) {
		auto Row = Recycled ? std::static_pointer_cast<FRow>(Recycled) : std::make_shared<FRow>();
		Row->SetVolatilePaint(Index % 2 == 0);
		return Row;
	});
	ASSERT_TRUE(List->RefreshItems(3));
	FMonaWidgetRoot Root;
	Root.SetSurface({100, 20}, 1);
	Root.SetContent(List);
	Root.Update();
	auto First = std::static_pointer_cast<FRow>(List->GetVisibleRow(0));
	ASSERT_TRUE(First);
	EXPECT_EQ(First->Samples, 1);
	ASSERT_TRUE(List->ScrollBy(20));
	const auto Idle = Root.Update();
	EXPECT_EQ(List->GetVisibleRow(1), First);
	EXPECT_EQ(Root.Update(), Idle);
	EXPECT_EQ(First->Samples, 1);
	ASSERT_TRUE(List->ScrollBy(20));
	Root.Update();
	EXPECT_EQ(List->GetVisibleRow(2), First);
	EXPECT_EQ(First->Samples, 2);
}

TEST_F(FMonaRetainedTests, TransferredDragCanLoseItsHostBeforeTheFirstDestinationSample)
{
	Durin::Tests::FMonaTestDrag Gesture;
	auto& Root = Gesture.Destination;
	Root.SetSurface({100, 20}, 1);
	Root.SetContent(std::make_shared<FDropTarget>());
	auto Operation = std::make_shared<FTestDrag>();
	ASSERT_TRUE(Gesture.Start(Operation, {2, 4, 1}));
	Root.CancelInteraction();
	EXPECT_FALSE(Root.IsDragDropping());
	EXPECT_EQ(Operation->Results, (std::vector{EMonaDropResult::Cancelled}));
}

TEST_F(FMonaRetainedTests, DragDecoratorFollowsPointerAndDisappearsOnCancellation)
{
	Durin::Tests::FMonaTestDrag Gesture;
	auto& Root = Gesture.Destination;
	auto Row = std::make_shared<MHorizontalBox>();
	auto Target = std::make_shared<FDropTarget>();
	auto Static = std::make_shared<MBox>(FVector2f{40, 20}, 0xff112233);
	Row->AddChild(Target, FMonaBoxSize::Fill());
	Row->AddChild(Static);
	Root.SetSurface({100, 20}, 1);
	Root.SetContent(Row);
	Root.Update();
	auto Drag = std::make_shared<FTestDrag>();
	ASSERT_TRUE(Gesture.Start(Drag));
	for (float X : {5.f, 10.f, 14.f})
	{
		Root.Dispatch({EMonaInput::Move, {X, 5}});
		auto List = Root.Update(0);
		ASSERT_EQ(List->size(), 2u);
		EXPECT_EQ(List->back().Bounds.Min, FVector2f(X, 5));
		EXPECT_EQ(List->front().Color, 0xff112233u);
		EXPECT_EQ(Root.Update(0), List);
	}
	Root.LoseCapture();
	EXPECT_FALSE(Root.IsDragDropping());
	EXPECT_EQ(Root.Update()->size(), 1u);
	EXPECT_EQ(Drag->Results, (std::vector{EMonaDropResult::Cancelled}));
}

TEST_F(FMonaRetainedTests, DragTransfersCaptureAndBubblesAcrossTheLiveHitPath)
{
	FMonaWidgetRoot Root;
	auto Row = std::make_shared<MHorizontalBox>();
	auto Source = std::make_shared<FDragSource>();
	auto Outer = std::make_shared<FDropTarget>();
	auto Child = std::make_shared<FDropTarget>();
	Child->bAccept = false;
	ASSERT_TRUE(Outer->ReplaceContent(Child));
	ASSERT_TRUE(Row->AddChild(Source));
	ASSERT_TRUE(Row->AddChild(Outer, FMonaBoxSize::Fill()));
	Root.SetSurface({100, 20}, 2);
	Root.SetContent(Row);
	EXPECT_FALSE(Root.Dispatch({EMonaInput::DragDetected, {8, 8}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {8, 8}}));
	ASSERT_EQ(Root.GetCapture(), Source);
	Root.Dispatch({EMonaInput::Move, {16, 8}});
	EXPECT_FALSE(Source->Operation);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {120, 8}}));
	ASSERT_TRUE(Root.IsDragDropping());
	ASSERT_TRUE(Source->Operation);
	EXPECT_EQ(Source->Lost, 1);
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_FALSE(Child->IsHovered());
	EXPECT_EQ(Child->Enters, 1);
	EXPECT_EQ(Outer->Enters, 1);
	EXPECT_EQ(Child->Overs, 1);
	EXPECT_EQ(Outer->Overs, 1);
	EXPECT_EQ(Outer->LocalOver, FVector2f(20, 4));
	EXPECT_TRUE(Source->Operation->bHandled);
	auto Paint = Root.Update();
	ASSERT_FALSE(Paint->empty());
	EXPECT_EQ(Paint->back().Color, 0xff123456u);
	EXPECT_EQ(Paint->back().Bounds.Min, FVector2f(60, 4));
	EXPECT_EQ(Root.Pick({120, 8}), Child);
	// A stationary pointer must be projected again when the surface scale changes.
	ASSERT_TRUE(Root.SetSurface({100, 20}, 2.5f));
	Root.Update(0.f);
	ASSERT_TRUE(Outer->LocalOver);
	EXPECT_FLOAT_EQ(Outer->LocalOver->x, 8.f);
	ASSERT_TRUE(Root.SetSurface({100, 20}, 2.f));
	Root.Update(0.f);
	Child->SetEnabled(false);
	Root.Update();
	EXPECT_EQ(Child->Leaves, 1);
	EXPECT_EQ(Outer->Leaves, 0);
	Child->SetEnabled(true);
	Root.Update();
	EXPECT_EQ(Child->Enters, 2);
	Outer->DropAction = [&] {
		EXPECT_FALSE(Root.IsDragDropping());
		Root.CancelDragDrop();
		Root.SetContent({});
	};
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {120, 8}}));
	EXPECT_EQ(Child->Drops, 1);
	EXPECT_EQ(Outer->Drops, 1);
	EXPECT_EQ(Outer->LocalDrop, FVector2f(20, 4));
	EXPECT_EQ(Child->Leaves, 2);
	EXPECT_EQ(Outer->Leaves, 1);
	EXPECT_EQ(Source->Releases, 0);
	EXPECT_EQ(Source->Operation->Results, (std::vector{EMonaDropResult::Accepted}));
	EXPECT_TRUE(Root.Update()->empty());
}

TEST_F(FMonaRetainedTests, DragRehitsAtReleaseAndBalancesCancellation)
{
	FMonaWidgetRoot Root;
	auto Row = std::make_shared<MHorizontalBox>();
	auto Source = std::make_shared<FDragSource>();
	auto Target = std::make_shared<FDropTarget>();
	Row->AddChild(Source);
	Row->AddChild(Target, FMonaBoxSize::Fill());
	Root.SetSurface({100, 20}, 1);
	Root.SetContent(Row);
	auto Begin = [&] {
		EXPECT_TRUE(Root.Dispatch({EMonaInput::Down, {2, 2}}));
		EXPECT_TRUE(Root.Dispatch({EMonaInput::Move, {60, 2}}));
		EXPECT_TRUE(Root.IsDragDropping());
		return Source->Operation;
	};
	auto First = Begin();
	Root.PointerLeave();
	EXPECT_EQ(Target->Leaves, 1);
	EXPECT_TRUE(Root.IsDragDropping());
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Up, {60, 2}}));
	EXPECT_EQ(First->Results, (std::vector{EMonaDropResult::Accepted}));
	auto Second = Begin();
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Up, {150, 2}}));
	EXPECT_EQ(Second->Results, (std::vector{EMonaDropResult::Rejected}));
	auto Covered = Begin();
	EXPECT_TRUE(Root.Dispatch({.Type = EMonaInput::Up, .Position = {60, 2}, .bPointerOccluded = true}));
	EXPECT_EQ(Covered->Results, (std::vector{EMonaDropResult::Rejected}));
	EXPECT_EQ(Target->Drops, 1);
	for (int Cause = 0; Cause != 5; ++Cause)
	{
		auto Operation = Begin();
		switch (Cause)
		{
		case 0: EXPECT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape})); break;
		case 1: Root.LoseCapture(); break;
		case 2: Root.CancelInteraction(); break;
		case 3: Root.CancelDragDrop(); break;
		case 4: Root.SetContent({}); break;
		}
		Root.CancelDragDrop();
		EXPECT_FALSE(Root.IsDragDropping());
		EXPECT_EQ(Operation->Results, (std::vector{EMonaDropResult::Cancelled}));
		EXPECT_EQ(Target->Enters, Target->Leaves);
		EXPECT_EQ(Target->Drops, 1);
	}
}

TEST_F(FMonaRetainedTests, DragAtListEdgesRehitsRecycledRowsWithoutPointerMotion)
{
	using FZone = EMonaItemDropZone;
	struct FRow final : MTableRowBase
	{
		auto OnCanAcceptDrop(const FMonaDragDropEvent& Event, FZone Proposed, FMonaListItemId) const
			-> std::optional<FZone> override
		{
			if (!Event.GetOperationAs<FTestDrag>()) return {};
			return Proposed;
		}
		auto OnAcceptDrop(const FMonaDragDropEvent& Event, FZone Zone, FMonaListItemId Item) -> bool override
		{
			Event.GetOperationAs<FTestDrag>()->Item = Item;
			return Zone == FZone::BelowItem;
		}
	};
	const FMonaListItemId Items[] = {{1}, {2}, {3}, {4}, {5}, {6}};
	auto List = std::make_shared<MListView>(20.f, FMonaListItemsSource::Create(Items),
		[](FMonaListItemId, std::shared_ptr<MWidget> Row) { return Row ? Row : std::make_shared<FRow>(); });
	auto Source = std::make_shared<FDragSource>();
	auto Panel = std::make_shared<MHorizontalBox>();
	Panel->AddChild(Source);
	Panel->AddChild(List, FMonaBoxSize::Fill());
	FMonaWidgetRoot Root;
	Root.SetSurface({140, 60}, 1);
	Root.SetContent(Panel);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {5, 5}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {70, 59}}));
	ASSERT_TRUE(Root.IsDragDropping());
	auto FirstTarget = std::dynamic_pointer_cast<FRow>(List->GetVisibleRow(2));
	ASSERT_TRUE(FirstTarget);
	EXPECT_EQ(FirstTarget->GetItemDropZone(), FZone::BelowItem);
	Root.Update(0.f);
	EXPECT_EQ(List->GetOffset(), 0.f);
	Root.Update(0.05f);
	EXPECT_NEAR(List->GetOffset(), 9.33333f, 0.001f);
	EXPECT_FALSE(FirstTarget->GetItemDropZone());
	auto NextTarget = std::dynamic_pointer_cast<FRow>(List->GetVisibleRow(3));
	ASSERT_TRUE(NextTarget);
	EXPECT_EQ(NextTarget->GetItemDropZone(), FZone::OntoItem);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {70, 30}}));
	const float Offset = List->GetOffset();
	Root.Update(0.1f);
	EXPECT_EQ(List->GetOffset(), Offset);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {70, 1}}));
	Root.Update(0.1f);
	EXPECT_EQ(List->GetOffset(), 0.f);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {70, 59}}));
	for (int I = 0; I < 5; ++I)
	{
		ASSERT_TRUE(List->RefreshItems(FMonaListItemsSource::Create(Items)));
		Root.Update(0.1f);
	}
	EXPECT_EQ(List->GetOffset(), 60.f);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {70, 59}}));
	EXPECT_EQ(Source->Operation->Item, FMonaListItemId{6});
	EXPECT_EQ(Source->Operation->Results, (std::vector{EMonaDropResult::Accepted}));
	EXPECT_EQ(List->GetSelection().GetSelectedCount(), 0);
}

TEST_F(FMonaRetainedTests, DragPayloadSurvivesRebindingTheSourceRow)
{
	struct FRow final : MTableRowBase
	{
		std::shared_ptr<FTestDrag> Operation;
		auto OnDragDetected(const FMonaInput&) -> std::shared_ptr<FMonaDragDropOperation> override
		{
			Operation = std::make_shared<FTestDrag>();
			Operation->Item = *GetItemId();
			return Operation;
		}
		auto OnCanAcceptDrop(const FMonaDragDropEvent& Event, EMonaItemDropZone Zone, FMonaListItemId Id) const
			-> std::optional<EMonaItemDropZone> override
		{
			auto Payload = Event.GetOperationAs<FTestDrag>();
			if (!Payload || Payload->Item == Id) return {};
			return Zone;
		}
		auto OnAcceptDrop(const FMonaDragDropEvent&, EMonaItemDropZone Zone, FMonaListItemId Id) -> bool override
		{
			return Zone == EMonaItemDropZone::AboveItem && Id == FMonaListItemId{2};
		}
	};
	const FMonaListItemId Items[] = {{1}, {2}};
	auto List = std::make_shared<MListView>(20.f, FMonaListItemsSource::Create(Items),
		[](FMonaListItemId, std::shared_ptr<MWidget> Row) { return Row ? Row : std::make_shared<FRow>(); });
	List->SetSelectionMode(EMonaSelectionMode::Multi);
	List->SelectAll();
	FMonaWidgetRoot Root;
	Root.SetSurface({100, 20}, 1);
	Root.SetContent(List);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {2, 2}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {7, 2}}));
	ASSERT_TRUE(Root.IsDragDropping());
	auto Source = std::dynamic_pointer_cast<FRow>(List->GetVisibleRow(0));
	ASSERT_TRUE(Source);
	auto Payload = std::move(Source->Operation);
	ASSERT_TRUE(Payload);
	ASSERT_TRUE(List->ScrollBy(20));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {7, 2}}));
	EXPECT_EQ(Source, List->GetVisibleRow(1));
	EXPECT_EQ(Payload->Results, (std::vector{EMonaDropResult::Accepted}));
	EXPECT_EQ(List->GetSelection().GetSelectedCount(), 2);
}

TEST_F(FMonaRetainedTests, TreeScrollAnchorFollowsStableIdsAndFallsBackToOffset)
{
	using FSource = FMonaTreeItemsSource;
	auto Make = [](std::vector<FSource::FItem> Items) { return FSource::Create(Items); };
	MTreeView Tree(20, Make({{{1}, {}}, {{2}, {}}, {{3}, {}}}), {});
	ASSERT_TRUE(Tree.SetScrollOffset(27.5f));
	auto Anchor = Tree.CaptureScrollAnchor();
	EXPECT_EQ(Anchor.Item.Value, 2u);
	ASSERT_TRUE(Tree.RefreshTree(Make({{{4}, {}}, {{1}, {}}, {{2}, {}}, {{3}, {}}})));
	Tree.RestoreScrollAnchor(Anchor);
	EXPECT_FLOAT_EQ(Tree.GetOffset(), 47.5f);
	ASSERT_TRUE(Tree.RefreshTree(Make({{{4}, {}}, {{1}, {}}})));
	Tree.RestoreScrollAnchor(Anchor);
	EXPECT_FLOAT_EQ(Tree.GetOffset(), 27.5f);
	ASSERT_TRUE(Tree.RefreshTree(Make({})));
	Tree.RestoreScrollAnchor(Anchor);
	EXPECT_FLOAT_EQ(Tree.GetOffset(), 0.f);
	EXPECT_EQ(Tree.CaptureScrollAnchor().Item.Value, 0u);
}

TEST_F(FMonaRetainedTests, TreeProjectsStableOrderedForestsAndPrunesHiddenSelection)
{
	using FId = FMonaListItemId;
	using FSource = FMonaTreeItemsSource;
	auto Make = [](const std::vector<FSource::FItem>& Items) { return FSource::Create(Items); };
	EXPECT_TRUE(Make({}));
	EXPECT_FALSE(Make({{{}, {}}}));
	EXPECT_FALSE(Make({{{1}, {}}, {{1}, {}}}));
	EXPECT_FALSE(Make({{{1}, {2}}}));
	EXPECT_FALSE(Make({{{1}, {2}}, {{2}, {1}}, {{3}, {}}}));
	auto Source = Make({{{4}, {2}}, {{1}, {}}, {{2}, {1}}, {{3}, {1}, false}, {{5}, {}}});
	ASSERT_TRUE(Source);
	ASSERT_EQ(Source->Find({4})->Depth, 2);
	MTreeView Tree(20.f, Source, {}), Other(20.f, Source, {});
	auto Visible = [&] {
		const auto& Items = Tree.GetItemsSource()->GetItems();
		return std::vector<FId>(Items.begin(), Items.end());
	};
	EXPECT_EQ(Visible(), (std::vector<FId>{{1}, {5}}));
	EXPECT_FALSE(static_cast<MListView&>(Tree).RefreshItems(Tree.GetItemsSource()));
	ASSERT_TRUE(Tree.SetSelectionMode(EMonaSelectionMode::Multi));
	std::vector<FId> Changes;
	Tree.SetOnExpansionChanged([&](FId Id, bool Expanded) {
		EXPECT_EQ(Tree.IsItemExpanded(Id), Expanded);
		Changes.push_back(Id);
	});
	EXPECT_TRUE(Tree.SetItemExpansion({1}, true, true));
	EXPECT_FALSE(Tree.SetItemExpansion({1}, true));
	EXPECT_FALSE(Tree.SetItemExpansion({4}, true));
	EXPECT_EQ(Changes, (std::vector<FId>{{1}, {2}}));
	EXPECT_FALSE(Other.IsItemExpanded({1}));
	EXPECT_EQ(Visible(), (std::vector<FId>{{1}, {2}, {4}, {3}, {5}}));
	EXPECT_TRUE(Tree.SelectAll());
	EXPECT_EQ(Tree.GetSelectedItems(), (std::vector<FId>{{1}, {2}, {4}, {5}}));
	EXPECT_TRUE(Tree.SetItemExpansion({1}, false));
	EXPECT_TRUE(Tree.IsItemExpanded({2}));
	EXPECT_EQ(Tree.GetSelectedItems(), (std::vector<FId>{{1}, {5}}));
	EXPECT_TRUE(Tree.SetItemExpansion({1}, true));
	EXPECT_FALSE(Tree.RefreshTree(nullptr));
	EXPECT_TRUE(Tree.RefreshTree(Make({{{5}, {}}, {{2}, {}}, {{1}, {}}, {{4}, {1}}})));
	EXPECT_FALSE(Tree.IsItemExpanded({2}));
	EXPECT_EQ(Visible(), (std::vector<FId>{{5}, {2}, {1}, {4}}));
	EXPECT_TRUE(Tree.ClearExpandedItems());
	EXPECT_EQ(Visible(), (std::vector<FId>{{5}, {2}, {1}}));

	// Selection reconciliation can replace the tree before expansion notifications run.
	ASSERT_TRUE(Tree.SetItemExpansion({1}, true));
	ASSERT_TRUE(Tree.SetSelection({4}));
	Tree.SetOnSelectionChanged([&](const auto&, EMonaSelectInfo) {
		EXPECT_TRUE(Tree.RefreshTree(Make({{{7}, {}}})));
	});
	Changes.clear();
	EXPECT_TRUE(Tree.SetItemExpansion({1}, false));
	EXPECT_TRUE(Changes.empty());
	EXPECT_EQ(Visible(), (std::vector<FId>{{7}}));
}

TEST_F(FMonaRetainedTests, TreeMovesUsePostRemovalSiblingIndicesAndRejectCycles)
{
	using FId = FMonaListItemId;
	using FZone = EMonaItemDropZone;
	const std::vector<FMonaTreeItemsSource::FItem> Nodes = {
		{{1}, {}}, {{2}, {1}}, {{3}, {1}}, {{4}, {1}}, {{5}, {2}}, {{6}, {5}, false}, {{7}, {}}, {{8}, {}}};
	auto Tree = FMonaTreeItemsSource::Create(Nodes);
	ASSERT_TRUE(Tree);
	for (auto Zone : {FZone::AboveItem, FZone::BelowItem, FZone::OntoItem})
	{
		EXPECT_FALSE(Tree->ResolveMove({1}, {6}, Zone));
		EXPECT_FALSE(Tree->ResolveMove({2}, {2}, Zone));
		EXPECT_FALSE(Tree->ResolveMove({9}, {2}, Zone));
		EXPECT_FALSE(Tree->ResolveMove({2}, {9}, Zone));
	}
	EXPECT_FALSE(Tree->ResolveMove({2}, {3}, FZone::AboveItem));
	EXPECT_FALSE(Tree->ResolveMove({3}, {2}, FZone::BelowItem));
	EXPECT_FALSE(Tree->ResolveMove({4}, {1}, FZone::OntoItem));
	auto Down = Tree->ResolveMove({2}, {4}, FZone::BelowItem);
	ASSERT_TRUE(Down);
	EXPECT_EQ(Down->Index, 2);
	auto Sorted = Tree->WithMove(*Down);
	ASSERT_TRUE(Sorted);
	EXPECT_EQ(Sorted->Find({1})->Children, (std::vector<FId>{{3}, {4}, {2}}));
	EXPECT_EQ(Tree->Find({1})->Children.front(), FId{2});
	EXPECT_FALSE(Sorted->WithMove(*Down));
	auto Up = Sorted->ResolveMove({2}, {3}, FZone::AboveItem);
	ASSERT_TRUE(Up);
	EXPECT_EQ(Up->Index, 0);
	auto Restored = Sorted->WithMove(*Up);
	ASSERT_TRUE(Restored);
	EXPECT_EQ(Restored->Find({1})->Children, Tree->Find({1})->Children);
	auto Promote = Tree->ResolveMove({2}, {7}, FZone::AboveItem);
	ASSERT_TRUE(Promote);
	EXPECT_EQ(Promote->Parent, FId{});
	EXPECT_EQ(Promote->Index, 1);
	auto Roots = Tree->WithMove(*Promote);
	ASSERT_TRUE(Roots);
	EXPECT_EQ(Roots->GetRoots()[1], FId{2});
	EXPECT_EQ(Roots->Find({6})->Depth, 2);
	EXPECT_FALSE(Roots->Find({6})->bSelectable);
	auto Append = Roots->ResolveMove({2}, {1}, FZone::OntoItem);
	ASSERT_TRUE(Append);
	EXPECT_EQ(Append->Index, 2);
	++Append->Index;
	EXPECT_FALSE(Roots->WithMove(*Append));
}

TEST_F(FMonaRetainedTests, TreeRowDragUsesReleaseZoneAndPreservesExpandedSubtrees)
{
	using FId = FMonaListItemId;
	using FZone = EMonaItemDropZone;
	const std::vector<FMonaTreeItemsSource::FItem> Nodes = {{{1}, {}}, {{2}, {1}}, {{3}, {}}, {{4}, {}}};
	auto Tree = std::make_shared<MTreeView>(20.f, FMonaTreeItemsSource::Create(Nodes),
		[](FId, std::shared_ptr<MWidget> Row) { return Row ? Row : std::make_shared<MTableRowBase>(); });
	Tree->SetSelectionMode(EMonaSelectionMode::Single);
	Tree->SetItemExpansion({1}, true);
	Tree->SetOnReparent([](const auto& Move, auto) {
		return Move.Zone == FZone::BelowItem && Move.Index == 2;
	});
	FMonaWidgetRoot Root;
	Root.SetSurface({120, 120}, 1);
	Root.SetContent(Tree);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {10, 10}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {10, 30}}));
	auto Child = std::dynamic_pointer_cast<MTableRowBase>(Tree->GetVisibleRow(FId{2}));
	ASSERT_TRUE(Child);
	EXPECT_FALSE(Child->GetItemDropZone());
	Root.Dispatch({EMonaInput::Move, {10, 61}});
	auto Target = std::dynamic_pointer_cast<MTableRowBase>(Tree->GetVisibleRow(FId{4}));
	ASSERT_TRUE(Target);
	EXPECT_EQ(Target->GetItemDropZone(), FZone::AboveItem);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {10, 79}}));
	Root.Update();
	EXPECT_TRUE(Tree->IsItemExpanded({1}));
	EXPECT_EQ(Child, Tree->GetVisibleRow(3));
	const auto& Items = Tree->GetItemsSource()->GetItems();
	EXPECT_EQ(std::vector<FId>(Items.begin(), Items.end()), (std::vector<FId>{{3}, {4}, {1}, {2}}));
}

TEST_F(FMonaRetainedTests, TreeRowDropExpandsOnlyAfterContinuousAcceptedHover)
{
	using FId = FMonaListItemId;
	using FZone = EMonaItemDropZone;
	const std::vector<FMonaTreeItemsSource::FItem> Nodes = {{{1}, {}}, {{2}, {}}, {{3}, {2}}, {{4}, {}}};
	auto Tree = std::make_shared<MTreeView>(20.f, FMonaTreeItemsSource::Create(Nodes),
		[](FId, std::shared_ptr<MWidget> Row) { return Row ? Row : std::make_shared<MTableRowBase>(); });
	ASSERT_TRUE(Tree->SetSelectionMode(EMonaSelectionMode::Single));
	int Commits = 0;
	bool Allowed = true;
	Tree->SetOnReparent([&](const auto& Move, auto Proposal) {
		++Commits;
		EXPECT_EQ(Move.Zone, FZone::OntoItem);
		EXPECT_EQ(Move.Parent, FId{2});
		EXPECT_EQ(Move.Index, 1);
		EXPECT_EQ(Proposal->Find({1})->Parent, FId{2});
		return true;
	}, [&](const auto&) { return Allowed; }, 0.15f);
	FMonaWidgetRoot Root;
	Root.SetSurface({120, 120}, 1);
	Root.SetContent(Tree);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {10, 10}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {10, 30}}));
	ASSERT_TRUE(Root.IsDragDropping());
	auto Target = std::dynamic_pointer_cast<MTableRowBase>(Tree->GetVisibleRow(FId{2}));
	ASSERT_TRUE(Target);
	EXPECT_EQ(Target->GetItemDropZone(), FZone::OntoItem);
	Root.Update(0.1f);
	EXPECT_FALSE(Tree->IsItemExpanded({2}));
	Root.Dispatch({EMonaInput::Move, {10, 39}});
	EXPECT_EQ(Target->GetItemDropZone(), FZone::BelowItem);
	Root.Dispatch({EMonaInput::Move, {10, 30}});
	Root.Update(0.1f);
	EXPECT_FALSE(Tree->IsItemExpanded({2}));
	Allowed = false;
	Root.Update(0.1f);
	EXPECT_FALSE(Tree->IsItemExpanded({2}));
	Root.Dispatch({EMonaInput::Move, {10, 31}});
	EXPECT_FALSE(Target->GetItemDropZone());
	Allowed = true;
	Root.Dispatch({EMonaInput::Move, {10, 30}});
	Root.Update(0.1f);
	Root.Update(0.1f);
	EXPECT_TRUE(Tree->IsItemExpanded({2}));
	EXPECT_EQ(Commits, 0);
	EXPECT_EQ(Tree->GetTreeItemsSource()->Find({1})->Parent, FId{});
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {10, 30}}));
	EXPECT_EQ(Commits, 1);
	EXPECT_EQ(Tree->GetTreeItemsSource()->Find({2})->Children, (std::vector<FId>{{3}, {1}}));
	EXPECT_TRUE(Tree->GetSelection().IsSelected({1}));
}

TEST_F(FMonaRetainedTests, BoundDragValidatesAtReleaseAndNeverPublishesAProposal)
{
	using FSource = FMonaTreeItemsSource;
	using FId = FMonaListItemId;
	using EPhase = MTreeView::EDropPhase;
	auto Provider = std::make_shared<FSource::FProvider>();
	Provider->OnGetItem = [](FId Item) { return FSource::FInfo{{Item.Value == 3 ? 2u : 0u}, true, Item.Value == 2}; };
	Provider->OnGetChildren = [](FId, std::vector<FSource::FChild>& Out) { Out.push_back({{3}, true, false}); };
	const std::array Roots{FId{1}, FId{2}};
	auto Source = FSource::Bind(Roots, Provider, 3);
	auto Tree = std::make_shared<MTreeView>(20.f, Source, [](FId, std::shared_ptr<MWidget>) {
		return std::make_shared<MTableRowBase>();
	});
	Tree->SetSelectionMode(EMonaSelectionMode::Single);
	FMonaWidgetRoot Root;
	Root.SetSurface({120, 120}, 1);
	Root.SetContent(Tree);
	int Drops = 0;
	bool Allowed = true;
	auto Begin = [&](auto Revision, FId Item) {
		EXPECT_EQ(Revision, Source);
		EXPECT_EQ(Item, FId{1});
		return std::make_shared<FTestDrag>();
	};
	auto Receive = [&](const FMonaDragDropEvent& Event, auto Revision, FId Target, EMonaItemDropZone Zone, EPhase Phase) {
		EXPECT_EQ(Revision, Source);
		if (Phase == EPhase::Drop) ++Drops;
		return Event.GetOperationAs<FTestDrag>() && Allowed && Target == FId{2} && Zone == EMonaItemDropZone::OntoItem;
	};
	Tree->SetDragDrop(Begin, Receive, 0.15f);
	auto Start = [&] {
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {10, 10}}));
		Root.Dispatch({EMonaInput::Move, {10, 30}});
		ASSERT_TRUE(Root.IsDragDropping());
	};
	Start();
	Root.Update(0.1f);
	EXPECT_FALSE(Tree->IsItemExpanded({2}));
	Root.Dispatch({EMonaInput::Move, {12, 31}});
	Root.Update(0.1f);
	EXPECT_TRUE(Tree->IsItemExpanded({2}));
	Allowed = false;
	Root.Dispatch({EMonaInput::Up, {10, 30}});
	EXPECT_EQ(Drops, 0);
	Allowed = true;
	Start();
	Tree->SetDragDrop(Begin, Receive);
	Root.Dispatch({EMonaInput::Up, {10, 30}});
	EXPECT_EQ(Drops, 0);
	Start();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {10, 30}}));
	EXPECT_EQ(Drops, 1);
	EXPECT_EQ(Tree->GetTreeItemsSource(), Source);
	EXPECT_FALSE(Tree->IsTreeRefreshPending());
	Start();
	Provider.reset();
	Root.Dispatch({EMonaInput::Up, {10, 30}});
	EXPECT_EQ(Drops, 1);
}

TEST_F(FMonaRetainedTests, CustomRowCannotCommitAnUnvalidatedReparent)
{
	using FId = FMonaListItemId;
	struct FRow final : MTableRowBase
	{
		auto OnCanAcceptDrop(const FMonaDragDropEvent& Event, EMonaItemDropZone Zone, FId Id) const
			-> std::optional<EMonaItemDropZone> override
		{
			if (Event.Pointer.Type == EMonaInput::Up) return Zone;
			return MTableRowBase::OnCanAcceptDrop(Event, Zone, Id);
		}
	};
	const std::vector<FMonaTreeItemsSource::FItem> Nodes = {{{1}, {}}, {{2}, {}}};
	auto Tree = std::make_shared<MTreeView>(20.f, FMonaTreeItemsSource::Create(Nodes),
		[](FId, std::shared_ptr<MWidget>) { return std::make_shared<FRow>(); });
	Tree->SetSelectionMode(EMonaSelectionMode::Single);
	int Commits = 0;
	Tree->SetOnReparent([&](const auto&, auto) { ++Commits; return true; });
	FMonaWidgetRoot Root;
	Root.SetSurface({120, 120}, 1);
	Root.SetContent(Tree);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {10, 10}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {10, 30}}));
	ASSERT_TRUE(Root.IsDragDropping());
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {10, 30}}));
	EXPECT_EQ(Commits, 0);
}

TEST_F(FMonaRetainedTests, TreeDropRechecksPolicyAndSnapshotAndPublishesOnce)
{
	using FId = FMonaListItemId;
	const std::vector<FMonaTreeItemsSource::FItem> Nodes = {{{1}, {}}, {{2}, {}}, {{3}, {1}}};
	auto Tree = std::make_shared<MTreeView>(20.f, FMonaTreeItemsSource::Create(Nodes),
		[](FId, std::shared_ptr<MWidget> Row) { return Row ? Row : std::make_shared<MTableRowBase>(); });
	Tree->SetSelectionMode(EMonaSelectionMode::Single);
	FMonaWidgetRoot Root;
	Root.SetSurface({120, 120}, 1);
	Root.SetContent(Tree);
	int Commits = 0;
	bool Allowed = true, Accept = false;
	Tree->SetOnReparent([&](const auto&, auto) { ++Commits; return Accept; }, [&](const auto&) { return Allowed; });
	auto Start = [&] {
		EXPECT_TRUE(Root.Dispatch({EMonaInput::Down, {10, 10}}));
		EXPECT_TRUE(Root.Dispatch({EMonaInput::Move, {10, 30}}));
		EXPECT_TRUE(Root.IsDragDropping());
	};
	Start();
	Allowed = false;
	Root.Dispatch({EMonaInput::Up, {10, 30}});
	EXPECT_EQ(Commits, 0);
	Allowed = true;
	Start();
	ASSERT_TRUE(Tree->RefreshTree(FMonaTreeItemsSource::Create(Nodes)));
	Root.Dispatch({EMonaInput::Up, {10, 30}});
	EXPECT_EQ(Commits, 0);
	Start();
	Root.Dispatch({EMonaInput::Up, {10, 30}});
	EXPECT_EQ(Commits, 1);
	EXPECT_FALSE(Tree->IsItemExpanded({2}));
	EXPECT_EQ(Tree->GetTreeItemsSource()->Find({1})->Parent, FId{});
	Accept = true;
	Start();
	Root.CancelDragDrop();
	EXPECT_EQ(Commits, 1);
	Start();
	Root.Dispatch({EMonaInput::Up, {10, 30}});
	EXPECT_EQ(Commits, 2);
	EXPECT_TRUE(Tree->IsItemExpanded({2}));
	EXPECT_EQ(Tree->GetTreeItemsSource()->Find({3})->Depth, 2);
	EXPECT_TRUE(Tree->GetSelection().IsSelected({1}));
}

TEST_F(FMonaRetainedTests, TreeKeysNavigateBranchesAndVisibleRows)
{
	using FId = FMonaListItemId;
	const std::vector<FMonaTreeItemsSource::FItem> Nodes = {
		{{1}, {}}, {{2}, {1}, false}, {{3}, {1}}, {{4}, {3}}, {{5}, {}}};
	auto Tree = std::make_shared<MTreeView>(20.f, FMonaTreeItemsSource::Create(Nodes),
		[](FId, std::shared_ptr<MWidget> Row) { return Row ? Row : std::make_shared<MTableRowBase>(); });
	ASSERT_TRUE(Tree->SetSelectionMode(EMonaSelectionMode::Single));
	FMonaWidgetRoot Root;
	Root.SetSurface({100, 60}, 1);
	Root.SetContent(Tree);
	Root.Update();
	ASSERT_TRUE(Root.SetFocus(Tree));
	auto Press = [&](EKey Key, FId Expected, EKeyModFlags Mods = {}) {
		EXPECT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = Key, .Mods = Mods}));
		EXPECT_EQ(Tree->GetSelection().GetSelectorItem(), Expected);
	};
	Press(EKey::Down, {1});
	Press(EKey::Right, {1});
	Press(EKey::Right, {3});
	Press(EKey::Right, {3});
	Press(EKey::Right, {4});
	Press(EKey::Left, {3});
	Press(EKey::Left, {3});
	EXPECT_FALSE(Tree->IsItemExpanded({3}));
	Press(EKey::Left, {1});
	Press(EKey::Right, {1}, EKeyModFlags::Shift);
	EXPECT_TRUE(Tree->IsItemExpanded({3}));
	Press(EKey::Left, {1}, EKeyModFlags::Shift);
	EXPECT_FALSE(Tree->IsItemExpanded({3}));
	Press(EKey::Down, {5});
}

TEST_F(FMonaRetainedTests, TreeAndListIndicesHandleSparseIdsHolesAndUnsignedLimits)
{
	using FId = FMonaListItemId;
	using FTree = FMonaTreeItemsSource;
	constexpr uint64 Last = std::numeric_limits<uint64>::max();
	for (const uint64 First : std::array<uint64, 2>{1, Last - 3})
	{
		const std::array Items{FId{Last}, FId{First}, FId{Last - 1}};
		auto List = FMonaListItemsSource::Create(Items, std::array{Items[1]});
		ASSERT_TRUE(List);
		EXPECT_EQ(List->FindIndex(Items[0]), 0);
		EXPECT_EQ(List->FindIndex(Items[1]), 1);
		EXPECT_FALSE(List->IsSelectable(Items[1]));
		EXPECT_FALSE(List->FindIndex({First + 1}));
		EXPECT_FALSE(List->FindIndex({First - 1}));
		EXPECT_FALSE(List->FindIndex({0}));
		EXPECT_FALSE(FMonaListItemsSource::Create(std::array{Items[0], Items[1], Items[0]}));
		EXPECT_FALSE(FMonaListItemsSource::Create(Items, std::array{FId{First + 1}}));
		auto Tree = FTree::Create(std::array{FTree::FItem{Items[0], Items[1]}, FTree::FItem{Items[1], {}},
			FTree::FItem{Items[2], Items[0]}});
		ASSERT_TRUE(Tree);
		ASSERT_TRUE(Tree->Find(Items[2]));
		EXPECT_EQ(Tree->Find(Items[2])->Depth, 2);
		EXPECT_FALSE(Tree->Find({First + 1}));
		EXPECT_FALSE(Tree->Find({0}));
	}
}

TEST_F(FMonaRetainedTests, TreeRefreshCoalescesWithoutPublishingTransientSelection)
{
	using FSource = FMonaTreeItemsSource;
	using FId = FMonaListItemId;
	const auto Initial = FSource::Create(std::array{FSource::FItem{{1}, {}}, FSource::FItem{{2}, {1}}});
	const auto Empty = FSource::Create({});
	const std::vector<FSource::FItem> Items{{{1}, {}}, {{2}, {1}}, {{3}, {2}}};
	const auto Next = FSource::Create(Items);
	int Generated = 0;
	auto Tree = std::make_shared<MTreeView>(20.f, Initial, [&](FId, std::shared_ptr<MWidget>) {
		++Generated;
		return std::make_shared<MTableRowBase>();
	});
	FMonaWidgetRoot Root;
	Root.SetSurface({120, 40}, 1);
	Root.SetContent(Tree);
	Tree->SetSelectionMode(EMonaSelectionMode::Multi);
	Tree->SetItemExpansion({1}, true);
	Tree->SetSelection({2});
	Root.Update();
	const auto Row = Tree->GetVisibleRow(FId{2});
	ASSERT_TRUE(Row);
	const auto Visible = Tree->GetItemsSource();
	int Changes = 0;
	Tree->SetOnSelectionChanged([&](const auto&, EMonaSelectInfo Info) {
		++Changes;
		EXPECT_EQ(Info, EMonaSelectInfo::Refresh);
	});
	EXPECT_TRUE(Tree->RequestTreeRefresh(Empty));
	EXPECT_FALSE(Tree->RequestTreeRefresh(nullptr));
	EXPECT_TRUE(Tree->RequestTreeRefresh(Next));
	EXPECT_TRUE(Tree->IsTreeRefreshPending());
	EXPECT_EQ(Tree->GetTreeItemsSource(), Initial);
	Root.Update();
	EXPECT_FALSE(Tree->IsTreeRefreshPending());
	EXPECT_EQ(Tree->GetTreeItemsSource(), Next);
	EXPECT_EQ(Tree->GetItemsSource(), Visible);
	EXPECT_EQ(Tree->GetVisibleRow(FId{2}), Row);
	EXPECT_EQ(Generated, 2);
	EXPECT_EQ(Changes, 0);

	// Restore in one projection. A rejected or removed branch cannot be resurrected.
	ASSERT_TRUE(Tree->RequestTreeRefresh(Next, std::vector<FId>{{1}, {2}, {3}, {9}}));
	Root.Update();
	EXPECT_EQ(Tree->GetItemsSource()->GetItems().size(), 3u);
	EXPECT_FALSE(Tree->IsItemExpanded({3}));
	EXPECT_FALSE(Tree->IsItemExpanded({9}));
	EXPECT_EQ(Generated, 2);
	const auto Expanded = Tree->GetItemsSource();
	auto Disabled = Items;
	Disabled[1].bSelectable = false;
	ASSERT_TRUE(Tree->RequestTreeRefresh(FSource::Create(Disabled)));
	Root.Update();
	EXPECT_NE(Tree->GetItemsSource(), Expanded);
	EXPECT_FALSE(Tree->GetItemsSource()->IsSelectable({2}));
	EXPECT_EQ(Changes, 1);
	EXPECT_EQ(Tree->GetSelection().GetSelectedCount(), 0);

	Tree->RequestTreeRefresh(Empty);
	ASSERT_TRUE(Tree->RefreshTree(Initial));
	Root.Update();
	EXPECT_EQ(Tree->GetTreeItemsSource(), Initial);
	EXPECT_FALSE(Tree->IsTreeRefreshPending());
}

TEST_F(FMonaRetainedTests, RefreshRequestedBySelectionReconciliationSurvivesPublication)
{
	using FSource = FMonaTreeItemsSource;
	const auto First = FSource::Create(std::array{FSource::FItem{{1}, {}}});
	const auto Final = FSource::Create(std::array{FSource::FItem{{2}, {}}});
	auto Tree = std::make_shared<MTreeView>(20.f, First, [](FMonaListItemId, std::shared_ptr<MWidget>) {
		return std::make_shared<MTableRowBase>();
	});
	FMonaWidgetRoot Root;
	Root.SetSurface({100, 40}, 1);
	Root.SetContent(Tree);
	Tree->SetSelectionMode(EMonaSelectionMode::Single);
	Tree->SetSelection({1});
	Root.Update();
	Tree->SetOnSelectionChanged([&](const auto&, EMonaSelectInfo) { Tree->RequestTreeRefresh(Final); });
	Tree->RequestTreeRefresh(FSource::Create({}));
	Root.Update();
	EXPECT_EQ(Tree->GetTreeItemsSource(), Final);
	EXPECT_TRUE(Tree->GetVisibleRow(FMonaListItemId{2}));
}

TEST_F(FMonaRetainedTests, BoundTreeReadsOnlyExpandedBranchesAndRejectsRetiredProviders)
{
	using FSource = FMonaTreeItemsSource;
	using FId = FMonaListItemId;
	auto Provider = std::make_shared<FSource::FProvider>();
	std::vector<uint64> Reads;
	Provider->OnGetItem = [](FId Id) -> std::optional<FSource::FInfo> {
		if (!Id.Value || Id.Value > 5) return {};
		return FSource::FInfo{{Id.Value == 1 ? 0u : Id.Value <= 3 ? 1u : Id.Value - 2}, Id.Value != 2, Id.Value <= 3};
	};
	Provider->OnGetChildren = [&](FId Id, std::vector<FSource::FChild>& Out) {
		Reads.push_back(Id.Value);
		if (Id.Value == 1) Out = {{{2}, false, true}, {{3}, true, true}};
		else Out.push_back({{Id.Value + 2}, true, false});
	};
	auto Model = FSource::Bind(std::array{FId{1}}, Provider, 5);
	ASSERT_TRUE(Model && Model->IsBound());
	EXPECT_FALSE(Model->Find({1}));
	auto Tree = std::make_shared<MTreeView>(20.f, Model,
		[](FId, std::shared_ptr<MWidget>) { return std::make_shared<MTableRowBase>(); });
	Tree->SetSelectionMode(EMonaSelectionMode::Single);
	FMonaWidgetRoot Root;
	Root.SetSurface({100, 100}, 1);
	Root.SetContent(Tree);
	Root.Update();
	EXPECT_TRUE(Reads.empty());
	ASSERT_TRUE(Tree->SetItemExpansion({1}, true));
	EXPECT_EQ(Reads, (std::vector<uint64>{1}));
	Reads.clear();
	Root.Update();
	Root.Update();
	EXPECT_TRUE(Reads.empty());
	ASSERT_TRUE(Tree->RequestRevealItem({5}));
	EXPECT_EQ(Reads, (std::vector<uint64>{1, 3}));
	EXPECT_FALSE(Tree->GetRowInfo({4}));
	ASSERT_TRUE(Tree->GetRowInfo({5}));
	EXPECT_EQ(Tree->GetRowInfo({5})->Depth, 2);
	EXPECT_FALSE(Tree->GetItemsSource()->IsSelectable({2}));
	Root.Update();
	ASSERT_TRUE(Root.SetFocus(Tree));
	Tree->SetSelection({1});
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Right}));
	EXPECT_EQ(Tree->GetSelection().GetSelectorItem(), FId{3});
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Left}));
	EXPECT_FALSE(Tree->IsItemExpanded({3}));
	ASSERT_TRUE(Tree->SetItemExpansion({1}, true, true));
	EXPECT_EQ(Tree->GetItemsSource()->GetItems().size(), 5u);
	EXPECT_FALSE(Model->ResolveMove({3}, {2}, EMonaItemDropZone::OntoItem));
	ASSERT_TRUE(Tree->RequestTreeRefresh(Model, std::vector<FId>{{1}}));
	Provider.reset();
	EXPECT_FALSE(Model->IsCurrent());
	EXPECT_FALSE(Model->GetInfo({1}));
	EXPECT_FALSE(Tree->RequestRevealItem({5}));
	EXPECT_FALSE(Tree->RefreshTree(Model));
	Root.Update();
	EXPECT_TRUE(Tree->GetItemsSource()->GetItems().empty());
}

TEST_F(FMonaRetainedTests, BoundTreeDoesNotVisitHiddenDescendantsOfLargeModels)
{
	using FSource = FMonaTreeItemsSource;
	using FId = FMonaListItemId;
	using FClock = std::chrono::steady_clock;
	using FUs = std::chrono::duration<double, std::micro>;
	const char* Timing = std::getenv("DURIN_OUTLINER_TIMINGS");
	const bool Measure = Timing && std::string_view(Timing) == "1";
	constexpr uint64 Count = 10000;
	for (const uint64 Width : std::array<uint64, 2>{4, Count})
	{
		auto Provider = std::make_shared<FSource::FProvider>();
		int Reads = 0;
		auto IsBranch = [Width](uint64 Id) { return Id <= 1 + (Count - 2) / Width; };
		Provider->OnGetItem = [&](FId Id) -> std::optional<FSource::FInfo> {
			if (!Id.Value || Id.Value > Count) return {};
			return FSource::FInfo{{Id.Value == 1 ? 0 : 1 + (Id.Value - 2) / Width}, true, IsBranch(Id.Value)};
		};
		Provider->OnGetChildren = [&](FId Id, std::vector<FSource::FChild>& Out) {
			++Reads;
			const auto Start = 2 + (Id.Value - 1) * Width;
			for (auto Child = Start; Child <= Count && Child < Start + Width; ++Child)
				Out.push_back({{Child}, true, IsBranch(Child)});
		};
		for (int Sample = Measure ? -4 : 0; Sample < (Measure ? 32 : 1); ++Sample)
		{
			Reads = 0;
			const auto Start = FClock::now();
			auto Model = FSource::Bind(std::array{FId{1}}, Provider, Count);
			const auto Bound = FClock::now();
			MTreeView Tree(20.f, Model, {});
			const auto Collapsed = FClock::now();
			EXPECT_EQ(Reads, 0);
			Tree.SetItemExpansion({1}, true);
			const auto Open = FClock::now();
			EXPECT_EQ(Reads, 1);
			EXPECT_EQ(Tree.GetItemsSource()->GetItems().size(), std::min(Count, Width + 1));
			Tree.SetItemExpansion({1}, false);
			Reads = 0;
			const auto BeforeAll = FClock::now();
			Tree.SetItemExpansion({1}, true, true);
			const auto AfterAll = FClock::now();
			EXPECT_EQ(Reads, 1 + (Count - 2) / Width);
			ASSERT_EQ(Tree.GetItemsSource()->GetItems().size(), Count);
			if (Measure && Sample >= 0)
				std::cout << std::format("[TreePull] {},{},{:.3f},{:.3f},{:.3f},{:.3f}\n",
					Width, Sample, FUs(Bound - Start).count(), FUs(Collapsed - Bound).count(),
					FUs(Open - Collapsed).count(), FUs(AfterAll - BeforeAll).count());
		}
	}
}

TEST_F(FMonaRetainedTests, TreePublicationSeparatesForestProjectionAndMountedRows)
{
	using FSource = FMonaTreeItemsSource;
	using FClock = std::chrono::steady_clock;
	using FUs = std::chrono::duration<double, std::micro>;
	const char* Timing = std::getenv("DURIN_OUTLINER_TIMINGS");
	const bool Measure = Timing && std::string_view(Timing) == "1";
	for (const int Count : {1000, 10000})
	{
		for (const bool Nested : {false, true})
		{
			std::vector<FSource::FItem> Items;
			for (uint64 Id = 1; Id <= static_cast<uint64>(Count); ++Id)
				Items.push_back({{Id}, {Id == 1 ? 0u : Nested ? 1 + (Id - 2) / 4 : 1u}});
			for (int Sample = Measure ? -4 : 0; Sample < (Measure ? 32 : 1); ++Sample)
			{
				int Generated = 0;
				const auto Start = FClock::now();
				auto Forest = FSource::Create(Items);
				const auto Built = FClock::now();
				auto Tree = std::make_shared<MTreeView>(20.f, Forest, [&](FMonaListItemId, std::shared_ptr<MWidget>) {
					++Generated;
					return std::make_shared<MTableRowBase>();
				});
				const auto Collapsed = FClock::now();
				Tree->SetItemExpansion({1}, true, true);
				const auto Projected = FClock::now();
				ASSERT_EQ(Tree->GetItemsSource()->GetItems().size(), Items.size());
				FMonaWidgetRoot Root;
				Root.SetSurface({480, 720}, 1);
				Root.SetContent(Tree);
				const auto Mount = FClock::now();
				Root.Update();
				const auto Mounted = FClock::now();
				ASSERT_EQ(Generated, 36);
				const auto Previous = Tree->GetItemsSource();
				auto Replacement = FSource::Create(Items);
				const auto Reuse = FClock::now();
				Tree->RefreshTree(Replacement);
				const auto Reused = FClock::now();
				ASSERT_EQ(Previous, Tree->GetItemsSource());
				Root.Update();
				EXPECT_EQ(Generated, 36);
				if (Measure && Sample >= 0)
					std::cout << std::format("[TreePublish] {},{},{},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f}\n",
						Count, Nested ? "nested" : "wide", Sample, FUs(Built - Start).count(), FUs(Collapsed - Built).count(),
						FUs(Projected - Collapsed).count(), FUs(Mounted - Mount).count(), FUs(Reused - Reuse).count());
			}
		}
	}
}

TEST_F(FMonaRetainedTests, TreeRevealsDeepPathsWithoutRealizingOffscreenRows)
{
	using FId = FMonaListItemId;
	std::vector<FMonaTreeItemsSource::FItem> Nodes;
	for (uint64 I = 1; I <= 10000; ++I) Nodes.push_back({{I}, {I - 1}});
	int Generated = 0;
	auto Tree = std::make_shared<MTreeView>(20.f, FMonaTreeItemsSource::Create(Nodes),
		[&](FId, std::shared_ptr<MWidget>) {
			++Generated;
			return std::make_shared<MTableRowBase>();
		});
	FMonaWidgetRoot Root;
	Root.SetSurface({100, 40}, 1);
	Root.SetContent(Tree);
	EXPECT_FALSE(Tree->RequestRevealItem({10001}));
	ASSERT_TRUE(Tree->RequestRevealItem({10000}));
	Root.Update();
	EXPECT_EQ(Tree->GetOffset(), 199960.f);
	EXPECT_TRUE(Tree->GetVisibleRow(FId{10000}));
	EXPECT_EQ(Generated, 2);
	EXPECT_TRUE(Tree->SetItemExpansion({1}, false, true));
	EXPECT_FALSE(Tree->IsItemExpanded({9999}));
}

TEST_F(FMonaRetainedTests, TableViewportOwnsClippingRefreshAndScrollPublication)
{
	struct FView final : MTableViewBase
	{
		FView() : MTableViewBase(20) {}
		int32 Count = 10000, Begin = 0, End = 0, Resets = 0;
		auto GetLineCount() const -> int32 override { return Count; }
		auto Refresh() -> void { RequestListRefresh(); }
		auto RegenerateItems(int32 First, int32 Limit, bool Reset) -> void override
		{
			Begin = First;
			End = Limit;
			if (Reset) ++Resets;
		}
	};
	FMonaWidgetRoot Root;
	auto View = std::make_shared<FView>();
	Root.SetSurface({100, 55}, 1);
	Root.SetContent(View);
	View->Refresh();
	View->Refresh();
	EXPECT_TRUE(View->IsPendingRefresh());
	Root.Update();
	EXPECT_FALSE(View->IsPendingRefresh());
	EXPECT_EQ(View->Resets, 1);
	EXPECT_EQ(View->Begin, 0);
	EXPECT_EQ(View->End, 3);
	std::vector<float> Changes;
	View->SetOnScrolled([&](FMonaTableScrollMetrics Metrics) {
		Changes.push_back(Metrics.Offset);
		EXPECT_EQ(View->Begin, static_cast<int32>(Metrics.Offset / 20));
	});
	EXPECT_TRUE(View->ScrollBy(15));
	EXPECT_TRUE(View->ScrollBy(10));
	EXPECT_FALSE(View->ScrollBy(std::numeric_limits<float>::infinity()));
	EXPECT_TRUE(Changes.empty());
	Root.Update();
	EXPECT_EQ(Changes, (std::vector<float>{25}));
	EXPECT_EQ(View->Begin, 1);
	EXPECT_EQ(View->End, 4);
	EXPECT_TRUE(View->SetScrollOffset(200000));
	Root.Update();
	EXPECT_EQ(View->GetScrollMetrics().Position(), 1);
	EXPECT_EQ(View->End, 10000);
	EXPECT_FALSE(Root.Dispatch({EMonaInput::Wheel, {2, 2}, EKey::None, -1}));
	View->Count = 2;
	View->Refresh();
	Root.Update();
	EXPECT_EQ(View->GetOffset(), 0);
	EXPECT_EQ(View->GetScrollMetrics().ThumbFraction(), 1);
	EXPECT_EQ(Changes, (std::vector<float>{25, 199945, 0}));
}

TEST_F(FMonaRetainedTests, CustomPanelRetainsSlotsAcrossReorderAndRevokesDeferredEditsAfterRemoval)
{
	struct FOffset
	{
		float X;
		auto IsValid() const -> bool { return std::isfinite(X) && X >= 0; }
	};
	struct FCanvas final : TMonaPanel<FOffset>
	{
		using MContainerWidget::SetChildOrder;
		auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override
		{
			for (size_t I = 0; I < SlotCount(); ++I)
			{
				const auto& Slot = SlotAt(I);
				auto Area = Bounds;
				Area.Min.x += Slot.Value.X;
				Arrange(*Slot.Content, Align(*Slot.Content, Area));
			}
		}
	};
	struct FTarget final : MBox
	{
		using MBox::MBox;
		std::function<void()> Press;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type != EMonaInput::Down || !Press) return {};
			Press();
			return {.bHandled = true};
		}
	};
	auto A = std::make_shared<FTarget>(FVector2f{10, 10}, 1);
	auto B = std::make_shared<FTarget>(FVector2f{10, 10}, 2);
	EXPECT_FALSE(MNew<FCanvas>({.Slots = {{A, {0}}, {A, {2}}}}));
	EXPECT_FALSE(MNew<FCanvas>({.Slots = {{A, {0}}, {B, {-1}}}}));
	EXPECT_FALSE(A->GetParent());
	EXPECT_FALSE(B->GetParent());
	std::shared_ptr<FCanvas> Panel;
	ASSERT_TRUE(MAssignNew(Panel, {.Slots = {{A, {0}}, {B, {10}}}}));
	const auto Handle = Panel->GetSlotHandle(A);
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({40, 20}, 1));
	ASSERT_TRUE(Root.SetContent(Panel));
	ASSERT_TRUE(Root.SetFocus(B));
	EXPECT_EQ(Root.Pick({20, 5}), B);
	ASSERT_TRUE(Panel->SetChildOrder({B, A}));
	EXPECT_EQ(Root.GetFocus(), B);
	ASSERT_TRUE(Handle.Set({5}, {.Padding = {.Left = 1}}));
	const auto Paint = Root.Update();
	ASSERT_EQ(Paint->size(), 2u);
	EXPECT_EQ(Paint->back().Color, 1u);
	EXPECT_EQ(Paint->back().Bounds.Min.x, 6);
	EXPECT_EQ(Root.Pick({20, 5}), A);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
	EXPECT_EQ(Root.GetFocus(), A);
	A->Press = [&] {
		EXPECT_TRUE(Panel->RemoveChild(A));
		EXPECT_TRUE(Panel->AddSlot({A, {30}}));
		EXPECT_TRUE(Handle.Set({0}));
	};
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {20, 5}}));
	EXPECT_FALSE(Handle.IsValid());
	EXPECT_FALSE(Handle.Set({0}));
	EXPECT_EQ(Root.Pick({20, 5}), B);
	EXPECT_EQ(Root.Pick({35, 5}), A);
}

TEST_F(FMonaRetainedTests, NumericSlotCanDetermineDesiredWidth)
{
	struct FTrack final : TMonaPanel<float>
	{
		auto ComputeDesiredSize() const -> FVector2f override
		{
			return {SlotCount() ? SlotAt(0).Value : 0.f, 10.f};
		}
	};
	auto Child = std::make_shared<MSizeBox>();
	auto Track = MNew<FTrack>({.Slots = {{Child, 20.f}}});
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({100, 40}, 1));
	ASSERT_TRUE(Root.SetContent(Track));
	Root.Update();
	EXPECT_EQ(Track->GetCachedDesiredSize().x, 20.f);
	ASSERT_TRUE(Track->SetSlot(Child, 40.f));
	Root.Update();
	EXPECT_EQ(Track->GetCachedDesiredSize().x, 40.f);
}

TEST_F(FMonaRetainedTests, BoundSlotFollowsContentAndCanRetireDuringItsOwnGetter)
{
	struct FStack final : MOverlay { using MContainerWidget::SetChildOrder; };
	auto A = std::make_shared<MBox>(FVector2f{20, 10}, 1);
	auto B = std::make_shared<MBox>(FVector2f{20, 10}, 2);
	std::shared_ptr<FStack> Panel;
	int Layer = 0;
	bool Remove = false;
	int Calls = 0;
	auto Read = [&]() -> FStack::FSlotSettings {
		++Calls;
		if (Remove)
		{
			EXPECT_TRUE(Panel->RemoveChild(A));
			EXPECT_TRUE(Panel->AddChild(A, -1));
		}
		return {Layer, {.Padding = {.Left = 5}}};
	};
	ASSERT_TRUE(MAssignNew(Panel, {.Slots = {{.Content = A, .Binding = TAttribute<FStack::FSlotSettings>::CreateLambda(Read)}, {B, 1}}}));
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({40, 20}, 1));
	ASSERT_TRUE(Root.SetContent(Panel));
	Root.Update();
	EXPECT_EQ(Root.Pick({20, 5}), B);
	ASSERT_TRUE(Panel->SetChildOrder({B, A}));
	Layer = 2;
	Root.Update();
	EXPECT_EQ(Root.Pick({20, 5}), A);
	EXPECT_EQ(Root.Pick({2, 5}), B);
	Remove = true;
	Root.Update();
	const int AtRemoval = Calls;
	Root.Update();
	EXPECT_EQ(Calls, AtRemoval);
	EXPECT_EQ(Root.Pick({20, 5}), B);
	Remove = false;
	ASSERT_TRUE(Panel->SetSlot({.Content = A, .Binding = TAttribute<FStack::FSlotSettings>::CreateLambda(Read)}));
	Root.Update();
	EXPECT_EQ(Root.Pick({20, 5}), A);
	ASSERT_TRUE(Panel->SetSlot(A, -1));
	const int AtReplacement = Calls;
	Root.Update();
	EXPECT_EQ(Calls, AtReplacement);
	EXPECT_EQ(Root.Pick({20, 5}), B);
}

TEST_F(FMonaRetainedTests, PanelReorderingRequiresAnExactPermutationAndRetainsCapture)
{
	struct FPanel final : MHorizontalBox
	{
		using MContainerWidget::SetChildOrder;
	};
	FMonaWidgetRoot Root;
	auto Panel = std::make_shared<FPanel>();
	auto Source = std::make_shared<FDragSource>();
	auto Other = std::make_shared<MBox>(FVector2f{40, 20}, 1);
	Panel->AddChild(Source);
	Panel->AddChild(Other);
	Root.SetSurface({80, 20}, 1);
	Root.SetContent(Panel);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {5, 5}}));
	ASSERT_EQ(Root.GetCapture(), Source);
	EXPECT_FALSE(Panel->SetChildOrder({Source}));
	EXPECT_FALSE(Panel->SetChildOrder({Other, Other}));
	EXPECT_FALSE(Panel->SetChildOrder({Source, std::make_shared<MWidget>()}));
	EXPECT_EQ(Root.Pick({5, 5}), Source);
	ASSERT_TRUE(Panel->SetChildOrder({Other, Source}));
	EXPECT_EQ(Root.Pick({5, 5}), Other);
	EXPECT_EQ(Root.GetCapture(), Source);
	EXPECT_EQ(Source->Lost, 0);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {5, 5}}));
	EXPECT_EQ(Source->Releases, 1);
}

TEST_F(FMonaRetainedTests, BoxSlotsShareMeasurementAlignmentAndClipping)
{
	FMonaWidgetRoot Root;
	auto Row = std::make_shared<MHorizontalBox>();
	auto A = std::make_shared<MBox>(FVector2f{16, 8}, 1);
	auto B = std::make_shared<MBox>(FVector2f{10, 10}, 2);
	auto C = std::make_shared<MBox>(FVector2f{6, 6}, 3);
	EXPECT_FALSE(Row->AddChild(A, {}, {.Padding = {-1}}));
	EXPECT_FALSE(Row->AddChild(A, FMonaBoxSize::Fill(0.f)));
	EXPECT_FALSE(Row->AddChild(A, FMonaBoxSize::Fill(std::numeric_limits<float>::infinity())));
	ASSERT_TRUE(Row->AddChild(A, {}, {.Padding = {2, 1, 2, 1}, .Vertical = EMonaAlign::Center}));
	ASSERT_TRUE(Row->AddChild(B, FMonaBoxSize::Fill()));
	ASSERT_TRUE(Row->AddChild(C, FMonaBoxSize::Fill(3.f)));
	ASSERT_TRUE(Root.SetSurface({100, 20}, 1.5f));
	ASSERT_TRUE(Root.SetContent(Row));
	auto Paint = Root.Update();
	ASSERT_EQ(Paint->size(), 3u);
	EXPECT_EQ(Row->GetCachedDesiredSize(), FVector2f(36, 10));
	EXPECT_EQ(Paint->front().Bounds.Min, FVector2f(2, 6));
	EXPECT_EQ(Paint->at(1).Bounds.Max, FVector2f(40, 20));
	EXPECT_EQ(Root.Pick({59, 9}), B);
	EXPECT_EQ(Root.Pick({60, 9}), C);
	ASSERT_TRUE(Row->SetSlot(B, FMonaBoxSize::Fill()));
	EXPECT_EQ(Root.Update(), Paint);
	ASSERT_TRUE(Row->SetSlot(B, FMonaBoxSize::Fill(), {.Horizontal = EMonaAlign::End}));
	EXPECT_EQ(Root.Update()->at(1).Bounds.Min.x, 30);
	A->SetCollapsed(true);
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
	ASSERT_TRUE(Column->AddChild(A, FMonaBoxSize::Fill(), {.Horizontal = EMonaAlign::Start}));
	Root.SetContent(Column);
	Root.SetSurface({40, 30}, 1);
	EXPECT_EQ(Root.Update()->front().Bounds.Max, FVector2f(16, 30));
}

TEST_F(FMonaRetainedTests, QueuedBoxMovesApplySlotsOnlyToTheCurrentOwner)
{
	struct FRow : MHorizontalBox
	{
		std::function<void()> Press;
		auto OnInput(const FMonaInput&) -> FMonaReply override
		{
			Press();
			return {.bHandled = true};
		}
	};
	FMonaWidgetRoot Root;
	auto Tree = std::make_shared<MVerticalBox>();
	auto Row = std::make_shared<FRow>();
	auto Next = std::make_shared<MHorizontalBox>();
	auto Child = std::make_shared<MBox>(FVector2f{10, 10}, 1);
	ASSERT_TRUE(Row->AddChild(Child));
	ASSERT_TRUE(Tree->AddChild(Row));
	ASSERT_TRUE(Tree->AddChild(Next));
	ASSERT_TRUE(Root.SetSurface({100, 40}, 1));
	ASSERT_TRUE(Root.SetContent(Tree));
	Row->Press = [&] {
		EXPECT_TRUE(Row->RemoveChild(Child));
		EXPECT_TRUE(Next->AddChild(Child, FMonaBoxSize::Fill()));
		EXPECT_TRUE(Row->SetSlot(Child, {}, {.Padding = {9}}));
		EXPECT_EQ(Child->GetParent(), Row);
	};
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {4, 4}}));
	EXPECT_EQ(Child->GetParent(), Next);
	ASSERT_EQ(Root.Update()->size(), 1u);
	EXPECT_EQ(Root.Update()->front().Bounds, (FMonaRect{{0, 0}, {100, 10}}));
	EXPECT_FALSE(Next->AddChild(Child));
	EXPECT_FALSE(Next->AddChild(Tree));
}

TEST_F(FMonaRetainedTests, SplitTracksBorrowFromNeighborsOnlyWhenMinimaFit)
{
	FMonaSplitTrack Tracks[] = {{1.f, 20}, {std::nullopt, 0, 10}, {1.f}, {1.f, 50}};
	ASSERT_TRUE(AllocateSplitTracks(Tracks, 100));
	EXPECT_EQ(Tracks[0].Length, 30);
	EXPECT_EQ(Tracks[1].Length, 10);
	EXPECT_EQ(Tracks[2].Length, 10);
	EXPECT_EQ(Tracks[3].Length, 50);
	EXPECT_FALSE(AllocateSplitTracks(Tracks, 40));
	for (const auto& Track : Tracks) EXPECT_EQ(Track.Length, 10);
	Tracks[0].Minimum = 40;
	ASSERT_TRUE(AllocateSplitTracks(Tracks, 100));
	EXPECT_EQ(Tracks[0].Length, 40);
	EXPECT_EQ(Tracks[2].Length, 0);
	EXPECT_EQ(Tracks[3].Length, 50);
}

TEST_F(FMonaRetainedTests, SizeBoxSeparatesPaddedDesireFromParentAllotment)
{
	FMonaWidgetRoot Root;
	auto Box = std::make_shared<MSizeBox>();
	auto Child = std::make_shared<MBox>(FVector2f{20, 10}, 1);
	Root.SetSurface({80, 40}, 1);
	Root.SetContent(Box);
	ASSERT_TRUE(Box->SetConstraints({.Override = 2.f, .Limits = {.Min = 10.f}}, {.Limits = {.Max = 12.f}}));
	EXPECT_TRUE(Root.Update()->empty());
	EXPECT_EQ(Box->GetCachedDesiredSize(), FVector2f(0, 0));
	ASSERT_TRUE(Box->SetContent(Child, {.Padding = {4, 3, 4, 3}}));
	auto First = Root.Update();
	ASSERT_EQ(First->size(), 1u);
	EXPECT_EQ(Box->GetCachedDesiredSize(), FVector2f(2, 12));
	EXPECT_EQ(First->front().Bounds, (FMonaRect{{4, 3}, {76, 37}}));
	EXPECT_FALSE(Box->SetConstraints({.Override = 40.f}, {.Limits = {12.f, 8.f}}));
	EXPECT_FALSE(Box->SetConstraints({.Override = -1.f}, {}));
	EXPECT_FALSE(Box->SetConstraints({}, {.Override = std::numeric_limits<float>::infinity()}));
	EXPECT_EQ(Root.Update(), First);
	ASSERT_TRUE(Box->SetConstraints({.Limits = {.Min = 32.f}}, {.Override = 0.f}));
	Root.Update();
	EXPECT_EQ(Box->GetCachedDesiredSize(), FVector2f(32, 0));
	ASSERT_TRUE(Box->SetContent(Child, {.Padding = {4, 3, 4, 3}, .Horizontal = EMonaAlign::End}));
	EXPECT_EQ(Root.Pick({60, 10}), Child);
	EXPECT_EQ(Root.Update()->front().Bounds.Min.x, 56);
	Root.SetSurface({3, 3}, 1);
	EXPECT_TRUE(Root.Update()->empty());
	Child->SetCollapsed(true);
	Root.Update();
	EXPECT_EQ(Box->GetCachedDesiredSize(), FVector2f(0, 0));
}

TEST_F(FMonaRetainedTests, BoxRulesClampStretchAndRedistributeContent)
{
	FMonaWidgetRoot Root;
	auto Row = std::make_shared<MHorizontalBox>();
	auto A = std::make_shared<MBox>(FVector2f{20, 8}, 1);
	auto B = std::make_shared<MBox>(FVector2f{20, 8}, 2);
	Root.SetSurface({100, 20}, 1);
	Root.SetContent(Row);
	auto First = FMonaBoxSize::Fill();
	First.Limits.Max = 20.f;
	ASSERT_TRUE(Row->AddChild(A, First));
	ASSERT_TRUE(Row->AddChild(B, FMonaBoxSize::Fill(3)));
	auto Check = [&](float Middle, float End) {
		const auto Paint = Root.Update();
		ASSERT_EQ(Paint->size(), 2u);
		EXPECT_FLOAT_EQ(Paint->front().Bounds.Max.x, Middle);
		EXPECT_EQ(Paint->back().Bounds.Min.x, Paint->front().Bounds.Max.x);
		EXPECT_FLOAT_EQ(Paint->back().Bounds.Max.x, End);
	};
	Check(20, 95);
	EXPECT_EQ(Root.Pick({96, 1}), Row);
	const FMonaBoxSize Content{EMonaSizeRule::StretchContent};
	First = Content;
	First.Limits.Max = 30.f;
	ASSERT_TRUE(Row->SetSlot(A, First));
	ASSERT_TRUE(Row->SetSlot(B, Content));
	Check(30, 100);
	const auto Stable = Root.Update();
	EXPECT_FALSE(Row->SetSlot(A, {.Rule = EMonaSizeRule::StretchContent, .Shrink = -1}));
	EXPECT_FALSE(Row->SetSlot(A, {.Limits = {10.f, 5.f}}));
	EXPECT_EQ(Root.Update(), Stable);
	ASSERT_TRUE(Row->SetSlot(A, Content));
	A->SetSize({60, 8});
	B->SetSize({40, 8});
	Root.SetSurface({50, 20}, 1);
	Check(30, 50);
	First = Content;
	First.Limits.Min = 35.f;
	Row->SetSlot(A, First);
	Check(35, 50);
	Row->SetSlot(A, FMonaBoxSize::Fill());
	Check(25, 50);
	Row->SetSlot(A, FMonaBoxSize::Fill(std::numeric_limits<float>::max()));
	Row->SetSlot(B, FMonaBoxSize::Fill(std::numeric_limits<float>::max()));
	Check(25, 50);
	Root.SetSurface({0, 20}, 1);
	EXPECT_TRUE(Root.Update()->empty());
}

TEST_F(FMonaRetainedTests, OverlayOrdersPaintAndHitWithoutReparenting)
{
	FMonaWidgetRoot Root;
	auto Layers = std::make_shared<MOverlay>();
	auto A = std::make_shared<MBox>(FVector2f{10, 20}, 1);
	auto B = std::make_shared<MBox>(FVector2f{20, 10}, 2);
	ASSERT_TRUE(Layers->AddChild(A, 1));
	ASSERT_TRUE(Layers->AddChild(B, 1, {.Padding = {2, 2, 2, 2}}));
	Root.SetContent(Layers);
	Root.SetSurface({80, 40}, 1);
	Root.Dispatch({EMonaInput::Move, {10, 10}});
	const auto Paint = Root.Update();
	ASSERT_EQ(Paint->size(), 2u);
	EXPECT_EQ(Layers->GetCachedDesiredSize(), FVector2f(24, 20));
	EXPECT_EQ(Paint->back().Color, 2u);
	EXPECT_TRUE(B->IsHovered());
	EXPECT_EQ(Root.Pick({1, 1}), A);
	ASSERT_TRUE(Layers->SetSlot(A, 2));
	EXPECT_EQ(Root.Pick({10, 10}), A);
	EXPECT_EQ(Root.GetSnapshot(), Paint);
	EXPECT_TRUE(A->IsHovered());
	EXPECT_FALSE(B->IsHovered());
	EXPECT_EQ(Root.Update()->back().Color, 1u);
	A->SetCollapsed(true);
	EXPECT_EQ(Root.Pick({10, 10}), B);
	ASSERT_TRUE(Layers->RemoveChild(A));
	EXPECT_EQ(Root.Update()->size(), 1u);
	A->SetCollapsed(false);
	auto Row = std::make_shared<MVerticalBox>();
	ASSERT_TRUE(Row->AddChild(A, FMonaBoxSize::Fill()));
	ASSERT_TRUE(Layers->AddChild(Row, -1));
	EXPECT_EQ(Root.Update()->front().Bounds.Max.y, 40);
}

TEST_F(FMonaRetainedTests, GridSizesSpansAndClipsNarrowTracks)
{
	FMonaWidgetRoot Root;
	auto Grid = std::make_shared<MGridPanel>();
	auto Wide = std::make_shared<MBox>(FVector2f{90, 40}, 1);
	auto A = std::make_shared<MBox>(FVector2f{60, 10}, 2);
	auto B = std::make_shared<MBox>(FVector2f{12, 10}, 3);
	EXPECT_FALSE(Grid->AddChild(A, {.Column = -1}));
	EXPECT_FALSE(Grid->AddChild(A, {.Row = 1, .RowSpan = std::numeric_limits<int32>::max()}));
	EXPECT_FALSE(Grid->AddChild(A, {.ColumnSpan = 0}));
	ASSERT_TRUE(Grid->AddChild(Wide, {.ColumnSpan = 2, .RowSpan = 2}));
	ASSERT_TRUE(Grid->AddChild(A));
	ASSERT_TRUE(Grid->AddChild(B, {.Column = 1, .Row = 1}));
	Root.SetSurface({140, 80}, 1);
	Root.SetContent(Grid);
	auto Auto = Root.Update();
	ASSERT_EQ(Auto->size(), 3u);
	EXPECT_EQ(Grid->GetCachedDesiredSize(), FVector2f(105, 40));
	EXPECT_EQ(Auto->back().Bounds, (FMonaRect{{60, 20}, {105, 40}}));
	EXPECT_FALSE(Grid->SetColumnFill(FMonaGridCell::MaxTracks, 1));
	EXPECT_FALSE(Grid->SetRowFill(1, -1));
	ASSERT_TRUE(Grid->SetColumnFill(1, 1));
	ASSERT_TRUE(Grid->SetRowFill(1, 1));
	auto Fill = Root.Update();
	EXPECT_EQ(Fill->back().Bounds, (FMonaRect{{60, 20}, {140, 80}}));
	EXPECT_EQ(Fill->front().Bounds.Max, Fill->back().Bounds.Max);
	EXPECT_EQ(Root.Pick({60, 20}), B);
	EXPECT_EQ(Root.Pick({58, 25}), Wide);
	Root.SetSurface({30, 10}, 1);
	auto Narrow = Root.Update();
	ASSERT_EQ(Narrow->size(), 2u);
	EXPECT_EQ(Narrow->back().Clip.Max, FVector2f(30, 10));
	ASSERT_TRUE(Grid->RemoveChild(Wide));
	ASSERT_TRUE(Grid->SetSlot(B, {.Column = 2, .Row = 1}));
	Root.SetSurface({120, 60}, 1);
	EXPECT_EQ(Root.Update()->back().Bounds.Min.x, 108);
	B->SetCollapsed(true);
	Root.Update();
	EXPECT_EQ(Grid->GetCachedDesiredSize(), FVector2f(60, 10));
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

TEST_F(FMonaRetainedTests, InheritingParentCanArrangeAVisibleChildOutsideItsOwnHitRect)
{
	struct FOffsetPanel final : MPanel
	{
		FMonaRect Placement;
		EMonaClipping Policy = EMonaClipping::Inherit;
		auto GetClipping() const -> EMonaClipping override { return Policy; }
		auto OnArrangeChildren(FMonaRect, const FArrangeChild& Arrange) const -> void override
		{
			Arrange(*GetChildren().front(), Placement);
		}
	};
	for (const auto Policy : {EMonaClipping::Inherit, EMonaClipping::ClipToBounds, EMonaClipping::OnDemand})
	{
		FMonaWidgetRoot Root;
		auto Host = std::make_shared<FOffsetPanel>();
		auto Panel = std::make_shared<FOffsetPanel>();
		auto Leaf = std::make_shared<MBox>(FVector2f{24, 16}, 1);
		Host->Placement = {{-12, 0}, {-2, 16}};
		Panel->Placement = {{0, 0}, {24, 16}};
		Panel->Policy = Policy;
		ASSERT_TRUE(Panel->AddChild(Leaf));
		ASSERT_TRUE(Host->AddChild(Panel));
		ASSERT_TRUE(Root.SetContent(Host));
		ASSERT_TRUE(Root.SetSurface({80, 40}, 1));
		const auto List = Root.Update();
		EXPECT_FALSE(Panel->GetArrangedGeometry().IsArranged());
		if (Policy == EMonaClipping::Inherit)
		{
			ASSERT_EQ(List->size(), 1u);
			EXPECT_EQ(Root.Pick({2, 2}), Leaf);
		}
		else
		{
			EXPECT_TRUE(List->empty());
			EXPECT_EQ(Root.Pick({2, 2}), Host);
		}
	}
}

TEST_F(FMonaRetainedTests, SharedPaintClipPreservesSiblingHitsAtFractionalScale)
{
	for (const int Count : {2, 40})
	{
		FMonaWidgetRoot Root;
		auto Stack = std::make_shared<MVerticalBox>();
		std::vector<std::shared_ptr<MBox>> Rows;
		for (int I = 0; I < Count; ++I)
		{
			auto Row = std::make_shared<MBox>(FVector2f{40, 16}, I + 1);
			ASSERT_TRUE(Stack->AddChild(Row));
			Rows.push_back(Row);
		}
		ASSERT_TRUE(Root.SetContent(Stack));
		ASSERT_TRUE(Root.SetSurface({40, 16.f * Count}, 1.25f));
		const auto List = Root.Update();
		ASSERT_EQ(List->size(), Count);
		for (int I = 0; I < Count; ++I)
		{
			const auto& Box = List->at(I);
			EXPECT_EQ(Box.Clip, Stack->GetArrangedGeometry().PaintClip);
			EXPECT_EQ(Rows[I]->GetArrangedGeometry().Clip, Box.Bounds);
			EXPECT_EQ(Root.Pick({10, 20.f * I}), Rows[I]);
			EXPECT_EQ(Root.Pick({10, 20.f * I + 19}), Rows[I]);
		}
		EXPECT_FALSE(Root.Pick({10, 20.f * Count}));
	}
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
	EXPECT_EQ(Second->GetArrangedGeometry().Clip.Min, FVector2f(0, 25));
	EXPECT_EQ(List->at(1).Clip.Min, FVector2f(0, 0));
	EXPECT_EQ(List->at(1).Clip.Max, FVector2f(100, 40));
	EXPECT_EQ(Root.Pick({0, 49}), First);
	EXPECT_EQ(Root.Pick({0, 50}), Second);
	EXPECT_FALSE(Root.Pick({0, 80}));
	EXPECT_FALSE(Root.Pick({200, 1}));
	First->SetCollapsed(true);
	EXPECT_EQ(Root.Pick({0, 0}), Second);
	EXPECT_EQ(Stack->GetCachedDesiredSize(), FVector2f(40, 25));
	EXPECT_EQ(Root.Update()->size(), 1u);
	EXPECT_FALSE(Root.SetSurface({1, 1}, 0));
	ASSERT_TRUE(Root.SetSurface({}, 1));
	EXPECT_TRUE(Root.Update()->empty());
	EXPECT_FALSE(Root.Pick({0, 0}));
}

TEST_F(FMonaRetainedTests, RemovingLeavesDiscardsPendingMeasurement)
{
	FMonaWidgetRoot Root;
	auto Stack = std::make_shared<MVerticalBox>();
	auto A = std::make_shared<FMeasureLeaf>(FVector2f{30, 20}, 1);
	auto B = std::make_shared<FMeasureLeaf>(FVector2f{30, 20}, 2);
	Stack->AddChild(A);
	Stack->AddChild(B);
	Root.SetContent(Stack);
	Root.SetSurface({30, 40}, 1);
	Root.Update();
	A->Remeasure();
	ASSERT_TRUE(Stack->RemoveChild(A));
	A.reset();
	EXPECT_EQ(Root.Pick({5, 5}), B);
	B->Remeasure();
	Root.SetContent(nullptr);
	EXPECT_TRUE(Root.Update()->empty());
}

TEST_F(FMonaRetainedTests, CollapsedBranchPublishesLatestLeafStateWhenShown)
{
	FMonaWidgetRoot Root;
	auto Branch = std::make_shared<MVerticalBox>();
	auto Leaf = std::make_shared<FMeasureLeaf>(FVector2f{30, 20}, 1);
	ASSERT_TRUE(Branch->AddChild(Leaf));
	Branch->SetCollapsed(true);
	ASSERT_TRUE(Root.SetSurface({40, 40}, 1));
	ASSERT_TRUE(Root.SetContent(Branch));
	const auto Hidden = Root.Update();
	Leaf->SetColor(2);
	Leaf->Remeasure();
	EXPECT_EQ(Root.Update(), Hidden);
	Branch->SetCollapsed(false);
	const auto Shown = Root.Update();
	ASSERT_EQ(Shown->size(), 1u);
	EXPECT_EQ(Shown->front().Color, 2u);
	EXPECT_EQ(Branch->GetCachedDesiredSize(), FVector2f(30, 20));
}

TEST_F(FMonaRetainedTests, PickingUsesUpdatedLeafSizesBeforePaintPublication)
{
	struct FLeaf final : MBox
	{
		using MBox::MBox;
		float Extra = 0;
		auto Request() -> void { Invalidate(EMonaInvalidateWidgetReason::MeasureLeaf); }
		auto ComputeDesiredSize() const -> FVector2f override
		{
			return MBox::ComputeDesiredSize() + FVector2f{0, Extra};
		}
	};
	auto A = std::make_shared<FLeaf>(FVector2f{40, 20}, 1);
	auto B = std::make_shared<FLeaf>(FVector2f{40, 20}, 2);
	auto Stack = std::make_shared<MVerticalBox>();
	ASSERT_TRUE(Stack->AddChild(A));
	ASSERT_TRUE(Stack->AddChild(B));
	FMonaWidgetRoot Root;
	Root.SetContent(Stack);
	Root.SetSurface({40, 60}, 1);
	auto Old = Root.Update();
	B->Request();
	A->Request();
	B->Request();
	EXPECT_EQ(Root.Pick({1, 22}), B);
	EXPECT_EQ(Root.GetSnapshot(), Old);

	A->Extra = 5;
	A->Request();
	B->Request();
	EXPECT_EQ(Root.Pick({1, 22}), A);
	EXPECT_EQ(Stack->GetCachedDesiredSize(), FVector2f(40, 45));
	EXPECT_EQ(Root.Update()->back().Bounds.Min.y, 25);
}

TEST_F(FMonaRetainedTests, OrderedLayoutMatchesFullTraversalAcrossReuseScaleAndVisibility)
{
	struct FLeaf final : MBox
	{
		using MBox::MBox;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto Refresh(EMonaInvalidateWidgetReason Reason) -> void { Invalidate(Reason); }
	};
	FMonaWidgetRoot Root;
	struct FStack final : MVerticalBox { using MContainerWidget::SetChildOrder; };
	auto Stack = std::make_shared<FStack>();
	auto A = std::make_shared<FLeaf>(FVector2f{40, 40}, 1);
	auto B = std::make_shared<FLeaf>(FVector2f{40, 40}, 2);
	Stack->AddChild(A);
	Root.SetContent(Stack);
	Root.SetSurface({80, 90}, 1.25f);
	Root.Update();
	ASSERT_TRUE(Root.SetFocus(A));
	auto Compare = [&] {
		const auto Current = Root.Update();
		const auto Size = Stack->GetCachedDesiredSize();
		const auto Focus = Root.GetFocus();
		const auto Within = Stack->HasFocusWithin();
		const auto Path = Root.GetBubblePath({5, 5});
		const auto Hit = Root.Pick({10, 81});
		Root.RequestFullRebuild();
		const auto Full = Root.Update();
		EXPECT_EQ(Stack->GetCachedDesiredSize(), Size);
		EXPECT_EQ(Root.GetFocus(), Focus);
		EXPECT_EQ(Stack->HasFocusWithin(), Within);
		EXPECT_EQ(Root.Pick({10, 81}), Hit);
		const auto Reference = Root.GetBubblePath({5, 5});
		ASSERT_EQ(Reference.size(), Path.size());
		for (size_t I = 0; I < Path.size(); ++I)
		{
			EXPECT_EQ(Reference[I].Widget, Path[I].Widget);
			EXPECT_EQ(Reference[I].Geometry.Clip, Path[I].Geometry.Clip);
		}
		ASSERT_EQ(Current->size(), Full->size());
		for (size_t I = 0; I < Full->size(); ++I)
		{
			EXPECT_EQ(Current->at(I).Bounds, Full->at(I).Bounds);
			EXPECT_EQ(Current->at(I).Clip, Full->at(I).Clip);
			EXPECT_EQ(Current->at(I).Color, Full->at(I).Color);
		}
	};
	ASSERT_TRUE(Stack->AddChild(B));
	Compare();
	ASSERT_TRUE(Stack->SetChildOrder({B, A}));
	Compare();
	EXPECT_EQ(Root.GetFocus(), A);
	A->SetCollapsed(true);
	Compare();
	EXPECT_FALSE(Root.GetFocus());
	EXPECT_FALSE(A->GetArrangedGeometry().IsArranged());
	A->SetCollapsed(false);
	Root.SetSurface({80, 90}, 2);
	Compare();
	B->Refresh(EMonaInvalidateWidgetReason::MeasureLeaf);
	ASSERT_TRUE(Stack->RemoveChild(B));
	ASSERT_TRUE(Stack->AddChild(B));
	EXPECT_FALSE(B->GetArrangedGeometry().IsArranged());
	Compare();
	A->Refresh(EMonaInvalidateWidgetReason::Clipping);
	Compare();
	B->Refresh(EMonaInvalidateWidgetReason::Volatility);
	Compare();
}

TEST_F(FMonaRetainedTests, MeasurementCanScheduleTheNextPassWithoutReenteringLayout)
{
	struct FLeaf final : MBox
	{
		using MBox::MBox;
		mutable int Measures = 0;
		std::function<void()> Request;
		auto Refresh() -> void { Invalidate(EMonaInvalidateWidgetReason::MeasureLeaf); }
		auto ComputeDesiredSize() const -> FVector2f override
		{
			if (++Measures < 3) Request();
			return MBox::ComputeDesiredSize();
		}
	};
	FMonaWidgetRoot Root;
	auto Leaf = std::make_shared<FLeaf>(FVector2f{20, 20}, 1);
	Leaf->Request = [&] { Leaf->Refresh(); };
	Root.SetSurface({40, 40}, 1);
	Root.SetContent(Leaf);
	for (int Pass = 1; Pass <= 3; ++Pass)
	{
		Root.Update();
		EXPECT_EQ(Leaf->Measures, Pass);
	}
	const auto Last = Root.GetSnapshot();
	EXPECT_EQ(Root.Update(), Last);
}

TEST_F(FMonaRetainedTests, PaintTraversalDefersTreeEditsAndKeepsNextPublicationDirty)
{
	struct FDeferredBox final : MBox
	{
		using MBox::MBox;
		mutable std::function<void()> Edit;
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			MBox::OnPaint(Out, Bounds, Clip);
			if (Edit) std::exchange(Edit, {})();
		}
	};
	FMonaWidgetRoot Root;
	auto Stack = std::make_shared<MVerticalBox>();
	auto A = std::make_shared<FDeferredBox>(FVector2f{40, 20}, 1);
	auto B = std::make_shared<FMeasureLeaf>(FVector2f{40, 20}, 2);
	Stack->AddChild(A);
	Root.SetContent(Stack);
	Root.SetSurface({40, 40}, 1);
	A->Edit = [&] {
		EXPECT_TRUE(Stack->AddChild(B));
		EXPECT_FALSE(B->IsMounted());
	};
	EXPECT_EQ(Root.Update()->size(), 1u);
	A->Edit = [&] { B->Remeasure(); };
	EXPECT_EQ(Root.Update()->size(), 2u);
	const auto Next = Root.Update();
	EXPECT_EQ(Root.Update(), Next);

	A->Edit = [&] { B->Remeasure(); };
	A->SetColor(3);
	Root.Update();
	ASSERT_TRUE(Stack->RemoveChild(B));
	ASSERT_TRUE(Stack->AddChild(B));
	Root.Update();
	const auto Recycled = Root.GetSnapshot();
	EXPECT_EQ(Root.Update(), Recycled);
}

TEST_F(FMonaRetainedTests, CleanUpdatesReuseSnapshotsAndEditsPreservePriorPublications)
{
	FMonaWidgetRoot Root, Other;
	auto Box = std::make_shared<MBox>(FVector2f{30, 20}, 1);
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
	Box->SetColor(2);
	Box->SetColor(3);
	EXPECT_EQ(Root.GetSnapshot(), First);
	EXPECT_EQ(Root.Update()->at(0).Color, 3u);
	EXPECT_EQ(First->at(0).Color, 1u);
	Box->SetSize({30, 40});
	EXPECT_EQ(Root.Pick({10, 30}), Box);
	EXPECT_EQ(Root.Update()->at(0).Bounds.Max.y, 40);
	EXPECT_TRUE(Root.SetSurface({80, 80}, 2));
	EXPECT_EQ(Root.Pick({10, 60}), Box);
	EXPECT_EQ(Other.Update(), Independent);
}

namespace
{
	enum class EEditEvent { Begin, Preview, Commit, Cancel, Unchanged };

	class FDragBox final : public MBox
	{
	public:
		FDragBox() : MBox({40, 40}, 1) {}
		auto SupportsKeyboardFocus() const -> bool override { return true; }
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

TEST_F(FMonaRetainedTests, DisabledBranchesOccludeAndLoseOwnership)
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
	Layers->AddChild(Back);
	Layers->AddChild(Front);
	Front->AddChild(Child);
	Root.SetSurface({40, 40}, 1);
	Root.SetContent(Layers);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {4, 4}}));
	EXPECT_TRUE(Child->HasCapture() && Child->HasFocus());
	EXPECT_TRUE(Front->HasFocusWithin());
	EXPECT_FALSE(Front->ShouldShowFocusWithin());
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
	EXPECT_TRUE(Back->ShouldShowFocusWithin());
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
		case EStop::Collapse: Parent->SetCollapsed(true); break;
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

TEST_F(FMonaRetainedTests, ReparentDuringBubbleRevokesOldPathsBeforeTheNextEvent)
{
	struct FBranch final : MPanel
	{
		int Keys = 0, Moves = 0;
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::KeyDown) ++Keys;
			else if (Event.Type == EMonaInput::Move) ++Moves;
			else return {};
			return {true};
		}
	};
	struct FLeaf final : MBox
	{
		FLeaf() : MBox({20, 20}, 1) {}
		std::function<void()> MoveToSibling;
		int LostFocus = 0, LostCapture = 0;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::Down) return {.bHandled = true, .bFocus = true, .bCapture = true};
			if (Event.Type == EMonaInput::KeyDown && MoveToSibling) MoveToSibling();
			if (Event.Type == EMonaInput::FocusLost) ++LostFocus;
			if (Event.Type == EMonaInput::CaptureLost) ++LostCapture;
			return {};
		}
	};
	FMonaWidgetRoot Root;
	auto Parent = std::make_shared<FBranch>();
	auto Before = std::make_shared<FBranch>();
	auto After = std::make_shared<FBranch>();
	auto Leaf = std::make_shared<FLeaf>();
	ASSERT_TRUE(Parent->AddChild(After));
	ASSERT_TRUE(Parent->AddChild(Before));
	ASSERT_TRUE(Before->AddChild(Leaf));
	ASSERT_TRUE(Root.SetSurface({20, 20}, 1));
	ASSERT_TRUE(Root.SetContent(Parent));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {5, 5}}));
	EXPECT_TRUE(Before->HasFocusWithin());
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {50, 50}}));
	EXPECT_EQ(Before->Moves, 1);
	Leaf->MoveToSibling = [&] {
		EXPECT_TRUE(Before->RemoveChild(Leaf));
		EXPECT_TRUE(After->AddChild(Leaf));
	};
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::F}));
	Leaf->MoveToSibling = {};
	EXPECT_EQ(Before->Keys, 1);
	EXPECT_EQ(After->Keys, 0);
	EXPECT_EQ(Parent->Keys, 0);
	EXPECT_EQ(Leaf->LostFocus, 1);
	EXPECT_EQ(Leaf->LostCapture, 1);
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_FALSE(Parent->HasFocusWithin());
	ASSERT_EQ(Leaf->GetParent(), After);
	ASSERT_TRUE(Root.SetFocus(Leaf));
	EXPECT_TRUE(After->HasFocusWithin());
	EXPECT_FALSE(Before->HasFocusWithin());
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::F}));
	EXPECT_EQ(After->Keys, 1);
	EXPECT_EQ(Before->Keys, 1);
	EXPECT_EQ(Parent->Keys, 0);
}

TEST_F(FMonaRetainedTests, RemovedRequesterDoesNotTakeFocus)
{
	struct FRemoveOnDown final : MWidget
	{
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type != EMonaInput::Down) return {};
			std::static_pointer_cast<MPanel>(GetParent())->RemoveChild(shared_from_this());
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
			if (Event.Type == EMonaInput::KeyDown && Event.Key == EKey::Tab) return {};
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
	Stack->SetCollapsed(true);
	EXPECT_FALSE(Root.SetFocus(A));
}

TEST_F(FMonaRetainedTests, FocusRequestsCannotSurviveIneligibilityRecyclingOrHostCancellation)
{
	struct FField final : MBox
	{
		FField() : MBox({60, 20}, 1) {}
		using MWidget::RequestFocus;
		bool Eligible = true;
		int Receipts = 0, Losses = 0;
		std::function<void()> Lost;
		auto SupportsKeyboardFocus() const -> bool override { return Eligible; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::FocusReceived) ++Receipts;
			if (Event.Type == EMonaInput::FocusLost)
			{
				++Losses;
				EXPECT_FALSE(HasFocus());
				if (Lost) Lost();
			}
			if (Event.Type == EMonaInput::Down) return {.bHandled = true, .bFocus = true};
			return {};
		}
	};
	FMonaWidgetRoot Root;
	auto Parent = std::make_shared<MPanel>();
	auto Row = std::make_shared<MVerticalBox>();
	auto A = std::make_shared<FField>();
	auto B = std::make_shared<FField>();
	auto C = std::make_shared<FField>();
	Parent->AddChild(Row);
	Row->AddChild(A);
	Row->AddChild(B);
	Row->AddChild(C);
	Root.SetSurface({60, 40}, 1);
	Root.SetContent(Parent);
	ASSERT_TRUE(Root.SetFocus(A));
	ASSERT_TRUE(Root.SetFocus(A));
	EXPECT_EQ(A->Receipts, 1);
	EXPECT_TRUE(Parent->HasFocusWithin());
	A->Eligible = false;
	EXPECT_FALSE(Root.SetFocus(A));
	A->Eligible = true;
	B->Eligible = false;
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {2, 22}}));
	EXPECT_EQ(Root.GetFocus(), A);
	B->Eligible = true;
	A->Lost = [&] {
		EXPECT_EQ(Root.GetFocus(), B);
		B->Eligible = false;
	};
	EXPECT_FALSE(Root.SetFocus(B));
	EXPECT_EQ(B->Receipts, 0);
	EXPECT_EQ(B->Losses, 1);
	EXPECT_FALSE(Root.GetFocus());
	ASSERT_TRUE(Root.SetFocus(C)); // Offscreen but mounted.
	C->Lost = [&] {
		Row->RemoveChild(A);
		Row->AddChild(A);
		A->RequestFocus();
	};
	B->Eligible = true;
	ASSERT_TRUE(Root.SetFocus(B));
	EXPECT_EQ(A->Receipts, 1);
	B->Lost = [&] { A->RequestFocus(); };
	Root.CancelInteraction();
	EXPECT_FALSE(Root.GetFocus());
	EXPECT_EQ(B->Losses, 2);
}

TEST_F(FMonaRetainedTests, NavigationDoesNotAdvanceAgainAfterLayoutRedirectsFocus)
{
	struct FStop final : MBox
	{
		FStop() : MBox({20, 20}, 1) {}
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnHoverChanged(bool Inside) -> void override { if (Inside) RequestFocus(); }
	};
	FMonaWidgetRoot Root;
	auto Group = std::make_shared<MVerticalBox>();
	auto A = std::make_shared<FStop>();
	auto B = std::make_shared<FStop>();
	Group->AddChild(A);
	Group->AddChild(B);
	Root.SetSurface({40, 20}, 1);
	Root.SetContent(Group);
	Root.Dispatch({EMonaInput::Move, {10, 30}});
	ASSERT_TRUE(Root.SetFocus(A));
	Root.SetSurface({40, 40}, 1);
	EXPECT_FALSE(Root.Navigate(EMonaNavigation::Next));
	EXPECT_EQ(Root.GetFocus(), B);
	Root.SetSurface({40, 20}, 1);
	Root.Update();
	ASSERT_TRUE(Root.SetFocus(A));
	Root.SetSurface({40, 40}, 1);
	EXPECT_FALSE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
	EXPECT_EQ(Root.GetFocus(), B);
}

TEST_F(FMonaRetainedTests, SemanticActionsCarrySourceWithoutSynthesizingKeys)
{
	struct FStop final : MBox
	{
		FStop() : MBox({40, 20}, 1) {}
		std::vector<FMonaInput> Events;
		mutable EMonaInputSource NavigationSource = EMonaInputSource::Direct;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			Events.push_back(Event);
			if (Event.Type == EMonaInput::Down) return {.bHandled = true, .bFocus = true};
			if (Event.GetAction() == EMonaAction::Accept)
				return {.bHandled = true, .Navigation = EMonaNavigation::Next};
			return {};
		}
		auto OnNavigation(EMonaNavigation, EMonaInputSource Source) const -> FMonaNavigationReply override
		{
			NavigationSource = Source;
			return {};
		}
	};
	auto A = std::make_shared<FStop>();
	auto B = std::make_shared<FStop>();
	auto Stack = std::make_shared<MVerticalBox>();
	Stack->AddChild(A);
	Stack->AddChild(B);
	FMonaWidgetRoot Root;
	Root.SetContent(Stack);
	Root.SetSurface({40, 40}, 1);
	ASSERT_TRUE(Root.Navigate(EMonaNavigation::Next));
	ASSERT_EQ(A->Events.back().Source, EMonaInputSource::Direct);
	ASSERT_FALSE(Root.Dispatch({.Type = EMonaInput::Action}));
	ASSERT_EQ(A->Events.size(), 1u);
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Action, .Source = EMonaInputSource::Gamepad,
		.Action = EMonaAction::Accept}));
	ASSERT_EQ(A->Events.size(), 3u);
	EXPECT_EQ(A->Events[1].Type, EMonaInput::Action);
	EXPECT_EQ(A->Events[1].Key, EKey::None);
	EXPECT_EQ(A->Events[1].Source, EMonaInputSource::Gamepad);
	EXPECT_EQ(A->NavigationSource, EMonaInputSource::Gamepad);
	EXPECT_EQ(A->Events.back().Source, EMonaInputSource::Gamepad);
	ASSERT_EQ(Root.GetFocus(), B);
	EXPECT_EQ(B->Events.back().Source, EMonaInputSource::Gamepad);
	EXPECT_EQ(B->Events.back().FocusCause, EMonaFocusCause::Navigation);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
	EXPECT_EQ(B->NavigationSource, EMonaInputSource::Keyboard);
	EXPECT_EQ(A->Events.back().Source, EMonaInputSource::Keyboard);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {5, 25}}));
	EXPECT_EQ(B->Events.back().Source, EMonaInputSource::Pointer);
	ASSERT_TRUE(Root.Navigate(EMonaNavigation::Previous, EMonaInputSource::Gamepad));
	EXPECT_EQ(B->NavigationSource, EMonaInputSource::Gamepad);
	EXPECT_EQ(A->Events.back().Source, EMonaInputSource::Gamepad);
}

TEST_F(FMonaRetainedTests, NavigationBubblesBeforeDefaultsAndHonorsLogicalBoundaries)
{
	struct FStop final : MBox
	{
		FStop() : MBox({20, 20}, 1) {}
		using MWidget::RequestFocus;
		bool Eat = false;
		std::function<void()> Redirect;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type != EMonaInput::KeyDown) return {};
			if (Event.Key == EKey::Tab && Redirect) Redirect();
			if (Event.Key == EKey::A) return {.bHandled = true, .Navigation = EMonaNavigation::Next};
			return {.bHandled = Eat};
		}
	};
	struct FGroup final : MPanel
	{
		FMonaNavigationReply Rule;
		auto OnNavigation(EMonaNavigation, EMonaInputSource) const -> FMonaNavigationReply override { return Rule; }
	};
	FMonaWidgetRoot Root, Other;
	auto Stack = std::make_shared<MVerticalBox>();
	auto Group = std::make_shared<FGroup>();
	auto A = std::make_shared<FStop>();
	auto B = std::make_shared<FStop>();
	auto C = std::make_shared<FStop>();
	auto Foreign = std::make_shared<FStop>();
	Other.SetContent(Foreign);
	Root.SetSurface({100, 100}, 1);
	Root.SetContent(Stack);
	auto Tab = [&](EKeyModFlags Mods = EKeyModFlags::None) {
		return Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab, 0, Mods});
	};
	EXPECT_FALSE(Tab());
	Stack->AddChild(Group);
	Group->AddChild(A);
	EXPECT_TRUE(Tab(EKeyModFlags::Shift));
	EXPECT_TRUE(Tab());
	EXPECT_EQ(Root.GetFocus(), A);
	Group->AddChild(B);
	Stack->AddChild(C);
	A->Eat = true;
	EXPECT_TRUE(Tab());
	EXPECT_EQ(Root.GetFocus(), A);
	A->Eat = false;
	for (auto Mod : {EKeyModFlags::Control, EKeyModFlags::Alt, EKeyModFlags::Super}) EXPECT_FALSE(Tab(Mod));
	EXPECT_FALSE(Root.Dispatch({EMonaInput::KeyUp, {}, EKey::Tab}));
	EXPECT_FALSE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 9}));
	EXPECT_EQ(Root.GetFocus(), A);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::A}));
	EXPECT_EQ(Root.GetFocus(), B);
	Group->Rule = {EMonaNavigationRule::Stop};
	EXPECT_TRUE(Tab());
	EXPECT_EQ(Root.GetFocus(), B);
	Group->Rule = {EMonaNavigationRule::Wrap};
	EXPECT_TRUE(Tab());
	EXPECT_EQ(Root.GetFocus(), A);
	EXPECT_TRUE(Tab(EKeyModFlags::Shift));
	EXPECT_EQ(Root.GetFocus(), B);
	Group->Rule = {EMonaNavigationRule::Explicit, Foreign};
	EXPECT_FALSE(Tab());
	EXPECT_EQ(Root.GetFocus(), B);
	Other.SetContent({});
	Foreign.reset();
	EXPECT_FALSE(Tab());
	EXPECT_EQ(Root.GetFocus(), B);
	Group->Rule = {EMonaNavigationRule::Explicit, C};
	C->SetEnabled(false);
	EXPECT_FALSE(Tab());
	C->SetEnabled(true);
	ASSERT_TRUE(Tab());
	EXPECT_EQ(Root.GetFocus(), C);
	ASSERT_TRUE(Tab());
	EXPECT_EQ(Root.GetFocus(), A);
	Group->Rule = {};
	A->Redirect = [&] { C->RequestFocus(); };
	Tab();
	EXPECT_EQ(Root.GetFocus(), C);
	Group->SetCollapsed(true);
	EXPECT_TRUE(Tab(EKeyModFlags::Shift));
	EXPECT_EQ(Root.GetFocus(), C);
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

TEST_F(FMonaRetainedTests, CommandsWaitForStableUnhandledFocusAndNoCapture)
{
	using namespace Durin;
	struct FField final : MBox
	{
		FField() : MBox({40, 40}, 1) {}
		std::function<void()> Redirect;
		bool bConsume = false;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::Down) return {.bHandled = true, .bFocus = true, .bCapture = true};
			if (Event.Type != EMonaInput::KeyDown) return {};
			if (Redirect) Redirect();
			return {bConsume};
		}
		auto GetCommandList() const -> std::shared_ptr<const FMonaUICommandList> override { return Actions; }
		std::shared_ptr<FMonaUICommandList> Actions = std::make_shared<FMonaUICommandList>();
	};
	FMonaWidgetRoot Root;
	auto Box = std::make_shared<MVerticalBox>();
	auto A = std::make_shared<FField>();
	auto B = std::make_shared<FField>();
	Box->AddChild(A);
	Box->AddChild(B);
	ASSERT_TRUE(Root.SetSurface({120, 120}, 1));
	ASSERT_TRUE(Root.SetContent(Box));
	ASSERT_TRUE(Root.SetFocus(A));
	FMonaInputBindingManager Registry;
	Registry.RegisterContext({"Editor"});
	auto Command = Registry.RegisterCommand("Editor", "Delete", {EKey::Delete});
	int Count = 0;
	A->Actions->MapAction(Command, {[&] { ++Count; }});
	auto Press = [&] { return Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Delete}); };
	A->bConsume = true;
	EXPECT_TRUE(Press());
	A->bConsume = false;
	A->Redirect = [&] { B->RequestFocus(); };
	Press();
	ASSERT_EQ(Root.GetFocus(), B);
	A->Redirect = {};
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {5, 5}}));
	ASSERT_EQ(Root.GetCapture(), A);
	Press();
	EXPECT_EQ(Count, 0);
	Root.Dispatch({EMonaInput::Up, {5, 5}});
	EXPECT_TRUE(Press());
	EXPECT_EQ(Count, 1);
}

TEST_F(FMonaRetainedTests, CommandScopesShadowDisabledBindingsAndRespectExactChords)
{
	using namespace Durin;
	FMonaInputBindingManager Registry;
	ASSERT_TRUE(Registry.RegisterContext({"Viewport"}));
	ASSERT_TRUE(Registry.RegisterContext({"Tree"}));
	const auto Focus = Registry.RegisterCommand("Viewport", "Focus", {EKey::F});
	const auto Local = Registry.RegisterCommand("Tree", "Focus", {EKey::F});
	ASSERT_TRUE(Focus && Local);
	auto Parent = std::make_shared<FMonaUICommandList>();
	FMonaUICommandList List(Parent);
	int Count = 0;
	bool Enabled = false;
	ASSERT_TRUE(Parent->MapAction(Focus, {[&] { ++Count; }}));
	EXPECT_TRUE(List.ProcessCommandBindings(Focus->ActiveChord, false));
	EXPECT_FALSE(List.ProcessCommandBindings(Focus->ActiveChord, true));
	EXPECT_FALSE(List.ProcessCommandBindings({EKey::F, EKeyModFlags::Control}, false));
	ASSERT_TRUE(List.MapAction(Local, {[&] { Count += 10; }, [&] { return Enabled; }, true}));
	EXPECT_FALSE(List.MapAction(Focus, {[] {}}));
	EXPECT_FALSE(List.MapAction(Local, {[] {}}));
	EXPECT_FALSE(List.CanExecuteAction(Local));
	EXPECT_FALSE(List.TryExecuteAction(Local));
	EXPECT_FALSE(List.ProcessCommandBindings(Focus->ActiveChord, false));
	EXPECT_EQ(Count, 1);
	Enabled = true;
	EXPECT_TRUE(List.ProcessCommandBindings(Local->ActiveChord, true));
	EXPECT_EQ(Count, 11);
	EXPECT_TRUE(List.UnmapAction(Local));
	EXPECT_TRUE(List.TryExecuteAction(Focus));
	EXPECT_EQ(Count, 12);
	Parent.reset();
	EXPECT_FALSE(List.CanExecuteAction(Focus));
	EXPECT_FALSE(List.ProcessCommandBindings(Focus->ActiveChord, false));
}

TEST_F(FMonaRetainedTests, UnboundCommandsRequireExplicitInvocationAndCanUnmapThemselves)
{
	using namespace Durin;
	FMonaUICommandList List;
	FMonaInputBindingManager Registry;
	ASSERT_TRUE(Registry.RegisterContext({"Panel"}));
	const auto Close = Registry.RegisterCommand("Panel", "Close");
	ASSERT_TRUE(List.MapAction(Close, {[&] { EXPECT_TRUE(List.UnmapAction(Close)); }}));
	ASSERT_TRUE(List.MapAction(Registry.RegisterCommand("Panel", "Clear"), {[] {}}));
	EXPECT_FALSE(List.ProcessCommandBindings({}, false));
	EXPECT_TRUE(List.TryExecuteAction(Close));
	EXPECT_FALSE(List.TryExecuteAction(Close));
}

TEST_F(FMonaRetainedTests, MenuMetadataFollowsBindingAndTargetLifetime)
{
	using namespace Durin;
	FMonaInputBindingManager Manager;
	ASSERT_TRUE(Manager.RegisterContext({"Workspace"}));
	auto Toggle = Manager.RegisterCommand("Workspace", "Toggle", {EKey::F5}, "Play", "Stop");
	ASSERT_TRUE(Toggle);
	bool Current = true;
	auto Outer = std::make_shared<FMonaUICommandList>();
	FMonaUICommandList List(Outer, [&] { return [&] { return Current; }; });
	int Queries = 0;
	ASSERT_TRUE(Outer->MapAction(Toggle, {[] { ADD_FAILURE(); }, [] { return false; }, false,
		[&] { ++Queries; return true; }}));
	EXPECT_EQ(Toggle->GetLabel(), "Play");
	const auto State = List.QueryActionState(Toggle);
	EXPECT_FALSE(State.bEnabled);
	EXPECT_EQ(Toggle->GetLabel(State.bChecked), "Stop");
	EXPECT_EQ(Toggle->ActiveChord.ToString(), "F5");
	ASSERT_TRUE(Manager.SetActiveChord(Toggle, {EKey::Space, EKeyModFlags::Control}));
	EXPECT_EQ(Toggle->ActiveChord.ToString(), "Ctrl+Space");
	ASSERT_TRUE(Manager.SetActiveChord(Toggle, {}));
	EXPECT_TRUE(Toggle->ActiveChord.ToString().empty());
	Current = false;
	EXPECT_FALSE(List.QueryActionState(Toggle).bChecked);
	Current = true;
	ASSERT_TRUE(Manager.UnregisterContext("Workspace"));
	EXPECT_FALSE(List.QueryActionState(Toggle).bChecked);
	EXPECT_EQ(Queries, 1);
}

TEST_F(FMonaRetainedTests, CommandStateDiscardsBindingRetiredDuringQuery)
{
	using namespace Durin;
	FMonaInputBindingManager Manager;
	ASSERT_TRUE(Manager.RegisterContext({"Workspace"}));
	auto Toggle = Manager.RegisterCommand("Workspace", "Toggle");
	FMonaUICommandList List;
	ASSERT_TRUE(List.MapAction(Toggle, {[] {}, {}, false, [&] {
		List.UnmapAction(Toggle);
		return true;
	}}));
	const auto State = List.QueryActionState(Toggle);
	EXPECT_FALSE(State.bEnabled);
	EXPECT_FALSE(State.bChecked);
}

TEST_F(FMonaRetainedTests, BindingContextsRejectConflictsAndRetireOldHandles)
{
	using namespace Durin;
	FMonaInputBindingManager Registry;
	EXPECT_FALSE(Registry.RegisterContext({"Tree", "Editor"}));
	ASSERT_TRUE(Registry.RegisterContext({"Editor"}));
	ASSERT_TRUE(Registry.RegisterContext({"Tree", "Editor"}));
	EXPECT_FALSE(Registry.RegisterContext({"Tree"}));
	const auto Focus = Registry.RegisterCommand("Editor", "Focus", {EKey::F});
	const auto Search = Registry.RegisterCommand("Tree", "Search", {EKey::F, EKeyModFlags::Control});
	ASSERT_TRUE(Focus && Search);
	EXPECT_EQ(Registry.FindCommand("Tree", "Search"), Search);
	EXPECT_FALSE(Registry.RegisterCommand("Tree", "Search"));
	EXPECT_FALSE(Registry.RegisterCommand("Tree", "Other", Focus->DefaultChord));
	EXPECT_FALSE(Registry.RegisterCommand("Editor", "Other", Search->DefaultChord));
	EXPECT_FALSE(Registry.SetActiveChord(Focus, Search->ActiveChord));
	EXPECT_FALSE(Registry.SetActiveChord(Search, Focus->ActiveChord));
	EXPECT_EQ(Search->ActiveChord, Search->DefaultChord);
	FMonaUICommandList List;
	int Count = 0;
	ASSERT_TRUE(List.MapAction(Search, {[&] { ++Count; }}));
	ASSERT_TRUE(Registry.SetActiveChord(Search, {EKey::G}));
	EXPECT_FALSE(List.ProcessCommandBindings(Search->DefaultChord, false));
	EXPECT_TRUE(List.ProcessCommandBindings({EKey::G}, false));
	ASSERT_TRUE(Registry.SetActiveChord(Search, {}));
	EXPECT_FALSE(List.ProcessCommandBindings({EKey::G}, false));
	EXPECT_TRUE(List.TryExecuteAction(Search));
	ASSERT_TRUE(Registry.SetActiveChord(Search, Search->DefaultChord));
	EXPECT_TRUE(List.ProcessCommandBindings(Search->DefaultChord, false));
	EXPECT_FALSE(Registry.UnregisterContext("Editor"));
	ASSERT_TRUE(Registry.UnregisterContext("Tree"));
	EXPECT_FALSE(List.TryExecuteAction(Search));
	EXPECT_FALSE(Registry.SetActiveChord(Search, {EKey::G}));
	ASSERT_TRUE(Registry.RegisterContext({"Tree", "Editor"}));
	const auto NewSearch = Registry.RegisterCommand("Tree", "Search", Search->DefaultChord);
	ASSERT_TRUE(NewSearch);
	EXPECT_FALSE(List.TryExecuteAction(NewSearch));
	EXPECT_FALSE(List.ProcessCommandBindings(NewSearch->ActiveChord, false));
	EXPECT_EQ(Count, 3);
}

TEST_F(FMonaRetainedTests, DoubleClickIsOnePrimaryPairInDesktopUnitsAndDragCancelsRelease)
{
	using namespace Durin;
	struct FReceiver final : MBox
	{
		FReceiver() : MBox({80, 40}, 1) {}
		int Downs = 0, Ups = 0, Pairs = 0, Activations = 0;
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::Down)
			{
				++Downs;
				if (Event.bDoubleClick) ++Pairs;
				return {.bHandled = true, .bDetectDrag = true};
			}
			if (Event.Type == EMonaInput::Up)
			{
				++Ups;
				if (Event.bDoubleClick) ++Activations;
				return {.bHandled = true, .bRelease = true};
			}
			return {};
		}
	};
	FMonaWidgetRoot Root;
	Root.SetSurface({80, 40}, 2.f);
	Root.SetDoubleClickSettings(.25, {2, 3});
	auto Box = std::make_shared<FReceiver>();
	ASSERT_TRUE(Root.SetContent(Box));
	auto Click = [&](double Time, FVector2f Point = {20, 20}, EKeyModFlags Mods = EKeyModFlags::None) {
		EXPECT_TRUE(Root.Dispatch({.Type = EMonaInput::Down, .Position = Point, .Mods = Mods}, Time));
		EXPECT_TRUE(Root.Dispatch({EMonaInput::Up, Point}, Time));
	};
	Click(1);
	Click(1.25, {22, 23});
	Click(1.3);
	EXPECT_EQ(Box->Downs, 3);
	EXPECT_EQ(Box->Ups, 3);
	EXPECT_EQ(Box->Pairs, 1);
	EXPECT_EQ(Box->Activations, 1);
	Click(2);
	Click(2.1, {23, 20});
	Click(2.2, {23, 20}, EKeyModFlags::Shift);
	Click(2.3);
	Root.Dispatch({EMonaInput::ContextMenu, {20, 20}});
	Click(2.4);
	Root.CancelInteraction();
	Click(2.5);
	EXPECT_EQ(Box->Pairs, 1);
	Root.Dispatch({EMonaInput::Down, {20, 20}}, 2.6);
	Root.Dispatch({EMonaInput::Move, {34, 20}});
	Root.Dispatch({EMonaInput::Up, {20, 20}});
	EXPECT_EQ(Box->Pairs, 2);
	EXPECT_EQ(Box->Activations, 1);
	Click(3);
	Root.Dispatch({EMonaInput::Down, {20, 20}}, 3.1);
	Root.LoseCapture();
	Root.Dispatch({EMonaInput::Up, {20, 20}});
	Click(3.2);
	Root.SetContent(nullptr);
	ASSERT_TRUE(Root.SetContent(Box));
	Click(3.3);
	EXPECT_EQ(Box->Activations, 1);
}
