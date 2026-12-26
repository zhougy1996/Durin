#include "Application/MonaApplication.h"
#include "Rendering/MonaElementBatcher.h"
#include "Application/MonaUICommandList.h"

#include "Profiling/Profiling.h"

#include "CoreGlobals.h"

#include "Application/MonaWindowHelper.h"
#include "Fonts/MonaFontServices.h"
#include "ApplicationCore.h"
#include "Rendering/MonaRHIRenderer.h"
#include "Rendering/MonaRHIRenderingPolicy.h"
#include "Rendering/MonaReview.h"
#include "Styling/MonaStyle.h"
#include "Widgets/MWindow.h"

#include "RenderingThread.h"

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

			if (!std::ranges::contains(WindowDestroyQueue, InWindow))
			{
				WindowDestroyQueue.push_back(InWindow);
				NewlyQueuedWindows.push_back(InWindow);
			}

			for (const std::shared_ptr<MWindow>& ChildWindow : InWindow->GetChildWindows())
			{
				QueueWindowHierarchyForDestroy(ChildWindow, WindowDestroyQueue, NewlyQueuedWindows);
			}
		}
	}

	std::shared_ptr<FMonaApplication> FMonaApplication::CurrentApplication = nullptr;

	FMonaApplication::~FMonaApplication() = default;

	auto FMonaApplication::Create() -> void
	{
		requiref(!CurrentApplication, "Mona application already initialized.");
		CurrentApplication = std::shared_ptr<FMonaApplication>(new FMonaApplication());
		FMonaFontServices::Initialize();
		GApp = CurrentApplication;
	}

	auto FMonaApplication::Shutdown() -> void
	{
		if (!CurrentApplication) return;
		CurrentApplication->CloseAllWindowsImmediately();
		FMonaFontServices::Shutdown();
		CurrentApplication.reset();
		GApp.reset();
		DURIN_DEBUG(STR("Application shut down"));
	}

	auto FMonaApplication::Get() -> FMonaApplication&
	{
		return *CurrentApplication;
	}

	auto FMonaApplication::IsInitialized() -> bool
	{
		return CurrentApplication != nullptr;
	}

	auto FMonaApplication::Tick() -> void
	{
		PumpPlatformEvents();
	}

	auto FMonaApplication::PumpPlatformEvents() -> void
	{
		PumpPlatformEvents(0.0);
	}

	auto FMonaApplication::PumpPlatformEvents(double WaitTimeoutSeconds) -> void
	{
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
	}

	auto FMonaApplication::GetActiveTopLevelWindow() -> std::shared_ptr<MWindow>
	{
		return std::as_const(*this).GetActiveTopLevelWindow();
	}

	struct FNativeSurface
	{
		FNativeSurface(MWindow& InWindow, FMonaDragDropSession& Session) : Window(InWindow), Root(Session) {}

		MWindow& Window; // Owned by Root.
		FMonaWidgetRoot Root;
		std::weak_ptr<MWidget> DefaultFocus;

		auto Activate() -> void
		{
			if (!Root.GetFocus())
				if (auto Target = DefaultFocus.lock()) Root.SetFocus(Target);
		}

		FVector2f Logical{};
		float Scale = 1;
		FMonaElementBatcher Batcher;
		std::optional<FMonaSurfaceSubmission> Submission;
		std::function<void(FMonaSurfaceSubmission)> Submit;

		auto SyncGeometry() -> void
		{
			const auto Geometry = Window.GetWindowGeometryInScreen();
			const float NewScale = Geometry.Scale;
			const auto Size = Geometry.GetLogicalSize();
			if (Scale == NewScale && Logical == Size) return;
			Submission.reset();
			if (Scale != NewScale && (Root.GetCapture() || Root.IsDragDropping())) Root.CancelInteraction();
			Scale = NewScale;
			Logical = Size;
			Root.SetSurface(Logical, Scale);
		}

		auto Dispatch(FMonaInput Event) -> void
		{
			SyncGeometry();
			if (Event.Type == EMonaInput::Down)
			{
				const auto Settings = GetDoubleClickSettings();
				Root.SetDoubleClickSettings(Settings.Interval, Settings.HalfExtent);
			}
			Root.Dispatch(Event);
		}
	};

	auto FMonaApplication::AddNativeWindow(const std::shared_ptr<MWindow>& Window, FPrepareSurfaceShaders Prepare, bool bShow) -> bool
	{
		// Native targets are created here. Existing scene and platform windows cannot be adopted.
		if (!Renderer || !Window || Window->GetNativeWindow() || Window->GetParentWindow()
			|| std::ranges::contains(Windows, Window)) return false;
		if (!MountNativeSurface(Window, Prepare)) return false;
		if (bShow) Window->ShowWindow();
		return true;
	}

	auto FMonaApplication::AttachNativeSurface(const std::shared_ptr<MWindow>& Window, FPrepareSurfaceShaders Prepare) -> bool
	{
		if (!Renderer || !Window || Window->GetParentWindow() || Surfaces.contains(Window.get())
			|| Renderer->HasViewport(*Window) || std::ranges::contains(WindowDestroyQueue, Window)) return false;
		const auto Native = Window->GetNativeWindow();
		if (!Native || Native->IsVisible() || FindWindowByPlatformWindow(Native) != Window || FindGameInput(Native)) return false;
		return MountNativeSurface(Window, Prepare);
	}

	auto FMonaApplication::MountNativeSurface(const std::shared_ptr<MWindow>& Window, FPrepareSurfaceShaders Prepare) -> bool
	{
		// Mount locally so any failure unmounts the tree without retiring the platform window.
		auto Surface = std::make_shared<FNativeSurface>(*Window, User.Drag);
		if (!Surface->Root.SetContent(Window)) return false;
		// Vulkan resolves its presentation target through the registered application window.
		// Registration reads the mounted state to choose the native monitor scaling policy.
		const bool bCreateWindow = !Window->GetNativeWindow();
		if (bCreateWindow && !AddWindow(Window, false)) return false;
		const bool bHasTarget = Renderer->CreateViewport(Window);
		if (bHasTarget && !SurfaceResources) SurfaceResources = CreateSurfaceResources(Prepare);
		if (!bHasTarget || !SurfaceResources)
		{
			if (bCreateWindow) RequestDestroyWindow(Window);
			else if (bHasTarget) Renderer->OnWindowDestroyed(Window);
			return false;
		}
		Surface->Submit = [this, Window, Buffers = CreateSurfaceBuffers()](FMonaSurfaceSubmission Submission) {
			if (auto Target = Renderer->PrepareViewportForDraw(*Window))
				SubmitSurface(SurfaceResources, Buffers, Target, std::move(Submission));
		};
		Surfaces.emplace(Window.get(), std::move(Surface));
		return true;
	}

	auto FMonaApplication::AddSurfaceWindow(const std::shared_ptr<MWindow>& Window,
		std::function<void(FMonaSurfaceSubmission)> Submit) -> bool
	{
		if (!Window || !Submit || Window->GetParentWindow() || std::ranges::contains(Windows, Window)) return false;
		if (Window->GetNativeWindow() && FindWindowByPlatformWindow(Window->GetNativeWindow())) return false;
		auto Surface = std::make_shared<FNativeSurface>(*Window, User.Drag);
		if (!Surface->Root.SetContent(Window)) return false;
		Surface->Submit = std::move(Submit);
		if (!AddWindow(Window, false)) return false;
		Surfaces.emplace(Window.get(), Surface);
		return true;
	}

	auto FMonaApplication::FindSurface(const std::shared_ptr<FGenericWindow>& Platform) const -> std::shared_ptr<FNativeSurface>
	{
		if (Surfaces.empty()) return {};
		auto Window = FindWindowByPlatformWindow(Platform);
		const auto It = Surfaces.find(Window.get());
		return It == Surfaces.end() ? nullptr : It->second;
	}

	auto FMonaApplication::SetSurfaceDefaultFocus(const std::shared_ptr<MWindow>& Window, const std::shared_ptr<MWidget>& Target) -> bool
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

	auto FMonaApplication::SetSurfaceStyleSet(const std::shared_ptr<MWindow>& Window, std::shared_ptr<const FMonaStyleSet> Style) -> bool
	{
		const auto It = Surfaces.find(Window.get());
		if (It == Surfaces.end()) return false;
		It->second->Root.SetStyleSet(std::move(Style));
		return true;
	}

	auto FMonaApplication::SetSurfaceStyleSource(const std::shared_ptr<MWindow>& Window, std::shared_ptr<const FMonaStyleSource> Source) -> bool
	{
		const auto It = Surfaces.find(Window.get());
		if (It == Surfaces.end()) return false;
		It->second->Root.SetStyleSource(std::move(Source));
		return true;
	}

	auto FMonaApplication::PrepareSurfaces() -> void
	{
		if (Surfaces.empty()) return;
		// A callback can close its own window or another surface during this pass.
		for (auto Snapshot = Windows; const auto& Window : Snapshot)
		{
			auto It = Surfaces.find(Window.get());
			if (It == Surfaces.end()) continue;
			auto Surface = It->second;
			Surface->Submission.reset();
			const auto Size = Window->GetWindowSize();
			const auto Pixels = Window->GetViewportSize();
			if (Window->IsMinimized() || Size.x <= 0 || Size.y <= 0 || Pixels.x <= 0 || Pixels.y <= 0)
			{
				if (Window->IsMinimized()) OnWindowFocus(Window->GetNativeWindow(), false);
				Surface->Root.CancelInteraction();
				continue;
			}
			Surface->SyncGeometry();
			const double Start = Review::Now();
			auto Paint = Surface->Root.Update();
			Surface->Submission = Surface->Batcher.AddCachedElements(Paint, Surface->Logical, Pixels);
			if (const auto* Style = Surface->Root.GetPublishedStyle())
				Surface->Submission->WindowBackground = Style->Values.WindowBackground;
			if (Review::CaptureSurfaces)
			{
				Surface->Submission->PrepareMilliseconds = Review::Now() - Start;
				Surface->Submission->SurfaceId = reinterpret_cast<uint64>(Surface.get());
				Surface->Submission->PaintStats = Surface->Root.GetLastPaintStats();
			}
		}
	}

	auto FMonaApplication::SubmitSurfaces() -> void
	{
		if (Surfaces.empty()) return;
		// A callback can close its own window or another surface during this pass.
		for (auto Snapshot = Windows; const auto& Window : Snapshot)
		{
			auto It = Surfaces.find(Window.get());
			if (It == Surfaces.end()) continue;
			auto Surface = It->second;
			Surface->SyncGeometry();
			auto Submission = std::exchange(Surface->Submission, std::nullopt);
			if (!Submission || Window->IsMinimized() || Submission->Pixels != Window->GetViewportSize()) continue;
			Surface->Submit(std::move(*Submission));
		}
	}

	auto FMonaApplication::AddWindow(std::shared_ptr<MWindow> InMonaWindow, const bool bShowImmediately) -> std::shared_ptr<MWindow>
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

	auto FMonaApplication::BindEmbeddedInput(const std::shared_ptr<FGenericWindow>& Window,
		const std::shared_ptr<const FMonaUICommandList>& Commands) -> bool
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

	auto FMonaApplication::CaptureGameInput(const std::shared_ptr<FGenericWindow>& Window) -> bool
	{
		auto* Route = FindGameInput(Window);
		if (!Route || !User.HasFocus(Window) || Route->Commands.expired() || !Window->IsFocused()) return false;
		if (auto Surface = FindSurface(Window)) Surface->Root.LoseCapture();
		if (!User.HasFocus(Window)) return false;
		User.bGameCapture = true;
		return true;
	}

	auto FMonaApplication::ReleaseGameInputCapture(const std::shared_ptr<FGenericWindow>& Window) -> void
	{
		if (auto* Route = FindGameInput(Window))
		{
			Route->CancelPresses();
			if (User.HasFocus(Window)) User.bGameCapture = false;
		}
	}

	auto FMonaApplication::BindGameWindowInput(const std::shared_ptr<MWindow>& Window,
		const std::shared_ptr<const FMonaUICommandList>& Commands) -> bool
	{
		if (!Window || !Commands || Surfaces.contains(Window.get()) || std::ranges::contains(WindowDestroyQueue, Window)) return false;
		const auto Native = Window->GetNativeWindow();
		if (!Native || FindWindowByPlatformWindow(Native) != Window) return false;
		std::erase_if(GameWindows, [](const auto& Entry) { return Entry.first.expired(); });
		return GameWindows.try_emplace(Native, FGameWindowInput{Commands}).second;
	}

	auto FMonaApplication::InitializeRenderer() -> void
	{
		requiref(!Renderer, "Mona renderer already initialized.");
		Renderer = std::make_shared<FMonaRHIRenderer>();
	}

	auto FMonaApplication::ShutdownRenderer() -> void
	{
		SurfaceResources.reset();
		Renderer.reset();
	}

	auto FMonaApplication::RequestDestroyWindow(std::shared_ptr<MWindow> InWindow) -> void
	{
		if (InWindow == nullptr)
		{
			return;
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
			if (auto Native = WindowToDestroy->GetNativeWindow())
			{
				std::erase_if(RetiredWindows, [](const auto& Entry) { return Entry.expired(); });
				RetiredWindows.emplace(Native);
				OnWindowFocus(Native, false);
				GameWindows.erase(std::weak_ptr<FGenericWindow>(Native));
			}
			if (auto Node = Surfaces.extract(WindowToDestroy.get()); Node)
				Node.mapped()->Root.CancelInteraction();
			if (Renderer) Renderer->OnWindowDestroyed(WindowToDestroy);
		}
		if (bRestoreFocus && !GetFocusedWindow() && !std::ranges::contains(WindowDestroyQueue, Parent))
		{
			if (auto Native = Parent->GetNativeWindow(); Native && Native->IsVisible() && !Native->IsMinimized())
				Native->Focus();
		}
	}

	auto FMonaApplication::CloseAllWindowsImmediately() -> void
	{
		// Queue owners with their children so shutdown never reactivates a closing parent.
		const auto WindowsToDestroy = Windows;
		for (const std::shared_ptr<MWindow>& Window : WindowsToDestroy)
		{
			RequestDestroyWindow(Window);
		}

		FlushPendingWindowDestroys();
	}

	auto FMonaApplication::DestroyWindowsImmediately() -> void
	{
		while (!WindowDestroyQueue.empty())
		{
			std::shared_ptr<MWindow> Window = WindowDestroyQueue.front();
			FlushRenderingCommands();
			WindowDestroyQueue.erase(WindowDestroyQueue.begin());
			Window->SetParentWindow(nullptr);
			const std::vector<std::shared_ptr<MWindow>> ChildWindows = Window->GetChildWindows();
			for (const std::shared_ptr<MWindow>& ChildWindow : ChildWindows)
			{
				ChildWindow->SetParentWindow(nullptr);
			}
			std::erase(Windows, Window);
		}
		WindowDestroyQueue.clear();

		if (Windows.empty())
		{
			RequestEngineExit();
		}
	}

	auto FMonaApplication::OnWindowCloseRequested(const std::shared_ptr<FGenericWindow>& PlatformWindow) -> void
	{
		// Native intent is not authorization: the window owner may defer or cancel it.
		PlatformWindow->SetShouldClose(false);
		// A deferred close must not allow a drop on that surface later in the same event pump.
		if (auto Target = User.PointerSurface.lock(); Target && Target->Window.GetNativeWindow() == PlatformWindow)
			CancelDragDrop();
		const bool bGameHandled = GameEventHandler && GameEventHandler->OnWindowCloseRequested(PlatformWindow);
		const auto* Route = FindGameInput(PlatformWindow);
		auto* UI = Route && !Route->bEmbedded ? nullptr : MonaEventHandler.get();
		if ((!FindSurface(PlatformWindow) && UI && UI->OnWindowCloseRequested(PlatformWindow)) || bGameHandled)
		{
			return;
		}

		std::shared_ptr<MWindow> Window = FMonaWindowHelper::FindWindowByPlatformWindow(Windows, PlatformWindow);
		if (Window)
		{
			Window->RequestCloseWindow();
		}
	}

	auto FMonaApplication::FlushPendingWindowDestroys() -> void
	{
		DestroyWindowsImmediately();
	}

	auto FMonaApplication::PollEvents() -> void
	{
		if (Windows.empty())
		{
			return;
		}

		// GLFW event pumping is process-global, so one poll dispatches callbacks for all Mona windows.
		if (const std::shared_ptr<MWindow>& EventWindow = Windows.front())
		{
			EventWindow->PollEvents();
		}

		FlushPendingWindowDestroys();
	}

	auto FMonaApplication::WaitForEvents(double TimeoutSeconds) const -> void
	{
		if (!Windows.empty())
		{
			// GLFW event waiting is process-global, just like polling.
			Windows.front()->GetNativeWindow()->WaitEventsTimeout(TimeoutSeconds);
		}
	}

	auto FMonaApplication::AreAllWindowsMinimized() const -> bool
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

	auto FMonaApplication::GetWindows() const -> const std::vector<std::shared_ptr<MWindow>>&
	{
		return Windows;
	}

	auto FMonaApplication::ProcessDeferredEvents() -> void
	{
	}

	auto FMonaApplication::FindWidgetWindow(const std::shared_ptr<MWidget>& InWidget) -> std::shared_ptr<MWindow>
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

	auto FMonaApplication::GetRenderer() const -> FMonaRenderer*
	{
		return Renderer.get();
	}

	auto FMonaApplication::DrawWindows() -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Mona.DrawWindows");
		// A menu callback may register another top-level window.
		for (auto Snapshot = Windows; const auto& Window : Snapshot)
		{
			if (Window != nullptr)
			{
				Window->DrawImmediate();
			}
		}
	}

	auto FMonaApplication::FindWindowByPlatformWindow(const std::shared_ptr<FGenericWindow>& InPlatformWindow) const -> std::shared_ptr<MWindow>
	{
		return FMonaWindowHelper::FindWindowByPlatformWindow(Windows, InPlatformWindow);
	}

	auto FMonaApplication::FindMonaWindowByNativeWindowHandle(void* InNativeWindowHandle) const -> std::shared_ptr<MWindow>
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

	auto FMonaApplication::FindWindowByNativeWindowHandle(void* InNativeWindowHandle) -> std::shared_ptr<FGenericWindow>
	{
		if (const std::shared_ptr<MWindow> Window = FindMonaWindowByNativeWindowHandle(InNativeWindowHandle))
		{
			return Window->GetNativeWindow();
		}
		return nullptr;
	}

	auto FMonaApplication::SetMonaEventHandler(std::unique_ptr<FMonaEventHandler> InHandler) -> void
	{
		MonaEventHandler = std::move(InHandler);
	}

	auto FMonaApplication::SetGameEventHandler(std::unique_ptr<FMonaEventHandler> InHandler) -> void
	{
		GameEventHandler = std::move(InHandler);
	}

	auto FMonaApplication::GetFocusedWindow() const -> std::shared_ptr<FGenericWindow>
	{
		return User.Focus.lock();
	}

	auto FMonaApplication::OfferExternalDrag(std::shared_ptr<FMonaDragDropOperation> Operation) -> void
	{
		const auto Source = GetFocusedWindow();
		if (!Source || FindSurface(Source) || IsDragDropping()) return;
		const auto Owner = InputOwner(Source);
		if (Owner == EInputOwner::Shared || Owner == EInputOwner::Editor)
			User.ExternalDrag = std::move(Operation);
	}

	auto FMonaApplication::CancelDragDrop() -> void
	{
		User.ExternalDrag.reset();
		if (auto Target = User.PointerSurface.lock()) Target->Root.CancelDragDrop();
	}

	auto FMonaApplication::GetPointerCaptureWindow() const -> std::shared_ptr<FGenericWindow>
	{
		auto Window = GetFocusedWindow();
		if (!Window) return {};
		const auto Owner = InputOwner(Window);
		if (Owner == EInputOwner::Game && User.bGameCapture) return Window;
		if (Owner == EInputOwner::Shared && Window->GetCursorMode() == ECursorMode::Captured) return Window;
		// The root can release capture during layout, recycling or cancellation.
		auto Surface = FindSurface(Window);
		return Surface && (Surface->Root.GetCapture() || IsDragDropping()) ? Window : nullptr;
	}

	auto FMonaApplication::GetActiveTopLevelWindow() const -> std::shared_ptr<MWindow>
	{
		auto Native = GetFocusedWindow();
		return Native ? GetRootWindow(FindWindowByPlatformWindow(Native)) : nullptr;
	}

	auto FMonaApplication::NotifyFocus(const std::shared_ptr<FGenericWindow>& Window, bool bFocused, uint64 Version) -> void
	{
		// Suspend gameplay before a UI callback can redirect focus or rebind the host.
		if (!bFocused)
		{
			if (auto* Route = FindGameInput(Window)) Route->CancelPresses();
			if (GameEventHandler) GameEventHandler->OnWindowFocused(Window, false);
			if (Version != User.FocusVersion) return;
		}
		if (auto Surface = FindSurface(Window))
		{
			if (bFocused) Surface->Activate();
			else Surface->Root.CancelInteraction();
		}
		else if (auto* Route = FindGameInput(Window); (!Route || Route->bEmbedded) && MonaEventHandler)
			MonaEventHandler->OnWindowFocused(Window, bFocused);
		if (bFocused && Version == User.FocusVersion && GameEventHandler)
			GameEventHandler->OnWindowFocused(Window, true);
	}

	void FMonaApplication::OnWindowFocus(const std::shared_ptr<FGenericWindow>& Window, bool bFocused)
	{
		if (!Window) return;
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

	FMonaApplication::FMonaApplication()
	{
		MessageHandler = this;
		MonaEventHandler = std::make_unique<FMonaEventHandler>(); // Default handler, does nothing
	}

	auto FMonaApplication::MakeWindow(const std::shared_ptr<MWindow>& InMonaWindow, bool bInShowImmediately) -> std::shared_ptr<FGenericWindow>
	{
		std::shared_ptr<FGenericWindow> NewWindow = MakePlatformWindow();

		const auto Definition = std::make_shared<FGenericWindowDefinition>();

		Definition->Title = InMonaWindow->GetTitle();
		Definition->bScaleToMonitor = InMonaWindow->IsRetainedSurface();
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

	auto FMonaApplication::OnWindowResize(const std::shared_ptr<FGenericWindow>& InPlatformWindow, int32 InWidth, int32 InHeight, bool bInWasMinimized) -> void
	{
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
		else if (MonaEventHandler)
		{
			MonaEventHandler->OnWindowResized(InPlatformWindow, InWidth, InHeight, bInWasMinimized);
		}
	}

	auto FMonaApplication::OnWindowViewportResize(const std::shared_ptr<FGenericWindow>& InPlatformWindow, int32 InWidth, int32 InHeight, bool bInWasMinimized) -> void
	{
		if (bInWasMinimized) OnWindowFocus(InPlatformWindow, false);
		if (const std::shared_ptr<MWindow> Window = FMonaWindowHelper::FindWindowByPlatformWindow(Windows, InPlatformWindow))
		{
			const FVector2f NewViewportSize = FVector2f(static_cast<float>(InWidth), static_cast<float>(InHeight));
			Window->SetCachedViewportSize(NewViewportSize);

			if (auto Surface = FindSurface(InPlatformWindow))
			{
				if (bInWasMinimized) Surface->Root.CancelInteraction();
			}
			else if (MonaEventHandler)
			{
				MonaEventHandler->OnWindowViewportResized(InPlatformWindow, InWidth, InHeight, bInWasMinimized);
			}

			if (!bInWasMinimized && Renderer)
			{
				Renderer->RequestResize(Window, InWidth, InHeight);
			}
		}
	}

	auto FMonaApplication::OnWindowMoved(const std::shared_ptr<FGenericWindow>& InPlatformWindow, int32 InX, int32 InY) -> void
	{
		if (const std::shared_ptr<MWindow> Window = FMonaWindowHelper::FindWindowByPlatformWindow(Windows, InPlatformWindow))
		{
			Window->SetCachedScreenPosition(FVector2f(static_cast<float>(InX), static_cast<float>(InY)));
		}

		if (MonaEventHandler && !FindSurface(InPlatformWindow))
		{
			MonaEventHandler->OnWindowMoved(InPlatformWindow, InX, InY);
		}
	}

	auto FMonaApplication::GetInputCapture(const std::shared_ptr<FGenericWindow>& Window) const -> FMonaInputCapture
	{
		if (InputOwner(Window) == EInputOwner::Game) return {};
		// Outside captured PIE, retained surfaces own both devices.
		if (FindSurface(Window) || InputOwner(Window) == EInputOwner::Blocked) return {true, true};
		if (auto* UI = ImmediateInput(Window)) return UI->GetInputCapture(Window);
		return {};
	}

	auto FMonaApplication::FindGameInput(const std::shared_ptr<FGenericWindow>& Window) -> FGameWindowInput*
	{
		auto It = GameWindows.find(Window);
		return It == GameWindows.end() ? nullptr : &It->second;
	}

	auto FMonaApplication::InputOwner(const std::shared_ptr<FGenericWindow>& Window) const -> EInputOwner
	{
		if (RetiredWindows.contains(Window)) return EInputOwner::Blocked;
		const auto It = GameWindows.find(Window);
		if (It == GameWindows.end()) return EInputOwner::Shared;
		const auto& Route = It->second;
		if (Route.Commands.expired()) return Route.bEmbedded ? EInputOwner::Shared : EInputOwner::Blocked;
		if (!User.HasFocus(Window)) return EInputOwner::Blocked;
		return Route.bEmbedded && !User.bGameCapture ? EInputOwner::Editor : EInputOwner::Game;
	}

	auto FMonaApplication::DispatchInput(EInputOwner Owner, auto&& Deliver) -> bool
	{
		if (Owner == EInputOwner::Blocked) return true;
		if (Owner == EInputOwner::Game) return GameEventHandler && Deliver(*GameEventHandler);
		const bool bUIHandled = MonaEventHandler && Deliver(*MonaEventHandler);
		if (Owner == EInputOwner::Editor) return bUIHandled;
		const bool bGameHandled = GameEventHandler && Deliver(*GameEventHandler);
		return bUIHandled || bGameHandled;
	}

	auto FMonaApplication::OnKeyDown(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EKey Key, EKeyModFlags Mods, bool IsRepeat) -> bool
	{
		if (!User.HasFocus(InPlatformWindow)) return true;
		if (IsDragDropping())
		{
			if (Key == EKey::Escape) CancelDragDrop();
			return true;
		}
		if (auto Surface = FindSurface(InPlatformWindow); Surface && InputOwner(InPlatformWindow) != EInputOwner::Game)
		{
			Surface->Dispatch({EMonaInput::KeyDown, {}, Key, 0, Mods, IsRepeat});
			return true;
		}
		const auto Owner = InputOwner(InPlatformWindow);
		if (auto* Route = FindGameInput(InPlatformWindow))
		{
			if (IsRepeat)
			{
				auto Held = Route->Keys.find(Key);
				if (Held != Route->Keys.end() && Held->second == FGameWindowInput::EOwner::Consumed) return true;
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
		return DispatchInput(Owner, [&](FMonaEventHandler& Target) { return Target.OnKeyDown(InPlatformWindow, Key, Mods, IsRepeat); });
	}

	auto FMonaApplication::OnKeyUp(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EKey Key, EKeyModFlags Mods) -> bool
	{
		if (auto Surface = FindSurface(InPlatformWindow); Surface && InputOwner(InPlatformWindow) != EInputOwner::Game)
		{
			if (auto* Route = FindGameInput(InPlatformWindow); Route && Route->Keys.erase(Key)) return true;
			if (!IsDragDropping() && User.HasFocus(InPlatformWindow)) Surface->Dispatch({EMonaInput::KeyUp, {}, Key, 0, Mods});
			if (GameEventHandler) GameEventHandler->OnKeyUp(InPlatformWindow, Key, Mods);
			return true;
		}
		const auto Owner = InputOwner(InPlatformWindow);
		if (auto* Route = FindGameInput(InPlatformWindow))
		{
			auto Held = Route->Keys.extract(Key);
			if (Held && Held.mapped() == FGameWindowInput::EOwner::Consumed) return true;
			// A modifier pressed before capture still belongs to the editor.
			if (!Held && Route->bEmbedded && Owner == EInputOwner::Game)
				return MonaEventHandler && MonaEventHandler->OnKeyUp(InPlatformWindow, Key, Mods);
			if (!Held && !Route->bEmbedded && !Route->Commands.expired())
				return GameEventHandler && GameEventHandler->OnKeyUp(InPlatformWindow, Key, Mods);
		}
		if (Owner == EInputOwner::Shared && !User.HasFocus(InPlatformWindow))
			return GameEventHandler && GameEventHandler->OnKeyUp(InPlatformWindow, Key, Mods);
		return DispatchInput(Owner, [&](FMonaEventHandler& Target) { return Target.OnKeyUp(InPlatformWindow, Key, Mods); });
	}

	auto FMonaApplication::OnKeyChar(const std::shared_ptr<FGenericWindow>& InPlatformWindow, uint32 Codepoint) -> bool
	{
		if (!User.HasFocus(InPlatformWindow)) return true;
		if (auto Surface = FindSurface(InPlatformWindow); Surface && InputOwner(InPlatformWindow) != EInputOwner::Game)
		{
			if (IsDragDropping()) return true;
			Surface->Dispatch({.Type = EMonaInput::Character, .Codepoint = Codepoint});
			return true;
		}
		if (auto Owner = InputOwner(InPlatformWindow); Owner != EInputOwner::Shared)
			return DispatchInput(Owner, [&](FMonaEventHandler& Target) { return Target.OnKeyChar(InPlatformWindow, Codepoint); });
		if (GameEventHandler && GameEventHandler->OnKeyChar(InPlatformWindow, Codepoint)) return true;
		return MonaEventHandler && MonaEventHandler->OnKeyChar(InPlatformWindow, Codepoint);
	}

	auto FMonaApplication::FindPointerWindow(FVector2d Desktop) const -> std::shared_ptr<MWindow>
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
			if (!IsVisible(Window)) continue;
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

	auto FMonaApplication::LocateWindowUnderMouse(FVector2d DesktopPosition) -> FMonaPointerHit
	{
		FMonaPointerHit Hit;
		Hit.Window = FindPointerWindow(DesktopPosition);
		if (!Hit.Window) return Hit;
		Hit.ClientPosition = Hit.Window->GetWindowGeometryInScreen().DesktopToClient(DesktopPosition);
		auto Native = Hit.Window->GetNativeWindow();
		if (auto Surface = FindSurface(Native))
		{
			Surface->SyncGeometry();
			Hit.Path = Surface->Root.GetBubblePath(FVector2f(Hit.ClientPosition));
			if (RetiredWindows.contains(Native)) return {};
		}
		return Hit;
	}

	auto FMonaApplication::RouteSurfacePointer(const std::shared_ptr<FGenericWindow>& Source,
		FVector2d Client, FMonaInput Event) -> bool
	{
		if (!Source || RetiredWindows.contains(Source) || InputOwner(Source) == EInputOwner::Game) return false;
		if (Surfaces.empty()) return false;
		auto Origin = FindWindowByPlatformWindow(Source);
		if (!Origin) return false;
		const bool FromSurface = Surfaces.contains(Origin.get());
		// Once admitted, the root owns the operation. Never resume a cancelled gesture.
		if ((User.ExternalDrag || (IsDragDropping() && !FindSurface(GetFocusedWindow())))
			&& (Event.Type == EMonaInput::Move || Event.Type == EMonaInput::Up))
		{
			const auto Owner = InputOwner(Source);
			if (Owner == EInputOwner::Game || Owner == EInputOwner::Blocked || Source->IsMinimized()
				|| !Source->IsVisible() || Source->GetCursorMode() == ECursorMode::Captured)
				CancelDragDrop();
			else
			{
				const auto Desktop = Origin->GetWindowGeometryInScreen().ClientToDesktop(Client);
				Event.DesktopPosition = Desktop;
				if (User.ExternalDrag)
				{
					auto Under = FindPointerWindow(Desktop);
					auto Hit = Under ? FindSurface(Under->GetNativeWindow()) : nullptr;
					if (Hit && Hit->Root.BeginExternalDrag(std::move(User.ExternalDrag))) User.PointerSurface = Hit;
				}
				if (IsDragDropping()) RouteDesktopDrag(Desktop, Event);
			}
			if (Event.Type == EMonaInput::Up) User.ExternalDrag.reset();
			return FromSurface;
		}
		if (Source->GetCursorMode() == ECursorMode::Captured || Source->IsMinimized() || !Source->IsVisible()) return FromSurface;
		// Only a retained capture can borrow a move or release from another backend.
		auto Capture = GetPointerCaptureWindow();
		auto Target = Capture ? FindSurface(Capture) : nullptr;
		if (!FromSurface && (!Target || (Event.Type != EMonaInput::Move && Event.Type != EMonaInput::Up)
			|| InputOwner(Source) != EInputOwner::Shared)) return false;

		const auto Desktop = Origin->GetWindowGeometryInScreen().ClientToDesktop(Client);
		if (Capture && (!Target || Event.Type == EMonaInput::ContextMenu)) return FromSurface;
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
		if (Previous && Previous != Target) Previous->Root.PointerLeave();
		if (!Target) return true;
		const auto Native = Target->Window.GetNativeWindow();
		if (!Native || RetiredWindows.contains(Native)) return true;
		const bool Press = Event.Type == EMonaInput::Down || Event.Type == EMonaInput::MiddleDown || Event.Type == EMonaInput::ContextMenu;
		if (Press && User.Focus.expired() && Source == Native) OnWindowFocus(Native, true);
		if ((Press || Event.Type == EMonaInput::Up) && !User.HasFocus(Native)) return true;
		Event.bPointerOccluded = Under && Under->GetNativeWindow() != Native;
		Event.Position = FVector2f(Target->Window.GetWindowGeometryInScreen().DesktopToClient(Desktop));
		Target->Dispatch(Event);
		// Drag detection can recycle the source or change window order.
		if (IsDragDropping()) RouteDesktopDrag(Desktop, Event);
		return true;
	}

	auto FMonaApplication::RouteDesktopDrag(FVector2d Desktop, FMonaInput Event) -> void
	{
		if (Event.Type != EMonaInput::Move && Event.Type != EMonaInput::Up) return;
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
			Event.Position = FVector2f(Previous->Window.GetWindowGeometryInScreen().DesktopToClient(Desktop));
			if (!Previous->Root.TransferDragTo(Destination->Root, Event)) return;
			User.PointerSurface = Destination;
		}
		if (!Destination->Root.IsDragDropping()) return;
		if (RetiredWindows.contains(Destination->Window.GetNativeWindow())) return CancelDragDrop();
		Event.bPointerOccluded = !Hit;
		Event.Position = FVector2f(Destination->Window.GetWindowGeometryInScreen().DesktopToClient(Desktop));
		Destination->Root.Dispatch(Event);
	}

	auto FMonaApplication::OnMouseMove(const std::shared_ptr<FGenericWindow>& InPlatformWindow, const FVector2d CursorPos) -> bool
	{
		if (RouteSurfacePointer(InPlatformWindow, CursorPos, {EMonaInput::Move})) return true;
		return DispatchInput(InputOwner(InPlatformWindow), [&](FMonaEventHandler& Target) { return Target.OnMouseMove(InPlatformWindow, CursorPos); });
	}

	auto FMonaApplication::OnMouseCaptureLost(const std::shared_ptr<FGenericWindow>& Window) -> void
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
			if (GameEventHandler) GameEventHandler->OnMouseCaptureLost(Window);
		}
	}

	auto FMonaApplication::OnMouseEnter(const std::shared_ptr<FGenericWindow>& InPlatformWindow) -> void
	{
		if (auto* UI = ImmediateInput(InPlatformWindow); UI && !FindSurface(InPlatformWindow))
		{
			UI->OnMouseEnter(InPlatformWindow);
		}
		if (GameEventHandler) GameEventHandler->OnMouseEnter(InPlatformWindow);
	}

	auto FMonaApplication::OnMouseLeave(const std::shared_ptr<FGenericWindow>& InPlatformWindow) -> void
	{
		if (auto Surface = FindSurface(InPlatformWindow))
		{
			if (User.PointerSurface.lock() == Surface)
			{
				if (!IsDragDropping()) User.PointerSurface.reset();
				Surface->Root.PointerLeave();
			}
		}
		else if (auto* UI = ImmediateInput(InPlatformWindow))
		{
			UI->OnMouseLeave(InPlatformWindow);
		}
		if (GameEventHandler) GameEventHandler->OnMouseLeave(InPlatformWindow);
	}

	auto FMonaApplication::OnMouseDown(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EMouseButton Button, FVector2d CursorPos, EKeyModFlags Mods) -> bool
	{
		if (FindSurface(InPlatformWindow) && InputOwner(InPlatformWindow) != EInputOwner::Game)
		{
			if (Button == EMouseButton::Middle) RouteSurfacePointer(InPlatformWindow, CursorPos, {EMonaInput::MiddleDown, {}, EKey::None, 0, Mods});
			if (Button == EMouseButton::Left) RouteSurfacePointer(InPlatformWindow, CursorPos, {EMonaInput::Down, {}, EKey::None, 0, Mods});
			if (Button == EMouseButton::Right) RouteSurfacePointer(InPlatformWindow, CursorPos, {EMonaInput::ContextMenu, {}, EKey::None, 0, Mods});
			return true;
		}
		const auto Owner = InputOwner(InPlatformWindow);
		if (auto* Route = FindGameInput(InPlatformWindow))
		{
			if (Owner == EInputOwner::Game) Route->Buttons[Button] = FGameWindowInput::EOwner::Game;
			else Route->Buttons.erase(Button);
		}
		return DispatchInput(Owner, [&](FMonaEventHandler& Target) { return Target.OnMouseDown(InPlatformWindow, Button, CursorPos, Mods); });
	}

	auto FMonaApplication::OnMouseUp(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EMouseButton Button, FVector2d CursorPos) -> bool
	{
		if (Button == EMouseButton::Left && User.ExternalDrag && Surfaces.empty()) CancelDragDrop();
		if (Button == EMouseButton::Left ? RouteSurfacePointer(InPlatformWindow, CursorPos, {EMonaInput::Up})
			: FindSurface(InPlatformWindow) && InputOwner(InPlatformWindow) != EInputOwner::Game)
		{
			if (Button == EMouseButton::Middle || Button == EMouseButton::Right)
				RouteSurfacePointer(InPlatformWindow, CursorPos, {Button == EMouseButton::Middle ? EMonaInput::MiddleUp : EMonaInput::RightUp});
			if (auto* Route = FindGameInput(InPlatformWindow); Route && Route->Buttons.erase(Button)) return true;
			if (GameEventHandler) GameEventHandler->OnMouseUp(InPlatformWindow, Button, CursorPos);
			return true;
		}
		const auto Owner = InputOwner(InPlatformWindow);
		if (auto* Route = FindGameInput(InPlatformWindow))
		{
			auto Held = Route->Buttons.extract(Button);
			if (Held && Held.mapped() == FGameWindowInput::EOwner::Consumed) return true;
			// The click that acquired embedded capture started in the editor.
			if (!Held && Route->bEmbedded && Owner == EInputOwner::Game)
				return MonaEventHandler && MonaEventHandler->OnMouseUp(InPlatformWindow, Button, CursorPos);
		}
		return DispatchInput(Owner, [&](FMonaEventHandler& Target) { return Target.OnMouseUp(InPlatformWindow, Button, CursorPos); });
	}

	bool FMonaApplication::OnMouseWheel(const std::shared_ptr<FGenericWindow>& InPlatformWindow, double DeltaX, double DeltaY)
	{
		if (FindSurface(InPlatformWindow) && InputOwner(InPlatformWindow) != EInputOwner::Game)
		{
			RouteSurfacePointer(InPlatformWindow, InPlatformWindow->GetCursorPosition(),
				{EMonaInput::Wheel, {}, EKey::None, static_cast<float>(DeltaY)});
			return true;
		}
		return DispatchInput(InputOwner(InPlatformWindow), [&](FMonaEventHandler& Target) { return Target.OnMouseWheel(InPlatformWindow, DeltaX, DeltaY); });
	}
} // namespace Durin::Mona
