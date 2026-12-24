#pragma once

#include "CoreMinimal.h"

#include "MonaAPI.h"
#include "Application/GenericApplication.h"
#include "Application/GenericApplicationMessageHandler.h"
#include "Application/MonaEventHandler.h"

namespace Durin
{
	class FShaderMapBase;
	class FMonaStyleSet;
	class FShaderType;
	class MWidget;
	class MWindow;
}

namespace Durin::Mona
{
	struct FNativeSurface;
	struct FSurfacePacket;
	class FSurfaceResources;
	using FPrepareSurfaceShaders = bool (*)(FShaderMapBase&, std::span<const FShaderType* const>);
	class FMonaRenderer;
	class FMonaEventHandler;

	// Owns the Mona window set and coordinates platform events, UI, and rendering.
	class FMonaApplication : public FGenericApplication, public FGenericApplicationMessageHandler
	{
	public:
		MONA_API ~FMonaApplication() override;

		MONA_API static auto Create() -> void;

		MONA_API static auto Shutdown() -> void;

		MONA_API static auto Get() -> FMonaApplication&;

		MONA_API static auto IsInitialized() -> bool;

		MONA_API auto Tick() -> void override;

		// Samples platform input before gameplay consumes the current frame.
		MONA_API auto PumpPlatformEvents() -> void;
		// A positive timeout waits for input before dispatching native callbacks.
		MONA_API auto PumpPlatformEvents(double WaitTimeoutSeconds) -> void;

		MONA_API auto GetActiveTopLevelWindow() -> std::shared_ptr<MWindow>;

		MONA_API auto AddWindow(std::shared_ptr<MWindow> InMonaWindow, bool bShowImmediately) -> std::shared_ptr<MWindow>;

		MONA_API auto AddNativeWindow(const std::shared_ptr<MWindow>& Window, FPrepareSurfaceShaders Prepare) -> bool;
		// A host can consume surface packets directly without a Mona-managed swapchain.
		MONA_API auto AddSurfaceWindow(const std::shared_ptr<MWindow>& Window,
			std::function<void(FSurfacePacket)> Submit) -> bool;
		MONA_API auto PrepareSurfaces() -> void;
		MONA_API auto SetSurfaceStyleSet(const std::shared_ptr<MWindow>& Window, std::shared_ptr<const FMonaStyleSet> Style) -> bool;
		MONA_API auto SubmitSurfaces() -> void;
		MONA_API auto InitializeRenderer() -> void;
		MONA_API auto ShutdownRenderer() -> void;

		MONA_API auto RequestDestroyWindow(std::shared_ptr<MWindow> InWindow) -> void;

		MONA_API auto CloseAllWindowsImmediately() -> void;

		MONA_API auto DestroyWindowsImmediately() -> void;

		MONA_API auto FlushPendingWindowDestroys() -> void;

		MONA_API auto OnWindowCloseRequested(const std::shared_ptr<FGenericWindow>& PlatformWindow) -> void override;

		MONA_API auto PollEvents() -> void;

		MONA_API auto WaitForEvents(double TimeoutSeconds) const -> void;

		MONA_API auto AreAllWindowsMinimized() const -> bool;

		MONA_API auto GetWindows() const -> const std::vector<std::shared_ptr<MWindow>>&;

		MONA_API static auto FindWidgetWindow(const std::shared_ptr<MWidget>& InWidget) -> std::shared_ptr<MWindow>;

		MONA_API auto FindWindowByPlatformWindow(const std::shared_ptr<FGenericWindow>& InPlatformWindow) const -> std::shared_ptr<MWindow>;

		MONA_API auto FindMonaWindowByNativeWindowHandle(void* InNativeWindowHandle) const -> std::shared_ptr<MWindow>;

		MONA_API auto GetRenderer() const -> FMonaRenderer*;

		MONA_API auto DrawWindows() -> void;

		MONA_API auto ProcessDeferredEvents() -> void override;

		MONA_API auto FindWindowByNativeWindowHandle(void* InNativeWindowHandle) -> std::shared_ptr<FGenericWindow> override;

		MONA_API auto SetMonaEventHandler(std::unique_ptr<FMonaEventHandler> InHandler) -> void;
		MONA_API auto SetGameEventHandler(std::unique_ptr<FMonaEventHandler> InHandler) -> void;
		// Query before gameplay evaluation; never use capture to drop physical releases.
		MONA_API auto GetInputCapture(const std::shared_ptr<FGenericWindow>& Window) const -> FMonaInputCapture;

		MONA_API auto GetActiveTopLevelWindow() const -> std::shared_ptr<MWindow>;

		// Message handler functions
		auto OnWindowFocus(const std::shared_ptr<FGenericWindow> &InPlatformWindow, bool bFocused) -> void override;

		auto OnWindowResize(const std::shared_ptr<FGenericWindow>& InPlatformWindow, int32 InWidth, int32 InHeight, bool bInWasMinimized) -> void override;

		auto OnWindowViewportResize(const std::shared_ptr<FGenericWindow>& InPlatformWindow, int32 InWidth, int32 InHeight, bool bInWasMinimized) -> void override;

		auto OnWindowMoved(const std::shared_ptr<FGenericWindow>& InPlatformWindow, int32 InX, int32 InY) -> void override;

		auto OnKeyDown(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EKey Key, EKeyModFlags Mods, bool IsRepeat) -> bool override;

		auto OnKeyUp(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EKey Key, EKeyModFlags Mods) -> bool override;

		auto OnKeyChar(const std::shared_ptr<FGenericWindow>& InPlatformWindow, uint32 Codepoint) -> bool override;

		auto OnMouseMove(const std::shared_ptr<FGenericWindow>& InPlatformWindow, FVector2d CursorPos) -> bool override;

		auto OnMouseCaptureLost(const std::shared_ptr<FGenericWindow>& Window) -> void override;
		auto OnMouseEnter(const std::shared_ptr<FGenericWindow>& InPlatformWindow) -> void override;

		auto OnMouseLeave(const std::shared_ptr<FGenericWindow>& InPlatformWindow) -> void override;

		auto OnMouseDown(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EMouseButton Button, FVector2d CursorPos, EKeyModFlags Mods = EKeyModFlags::None) -> bool override;

		auto OnMouseUp(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EMouseButton Button, FVector2d CursorPos) -> bool override;

		auto OnMouseWheel(const std::shared_ptr<FGenericWindow>& InPlatformWindow, double DeltaX, double DeltaY) -> bool override;

	protected:
		FMonaApplication();

		auto MakeWindow(const std::shared_ptr<MWindow>& InMonaWindow, bool bInShowImmediately) -> std::shared_ptr<FGenericWindow>;

		static std::shared_ptr<FMonaApplication> CurrentApplication;

		// Strong ownership keeps all registered top-level and child windows alive.
		std::vector<std::shared_ptr<MWindow>> Windows;

		std::weak_ptr<MWindow> ActiveTopLevelWindow;

		// Destruction is deferred until event dispatch and drawing are complete.
		std::vector<std::shared_ptr<MWindow>> WindowDestroyQueue;

		std::shared_ptr<FMonaRenderer> Renderer{};
		std::unordered_map<MWindow*, std::shared_ptr<FNativeSurface>> Surfaces;
		std::shared_ptr<FSurfaceResources> SurfaceResources;
		auto FindSurface(const std::shared_ptr<FGenericWindow>& Platform) const -> std::shared_ptr<FNativeSurface>;

		// UI event handler
		std::unique_ptr<FMonaEventHandler> MonaEventHandler{};
		std::unique_ptr<FMonaEventHandler> GameEventHandler{};

	};
} // namespace Durin::Mona
