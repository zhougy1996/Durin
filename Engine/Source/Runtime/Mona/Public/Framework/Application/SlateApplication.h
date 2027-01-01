#pragma once

#include "CoreMinimal.h"

#include "MonaAPI.h"
#include "Delegates/Delegate.h"
#include "MonaFwd.h"
#include "Application/GenericApplication.h"
#include "Application/GenericApplicationMessageHandler.h"
#include "Application/MonaGameEventHandler.h"
#include "Application/MonaApplicationBase.h"
#include "Framework/Application/MenuStack.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MToolTip.h"

namespace Durin
{
	class FMonaNamedStyleSet;
	class FUICommandList;
	class MWidget;
}

namespace Durin::Mona
{
	struct FNativeSurface;
	struct FPopupWindow;

	struct FMonaModalWindowArgs
	{
		std::shared_ptr<MWindow> Parent;
		std::shared_ptr<MWidget> InitialFocus;
		// Slow tasks retain modality across host frames. Their owner drives updates and destruction.
		bool bSlowTaskWindow = false;
		// Synchronous mode only. Runs outside platform dispatch and may open another modal.
		std::function<void()> OnTick;
	};

	// Owns the Mona window set and coordinates platform events, UI, and rendering.
	class FSlateApplication : public FMonaApplicationBase, public FGenericApplication, public FGenericApplicationMessageHandler
	{
	public:
		MONA_API ~FSlateApplication() override;

		MONA_API static auto Create() -> void;

		MONA_API static auto Shutdown() -> void;

		MONA_API static auto Get() -> FSlateApplication&;

		MONA_API static auto IsInitialized() -> bool;

		MONA_API auto Tick() -> void override;

		// Samples platform input before gameplay consumes the current frame.
		MONA_API auto PumpPlatformEvents() -> void;
		// A positive timeout waits for input before dispatching native callbacks.
		MONA_API auto PumpPlatformEvents(double WaitTimeoutSeconds) -> void;

		MONA_API auto GetActiveTopLevelWindow() -> std::shared_ptr<MWindow>;

		MONA_API auto AddWindow(std::shared_ptr<MWindow> InMonaWindow, bool bShowImmediately) -> std::shared_ptr<MWindow>;

		// Reports admission. Ordinary dialogs wait for closure, slow task windows return immediately.
		MONA_API auto CanAddModalWindow() const -> bool;
		auto GetMenuStack() -> FMenuStack& override { return MenuStack; }
		MONA_API auto AddModalWindow(std::shared_ptr<MWindow> Window, FMonaModalWindowArgs Args = {}) -> bool;
		MONA_API auto IsBlockedByModal(const std::shared_ptr<FGenericWindow>& Window) const -> bool;
		auto GetActiveModalWindow() const -> std::shared_ptr<MWindow> { return Modals.empty() ? nullptr : Modals.back().Window; }
		// One non-waiting platform poll and retained presentation at an explicit blocking-work boundary.
		MONA_API auto TickModalWindow(std::shared_ptr<MWindow> Window) -> void;

		MONA_API auto AddNativeWindow(const std::shared_ptr<MWindow>& Window, bool bShow = true) -> bool;
		// Share the parent's surface setup and attach the child only after native creation succeeds.
		MONA_API auto AddWindowAsNativeChild(const std::shared_ptr<MWindow>& Window,
			const std::shared_ptr<MWindow>& Parent, bool bShow = true) -> bool;
		// Mount an already registered hidden window before it acquires a presentation target.
		// The caller owns showing the window and retains its registration on failure.
		MONA_API auto AttachNativeSurface(const std::shared_ptr<MWindow>& Window) -> bool;
		// Restore this widget on activation when no control owns keyboard focus.
		MONA_API auto SetSurfaceDefaultFocus(const std::shared_ptr<MWindow>& Window, const std::shared_ptr<MWidget>& Target) -> bool;
		// Isolate a native game viewport from UI input. Only the supplied host actions precede gameplay.
		MONA_API auto BindGameWindowInput(const std::shared_ptr<MWindow>& Window,
			const std::shared_ptr<const FUICommandList>& Commands) -> bool;
		// A shared host loans both devices to its viewport only during capture.
		MONA_API auto BindEmbeddedInput(const std::shared_ptr<FGenericWindow>& Window,
			const std::shared_ptr<const FUICommandList>& Commands) -> bool;
		MONA_API auto CaptureGameInput(const std::shared_ptr<FGenericWindow>& Window) -> bool;
		MONA_API auto ReleaseGameInputCapture(const std::shared_ptr<FGenericWindow>& Window) -> void;
		MONA_API auto PrepareSurfaces() -> void;
		MONA_API auto GetWakeSchedule(double Now) const -> FMonaWakeSchedule;
		MONA_API auto SetSurfaceStyleSet(const std::shared_ptr<MWindow>& Window, std::shared_ptr<const FMonaNamedStyleSet> Style) -> bool;
		MONA_API auto SetSurfaceStyleSource(const std::shared_ptr<MWindow>& Window, std::shared_ptr<const FMonaStyleSource> Source) -> bool;
		// Only hosts that explicitly bind this source follow the application theme.
		auto SetAppStyleSource(std::shared_ptr<const FMonaStyleSource> Source) -> void { AppStyle = std::move(Source); }
		auto GetAppStyleSource() const -> std::shared_ptr<const FMonaStyleSource> { return AppStyle; }
		MONA_API auto SubmitSurfaces() -> void;
		MONA_API auto InitializeRenderer(std::unique_ptr<FMonaRenderer> InRenderer) -> void;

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

		// Run after platform input and widget dispatch, outside nested modal pumps.
		MONA_API auto Defer(std::function<void()> Action) -> void;
		// Cancellable one-shot work uses wall time, independent of any game world.
		MONA_API auto DeferAfter(std::chrono::milliseconds Delay, std::function<void()> Action) -> FDelegateHandle;
		MONA_API auto CancelDeferred(FDelegateHandle Handle) -> void;
		MONA_API auto ProcessDeferredEvents() -> void override;

		MONA_API auto FindWindowByNativeWindowHandle(void* InNativeWindowHandle) -> std::shared_ptr<FGenericWindow> override;

		MONA_API auto SetGameEventHandler(std::unique_ptr<FMonaGameEventHandler> InHandler) -> void;
		// Query before gameplay evaluation; never use capture to drop physical releases.
		MONA_API auto GetInputCapture(const std::shared_ptr<FGenericWindow>& Window) const -> FMonaInputCapture;

		// Native leaf for the desktop keyboard user. The active top-level may be its ancestor.
		auto GetFocusVersion() const -> uint64 { return User.FocusVersion; }
		MONA_API auto GetFocusedWindow() const -> std::shared_ptr<FGenericWindow>;
		MONA_API auto FindPointerWindow(FVector2d Desktop) const -> std::shared_ptr<MWindow>;
		// A drag can borrow the non-interactive hint window until completion.
		MONA_API auto SetDragPreview(FMonaPopupLayer Layer, FVector2f Desktop = {}, float Scale = 1) -> bool;
		MONA_API auto CancelDragDrop() -> void;
		MONA_API auto GetPointerCaptureWindow() const -> std::shared_ptr<FGenericWindow>;
		MONA_API auto GetActiveTopLevelWindow() const -> std::shared_ptr<MWindow>;

		// Message handler functions
		auto OnWindowFocus(const std::shared_ptr<FGenericWindow> &InPlatformWindow, bool bFocused) -> void override;

		auto OnWindowMaximized(const std::shared_ptr<FGenericWindow>& Window, bool bMaximized) -> void override;

		auto OnWindowResize(const std::shared_ptr<FGenericWindow>& InPlatformWindow, int32 InWidth, int32 InHeight, bool bInWasMinimized) -> void override;

		auto OnWindowViewportResize(const std::shared_ptr<FGenericWindow>& InPlatformWindow, int32 InWidth, int32 InHeight, bool bInWasMinimized) -> void override;

		auto OnWindowMoved(const std::shared_ptr<FGenericWindow>& InPlatformWindow, int32 InX, int32 InY) -> void override;

		auto OnKeyDown(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EKey Key, EKeyModFlags Mods, bool IsRepeat) -> bool override;

		auto OnKeyUp(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EKey Key, EKeyModFlags Mods) -> bool override;

		auto GetTextInputContext(const std::shared_ptr<FGenericWindow>& Window) -> std::shared_ptr<ITextInputMethodContext> override;
		auto OnKeyChar(const std::shared_ptr<FGenericWindow>& InPlatformWindow, uint32 Codepoint) -> bool override;

		auto OnMouseMove(const std::shared_ptr<FGenericWindow>& InPlatformWindow, FVector2d CursorPos) -> bool override;

		auto OnMouseCaptureLost(const std::shared_ptr<FGenericWindow>& Window) -> void override;
		auto OnMouseEnter(const std::shared_ptr<FGenericWindow>& InPlatformWindow) -> void override;

		auto OnMouseLeave(const std::shared_ptr<FGenericWindow>& InPlatformWindow) -> void override;

		auto OnMouseDown(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EMouseButton Button, FVector2d CursorPos, EKeyModFlags Mods = EKeyModFlags::None) -> bool override;

		auto OnMouseUp(const std::shared_ptr<FGenericWindow>& InPlatformWindow, EMouseButton Button, FVector2d CursorPos) -> bool override;

		auto OnMouseWheel(const std::shared_ptr<FGenericWindow>& InPlatformWindow, double DeltaX, double DeltaY) -> bool override;

	protected:
		FSlateApplication();

		auto MakeWindow(const std::shared_ptr<MWindow>& InMonaWindow, bool bInShowImmediately) -> std::shared_ptr<FGenericWindow>;

		static std::shared_ptr<FSlateApplication> CurrentApplication;
		std::shared_ptr<const FMonaStyleSource> AppStyle;

		// Strong ownership keeps all registered top-level and child windows alive.
		std::vector<std::shared_ptr<MWindow>> Windows;

		FMenuStack MenuStack;
		struct FModalWindow
		{
			std::shared_ptr<MWindow> Window;
			std::weak_ptr<FGenericWindow> Previous;
			FMonaFocusReturn ReturnFocus;
			bool bSlowTaskWindow;
		};
		std::vector<FModalWindow> Modals;
		auto RetireModalWindows() -> void;
		auto PresentModalWindow(const std::shared_ptr<MWindow>& Window) -> void;
		mutable bool bModalEntryBlocked = false;
		auto RunModalLoop(const std::shared_ptr<MWindow>& Window, const std::function<void()>& OnTick) -> void;

		// One desktop user, one primary pointer. Focus and drag paths can belong to different roots.
		struct FDesktopUser
		{
			std::weak_ptr<FGenericWindow> Focus;
			std::weak_ptr<FGenericWindow> LastFocus;
			std::weak_ptr<FNativeSurface> PointerSurface;
			// Several native popup windows can route to the same retained root.
			std::weak_ptr<FGenericWindow> PointerWindow;
			FMonaToolTipPresenter ToolTips;
			FMonaPopupLayer DragPreview;
			FVector2f PreviewPosition{};
			float PreviewScale = 1;
			std::weak_ptr<FPopupWindow> ActiveToolTipWindow;
			auto CloseToolTip() -> void;
			uint64 FocusVersion = 0;
			bool bGameCapture = false;

			auto HasFocus(const std::shared_ptr<FGenericWindow>& Window) const -> bool
			{
				return Window && Focus.lock() == Window;
			}
		} User;
		std::set<std::weak_ptr<FGenericWindow>, std::owner_less<>> RetiredWindows;
		auto RouteDesktopDrag(FVector2d Desktop, FMonaInput Event) -> void;
		auto RouteSurfacePointer(const std::shared_ptr<FGenericWindow>& Source, FVector2d Client, FMonaInput Event) -> bool;
		auto NotifyFocus(const std::shared_ptr<FGenericWindow>& Window, bool bFocused, uint64 Version) -> void;

		// Destruction is deferred until event dispatch and drawing are complete.
		std::deque<std::function<void()>> DeferredActions;
		struct FDelayedAction
		{
			FDelegateHandle Handle;
			std::function<void()> Execute;
		};
		std::multimap<std::chrono::steady_clock::time_point, FDelayedAction> DelayedActions;
		bool bProcessingDeferredEvents = false;
		std::vector<std::shared_ptr<MWindow>> WindowDestroyQueue;

		std::unique_ptr<FMonaRenderer> Renderer;
		std::unordered_map<MWindow*, std::shared_ptr<FNativeSurface>> Surfaces;
		auto FindSurface(const std::shared_ptr<FGenericWindow>& Platform) const -> std::shared_ptr<FNativeSurface>;
		auto PresentPopup(const std::shared_ptr<MWindow>& Owner, FNativeSurface& Surface,
			FMonaPopupLayer Layer, FVector2f Origin, float Scale, size_t Depth = 0) -> bool;
		auto CancelSurfaceInput(FNativeSurface& Surface) -> void;
		auto PreparePopups(const std::shared_ptr<MWindow>& Window, FNativeSurface& Surface,
			double Now, FMonaToolTipPresenter::FSnapshot& Paint) -> void;
		auto MountNativeSurface(const std::shared_ptr<MWindow>& Window, bool bRegister) -> bool;

		struct FGameWindowInput
		{
			std::weak_ptr<const FUICommandList> Commands;
			bool bEmbedded = false;
			// A press stays with its original recipient through release, even across a pause.
			enum class EOwner : uint8 { Game, Editor, Consumed };
			std::unordered_map<EKey, EOwner> Keys;
			std::unordered_map<EMouseButton, EOwner> Buttons;

			auto CancelPresses() -> void
			{
				for (auto& Pair : Keys) Pair.second = EOwner::Consumed;
				for (auto& Pair : Buttons) Pair.second = EOwner::Consumed;
			}
		};
		std::map<std::weak_ptr<FGenericWindow>, FGameWindowInput, std::owner_less<>> GameWindows;

		auto FindGameInput(const std::shared_ptr<FGenericWindow>& Window) -> FGameWindowInput*;
		enum class EInputOwner : uint8 { Shared, Editor, Game, Blocked };
		auto InputOwner(const std::shared_ptr<FGenericWindow>& Window) const -> EInputOwner;
		auto DispatchInput(EInputOwner Owner, auto&& Deliver) -> bool;

		std::unique_ptr<FMonaGameEventHandler> GameEventHandler{};

	};
} // namespace Durin::Mona
