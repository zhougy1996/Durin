#include "Application/MonaApplication.h"

#include "Profiling/Profiling.h"

#include "CoreGlobals.h"

#include "Application/MonaWindowHelper.h"
#include "Fonts/MonaFontServices.h"
#include "ApplicationCore.h"
#include "Rendering/MonaRHIRenderer.h"
#include "Rendering/MonaSurfaceRenderer.h"
#include "Rendering/MonaReview.h"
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
		return ActiveTopLevelWindow.lock();
	}

	struct FNativeSurface
	{
		MWindow& Window; // Owned by Root.
		FMonaWidgetRoot Root;
		FVector2f Logical{};
		float Scale = 1;
		std::optional<FSurfacePacket> Packet;
		std::function<void(FSurfacePacket)> Submit;

		auto SyncGeometry() -> void
		{
			// Windows client coordinates are pixels. Cocoa already delivers points.
#if defined(_WIN32)
			const float NewScale = Window.GetNativeWindow()->GetDpiScale();
#else
			const float NewScale = 1;
#endif
			const auto Size = Window.GetWindowSize() / NewScale;
			if (Scale == NewScale && Logical == Size) return;
			Packet.reset();
			if (Scale != NewScale && (Root.GetCapture() || Root.IsDragDropping())) Root.CancelInteraction();
			Scale = NewScale;
			Logical = Size;
			Root.SetSurface(Logical, Scale);
		}

		auto Dispatch(FMonaInput Event) -> void
		{
			SyncGeometry();
			Root.Dispatch(Event);
		}
	};

	auto FMonaApplication::AddNativeWindow(const std::shared_ptr<MWindow>& Window, FPrepareSurfaceShaders Prepare) -> bool
	{
		// Native targets are created here. Existing scene and platform windows cannot be adopted.
		if (!Renderer || !Window || Window->GetNativeWindow() || Window->GetParentWindow()
			|| std::ranges::contains(Windows, Window)) return false;
		if (!SurfaceResources) SurfaceResources = CreateSurfaceResources(Prepare);
		if (!SurfaceResources) return false;
		if (!AddSurfaceWindow(Window, [this, Window, Buffers = std::make_shared<FSurfaceBuffers>()](FSurfacePacket Packet) {
			if (auto Target = Renderer->PrepareViewportForDraw(*Window))
				SubmitSurface(SurfaceResources, Buffers, Target, std::move(Packet));
		})) return false;
		// Vulkan resolves its presentation target through the registered application window.
		if (!Renderer->CreateViewport(Window))
		{
			RequestDestroyWindow(Window);
			return false;
		}
		Window->ShowWindow();
		return true;
	}

	auto FMonaApplication::AddSurfaceWindow(const std::shared_ptr<MWindow>& Window,
		std::function<void(FSurfacePacket)> Submit) -> bool
	{
		if (!Window || !Submit || Window->GetParentWindow() || std::ranges::contains(Windows, Window)) return false;
		if (Window->GetNativeWindow() && FindWindowByPlatformWindow(Window->GetNativeWindow())) return false;
		auto Surface = std::make_shared<FNativeSurface>(*Window);
		if (!Surface->Root.SetContent(Window)) return false;
		Surface->Submit = std::move(Submit);
		AddWindow(Window, false);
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

	auto FMonaApplication::SetSurfaceStyleSet(const std::shared_ptr<MWindow>& Window, std::shared_ptr<const FMonaStyleSet> Style) -> bool
	{
		const auto It = Surfaces.find(Window.get());
		if (It == Surfaces.end()) return false;
		It->second->Root.SetStyleSet(std::move(Style));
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
			Surface->Packet.reset();
			const auto Size = Window->GetWindowSize();
			const auto Pixels = Window->GetViewportSize();
			if (Window->IsMinimized() || Size.x <= 0 || Size.y <= 0 || Pixels.x <= 0 || Pixels.y <= 0)
			{
				Surface->Root.CancelInteraction();
				continue;
			}
			Surface->SyncGeometry();
			const double Start = Review::Now();
			const auto* Previous = Review::CaptureSurfaces ? Surface->Root.GetSnapshot().get() : nullptr;
			auto Paint = Surface->Root.Update();
			Surface->Packet = PrepareSurfacePacket(*Paint, Surface->Logical, Pixels);
			if (Review::CaptureSurfaces)
			{
				Surface->Packet->PrepareMilliseconds = Review::Now() - Start;
				Surface->Packet->SurfaceId = reinterpret_cast<uint64>(Surface.get());
				Surface->Packet->Reused = Previous == Paint.get();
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
			auto Packet = std::exchange(Surface->Packet, std::nullopt);
			if (!Packet || Window->IsMinimized() || Packet->Pixels != Window->GetViewportSize()) continue;
			Surface->Submit(std::move(*Packet));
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
		if (bShowImmediately)
		{
			ActiveTopLevelWindow = RootWindow;
		}
		if (!InMonaWindow->GetNativeWindow())
		{
			MakeWindow(InMonaWindow, bShowImmediately);
		}
		else if (bShowImmediately)
		{
			InMonaWindow->ShowWindow();
		}

		return InMonaWindow;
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

		std::vector<std::shared_ptr<MWindow>> NewlyQueuedWindows;
		QueueWindowHierarchyForDestroy(InWindow, WindowDestroyQueue, NewlyQueuedWindows);

		for (const std::shared_ptr<MWindow>& WindowToDestroy : NewlyQueuedWindows)
		{
			if (ActiveTopLevelWindow.lock() == WindowToDestroy)
			{
				ActiveTopLevelWindow.reset();
			}
			if (auto Node = Surfaces.extract(WindowToDestroy.get()); Node)
				Node.mapped()->Root.CancelInteraction();
			if (Renderer) Renderer->OnWindowDestroyed(WindowToDestroy);
		}
	}

	auto FMonaApplication::CloseAllWindowsImmediately() -> void
	{
		const std::vector<std::shared_ptr<MWindow>> WindowsToDestroy(Windows.rbegin(), Windows.rend());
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
		const bool bGameHandled = GameEventHandler && GameEventHandler->OnWindowCloseRequested(PlatformWindow);
		if ((!FindSurface(PlatformWindow) && MonaEventHandler && MonaEventHandler->OnWindowCloseRequested(PlatformWindow)) || bGameHandled)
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

	auto FMonaApplication::GetActiveTopLevelWindow() const -> std::shared_ptr<MWindow>
	{
		return ActiveTopLevelWindow.lock();
	}

	void FMonaApplication::OnWindowFocus(const std::shared_ptr<FGenericWindow>& InPlatformWindow, bool bFocused)
	{
		const std::shared_ptr<MWindow> Window = FMonaWindowHelper::FindWindowByPlatformWindow(Windows, InPlatformWindow);

		if (bFocused)
		{
			if (Window)
			{
				FMonaWindowHelper::ArrangeWindowToFront(Windows, Window);
				ActiveTopLevelWindow = GetRootWindow(Window);
				// DURIN_DEBUG(STR("Window gained focus, setting active top level window to: {}"), Window->GetTitle());
			}
		}
		else
		{
			std::shared_ptr<MWindow> PinnedActiveTopLevelWindow = ActiveTopLevelWindow.lock();
			if (PinnedActiveTopLevelWindow && PinnedActiveTopLevelWindow->GetNativeWindow() == InPlatformWindow)
			{
				ActiveTopLevelWindow.reset();
				// DURIN_DEBUG(STR("Window lost focus, resetting active top level window"));
			}
		}

		if (auto Surface = FindSurface(InPlatformWindow))
		{
			if (!bFocused) Surface->Root.CancelInteraction();
		}
		else if (MonaEventHandler)
		{
			MonaEventHandler->OnWindowFocused(InPlatformWindow, bFocused);
		}
		if (GameEventHandler) GameEventHandler->OnWindowFocused(InPlatformWindow, bFocused);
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

		NewWindow->Initialize(Definition);
		InMonaWindow->SetNativeWindow(NewWindow);

		if (bInShowImmediately)
		{
			NewWindow->Show();
		}

		return NewWindow;
	}

	auto FMonaApplication::OnWindowResize(const std::shared_ptr<FGenericWindow>& InPlatformWindow, int32 InWidth, int32 InHeight, bool bInWasMinimized) -> void
	{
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
		// Dedicated native surfaces own both devices. Still forward physical releases.
		if (FindSurface(Window)) return {true, true};
		return MonaEventHandler ? MonaEventHandler->GetInputCapture(Window) : FMonaInputCapture{};
	}

	auto FMonaApplication::OnKeyDown(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EKey Key, EKeyModFlags Mods, bool IsRepeat) -> bool
	{
		if (auto Surface = FindSurface(InPlatformWindow))
		{
			Surface->Dispatch({EMonaInput::KeyDown, {}, Key, 0, Mods, IsRepeat});
			return true;
		}
		const bool bUIHandled = MonaEventHandler && MonaEventHandler->OnKeyDown(InPlatformWindow, Key, Mods, IsRepeat);
		const bool bGameHandled = GameEventHandler && GameEventHandler->OnKeyDown(InPlatformWindow, Key, Mods, IsRepeat);
		return bUIHandled || bGameHandled;
	}

	auto FMonaApplication::OnKeyUp(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EKey Key, EKeyModFlags Mods) -> bool
	{
		if (auto Surface = FindSurface(InPlatformWindow))
		{
			Surface->Dispatch({EMonaInput::KeyUp, {}, Key, 0, Mods});
			if (GameEventHandler) GameEventHandler->OnKeyUp(InPlatformWindow, Key, Mods);
			return true;
		}
		const bool bUIHandled = MonaEventHandler && MonaEventHandler->OnKeyUp(InPlatformWindow, Key, Mods);
		const bool bGameHandled = GameEventHandler && GameEventHandler->OnKeyUp(InPlatformWindow, Key, Mods);
		return bUIHandled || bGameHandled;
	}

	auto FMonaApplication::OnKeyChar(const std::shared_ptr<FGenericWindow>& InPlatformWindow, uint32 Codepoint) -> bool
	{
		if (auto Surface = FindSurface(InPlatformWindow))
		{
			Surface->Dispatch({.Type = EMonaInput::Character, .Codepoint = Codepoint});
			return true;
		}
		if (GameEventHandler && GameEventHandler->OnKeyChar(InPlatformWindow, Codepoint)) return true;
		return MonaEventHandler && MonaEventHandler->OnKeyChar(InPlatformWindow, Codepoint);
	}

	auto FMonaApplication::OnMouseMove(const std::shared_ptr<FGenericWindow>& InPlatformWindow, const FVector2d CursorPos) -> bool
	{
		if (auto Surface = FindSurface(InPlatformWindow))
		{
			Surface->Dispatch({EMonaInput::Move, FVector2f(CursorPos)});
			return true;
		}
		const bool bUIHandled = MonaEventHandler && MonaEventHandler->OnMouseMove(InPlatformWindow, CursorPos);
		const bool bGameHandled = GameEventHandler && GameEventHandler->OnMouseMove(InPlatformWindow, CursorPos);
		return bUIHandled || bGameHandled;
	}

	auto FMonaApplication::OnMouseCaptureLost(const std::shared_ptr<FGenericWindow>& Window) -> void
	{
		// GLFW releases Win32 capture after normal button up as well.
		if (auto Surface = FindSurface(Window))
		{
			Surface->Root.LoseCapture();
		}
		else if (GameEventHandler) GameEventHandler->OnMouseCaptureLost(Window);
	}

	auto FMonaApplication::OnMouseEnter(const std::shared_ptr<FGenericWindow>& InPlatformWindow) -> void
	{
		if (MonaEventHandler && !FindSurface(InPlatformWindow))
		{
			MonaEventHandler->OnMouseEnter(InPlatformWindow);
		}
		if (GameEventHandler) GameEventHandler->OnMouseEnter(InPlatformWindow);
	}

	auto FMonaApplication::OnMouseLeave(const std::shared_ptr<FGenericWindow>& InPlatformWindow) -> void
	{
		if (auto Surface = FindSurface(InPlatformWindow)) Surface->Root.PointerLeave();
		else if (MonaEventHandler)
		{
			MonaEventHandler->OnMouseLeave(InPlatformWindow);
		}
		if (GameEventHandler) GameEventHandler->OnMouseLeave(InPlatformWindow);
	}

	auto FMonaApplication::OnMouseDown(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EMouseButton Button, FVector2d CursorPos, EKeyModFlags Mods) -> bool
	{
		if (auto Surface = FindSurface(InPlatformWindow))
		{
			if (Button == EMouseButton::Left) Surface->Dispatch({EMonaInput::Down, FVector2f(CursorPos), EKey::None, 0, Mods});
			return true;
		}
		const bool bUIHandled = MonaEventHandler && MonaEventHandler->OnMouseDown(InPlatformWindow, Button, CursorPos, Mods);
		const bool bGameHandled = GameEventHandler && GameEventHandler->OnMouseDown(InPlatformWindow, Button, CursorPos, Mods);
		return bUIHandled || bGameHandled;
	}

	auto FMonaApplication::OnMouseUp(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EMouseButton Button, FVector2d CursorPos) -> bool
	{
		if (auto Surface = FindSurface(InPlatformWindow))
		{
			if (Button == EMouseButton::Left) Surface->Dispatch({EMonaInput::Up, FVector2f(CursorPos)});
			if (GameEventHandler) GameEventHandler->OnMouseUp(InPlatformWindow, Button, CursorPos);
			return true;
		}
		const bool bUIHandled = MonaEventHandler && MonaEventHandler->OnMouseUp(InPlatformWindow, Button, CursorPos);
		const bool bGameHandled = GameEventHandler && GameEventHandler->OnMouseUp(InPlatformWindow, Button, CursorPos);
		return bUIHandled || bGameHandled;
	}

	bool FMonaApplication::OnMouseWheel(const std::shared_ptr<FGenericWindow>& InPlatformWindow, double DeltaX, double DeltaY)
	{
		if (auto Surface = FindSurface(InPlatformWindow))
		{
			Surface->Dispatch({EMonaInput::Wheel, FVector2f(InPlatformWindow->GetCursorPosition()),
				EKey::None, static_cast<float>(DeltaY)});
			return true;
		}
		const bool bUIHandled = MonaEventHandler && MonaEventHandler->OnMouseWheel(InPlatformWindow, DeltaX, DeltaY);
		const bool bGameHandled = GameEventHandler && GameEventHandler->OnMouseWheel(InPlatformWindow, DeltaX, DeltaY);
		return bUIHandled || bGameHandled;
	}
} // namespace Durin::Mona
