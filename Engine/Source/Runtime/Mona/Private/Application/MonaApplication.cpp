#include "Framework/Application/SlateApplication.h"
#include "Styling/MonaNamedStyleSet.h"
#include "Styling/MonaWindowStyle.h"
#include "Application/TextInputMethod.h"
#include <exception>
#include "Application/MonaPopupWindows.h"
#include "Misc/Time.h"
#include "Templates/GuardValue.h"
#include "Threading/RunnableThread.h"
#include "Rendering/MonaElementBatcher.h"
#include "Framework/Commands/UICommandList.h"

#include "Profiling/Profiling.h"

#include "CoreGlobals.h"

#include "Application/MonaWindowHelper.h"
#include "Fonts/MonaFontServices.h"
#include "ApplicationCore.h"
#include "Rendering/MonaRenderer.h"
#include "Rendering/MonaSurfaceSubmission.h"
#include "Styling/MonaCoreStyle.h"
#include "Widgets/MWindow.h"

namespace Durin::Mona
{
	namespace
	{
		auto GetRootWindow(const std::shared_ptr<MWindow>& InWindow) -> std::shared_ptr<MWindow>
		{
			std::shared_ptr<MWindow> RootWindow = InWindow;
			while (RootWindow != nullptr)
			{
				const std::shared_ptr<MWindow> ParentWindow = RootWindow->GetParentWindow();
				if (ParentWindow == nullptr)
				{
					break;
				}
				RootWindow = ParentWindow;
			}
			return RootWindow;
		}

		auto QueueWindowHierarchyForDestroy(const std::shared_ptr<MWindow>& InWindow, std::vector<std::shared_ptr<MWindow>>& WindowDestroyQueue, std::vector<std::shared_ptr<MWindow>>& NewlyQueuedWindows) -> void
		{
			if (InWindow == nullptr)
			{
				return;
			}

			if (std::ranges::contains(WindowDestroyQueue, InWindow)) return;
			for (const auto& ChildWindow : InWindow->GetChildWindows())
			{
				QueueWindowHierarchyForDestroy(ChildWindow, WindowDestroyQueue, NewlyQueuedWindows);
			}
			WindowDestroyQueue.push_back(InWindow);
			NewlyQueuedWindows.push_back(InWindow);
		}
	}

	std::shared_ptr<FSlateApplication> FSlateApplication::CurrentApplication = nullptr;

	FSlateApplication::~FSlateApplication() = default;

	auto FSlateApplication::Create() -> void
	{
		requiref(!CurrentApplication, "Mona application already initialized.");
		MonaCoreStyle::Get();
		CurrentApplication = std::shared_ptr<FSlateApplication>(new FSlateApplication());
		WarmUpFonts();
		GApp = CurrentApplication;
	}

	auto FSlateApplication::Shutdown() -> void
	{
		if (!CurrentApplication) return;
		CurrentApplication->CloseAllWindowsImmediately();
		CurrentApplication->Renderer.reset();
		CurrentApplication.reset();
		GApp.reset();
		DURIN_DEBUG(STR("Application shut down"));
	}

	auto FSlateApplication::Get() -> FSlateApplication&
	{
		return *CurrentApplication;
	}

	auto FSlateApplication::IsInitialized() -> bool
	{
		return CurrentApplication != nullptr;
	}

	auto FSlateApplication::Tick() -> void
	{
		PumpPlatformEvents();
	}

	auto FSlateApplication::PumpPlatformEvents() -> void
	{
		PumpPlatformEvents(0.0);
	}

	auto FSlateApplication::GetActiveTopLevelWindow() -> std::shared_ptr<MWindow>
	{
		return std::as_const(*this).GetActiveTopLevelWindow();
	}

	auto FSlateApplication::FDesktopUser::CloseToolTip() -> void
	{
		ToolTips.Close();
		if (auto Popup = ActiveToolTipWindow.lock()) Popup->Hide();
		ActiveToolTipWindow.reset();
	}

	struct FNativeSurface
	{
		FNativeSurface(MWindow& InWindow, FMonaApplicationBase& Session) : Window(InWindow), Root(Session) {}

		MWindow& Window; // Owned by Root.
		FMonaWidgetRoot Root;
		bool bNativePopups = false;
		bool bHintFailed = false;
		FPopupWindows Popups;

		auto PopupWorkArea() const -> std::optional<FMonaRect>
		{
			if (!bNativePopups) return {};
			FVector2f Point;
			if (auto Anchor = Root.GetPopupAnchor()) Point = Anchor->GetArrangedGeometry().Clip.Min;
			else if (auto Tip = Root.GetToolTipTarget(); Tip && !bHintFailed) Point = Tip->Position;
			else return {};
			const auto Origin = Window.GetScreenPosition();
			FIntPoint Min, Max;
			if (!Window.GetNativeWindow()->IsVisible()
				|| !GetPopupWorkArea(FIntPoint(Root.GetSummonLocation().value_or(FVector2d(Origin + Point * DesktopScale))), Min, Max)) return {};
			return FMonaRect{(FVector2f(Min) - Origin) / DesktopScale, (FVector2f(Max) - Origin) / DesktopScale};
		}

		std::weak_ptr<MWidget> DefaultFocus;

		auto Activate() -> void
		{
			if (!Root.GetFocus())
				if (auto Target = DefaultFocus.lock()) Root.SetFocus(Target);
		}

		FVector2f Logical{};
		// Desktop units place windows. The root consumes framebuffer pixels.
		float DesktopScale = 1;
		float PixelsPerClientUnit = 1;

		auto DesktopToPixels(FVector2d Desktop) const -> FVector2f
		{
			return FVector2f(Window.GetWindowGeometryInScreen().DesktopToClient(Desktop)) * PixelsPerClientUnit;
		}
		FMonaElementBatcher Batcher;
		std::optional<FMonaSurfaceSubmission> Submission;

		auto SyncGeometry() -> void
		{
			const auto Geometry = Window.GetWindowGeometryInScreen();
			const float NewScale = Geometry.Scale;
			const auto Size = Geometry.GetLogicalSize();
			const auto Pixels = Window.GetViewportSize();
			const float Ratio = Geometry.ClientSize.x > 0 && Pixels.x > 0 ? Pixels.x / Geometry.ClientSize.x : 1.f;
			const bool ScaleChanged = DesktopScale != NewScale || PixelsPerClientUnit != Ratio;
			Root.SetDesktopGeometry(std::static_pointer_cast<MWindow>(Window.shared_from_this()), FVector2d(Window.GetScreenPosition()), NewScale);
			if (!ScaleChanged && Logical == Size) return;
			Submission.reset();
			if (ScaleChanged && (Root.GetCapture() || Root.IsDragDropping())) Root.CancelInteraction();
			DesktopScale = NewScale;
			Logical = Size;
			PixelsPerClientUnit = Ratio;
			Root.SetSurface(Logical, DesktopScale * Ratio);
		}

		auto Dispatch(FMonaInput Event) -> void
		{
			SyncGeometry();
			if (Event.DesktopPosition) Event.Position = DesktopToPixels(*Event.DesktopPosition);
#if defined(__APPLE__)
			// Use the workspace shortcut modifier only inside retained UI. Game input stays physical.
			if (Event.Has(EKeyModFlags::Super) && !Event.Has(EKeyModFlags::Control))
				Event.Mods = (Event.Mods & ~EKeyModFlags::Super) | EKeyModFlags::Control;
#endif
			if (Event.Type == EMonaInput::Down)
			{
				const auto Settings = GetDoubleClickSettings();
				Root.SetDoubleClickSettings(Settings.Interval, Settings.HalfExtent);
			}
			Root.Dispatch(Event);
		}
	};

	auto FSlateApplication::CanAddModalWindow() const -> bool
	{
		return GIsGameThreadIdInitialized && IsInGameThread() && CurrentApplication.get() == this && Renderer && !IsEngineExitRequested()
			&& !bModalEntryBlocked
			&& (Modals.empty() || Surfaces.contains(Modals.back().Window.get()));
	}

	auto FSlateApplication::IsBlockedByModal(const std::shared_ptr<FGenericWindow>& Window) const -> bool
	{
		if (Modals.empty()) return false;
		const auto& ActiveModal = Modals.back().Window;
		if (ActiveModal->GetNativeWindow() == Window) return false;
		for (auto Host = FindWindowByPlatformWindow(Window); Host; Host = Host->GetParentWindow())
			if (Host == ActiveModal) return false;
		return true;
	}

	auto FSlateApplication::AddModalWindow(std::shared_ptr<MWindow> Window, FMonaModalWindowArgs Args) -> bool
	{
		if (!CanAddModalWindow() || (Args.bSlowTaskWindow && Args.OnTick)
			|| !Window || Window->IsPopupWindow() || Window->GetParentWindow()
			|| Window == GetActiveModalWindow() || (Args.InitialFocus && !Window->ContainsWidget(Args.InitialFocus))) return false;
		auto Parent = Args.Parent ? Args.Parent : GetActiveModalWindow();
		if (Parent && (Parent == Window || Parent->IsPopupWindow() || !std::ranges::contains(Windows, Parent)
			|| RetiredWindows.contains(Parent->GetNativeWindow()) || IsBlockedByModal(Parent->GetNativeWindow()))) return false;

		// The host may already have mounted a hidden surface to configure its style and placement.
		auto KeepAlive = CurrentApplication;
		const TGuardValue ChangingModal(bModalEntryBlocked, true);
		if (Surfaces.contains(Window.get()))
		{
			if (Window->GetNativeWindow()->IsVisible() || FindGameInput(Window->GetNativeWindow())) return false;
		}
		else if (!AddNativeWindow(Window, false))
		{
			FlushPendingWindowDestroys();
			return false;
		}
		const auto Native = Window->GetNativeWindow();
		auto Previous = GetFocusedWindow();
		if (Parent) Parent->AddChildWindow(Window);
		Modals.push_back({Window, Previous, {}, Args.bSlowTaskWindow});
		std::exception_ptr Failure;
		try
		{
			CancelDragDrop();
			User.CloseToolTip();
			// A menu can belong to a different surface than the focused window.
			DismissAllMenus();
			if (auto Surface = FindSurface(Previous)) Modals.back().ReturnFocus = FMonaFocusReturn(Surface->Root.GetFocus());
			for (auto Hosts = Windows; const auto& Host : Hosts)
				if (auto It = Surfaces.find(Host.get()); It != Surfaces.end() && IsBlockedByModal(Host->GetNativeWindow()))
					RequestDestroyWindow(It->second->Popups.DetachFrom(0));
			if (Previous) OnWindowFocus(Previous, false);
			if (Args.InitialFocus) SetSurfaceDefaultFocus(Window, Args.InitialFocus);
			if (Surfaces.contains(Window.get()))
			{
				Window->ShowWindow();
				Native->Focus();
				if (Native->IsFocused()) OnWindowFocus(Native, true);
				if (!Args.bSlowTaskWindow) RunModalLoop(Window, Args.OnTick);
				else if (Native->IsVisible() && Surfaces.contains(Window.get()) && !IsEngineExitRequested()) return true;
			}
		}
		catch (...)
		{
			Failure = std::current_exception();
		}
		if (Surfaces.contains(Window.get())) RequestDestroyWindow(Window);
		FlushPendingWindowDestroys();
		if (Failure) std::rethrow_exception(Failure);
		return !Args.bSlowTaskWindow;
	}

	auto FSlateApplication::RetireModalWindows() -> void
	{
		const TGuardValue ChangingModal(bModalEntryBlocked, true);
		while (!Modals.empty() && !Surfaces.contains(Modals.back().Window.get()))
		{
			auto Modal = std::move(Modals.back());
			Modals.pop_back();
			Modal.Window->HideWindow();
			auto Previous = Modal.Previous.lock();
			if (!Previous || IsEngineExitRequested() || RetiredWindows.contains(Previous)
				|| IsBlockedByModal(Previous) || !Previous->IsVisible() || Previous->IsMinimized()) continue;
			Previous->Focus();
			if (Previous->IsFocused()) OnWindowFocus(Previous, true);
			if (auto Surface = FindSurface(Previous); Surface && User.HasFocus(Previous))
				Modal.ReturnFocus.Restore();
		}
	}

	auto FSlateApplication::TickModalWindow(std::shared_ptr<MWindow> Window) -> void
	{
		if (!CanAddModalWindow() || Modals.empty() || !Modals.back().bSlowTaskWindow || Modals.back().Window != Window) return;
		const TGuardValue Updating(bModalEntryBlocked, true);
		PumpPlatformEvents();
		if (!IsEngineExitRequested() && GetActiveModalWindow() == Window) PresentModalWindow(Window);
	}

	auto FSlateApplication::PresentModalWindow(const std::shared_ptr<MWindow>& Window) -> void
	{
		PrepareSurfaces();
		if (IsEngineExitRequested() || !Surfaces.contains(Window.get())) return;
		SubmitSurfaces();
		Renderer->FlushCommands();
	}

	auto FSlateApplication::RunModalLoop(const std::shared_ptr<MWindow>& Window, const std::function<void()>& OnTick) -> void
	{
		// A submission fence does not start another frame or pump engine tasks.
		auto Live = [&] {
			return !IsEngineExitRequested() && Surfaces.contains(Window.get()) && Window->GetNativeWindow()->IsVisible();
		};
		while (Live())
		{
			const double Start = FTime::Seconds();
			if (OnTick)
			{
				const TGuardValue AllowNested(bModalEntryBlocked, false);
				OnTick();
			}
			if (!Live()) break;
			PresentModalWindow(Window);
			if (!Live()) break;
			const double Interval = Window->IsMinimized() ? 0.1 : 1.0 / 60.0;
			PumpPlatformEvents(std::max(0.0, Interval - (FTime::Seconds() - Start)));
		}
	}

	auto FSlateApplication::AddNativeWindow(const std::shared_ptr<MWindow>& Window, bool bShow) -> bool
	{
		if (!Renderer || !Window || Window->GetParentWindow() || std::ranges::contains(Windows, Window)
			|| Renderer->HasViewport(*Window)) return false;
		// A synthetic window may supply geometry without owning an OS handle.
		// Real startup windows must pass the ownership checks in AttachNativeSurface.
		if (const auto Native = Window->GetNativeWindow())
		{
			if (Native->GetOSNativeWindowHandle() || FindWindowByPlatformWindow(Native) || RetiredWindows.contains(Native))
				return false;
		}
		if (!MountNativeSurface(Window, true)) return false;
		if (bShow) Window->ShowWindow();
		return true;
	}

	auto FSlateApplication::AddWindowAsNativeChild(const std::shared_ptr<MWindow>& Window,
		const std::shared_ptr<MWindow>& Parent, bool bShow) -> bool
	{
		auto It = Surfaces.find(Parent.get());
		if (It == Surfaces.end() || std::ranges::contains(WindowDestroyQueue, Parent) || IsBlockedByModal(Parent->GetNativeWindow())) return false;
		auto Owner = It->second;
		if (!AddNativeWindow(Window, false)) return false;
		if (!Surfaces.contains(Parent.get()) || IsBlockedByModal(Parent->GetNativeWindow()))
		{
			RequestDestroyWindow(Window);
			return false;
		}
		Parent->AddChildWindow(Window);
		SetSurfaceStyleSource(Window, Owner->Root.GetStyleSource());
		if (bShow) Window->ShowWindow();
		return true;
	}

	auto FSlateApplication::AttachNativeSurface(const std::shared_ptr<MWindow>& Window) -> bool
	{
		if (!Renderer || !Window || Window->GetParentWindow() || Surfaces.contains(Window.get())
			|| Renderer->HasViewport(*Window) || std::ranges::contains(WindowDestroyQueue, Window)) return false;
		const auto Native = Window->GetNativeWindow();
		if (!Native || Native->IsVisible() || FindWindowByPlatformWindow(Native) != Window || FindGameInput(Native)) return false;
		return MountNativeSurface(Window, false);
	}

	auto FSlateApplication::MountNativeSurface(const std::shared_ptr<MWindow>& Window, bool bRegister) -> bool
	{
		// Mount locally so any failure unmounts the tree without retiring the platform window.
		auto Surface = std::make_shared<FNativeSurface>(*Window, *this);
		if (!Surface->Root.SetContent(Window)) return false;
		// Vulkan resolves its presentation target through the registered application window.
		// Registration reads the mounted state to choose the native monitor scaling policy.
		if (bRegister && !AddWindow(Window, false)) return false;
		if (!Renderer->CreateSurfaceViewport(Window))
		{
			if (bRegister) RequestDestroyWindow(Window);
			return false;
		}
		Surface->bNativePopups = Renderer->SupportsNativePopups();
		Surfaces.emplace(Window.get(), std::move(Surface));
		return true;
	}

	auto FSlateApplication::FindSurface(const std::shared_ptr<FGenericWindow>& Platform) const -> std::shared_ptr<FNativeSurface>
	{
		if (Surfaces.empty() || RetiredWindows.contains(Platform)) return {};
		auto Window = FindWindowByPlatformWindow(Platform);
		while (Window && Window->IsPopupWindow()) Window = Window->GetParentWindow();
		const auto It = Surfaces.find(Window.get());
		return It == Surfaces.end() ? nullptr : It->second;
	}

	auto FSlateApplication::SetSurfaceDefaultFocus(const std::shared_ptr<MWindow>& Window, const std::shared_ptr<MWidget>& Target) -> bool
	{
		const auto It = Surfaces.find(Window.get());
		if (It == Surfaces.end() || (Target && !Window->ContainsWidget(Target))) return false;
		auto Surface = It->second;
		Surface->DefaultFocus = Target;
		const auto Native = Window->GetNativeWindow();
		if (User.HasFocus(Native)) Surface->Activate();
		else if (User.Focus.expired() && Native && Native->IsFocused()) OnWindowFocus(Native, true);
		return true;
	}

	auto FSlateApplication::SetSurfaceStyleSet(const std::shared_ptr<MWindow>& Window, std::shared_ptr<const FMonaNamedStyleSet> Style) -> bool
	{
		const auto It = Surfaces.find(Window.get());
		if (It == Surfaces.end()) return false;
		It->second->Root.SetStyleSet(std::move(Style));
		return true;
	}

	auto FSlateApplication::SetSurfaceStyleSource(const std::shared_ptr<MWindow>& Window, std::shared_ptr<const FMonaStyleSource> Source) -> bool
	{
		const auto It = Surfaces.find(Window.get());
		if (It == Surfaces.end()) return false;
		It->second->Root.SetStyleSource(std::move(Source));
		return true;
	}

	auto FSlateApplication::SetDragPreview(FMonaPopupLayer Layer, FVector2f Desktop, float Scale) -> bool
	{
		auto Surface = User.PointerSurface.lock();
		if (!Layer.Elements || Layer.MenuId || !IsDragDropping() || !Surface || !Surface->bNativePopups || Surface->bHintFailed)
		{
			if (User.DragPreview.Elements) User.CloseToolTip();
			User.DragPreview = {};
			return false;
		}
		User.DragPreview = std::move(Layer);
		User.PreviewPosition = Desktop;
		User.PreviewScale = Scale;
		return true;
	}

	auto FSlateApplication::PresentPopup(const std::shared_ptr<MWindow>& Owner, FNativeSurface& Surface,
		FMonaPopupLayer Layer, FVector2f Origin, float Scale, size_t Depth) -> bool
	{
		auto& Popups = Surface.Popups;
		if (!Layer.Elements) return false;
		const auto Logical = Layer.Bounds.Max - Layer.Bounds.Min;
		const auto Size = Logical * Scale;
		const FVector2f Pixels{std::ceil(Size.x), std::ceil(Size.y)};
		const auto Start = Origin + Layer.Bounds.Min * Scale;
		const FVector2f Position{std::round(Start.x), std::round(Start.y)};
		const bool IsToolTip = !Layer.MenuId;
		if (!IsToolTip && Depth < Popups.Menus.size() && Popups.Menus[Depth]->MenuId != Layer.MenuId)
			RequestDestroyWindow(Popups.DetachFrom(Depth));
		auto Popup = IsToolTip ? Popups.ToolTip : Depth < Popups.Menus.size() ? Popups.Menus[Depth] : nullptr;
		if (!Popup)
		{
			// Only a cache miss needs a new native handle. Complete the previous
			// branch before the platform can allocate its replacement.
			FlushPendingWindowDestroys();
			if (!Surfaces.contains(Owner.get())) return false;
			if (Depth && Popups.Menus.size() != Depth) return false;
			const auto Parent = Depth ? Popups.Menus.back()->Window : Owner;
			uint64 NativeUs = 0;
			FScopedMicrosecondTimer Timer(NativeUs);
			auto Child = MNew<MWindow>({});
			Child->bPopupWindow = true;
			Child->bInputTransparent = IsToolTip;
			Child->SetWindowDecorationMode(EWindowDecorationMode::None);
			Child->ReshapeWindow(Position, Pixels);
			Parent->AddChildWindow(Child);
			if (!AddWindow(Child, false))
			{
				Parent->RemoveChildWindow(Child);
				return false;
			}
			Timer.Stop();
			if (!Renderer->CreateSurfaceViewport(Child))
			{
				RequestDestroyWindow(Child);
				return false;
			}
			DURIN_TRACE("Popup created owner={} window={} type={} depth={} menu={} nativeUs={} platform={}",
				static_cast<void*>(Owner.get()), static_cast<void*>(Child.get()), IsToolTip ? "tooltip" : "menu", Depth, Layer.MenuId,
				NativeUs, static_cast<void*>(Child->GetNativeWindow().get()));
			Popup = std::make_shared<FPopupWindow>();
			Popup->Window = Child;
			Popup->MenuId = Layer.MenuId;
			if (IsToolTip) Popups.ToolTip = Popup;
			else
			{
				if (!GetMenuStack().OnWindowCreated(Layer.MenuId, Child, Parent))
				{
					RequestDestroyWindow(Child);
					return false;
				}
				Popups.Menus.push_back(Popup);
			}
		}
		if (IsToolTip) User.ActiveToolTipWindow = Popup;
		Popup->Present(Layer, Logical, Position, Pixels);
		return true;
	}

	auto FSlateApplication::PumpPlatformEvents(double WaitTimeoutSeconds) -> void
	{
		FMonaWakeSchedule Work;
		if (WaitTimeoutSeconds > 0.0)
		{
			const double Now = FTime::Seconds();
			Work = GetWakeSchedule(Now);
			WaitTimeoutSeconds = Work.LimitWait(Now, WaitTimeoutSeconds);
		}
		if (WaitTimeoutSeconds > 0.0)
		{
			WaitForEvents(WaitTimeoutSeconds);
			FlushPendingWindowDestroys();
		}
		else
		{
			PollEvents();
		}
		ProcessDeferredEvents();
		// A timer can wake an event-only iteration before the next engine frame.
		// Never advance simulation, frame-rate timers or rendering from this path.
		if (!Work.Deadline || bModalEntryBlocked || IsEngineExitRequested()) return;
		const double Now = FTime::Seconds();
		if (Now < *Work.Deadline) return;
		const TGuardValue Updating(bModalEntryBlocked, true);
		for (auto Snapshot = Windows; const auto& Window : Snapshot)
		{
			const auto It = Surfaces.find(Window.get());
			if (It == Surfaces.end()) continue;
			auto Native = Window->GetNativeWindow();
			if (!Native || !Native->IsVisible() || Native->IsMinimized() || IsBlockedByModal(Native)) continue;
			auto Surface = It->second;
			Surface->Root.PumpActiveTimers(Now);
		}
	}

	auto FSlateApplication::GetWakeSchedule(double Now) const -> FMonaWakeSchedule
	{
		FMonaWakeSchedule Work;
		if (Modals.empty() && !bModalEntryBlocked && !bProcessingDeferredEvents)
		{
			if (!DeferredActions.empty())
			{
				Work.Add(EMonaWakeReason::Request);
				Work.Include(Now);
			}
			if (!DelayedActions.empty())
			{
				const auto Remaining = DelayedActions.begin()->first - std::chrono::steady_clock::now();
				Work.Include(Now + std::chrono::duration<double>(Remaining).count());
			}
		}
		for (const auto& Window : Windows)
		{
			const auto It = Surfaces.find(Window.get());
			if (It == Surfaces.end()) continue;
			auto Native = Window->GetNativeWindow();
			if (!Native || !Native->IsVisible() || Native->IsMinimized() || IsBlockedByModal(Native)) continue;
			Work.Merge(It->second->Root.GetWakeSchedule(Now));
		}
		return Work;
	}

	auto FSlateApplication::CancelSurfaceInput(FNativeSurface& Surface) -> void
	{
		if (User.PointerSurface.lock().get() == &Surface) User.CloseToolTip();
		RequestDestroyWindow(Surface.Popups.DetachFrom(0));
		Surface.Root.CancelInteraction();
	}

	auto FSlateApplication::PreparePopups(const std::shared_ptr<MWindow>& Window, FNativeSurface& Surface,
		double Now, FMonaToolTipPresenter::FSnapshot& Paint) -> void
	{
		auto& Root = Surface.Root;
		auto& Popups = Surface.Popups;
		// Native resources follow the layers actually published by the menu stack.
		size_t Depth = 0;
		for (size_t I = 0; I < Root.GetMenuCount(); ++I)
		{
			const auto Layer = Root.GetPopupLayer(I);
			if (!Layer.MenuId) continue;
			if (!PresentPopup(Window, Surface, Layer, Window->GetScreenPosition(), Surface.DesktopScale, Depth))
			{
				if (!Surfaces.contains(Window.get())) return;
				GetMenuStack().Dismiss(Layer.MenuId);
				break;
			}
			++Depth;
		}
		RequestDestroyWindow(Popups.DetachFrom(Depth));
		if (!Surfaces.contains(Window.get())) return;

		if (!IsDragDropping() && !Root.GetToolTipTarget()) Surface.bHintFailed = false;
		if (User.PointerSurface.lock().get() == &Surface)
		{
			if (IsDragDropping() && User.DragPreview.Elements)
			{
				User.ToolTips.Close();
				if (!Surface.bHintFailed && PresentPopup(Window, Surface, User.DragPreview, User.PreviewPosition, User.PreviewScale)) return;
				if (!Surfaces.contains(Window.get()) || !User.DragPreview.Elements) return;
				Surface.bHintFailed = true;
				// The current drag already skipped inline paint when it requested a native preview.
				auto Combined = std::make_shared<FMonaWindowElementList>(*Paint);
				const auto Offset = (User.PreviewPosition - Window->GetScreenPosition()) / Surface.DesktopScale;
				for (auto Element : *User.DragPreview.Elements)
				{
					Element.TranslateOutput(Offset);
					Combined->push_back(std::move(Element));
				}
				Paint = std::move(Combined);
			}
			else
			{
				const auto Native = Window->GetNativeWindow();
				if (Native && Native->IsVisible() && Native->GetCursorMode() == ECursorMode::Free && !IsDragDropping())
					Paint = User.ToolTips.Update(Root, Now);
				else User.CloseToolTip();
				if (!Surfaces.contains(Window.get())) return;
				auto Layer = User.ToolTips.GetPopupLayer();
				if (Layer.Elements)
				{
					if (PresentPopup(Window, Surface, Layer, Window->GetScreenPosition(), Surface.DesktopScale)) return;
					if (!Surfaces.contains(Window.get())) return;
					Surface.bHintFailed = true;
					Root.SetPopupWorkArea({});
					Paint = User.ToolTips.Update(Root, Now);
				}
			}
		}
		if (Popups.ToolTip) Popups.ToolTip->Hide();
	}

	auto FSlateApplication::PrepareSurfaces() -> void
	{
		const TGuardValue Updating(bModalEntryBlocked, true);
		FlushPendingWindowDestroys();
		if (Surfaces.empty()) return;
		// Preserve drawing order across callbacks without pinning detached popup windows.
		std::vector<std::shared_ptr<MWindow>> Snapshot;
		Snapshot.reserve(Surfaces.size());
		for (const auto& Window : Windows)
			if (Surfaces.contains(Window.get()) && !IsBlockedByModal(Window->GetNativeWindow())) Snapshot.push_back(Window);
		for (const auto& Window : Snapshot)
		{
			auto It = Surfaces.find(Window.get());
			if (It == Surfaces.end()) continue;
			auto Surface = It->second;
			Surface->Submission.reset();
			const auto Size = Window->GetWindowSize();
			const auto Pixels = Window->GetViewportSize();
			const bool Visible = Window->GetNativeWindow()->IsVisible() && !Window->IsMinimized()
				&& Size.x > 0 && Size.y > 0 && Pixels.x > 0 && Pixels.y > 0;
			Surface->Root.SetWindowVisible(Visible);
			if (!Visible)
			{
				if (Window->IsMinimized()) OnWindowFocus(Window->GetNativeWindow(), false);
				CancelSurfaceInput(*Surface);
				continue;
			}
			Surface->SyncGeometry();
			auto& Root = Surface->Root;
			Root.TickWidgets();
			if (!Surfaces.contains(Window.get())) continue;
			Root.SetPopupWorkArea(Surface->PopupWorkArea());
			const auto Now = FTime::Seconds();
			const auto Work = Root.GetWakeSchedule(Now);
			// A clean viewport still needs a submission to resolve this frame's scene output.
			auto Paint = Work.NeedsUpdate() ? Root.Update(-1.f, Now) : Root.GetSnapshot();
			if (!Surfaces.contains(Window.get())) continue;
			PreparePopups(Window, *Surface, Now, Paint);
			if (!Surfaces.contains(Window.get())) continue;
			Surface->Submission = Surface->Batcher.AddCachedElements(Paint, Surface->Logical, Pixels);
			if (const auto* Style = Surface->Root.GetPublishedStyle())
				Surface->Submission->WindowBackground = Style->GetWidgetStyle<FMonaWindowStyle>("Window").Background;
			if (auto Native = Window->GetNativeWindow())
				RefreshTextInputMethod(Native->GetOSNativeWindowHandle());
		}
		// Dismissals, minimization and failed creations may have no replacement.
		// Finish those batches before scene and UI commands enter this frame.
		FlushPendingWindowDestroys();
	}

	auto FSlateApplication::SubmitSurfaces() -> void
	{
		if (Surfaces.empty()) return;
		const TGuardValue Updating(bModalEntryBlocked, true);
		std::vector<FMonaWindowDraw> Draws;
		Draws.reserve(Windows.size());
		for (auto Snapshot = Windows; const auto& Window : Snapshot)
		{
			if (IsBlockedByModal(Window->GetNativeWindow())) continue;
			auto It = Surfaces.find(Window.get());
			if (It == Surfaces.end()) continue;
			auto Surface = It->second;
			Surface->SyncGeometry();
			auto Submission = std::exchange(Surface->Submission, std::nullopt);
			if (!Submission || Window->IsMinimized() || Submission->Pixels != Window->GetViewportSize()) continue;
			Draws.push_back({Window, std::move(*Submission)});
			auto CollectPopup = [&](const std::shared_ptr<FPopupWindow>& Popup) {
				if (!Popup || !Popup->Submission) return;
				auto Frame = std::exchange(Popup->Submission, std::nullopt);
				if (Frame->Pixels == Popup->Window->GetViewportSize() && Popup->Window->GetNativeWindow()->IsVisible())
					Draws.push_back({Popup->Window, std::move(*Frame)});
			};
			CollectPopup(Surface->Popups.ToolTip);
			for (const auto& Menu : Surface->Popups.Menus) CollectPopup(Menu);
		}
		if (!Draws.empty()) Renderer->DrawWindows(Draws);
	}

	auto FSlateApplication::AddWindow(std::shared_ptr<MWindow> InMonaWindow, const bool bShowImmediately) -> std::shared_ptr<MWindow>
	{
		if (InMonaWindow == nullptr)
		{
			return nullptr;
		}

		const std::shared_ptr<MWindow> RootWindow = GetRootWindow(InMonaWindow);
		std::vector<std::shared_ptr<MWindow>> WindowHierarchy;
		FMonaWindowHelper::CollectWindowAndDescendants(RootWindow, WindowHierarchy);
		for (const std::shared_ptr<MWindow>& Window : WindowHierarchy)
		{
			if (!std::ranges::contains(Windows, Window))
			{
				Windows.push_back(Window);
			}
		}

		FMonaWindowHelper::ArrangeWindowToFront(Windows, InMonaWindow);
		if (!InMonaWindow->GetNativeWindow())
		{
			if (!MakeWindow(InMonaWindow, bShowImmediately))
			{
				std::erase(Windows, InMonaWindow);
				return {};
			}
		}
		else if (bShowImmediately)
		{
			InMonaWindow->ShowWindow();
		}

		if (auto Native = InMonaWindow->GetNativeWindow(); bShowImmediately && Native && Native->IsFocused())
			OnWindowFocus(Native, true);
		return InMonaWindow;
	}

	auto FSlateApplication::BindEmbeddedInput(const std::shared_ptr<FGenericWindow>& Window,
		const std::shared_ptr<const FUICommandList>& Commands) -> bool
	{
		if (!Window || !Commands || RetiredWindows.contains(Window)) return false;
		std::erase_if(GameWindows, [](const auto& Entry) { return Entry.first.expired(); });
		auto [It, Created] = GameWindows.try_emplace(Window);
		auto& Route = It->second;
		if (!Created && (!Route.bEmbedded || (User.HasFocus(Window) && User.bGameCapture))) return false;
		Route.bEmbedded = true;
		Route.Commands = Commands;
		if (User.Focus.expired() && Window->IsFocused()) OnWindowFocus(Window, true);
		return true;
	}

	auto FSlateApplication::CaptureGameInput(const std::shared_ptr<FGenericWindow>& Window) -> bool
	{
		auto* Route = FindGameInput(Window);
		if (!Modals.empty() || !Route || !User.HasFocus(Window) || Route->Commands.expired() || !Window->IsFocused()) return false;
		const auto Version = User.FocusVersion;
		// Pin the surface across CaptureLost. Its handler can close or replace the host.
		const auto Surface = FindSurface(Window);
		if (auto* Owner = CaptureRoot())
		{
			if (!Surface || &Surface->Root != Owner) return false;
			Owner->ReleasePointer({});
		}
		Route = FindGameInput(Window);
		if (Version != User.FocusVersion || FindSurface(Window) != Surface || !User.HasFocus(Window) || !Route || Route->Commands.expired()
			|| !Modals.empty() || !Window->IsFocused() || CaptureRoot() || IsDragDropping()) return false;
		User.bGameCapture = true;
		return true;
	}

	auto FSlateApplication::ReleaseGameInputCapture(const std::shared_ptr<FGenericWindow>& Window) -> void
	{
		if (auto* Route = FindGameInput(Window))
		{
			// Pausing ends pointer gestures, but a held key still owes its original receiver an up.
			for (auto& Pair : Route->Buttons) Pair.second = FGameWindowInput::EOwner::Consumed;
			if (User.HasFocus(Window)) User.bGameCapture = false;
		}
	}

	auto FSlateApplication::BindGameWindowInput(const std::shared_ptr<MWindow>& Window,
		const std::shared_ptr<const FUICommandList>& Commands) -> bool
	{
		if (!Window || !Commands || Surfaces.contains(Window.get()) || std::ranges::contains(WindowDestroyQueue, Window)) return false;
		const auto Native = Window->GetNativeWindow();
		if (!Native || FindWindowByPlatformWindow(Native) != Window) return false;
		std::erase_if(GameWindows, [](const auto& Entry) { return Entry.first.expired(); });
		return GameWindows.try_emplace(Native, FGameWindowInput{Commands}).second;
	}

	auto FSlateApplication::InitializeRenderer(std::unique_ptr<FMonaRenderer> InRenderer) -> void
	{
		requiref(InRenderer && !Renderer, "Mona requires one renderer per application.");
		Renderer = std::move(InRenderer);
	}

	auto FSlateApplication::RequestDestroyWindow(std::shared_ptr<MWindow> InWindow) -> void
	{
		if (InWindow == nullptr)
		{
			return;
		}

		// A delayed native close must not dismiss a replacement at the same depth.
		if (InWindow->IsPopupWindow())
		{
			if (auto Owner = FindSurface(InWindow->GetNativeWindow()))
			{
				if (const auto Id = Owner->Popups.DetachMenu(InWindow)) GetMenuStack().Dismiss(Id);
			}
		}
		// Restore the surviving owner only when the closing hierarchy owns native focus.
		const auto Focused = GetFocusedWindow();
		const auto Parent = InWindow->GetParentWindow();
		std::vector<std::shared_ptr<MWindow>> NewlyQueuedWindows;
		QueueWindowHierarchyForDestroy(InWindow, WindowDestroyQueue, NewlyQueuedWindows);

		const bool bRestoreFocus = Parent && Focused && Focused->IsFocused()
			&& std::ranges::any_of(NewlyQueuedWindows, [&](const auto& Window) { return Window->GetNativeWindow() == Focused; });
		for (const std::shared_ptr<MWindow>& WindowToDestroy : NewlyQueuedWindows)
		{
			if (WindowToDestroy->IsPopupWindow())
			{
				if (auto Owner = FindSurface(WindowToDestroy->GetNativeWindow()))
				{
					auto& Popups = Owner->Popups;
					if (Popups.ToolTip && Popups.ToolTip->Window == WindowToDestroy)
					{
						if (User.ActiveToolTipWindow.lock() == Popups.ToolTip) User.CloseToolTip();
						Popups.ToolTip.reset();
					}
				}
			}
			if (auto Native = WindowToDestroy->GetNativeWindow())
			{
				std::erase_if(RetiredWindows, [](const auto& Entry) { return Entry.expired(); });
				RetiredWindows.emplace(Native);
				OnWindowFocus(Native, false);
				GameWindows.erase(std::weak_ptr<FGenericWindow>(Native));
			}
			if (auto Node = Surfaces.extract(WindowToDestroy.get()); Node)
			{
				if (User.PointerSurface.lock() == Node.mapped()) User.CloseToolTip();
				Node.mapped()->Root.CancelInteraction();
			}
			if (Renderer) Renderer->OnWindowDestroyed(WindowToDestroy);
		}
		if (bRestoreFocus && !GetFocusedWindow() && !std::ranges::contains(WindowDestroyQueue, Parent))
		{
			if (auto Native = Parent->GetNativeWindow(); Native && !IsBlockedByModal(Native) && Native->IsVisible() && !Native->IsMinimized())
				Native->Focus();
		}
	}

	auto FSlateApplication::CloseAllWindowsImmediately() -> void
	{
		// Queue owners with their children so shutdown never reactivates a closing parent.
		const auto WindowsToDestroy = Windows;
		for (const std::shared_ptr<MWindow>& Window : WindowsToDestroy)
		{
			RequestDestroyWindow(Window);
		}

		DestroyWindowsImmediately();
	}

	auto FSlateApplication::DestroyWindowsImmediately() -> void
	{
		while (!WindowDestroyQueue.empty())
		{
			auto Batch = std::exchange(WindowDestroyQueue, {});
			if (Renderer) Renderer->FinishWindowDestruction(Batch.size());
			for (auto& Window : Batch)
			{
				Window->SetParentWindow(nullptr);
				std::erase(Windows, Window);
				Window.reset();
			}
		}

		RetireModalWindows();
		if (Windows.empty())
		{
			RequestEngineExit();
		}
	}

	auto FSlateApplication::OnWindowCloseRequested(const std::shared_ptr<FGenericWindow>& PlatformWindow) -> void
	{
		const TGuardValue Dispatching(bModalEntryBlocked, true);
		// Native intent is not authorization: the window owner may defer or cancel it.
		PlatformWindow->SetShouldClose(false);
		if (IsBlockedByModal(PlatformWindow)) return;
		if (auto Child = FindWindowByPlatformWindow(PlatformWindow); Child && Child->IsPopupWindow())
		{
			if (auto Owner = FindSurface(PlatformWindow))
			{
				if (Child->IsInputTransparent())
				{
					if (User.ActiveToolTipWindow.lock() == Owner->Popups.ToolTip) User.CloseToolTip();
				}
				else RequestDestroyWindow(Child);
			}
			return;
		}
		// A deferred close must not allow a drop on that surface later in the same event pump.
		if (auto Target = User.PointerSurface.lock(); Target && (Target->Window.GetNativeWindow() == PlatformWindow
			|| GetPointerCaptureWindow() == PlatformWindow))
			CancelDragDrop();
		if (Modals.empty() && GameEventHandler && GameEventHandler->OnWindowCloseRequested(PlatformWindow)) return;

		std::shared_ptr<MWindow> Window = FMonaWindowHelper::FindWindowByPlatformWindow(Windows, PlatformWindow);
		if (Window)
		{
			Window->RequestCloseWindow();
		}
	}

	auto FSlateApplication::FlushPendingWindowDestroys() -> void
	{
		if (!WindowDestroyQueue.empty()) DestroyWindowsImmediately();
	}

	auto FSlateApplication::PollEvents() -> void
	{
		if (Windows.empty())
		{
			return;
		}

		// GLFW event pumping is process-global, so one poll dispatches callbacks for all Mona windows.
		if (const std::shared_ptr<MWindow>& EventWindow = Windows.front())
		{
			const TGuardValue Pumping(bModalEntryBlocked, true);
			EventWindow->PollEvents();
		}

		FlushPendingWindowDestroys();
	}

	auto FSlateApplication::WaitForEvents(double TimeoutSeconds) const -> void
	{
		if (!Windows.empty())
		{
			// GLFW event waiting is process-global, just like polling.
			const TGuardValue Pumping(bModalEntryBlocked, true);
			Windows.front()->GetNativeWindow()->WaitEventsTimeout(TimeoutSeconds);
		}
	}

	auto FSlateApplication::AreAllWindowsMinimized() const -> bool
	{
		bool bHasMinimizedWindow = false;
		for (const std::shared_ptr<MWindow>& Window : Windows)
		{
			// Owned native surfaces can remain visible when their owner is minimized.
			if (!Window || (Window->GetParentWindow() && !Surfaces.contains(Window.get())))
			{
				continue;
			}

			const std::shared_ptr<FGenericWindow> NativeWindow = Window->GetNativeWindow();
			if (NativeWindow == nullptr)
			{
				continue;
			}

			if (Window->IsMinimized())
			{
				bHasMinimizedWindow = true;
				continue;
			}

			if (NativeWindow->IsVisible()) return false;
		}
		return bHasMinimizedWindow;
	}

	auto FSlateApplication::GetWindows() const -> const std::vector<std::shared_ptr<MWindow>>&
	{
		return Windows;
	}

	auto FSlateApplication::Defer(std::function<void()> Action) -> void
	{
		DeferredActions.push_back(std::move(Action));
	}

	auto FSlateApplication::DeferAfter(std::chrono::milliseconds Delay, std::function<void()> Action) -> FDelegateHandle
	{
		const auto Handle = FDelegateHandle::GenerateNewHandle();
		const auto Deadline = std::chrono::steady_clock::now() + std::max(Delay, std::chrono::milliseconds::zero());
		DelayedActions.emplace(Deadline, FDelayedAction{Handle, std::move(Action)});
		return Handle;
	}

	auto FSlateApplication::CancelDeferred(FDelegateHandle Handle) -> void
	{
		if (!Handle.IsValid()) return;
		const auto It = std::ranges::find_if(DelayedActions, [Handle](const auto& Entry) { return Entry.second.Handle == Handle; });
		if (It != DelayedActions.end()) DelayedActions.erase(It);
	}

	auto FSlateApplication::ProcessDeferredEvents() -> void
	{
		if ((DeferredActions.empty() && DelayedActions.empty()) || bProcessingDeferredEvents || bModalEntryBlocked || !Modals.empty()) return;
		const TGuardValue Processing(bProcessingDeferredEvents, true);
		const auto Cutoff = DelayedActions.empty() ? std::chrono::steady_clock::time_point::min() : std::chrono::steady_clock::now();
		// New requests belong to the next pump. Preserve the tail if an action opens a modal.
		for (auto Count = DeferredActions.size(); Count && !IsEngineExitRequested() && Modals.empty(); --Count)
		{
			auto Action = std::move(DeferredActions.front());
			DeferredActions.pop_front();
			Action();
		}
		while (!DelayedActions.empty() && DelayedActions.begin()->first < Cutoff && !IsEngineExitRequested() && Modals.empty())
		{
			auto Action = std::move(DelayedActions.begin()->second.Execute);
			DelayedActions.erase(DelayedActions.begin());
			Action();
		}
	}

	auto FSlateApplication::FindWidgetWindow(const std::shared_ptr<MWidget>& InWidget) -> std::shared_ptr<MWindow>
	{
		std::shared_ptr<MWidget> Curr = InWidget;
		while (Curr)
		{
			if (Curr->IsWindow())
			{
				return std::dynamic_pointer_cast<MWindow>(Curr);
			}
			Curr = Curr->GetParent();
		}

		return nullptr;
	}

	auto FSlateApplication::GetRenderer() const -> FMonaRenderer*
	{
		return Renderer.get();
	}

	auto FSlateApplication::FindWindowByPlatformWindow(const std::shared_ptr<FGenericWindow>& InPlatformWindow) const -> std::shared_ptr<MWindow>
	{
		return FMonaWindowHelper::FindWindowByPlatformWindow(Windows, InPlatformWindow);
	}

	auto FSlateApplication::FindMonaWindowByNativeWindowHandle(void* InNativeWindowHandle) const -> std::shared_ptr<MWindow>
	{
		for (const auto& Window : Windows)
		{
			std::shared_ptr<FGenericWindow> PlatformWindow = Window->GetNativeWindow();
			if (PlatformWindow && PlatformWindow->GetOSNativeWindowHandle() == InNativeWindowHandle)
			{
				return Window;
			}
		}
		return nullptr;
	}

	auto FSlateApplication::FindWindowByNativeWindowHandle(void* InNativeWindowHandle) -> std::shared_ptr<FGenericWindow>
	{
		if (const std::shared_ptr<MWindow> Window = FindMonaWindowByNativeWindowHandle(InNativeWindowHandle))
		{
			return Window->GetNativeWindow();
		}
		return nullptr;
	}

	auto FSlateApplication::SetGameEventHandler(std::unique_ptr<FMonaGameEventHandler> InHandler) -> void
	{
		GameEventHandler = std::move(InHandler);
	}

	auto FSlateApplication::GetFocusedWindow() const -> std::shared_ptr<FGenericWindow>
	{
		return User.Focus.lock();
	}

	auto FSlateApplication::CancelDragDrop() -> void
	{
		if (auto Target = User.PointerSurface.lock()) Target->Root.CancelDragDrop();
	}

	auto FSlateApplication::GetPointerCaptureWindow() const -> std::shared_ptr<FGenericWindow>
	{
		auto Window = GetFocusedWindow();
		if (!Window) return {};
		const auto Owner = InputOwner(Window);
		if (Owner == EInputOwner::Game && User.bGameCapture) return Window;
		if (Owner == EInputOwner::Shared && Window->GetCursorMode() == ECursorMode::Captured) return Window;
		// The root can release capture during layout, recycling or cancellation.
		auto Surface = FindSurface(Window);
		return Surface && (CaptureRoot() == &Surface->Root || IsDragDropping()) ? Window : nullptr;
	}

	auto FSlateApplication::GetActiveTopLevelWindow() const -> std::shared_ptr<MWindow>
	{
		auto Native = GetFocusedWindow();
		return Native ? GetRootWindow(FindWindowByPlatformWindow(Native)) : nullptr;
	}

	auto FSlateApplication::NotifyFocus(const std::shared_ptr<FGenericWindow>& Window, bool bFocused, uint64 Version) -> void
	{
		// Suspend gameplay before a UI callback can redirect focus or rebind the host.
		if (!bFocused)
		{
			if (auto* Route = FindGameInput(Window)) Route->CancelPresses();
			if (GameEventHandler && (Modals.empty() || IsBlockedByModal(Window))) GameEventHandler->OnWindowFocused(Window, false);
			if (Version != User.FocusVersion) return;
		}
		if (auto Surface = FindSurface(Window))
		{
			if (bFocused) Surface->Activate();
			else
			{
				CancelSurfaceInput(*Surface);
			}
		}
		if (Modals.empty() && bFocused && Version == User.FocusVersion && GameEventHandler)
			GameEventHandler->OnWindowFocused(Window, true);
	}

	void FSlateApplication::OnWindowFocus(const std::shared_ptr<FGenericWindow>& Window, bool bFocused)
	{
		const TGuardValue Dispatching(bModalEntryBlocked, true);
		if (!Window) return;
		if (auto Host = FindWindowByPlatformWindow(Window); Host && Host->IsPopupWindow()) return;
		if (bFocused && IsBlockedByModal(Window))
		{
			const auto ActiveModal = GetActiveModalWindow();
			if (Surfaces.contains(ActiveModal.get()) && ActiveModal->GetNativeWindow()->IsVisible())
				ActiveModal->GetNativeWindow()->Focus();
			return;
		}
		auto Previous = GetFocusedWindow();
		if (bFocused)
		{
			if (Previous == Window || RetiredWindows.contains(Window)) return;
			if (auto* Route = FindGameInput(Window); Route && !Route->bEmbedded && Route->Commands.expired()) return;
		}
		else if (Previous != Window) return; // A late loss cannot clear a newer owner.

		const auto Version = ++User.FocusVersion;
		User.Focus.reset();
		User.bGameCapture = false;
		CancelDragDrop();
		if (Previous)
		{
			User.LastFocus = Previous;
			NotifyFocus(Previous, false, Version);
		}
		// Focus callbacks may redirect focus or destroy the requested target.
		if (!bFocused || Version != User.FocusVersion || RetiredWindows.contains(Window)) return;
		auto Host = FindWindowByPlatformWindow(Window);
		if (Host && !Host->RequestActivation())
		{
			if (auto Old = User.LastFocus.lock(); Version == User.FocusVersion && Old && Old != Window
				&& !RetiredWindows.contains(Old)) Old->Focus();
			return;
		}
		if (Version != User.FocusVersion || RetiredWindows.contains(Window)) return;
		User.Focus = Window;
		if (Host) FMonaWindowHelper::ArrangeWindowToFront(Windows, Host);
		NotifyFocus(Window, true, Version);
	}

	FSlateApplication::FSlateApplication()
	{
		MessageHandler = this;
	}

	auto FSlateApplication::MakeWindow(const std::shared_ptr<MWindow>& InMonaWindow, bool bInShowImmediately) -> std::shared_ptr<FGenericWindow>
	{
		std::shared_ptr<FGenericWindow> NewWindow = MakePlatformWindow();

		const auto Definition = std::make_shared<FGenericWindowDefinition>();

		Definition->Title = InMonaWindow->GetTitle();
		if (InMonaWindow->IsPopupWindow())
		{
			// Placement has already been converted to desktop units using the owner's DPI.
			const auto Owner = InMonaWindow->GetParentWindow();
			if (!Owner || !Owner->GetNativeWindow()) return {};
			Definition->PopupOwner = Owner->GetNativeWindow();
			Definition->bMousePassthrough = InMonaWindow->IsInputTransparent();
		}
		else Definition->bScaleToMonitor = InMonaWindow->IsRetainedSurface();
		Definition->DecorationMode = InMonaWindow->GetWindowDecorationMode();

		const FVector2f DesiredScreenPosition = InMonaWindow->GetDesiredScreenPosition();
		Definition->XDesiredPositionOnScreen = DesiredScreenPosition.x;
		Definition->YDesiredPositionOnScreen = DesiredScreenPosition.y;
		const FVector2f DesiredSize = InMonaWindow->GetDesiredSize();
		Definition->WidthDesiredOnScreen = DesiredSize.x;
		Definition->HeightDesiredOnScreen = DesiredSize.y;
		Definition->MinimumClientSize = InMonaWindow->GetMinimumClientSize();

		NewWindow->Initialize(Definition);
		if (!NewWindow->GetOSNativeWindowHandle()) return {};
		InMonaWindow->SetNativeWindow(NewWindow);

		if (bInShowImmediately)
		{
			NewWindow->Show();
		}

		return NewWindow;
	}

	auto FSlateApplication::OnWindowMaximized(const std::shared_ptr<FGenericWindow>& PlatformWindow, bool bMaximized) -> void
	{
		const TGuardValue Dispatching(bModalEntryBlocked, true);
		if (auto Window = FMonaWindowHelper::FindWindowByPlatformWindow(Windows, PlatformWindow))
			if (auto Handler = Window->MaximizedChangedHandler) Handler(bMaximized);
	}

	auto FSlateApplication::OnWindowResize(const std::shared_ptr<FGenericWindow>& InPlatformWindow, int32 InWidth, int32 InHeight, bool bInWasMinimized) -> void
	{
		const TGuardValue Dispatching(bModalEntryBlocked, true);
		if (bInWasMinimized) OnWindowFocus(InPlatformWindow, false);
		if (const std::shared_ptr<MWindow> Window = FMonaWindowHelper::FindWindowByPlatformWindow(Windows, InPlatformWindow))
		{
			const FVector2f NewSize = FVector2f(static_cast<float>(InWidth), static_cast<float>(InHeight));
			Window->SetCachedSize(NewSize);
		}

		if (auto Surface = FindSurface(InPlatformWindow))
		{
			if (bInWasMinimized) Surface->Root.CancelInteraction();
		}
	}

	auto FSlateApplication::OnWindowViewportResize(const std::shared_ptr<FGenericWindow>& InPlatformWindow, int32 InWidth, int32 InHeight, bool bInWasMinimized) -> void
	{
		const TGuardValue Dispatching(bModalEntryBlocked, true);
		if (bInWasMinimized) OnWindowFocus(InPlatformWindow, false);
		if (const std::shared_ptr<MWindow> Window = FMonaWindowHelper::FindWindowByPlatformWindow(Windows, InPlatformWindow))
		{
			const FVector2f NewViewportSize = FVector2f(static_cast<float>(InWidth), static_cast<float>(InHeight));
			Window->SetCachedViewportSize(NewViewportSize);

			if (auto Surface = FindSurface(InPlatformWindow))
			{
				if (bInWasMinimized) Surface->Root.CancelInteraction();
			}

			if (!bInWasMinimized && Renderer)
			{
				Renderer->RequestResize(Window, InWidth, InHeight);
			}
		}
	}

	auto FSlateApplication::OnWindowMoved(const std::shared_ptr<FGenericWindow>& InPlatformWindow, int32 InX, int32 InY) -> void
	{
		if (const std::shared_ptr<MWindow> Window = FMonaWindowHelper::FindWindowByPlatformWindow(Windows, InPlatformWindow))
		{
			Window->SetCachedScreenPosition(FVector2f(static_cast<float>(InX), static_cast<float>(InY)));
		}
	}

	auto FSlateApplication::GetInputCapture(const std::shared_ptr<FGenericWindow>& Window) const -> FMonaInputCapture
	{
		const auto Owner = InputOwner(Window);
		if (Owner == EInputOwner::Game) return {};
		if (Owner != EInputOwner::Shared || FindSurface(Window)) return {true, true};
		return {};
	}

	auto FSlateApplication::FindGameInput(const std::shared_ptr<FGenericWindow>& Window) -> FGameWindowInput*
	{
		auto It = GameWindows.find(Window);
		return It == GameWindows.end() ? nullptr : &It->second;
	}

	auto FSlateApplication::InputOwner(const std::shared_ptr<FGenericWindow>& Window) const -> EInputOwner
	{
		if (RetiredWindows.contains(Window) || IsBlockedByModal(Window)) return EInputOwner::Blocked;
		const auto It = GameWindows.find(Window);
		if (It == GameWindows.end()) return EInputOwner::Shared;
		const auto& Route = It->second;
		if (Route.Commands.expired()) return Route.bEmbedded ? EInputOwner::Shared : EInputOwner::Blocked;
		if (!User.HasFocus(Window)) return EInputOwner::Blocked;
		return Route.bEmbedded && !User.bGameCapture ? EInputOwner::Editor : EInputOwner::Game;
	}

	auto FSlateApplication::DispatchInput(EInputOwner Owner, auto&& Deliver) -> bool
	{
		if (Owner == EInputOwner::Blocked || Owner == EInputOwner::Editor) return true;
		return Modals.empty() && GameEventHandler && Deliver(*GameEventHandler);
	}

	auto FSlateApplication::OnKeyDown(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EKey Key, EKeyModFlags Mods, bool IsRepeat) -> bool
	{
		if (IsBlockedByModal(InPlatformWindow)) return true;
		if (!User.HasFocus(InPlatformWindow)) return true;
		if (IsDragDropping())
		{
			if (Key == EKey::Escape) CancelDragDrop();
			return true;
		}
		if (auto Surface = FindSurface(InPlatformWindow); Surface && InputOwner(InPlatformWindow) != EInputOwner::Game)
		{
			if (auto* Route = FindGameInput(InPlatformWindow))
			{
				if (!IsRepeat) Route->Keys[Key] = FGameWindowInput::EOwner::Editor;
				else if (Route->Keys.contains(Key) && Route->Keys.at(Key) != FGameWindowInput::EOwner::Editor) return true;
			}
			Surface->Dispatch({.Type = EMonaInput::KeyDown, .Key = Key, .Mods = Mods, .bRepeat = IsRepeat});
			return true;
		}
		const auto Owner = InputOwner(InPlatformWindow);
		if (auto* Route = FindGameInput(InPlatformWindow))
		{
			if (IsRepeat)
			{
				auto Held = Route->Keys.find(Key);
				if (Held != Route->Keys.end() && (Held->second != FGameWindowInput::EOwner::Game || Owner != EInputOwner::Game)) return true;
				if (Owner == EInputOwner::Game && Held == Route->Keys.end()) return true;
			}
			else if (Owner == EInputOwner::Game)
			{
				// Pause can return the shared host to the editor inside the callback.
				Route->Keys[Key] = FGameWindowInput::EOwner::Consumed;
				auto Commands = Route->Commands.lock();
				const auto Version = User.FocusVersion;
				const auto Current = [&] {
					auto* Live = FindGameInput(InPlatformWindow);
					return Version == User.FocusVersion && Live && Live->Commands.lock() == Commands;
				};
				// Only an executed session control takes a physical press away from gameplay.
				if (!Commands || Commands->DispatchChord({Key, Mods}, false, Current) == EMonaCommandResult::Executed
					|| !Current()) return true;
				FindGameInput(InPlatformWindow)->Keys[Key] = FGameWindowInput::EOwner::Game;
			}
			else Route->Keys.erase(Key);
		}
		return DispatchInput(Owner, [&](FMonaGameEventHandler& Target) { return Target.OnKeyDown(InPlatformWindow, Key, Mods, IsRepeat); });
	}

	auto FSlateApplication::OnKeyUp(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EKey Key, EKeyModFlags Mods) -> bool
	{
		if (IsBlockedByModal(InPlatformWindow)) return true;
		const auto Owner = InputOwner(InPlatformWindow);
		auto Surface = FindSurface(InPlatformWindow);
		if (auto* Route = FindGameInput(InPlatformWindow))
		{
			auto Held = Route->Keys.extract(Key);
			if (Held)
			{
				switch (Held.mapped())
				{
				case FGameWindowInput::EOwner::Consumed: return true;
				case FGameWindowInput::EOwner::Game:
					if (GameEventHandler && Modals.empty()) GameEventHandler->OnKeyUp(InPlatformWindow, Key, Mods);
					return true;
				case FGameWindowInput::EOwner::Editor:
					if (Surface && User.HasFocus(InPlatformWindow)) Surface->Dispatch({.Type = EMonaInput::KeyUp, .Key = Key, .Mods = Mods});
					return true;
				}
			}
			if (Route->bEmbedded && Owner == EInputOwner::Game) return true;
			if (!Route->bEmbedded && !Route->Commands.expired())
				return GameEventHandler && GameEventHandler->OnKeyUp(InPlatformWindow, Key, Mods);
		}
		if (Surface && Owner != EInputOwner::Game)
		{
			if (!IsDragDropping() && User.HasFocus(InPlatformWindow)) Surface->Dispatch({.Type = EMonaInput::KeyUp, .Key = Key, .Mods = Mods});
			if (Modals.empty() && GameEventHandler) GameEventHandler->OnKeyUp(InPlatformWindow, Key, Mods);
			return true;
		}
		if (Owner == EInputOwner::Shared && !User.HasFocus(InPlatformWindow))
			return GameEventHandler && GameEventHandler->OnKeyUp(InPlatformWindow, Key, Mods);
		return DispatchInput(Owner, [&](FMonaGameEventHandler& Target) { return Target.OnKeyUp(InPlatformWindow, Key, Mods); });
	}

	auto FSlateApplication::GetTextInputContext(const std::shared_ptr<FGenericWindow>& Window)
		-> std::shared_ptr<ITextInputMethodContext>
	{
		if (!User.HasFocus(Window) || IsBlockedByModal(Window) || InputOwner(Window) == EInputOwner::Game) return {};
		const auto Surface = FindSurface(Window);
		if (!Surface) return {};
		auto Context = std::dynamic_pointer_cast<ITextInputMethodContext>(Surface->Root.GetFocus());
		return Context && Context->IsTextInputActive() ? Context : nullptr;
	}

	auto FSlateApplication::OnKeyChar(const std::shared_ptr<FGenericWindow>& InPlatformWindow, uint32 Codepoint) -> bool
	{
		if (IsBlockedByModal(InPlatformWindow)) return true;
		if (!User.HasFocus(InPlatformWindow)) return true;
		if (auto Surface = FindSurface(InPlatformWindow); Surface && InputOwner(InPlatformWindow) != EInputOwner::Game)
		{
			if (IsDragDropping()) return true;
			Surface->Dispatch({.Type = EMonaInput::Character, .Codepoint = Codepoint});
			return true;
		}
		return DispatchInput(InputOwner(InPlatformWindow), [&](FMonaGameEventHandler& Target) { return Target.OnKeyChar(InPlatformWindow, Codepoint); });
	}

	auto FSlateApplication::FindPointerWindow(FVector2d Desktop) const -> std::shared_ptr<MWindow>
	{
		auto IsVisible = [this](std::shared_ptr<MWindow> Host) {
			for (; Host; Host = Host->GetParentWindow())
			{
				auto Native = Host->GetNativeWindow();
				if (!Native || RetiredWindows.contains(Native) || Native->IsMinimized() || !Native->IsVisible()) return false;
			}
			return true;
		};
		std::shared_ptr<MWindow> Fallback;
		// The application order is back to front, with children after their owner.
		for (auto It = Windows.rbegin(); It != Windows.rend(); ++It)
		{
			const auto& Window = *It;
			if (Window->IsInputTransparent() || IsBlockedByModal(Window->GetNativeWindow()) || !IsVisible(Window)) continue;
			const auto Geometry = Window->GetWindowGeometryInScreen();
			if (!Geometry.Contains(Desktop)) continue;
			if (!Fallback) Fallback = Window;
			// GLFW reports the live hovered window, not the owner of arbitrary points.
			const auto Native = Window->GetNativeWindow();
			if (Native->IsHovered() && Native->GetCursorMode() != ECursorMode::Captured)
			{
				const auto Delta = Geometry.ClientToDesktop(Native->GetCursorPosition()) - Desktop;
				if (std::abs(Delta.x) < 1 && std::abs(Delta.y) < 1) return Window;
			}
		}
		return Fallback;
	}

	auto FSlateApplication::RouteSurfacePointer(const std::shared_ptr<FGenericWindow>& Source,
		FVector2d Client, FMonaInput Event) -> bool
	{
		if (!Source || RetiredWindows.contains(Source) || InputOwner(Source) == EInputOwner::Game) return false;
		if (IsBlockedByModal(Source)) return true;
		if (Surfaces.empty()) return false;
		auto Origin = FindWindowByPlatformWindow(Source);
		if (!Origin) return false;
		const bool FromSurface = Origin->IsPopupWindow() || Surfaces.contains(Origin.get());
		if (Source->IsMinimized() || !Source->IsVisible()) return FromSurface;
		if (Source->GetCursorMode() == ECursorMode::Captured)
		{
			// Locked coordinates are unbounded. Keep the right drag on its owner without desktop hit testing.
			auto Surface = FindSurface(Source);
			if (Surface && User.HasFocus(Source) && (Event.Type == EMonaInput::Move
				|| Event.Type == EMonaInput::Wheel || Event.Type == EMonaInput::RightUp))
			{
				Surface->SyncGeometry();
				if (Surface->Root.GetCapture())
				{
					Event.Position = FVector2f(Client) * Surface->PixelsPerClientUnit;
					Surface->Root.Dispatch(Event);
				}
			}
			return FromSurface;
		}
		// Only a retained capture can borrow a move or release from another backend.
		auto Capture = GetPointerCaptureWindow();
		auto Target = Capture ? FindSurface(Capture) : nullptr;
		if (!FromSurface && (!Target || (Event.Type != EMonaInput::Move && Event.Type != EMonaInput::Up)
			|| InputOwner(Source) != EInputOwner::Shared)) return false;

		const auto Desktop = Origin->GetWindowGeometryInScreen().ClientToDesktop(Client);
		if (Capture && (!Target || Event.Type == EMonaInput::RightDown)) return FromSurface;
		Event.DesktopPosition = Desktop;
		if (IsDragDropping())
		{
			RouteDesktopDrag(Desktop, Event);
			return true;
		}
		auto Under = FindPointerWindow(Desktop);
		if (!Target && Under) Target = FindSurface(Under->GetNativeWindow());
		auto Previous = User.PointerSurface.lock();
		User.PointerSurface = Target;
		User.PointerWindow = Under ? Under->GetNativeWindow() : Source;
		if (Previous != Target)
		{
			User.CloseToolTip();
			if (Previous) Previous->Root.PointerLeave();
		}
		if (!Target) return true;
		const auto Native = Target->Window.GetNativeWindow();
		if (!Native || RetiredWindows.contains(Native) || IsBlockedByModal(Native) || FindSurface(Native) != Target) return true;
		const bool Press = Event.Type == EMonaInput::Down || Event.Type == EMonaInput::MiddleDown || Event.Type == EMonaInput::RightDown;
		if (Press && User.Focus.expired() && Source == Native)
		{
			OnWindowFocus(Native, true);
			if (FindSurface(Native) != Target || IsBlockedByModal(Native) || InputOwner(Native) == EInputOwner::Game) return true;
		}
		if ((Press || Event.Type == EMonaInput::Up) && !User.HasFocus(Native)) return true;
		Event.bPointerOccluded = Under && FindSurface(Under->GetNativeWindow()) != Target;
		Target->Dispatch(Event);
		// Drag detection can recycle the source or change window order.
		if (IsDragDropping()) RouteDesktopDrag(Desktop, Event);
		return true;
	}

	auto FSlateApplication::RouteDesktopDrag(FVector2d Desktop, FMonaInput Event) -> void
	{
		if (Event.Type != EMonaInput::Move && Event.Type != EMonaInput::Up
			&& Event.Type != EMonaInput::MiddleUp && Event.Type != EMonaInput::RightUp) return;
		// Native capture stays with the focused source. Only the hit root owns a drop path.
		auto Previous = User.PointerSurface.lock();
		if (!Previous) return;
		auto Under = FindPointerWindow(Desktop);
		auto Hit = Under ? FindSurface(Under->GetNativeWindow()) : nullptr;
		auto Destination = Hit ? Hit : Previous;
		Destination->SyncGeometry();
		if (Previous != Destination)
		{
			Event.bPointerOccluded = true;
			Event.Position = Previous->DesktopToPixels(Desktop);
			if (!Previous->Root.TransferDragTo(Destination->Root, Event)) return;
			User.PointerSurface = Destination;
		}
		if (!Destination->Root.IsDragDropping()) return;
		const auto Native = Destination->Window.GetNativeWindow();
		if (!Native || RetiredWindows.contains(Native) || IsBlockedByModal(Native) || FindSurface(Native) != Destination)
			return CancelDragDrop();
		Event.bPointerOccluded = !Hit;
		Event.Position = Destination->DesktopToPixels(Desktop);
		Destination->Root.Dispatch(Event);
	}

	auto FSlateApplication::OnMouseMove(const std::shared_ptr<FGenericWindow>& InPlatformWindow, const FVector2d CursorPos) -> bool
	{
		if (RouteSurfacePointer(InPlatformWindow, CursorPos, {EMonaInput::Move})) return true;
		return DispatchInput(InputOwner(InPlatformWindow), [&](FMonaGameEventHandler& Target) { return Target.OnMouseMove(InPlatformWindow, CursorPos); });
	}

	auto FSlateApplication::OnMouseCaptureLost(const std::shared_ptr<FGenericWindow>& Window) -> void
	{
		if (auto Surface = FindSurface(Window))
		{
			// A receiving surface may report a late loss from an earlier gesture.
			if (IsDragDropping())
			{
				if (User.HasFocus(Window)) CancelDragDrop();
				return;
			}
			// GLFW also releases native capture after a normal button up. Only
			// interrupt a live widget capture, preserving the completed click.
			if (Surface->Root.GetCapture()) Surface->Root.LoseCapture();
		}
		else
		{
			if (User.HasFocus(Window)) CancelDragDrop();
			if (Modals.empty() && GameEventHandler) GameEventHandler->OnMouseCaptureLost(Window);
		}
	}

	auto FSlateApplication::OnMouseEnter(const std::shared_ptr<FGenericWindow>& InPlatformWindow) -> void
	{
		if (IsBlockedByModal(InPlatformWindow)) return;
		// GLFW can deliver an enter without a subsequent move at the same pixel.
		if (auto Surface = FindSurface(InPlatformWindow); Surface && Surface->Root.GetMenuCount()
			&& !IsDragDropping() && !GetPointerCaptureWindow() && InPlatformWindow->IsHovered())
			RouteSurfacePointer(InPlatformWindow, InPlatformWindow->GetCursorPosition(), {EMonaInput::Move});
		if (Modals.empty() && GameEventHandler) GameEventHandler->OnMouseEnter(InPlatformWindow);
	}

	auto FSlateApplication::OnMouseLeave(const std::shared_ptr<FGenericWindow>& InPlatformWindow) -> void
	{
		if (IsBlockedByModal(InPlatformWindow)) return;
		if (auto Surface = FindSurface(InPlatformWindow))
		{
			// A late leave from the owner must not cancel a child's first hover.
			if (User.PointerSurface.lock() == Surface && (IsDragDropping() || User.PointerWindow.lock() == InPlatformWindow))
			{
				if (!IsDragDropping()) User.PointerSurface.reset();
				User.PointerWindow.reset();
				User.CloseToolTip();
				Surface->Root.PointerLeave();
			}
		}
		if (Modals.empty() && GameEventHandler) GameEventHandler->OnMouseLeave(InPlatformWindow);
	}

	auto FSlateApplication::OnMouseDown(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EMouseButton Button, FVector2d CursorPos, EKeyModFlags Mods) -> bool
	{
		if (IsBlockedByModal(InPlatformWindow)) return true;
		if (FindSurface(InPlatformWindow) && InputOwner(InPlatformWindow) != EInputOwner::Game)
		{
			if (Button == EMouseButton::Middle) RouteSurfacePointer(InPlatformWindow, CursorPos, {.Type = EMonaInput::MiddleDown, .Mods = Mods});
			if (Button == EMouseButton::Left) RouteSurfacePointer(InPlatformWindow, CursorPos, {.Type = EMonaInput::Down, .Mods = Mods});
			if (Button == EMouseButton::Right) RouteSurfacePointer(InPlatformWindow, CursorPos, {.Type = EMonaInput::RightDown, .Mods = Mods});
			return true;
		}
		const auto Owner = InputOwner(InPlatformWindow);
		if (auto* Route = FindGameInput(InPlatformWindow))
		{
			if (Owner == EInputOwner::Game) Route->Buttons[Button] = FGameWindowInput::EOwner::Game;
			else Route->Buttons.erase(Button);
		}
		return DispatchInput(Owner, [&](FMonaGameEventHandler& Target) { return Target.OnMouseDown(InPlatformWindow, Button, CursorPos, Mods); });
	}

	auto FSlateApplication::OnMouseUp(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EMouseButton Button, FVector2d CursorPos) -> bool
	{
		if (IsBlockedByModal(InPlatformWindow)) return true;
		if (Button == EMouseButton::Left ? RouteSurfacePointer(InPlatformWindow, CursorPos, {EMonaInput::Up})
			: FindSurface(InPlatformWindow) && InputOwner(InPlatformWindow) != EInputOwner::Game)
		{
			if (Button == EMouseButton::Middle || Button == EMouseButton::Right)
				RouteSurfacePointer(InPlatformWindow, CursorPos, {Button == EMouseButton::Middle ? EMonaInput::MiddleUp : EMonaInput::RightUp});
			if (auto* Route = FindGameInput(InPlatformWindow); Route && Route->Buttons.erase(Button)) return true;
			if (Modals.empty() && GameEventHandler) GameEventHandler->OnMouseUp(InPlatformWindow, Button, CursorPos);
			return true;
		}
		const auto Owner = InputOwner(InPlatformWindow);
		if (auto* Route = FindGameInput(InPlatformWindow))
		{
			auto Held = Route->Buttons.extract(Button);
			if (Held && Held.mapped() == FGameWindowInput::EOwner::Consumed) return true;
			// The click that acquired embedded capture started in the editor.
			if (!Held && Route->bEmbedded && Owner == EInputOwner::Game) return true;
		}
		return DispatchInput(Owner, [&](FMonaGameEventHandler& Target) { return Target.OnMouseUp(InPlatformWindow, Button, CursorPos); });
	}

	bool FSlateApplication::OnMouseWheel(const std::shared_ptr<FGenericWindow>& InPlatformWindow, double DeltaX, double DeltaY)
	{
		if (IsBlockedByModal(InPlatformWindow)) return true;
		if (FindSurface(InPlatformWindow) && InputOwner(InPlatformWindow) != EInputOwner::Game)
		{
			RouteSurfacePointer(InPlatformWindow, InPlatformWindow->GetCursorPosition(),
				{.Type = EMonaInput::Wheel, .WheelDelta = static_cast<float>(DeltaY)});
			return true;
		}
		return DispatchInput(InputOwner(InPlatformWindow), [&](FMonaGameEventHandler& Target) { return Target.OnMouseWheel(InPlatformWindow, DeltaX, DeltaY); });
	}
} // namespace Durin::Mona
