#include "Feedback/ProgressTrack.h"
#include "Feedback/SlowTaskDialog.h"
#include "Application/MonaApplication.h"
#include "CoreGlobals.h"
#include "Editor/EditorEngine.h"
#include "Editor/EditorWindowPresentation.h"
#include "Misc/Time.h"
#include "Templates/SmartPointers.h"
#include "Widgets/MControls.h"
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
			auto Scroll = std::make_shared<MScrollBox>();
			auto Text = std::make_shared<MVerticalBox>();
			Text->AddChild(Title);
			Text->AddChild(Message);
			Text->AddChild(Details);
			Scroll->AddChild(Text);
			AddChild(Scroll, FMonaBoxSize::Fill(), {.Padding = {18, 14, 18, 8}});
			AddChild(Track, {}, {.Padding = {22, 0, 22, 12}});
			auto Footer = std::make_shared<MHorizontalBox>();
			Footer->AddChild(Elapsed, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
			Cancel = MNew<MButton>({.Caption = "Cancel", .OnClick = [Weak = std::weak_ptr(SharedThis(this))] { if (auto View = Weak.lock()) View->RequestCancel(); }});
			Footer->AddChild(Cancel);
			AddChild(Footer, {}, {.Padding = {18, 0, 18, 14}});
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
		std::shared_ptr<MWrappedLabel> Title = std::make_shared<MWrappedLabel>("", &FMonaStyles::Heading);
		std::shared_ptr<MWrappedLabel> Message = std::make_shared<MWrappedLabel>("");
		std::shared_ptr<MWrappedLabel> Details = std::make_shared<MWrappedLabel>("", &FMonaStyles::Caption);
		std::shared_ptr<MProgressTrack> Track = std::make_shared<MProgressTrack>();
		std::shared_ptr<MLabel> Elapsed = std::make_shared<MLabel>("", &FMonaStyles::Caption);
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (!Event.IsCancel()) return {};
			RequestCancel();
			return {true};
		}
	};

	FSlowTaskDialogPresenter::~FSlowTaskDialogPresenter() { Close(); }

	auto FSlowTaskDialogPresenter::Close() -> void
	{
		auto Panel = std::exchange(Window, {});
		View.reset();
		Owner = nullptr;
		NextRefresh = 0;
		if (!Panel || !Mona::FMonaApplication::IsInitialized() || !Panel->IsMounted()) return;
		Panel->RequestDestroyWindow();
		Mona::FMonaApplication::Get().FlushPendingWindowDestroys();
	}

	auto FSlowTaskDialogPresenter::Update(const std::optional<FSlowTaskSnapshot>& Task, const FFeedbackContext* Context) -> bool
	{
		if (!Task || Task->Status != ESlowTaskStatus::Running || !Mona::FMonaApplication::IsInitialized()
			|| IsEngineExitRequested() || (!Mount && (!GEditor || GEditor->IsShutdownRequested() || !GEditor->GetCapabilities().bPresentWorkspace)))
		{
			Close();
			return false;
		}
		auto& App = Mona::FMonaApplication::Get();
		if (Window && (!Window->IsMounted() || Owner != Context || View->Id != Task->Id)) Close();
		if (Window)
		{
			const bool Cancel = View->TakeCancel();
			View->Update(*Task);
			return Cancel && Task->bCanCancel && !Task->bCancelRequested;
		}
		if (!App.CanAddModalWindow() || App.GetActiveModalWindow()) return false;
		auto Panel = std::make_shared<MWindow>();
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
		Mona::FMonaApplication::Get().TickModalWindow(Window);
		// Deliver a click before the caller checks cancellation or starts the next step.
		Tick(Context);
	}
}
