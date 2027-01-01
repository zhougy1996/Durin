#include "Feedback/ProgressTrack.h"
#include "Feedback/SlowTaskDialog.h"
#include "Framework/Application/SlateApplication.h"
#include "CoreGlobals.h"
#include "Editor/EditorEngine.h"
#include "Editor/EditorWindowPresentation.h"
#include "Framework/WorkspaceDialogForm.h"
#include "Misc/Time.h"
#include "Templates/SmartPointers.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"
#include "Widgets/MScrollBox.h"
#include "Widgets/MWindow.h"

namespace Durin
{
	class MSlowTaskProgress final : public MVerticalBox
	{
	public:
		std::shared_ptr<MButton> Cancel;
		uint64 Id = 0;

		auto Build() -> void
		{
			auto Scroll = MNew<MScrollBox>({});
			auto Text = MNew<MVerticalBox>({});
			Text->AddSlot({.Content = Title});
			Text->AddSlot({.Content = Message});
			Text->AddSlot({.Content = Details});
			Scroll->AddSlot({.Content = Text});
			AddSlot({.Content = Scroll, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {18, 14, 18, 8}}});
			AddSlot({.Content = Track, .Layout = {.Padding = {22, 0, 22, 12}}});
			Cancel = MNew<MButton>({.Caption = "Cancel", .OnClick = [Weak = std::weak_ptr(SharedThis(this))] { if (auto View = Weak.lock()) View->RequestCancel(); }});
			AddDialogFooter(*this, Cancel, {}, Elapsed);
		}

		auto RequestCancel() -> void
		{
			if (State != ECancel::Ready) return;
			State = ECancel::Pending;
			Cancel->SetEnabled(false);
		}
		auto TakeCancel() -> bool
		{
			if (State != ECancel::Pending) return false;
			State = ECancel::Sent;
			return true;
		}

		auto Update(const FSlowTaskSnapshot& Task) -> void
		{
			Id = Task.Id;
			const bool Canceling = State == ECancel::Sent || Task.bCancelRequested;
			Title->SetText(Task.Title.empty() ? Task.Message : Task.Title);
			Message->SetText(Canceling ? "Canceling..." : Task.Message);
			Message->SetCollapsed(!Canceling && (Task.Message.empty() || Task.Title.empty() || Task.Title == Task.Message));
			Details->SetText(Task.Details);
			Details->SetCollapsed(Task.Details.empty());
			Track->Update(Task);
			Elapsed->SetText((Task.Fraction ? std::format("{:.0f}%   ", *Task.Fraction * 100.) : "")
				+ std::format("{:.1f} s elapsed", Task.ElapsedSeconds));
			if (!Canceling) State = Task.bCanCancel ? ECancel::Ready : ECancel::Hidden;
			else State = ECancel::Sent;
			Cancel->SetCollapsed(!Task.bCanCancel);
			Cancel->SetEnabled(State == ECancel::Ready);
			Cancel->SetText(Canceling ? "Canceling" : "Cancel");
		}

	private:
		enum class ECancel { Hidden, Ready, Pending, Sent };
		ECancel State = ECancel::Hidden;
		std::shared_ptr<MWrappedLabel> Title = MNew<MWrappedLabel>({.Text = "", .Role = "Heading"});
		std::shared_ptr<MWrappedLabel> Message = MNew<MWrappedLabel>({.Text = ""});
		std::shared_ptr<MWrappedLabel> Details = MNew<MWrappedLabel>({.Text = "", .Role = "Caption"});
		std::shared_ptr<MProgressTrack> Track = std::make_shared<MProgressTrack>();
		std::shared_ptr<MLabel> Elapsed = MNew<MLabel>({.Text = "", .Role = "Caption"});
		auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
		{
			if (!Event.IsCancel()) return FMonaReply::Unhandled();
			RequestCancel();
			return FMonaReply::Handled();
		}
	};

	FSlowTaskDialogPresenter::~FSlowTaskDialogPresenter() { Close(); }

	auto FSlowTaskDialogPresenter::Close() -> void
	{
		auto Panel = std::exchange(Window, {});
		View.reset();
		Owner = nullptr;
		NextRefresh = 0;
		if (!Panel || !Mona::FSlateApplication::IsInitialized() || !Panel->IsMounted()) return;
		Panel->RequestDestroyWindow();
		Mona::FSlateApplication::Get().FlushPendingWindowDestroys();
	}

	auto FSlowTaskDialogPresenter::Update(const std::optional<FSlowTaskSnapshot>& Task, const FFeedbackContext* Context) -> bool
	{
		if (!Task || Task->Status != ESlowTaskStatus::Running || !Mona::FSlateApplication::IsInitialized()
			|| IsEngineExitRequested() || (!Mount && (!GEditor || GEditor->IsShutdownRequested() || !GEditor->GetCapabilities().bPresentWorkspace)))
		{
			Close();
			return false;
		}
		auto& App = Mona::FSlateApplication::Get();
		if (Window && (!Window->IsMounted() || Owner != Context || View->Id != Task->Id)) Close();
		if (Window)
		{
			const bool Cancel = View->TakeCancel();
			View->Update(*Task);
			return Cancel && Task->bCanCancel && !Task->bCancelRequested;
		}
		if (!App.CanAddModalWindow() || App.GetActiveModalWindow()) return false;
		auto Panel = MNew<MWindow>({});
		Panel->SetTitle("Working");
		auto Progress = std::make_shared<MSlowTaskProgress>();
		Progress->Build();
		Progress->Update(*Task);
		Panel->SetCloseRequestHandler([Weak = std::weak_ptr(Progress)] {
			if (auto Current = Weak.lock()) Current->RequestCancel();
		});
		auto Parent = App.GetActiveTopLevelWindow();
		const bool Mounted = Mount ? Mount(Panel, Progress) : MountEditorWindow(Panel, Progress, {460, 194}, {320, 160});
		if (!Mounted) return false;
		if (!App.AddModalWindow(Panel, {.Parent = Parent, .InitialFocus = Task->bCanCancel ? Progress->Cancel : nullptr, .bSlowTaskWindow = true}))
		{
			if (Panel->IsMounted()) Panel->RequestDestroyWindow();
			App.FlushPendingWindowDestroys();
			return false;
		}
		Owner = Context;
		View = std::move(Progress);
		Window = std::move(Panel);
		return false;
	}

	auto FSlowTaskDialogPresenter::Tick(const std::optional<FSlowTaskSnapshot>& Task) -> bool
	{
		return Update(Task, nullptr);
	}

	auto FSlowTaskDialogPresenter::Tick(FFeedbackContext& Context) -> std::optional<FSlowTaskSnapshot>
	{
		auto Task = Context.GetVisibleTask();
		if (Update(Task, &Context) && Context.RequestCancel(Task->Id))
		{
			Task = Context.GetVisibleTask();
			Update(Task, &Context);
		}
		return Task;
	}

	auto FSlowTaskDialogPresenter::TickBlocking(FFeedbackContext& Context) -> void
	{
		const double Now = FTime::Seconds();
		const auto Task = Context.GetVisibleTask();
		// Throttle only repeated draws. Completion and a new task must change input ownership immediately.
		if (Window && Owner == &Context && Task && Task->Id == View->Id && Now < NextRefresh) return;
		if (Update(Task, &Context)) Context.RequestCancel(Task->Id);
		if (!Window) return;
		NextRefresh = Now + 1. / 30.;
		Mona::FSlateApplication::Get().TickModalWindow(Window);
		// Deliver a click before the caller checks cancellation or starts the next step.
		Tick(Context);
	}
}
