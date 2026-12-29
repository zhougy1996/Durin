#pragma once

#include "CoreMinimal.h"

#include "MonaAPI.h"
#include "Misc/ViewportPresentationTypes.h"
#include "Window/GenericWindow.h"
#include "Widgets/MWidget.h"
#include "Widgets/MonaAttribute.h"

namespace Durin::Mona { class FSlateApplication; }

namespace Durin
{
	// GLFW client units are pixels on Windows and points on Cocoa. The framebuffer
	// size is independent and must not enter desktop pointer conversion.
	struct FMonaWindowGeometry
	{
		FVector2d Origin{};
		FVector2f ClientSize{};
		float Scale = 1;

		auto ClientToDesktop(FVector2d Client) const -> FVector2d { return Origin + Client; }
		auto DesktopToClient(FVector2d Desktop) const -> FVector2d { return Desktop - Origin; }
		auto GetLogicalSize() const -> FVector2f { return ClientSize / Scale; }
		auto Contains(FVector2d Desktop) const -> bool
		{
			const auto Point = DesktopToClient(Desktop);
			return Point.x >= 0 && Point.y >= 0 && Point.x < ClientSize.x && Point.y < ClientSize.y;
		}
	};

	// Coordinates a Mona widget tree with its native platform window.
	class MWindow : public MCompoundWidget
	{
	public:
		MONA_API ~MWindow() override;

		auto IsRetainedSurface() const -> bool { return IsMounted() || bPopupWindow; }
		auto IsPopupWindow() const -> bool { return bPopupWindow; }
		auto IsInputTransparent() const -> bool { return bInputTransparent; }

		MONA_API auto IsWindow() -> bool override;

		MONA_API auto SetContent(const std::shared_ptr<MWidget>& InContent) -> bool;

		MONA_API auto PollEvents() const ->  void;

		MONA_API auto SetNativeWindow(std::shared_ptr<FGenericWindow> InNativeWindow) -> void;

		MONA_API auto GetNativeWindow() const -> std::shared_ptr<FGenericWindow>;

		MONA_API auto SetParentWindow(const std::shared_ptr<MWindow>& InParentWindow) -> void;

		MONA_API auto GetParentWindow() const -> std::shared_ptr<MWindow>;

		MONA_API auto AddChildWindow(const std::shared_ptr<MWindow>& InChildWindow) -> void;

		MONA_API auto RemoveChildWindow(const std::shared_ptr<MWindow>& InChildWindow) -> void;

		MONA_API auto GetChildWindows() const -> const std::vector<std::shared_ptr<MWindow>>&;

		using FCommandSource = std::function<std::shared_ptr<const FMonaUICommandList>()>;
		auto SetCommandSource(FCommandSource Source) -> void { CommandSource = std::move(Source); }
		auto GetCommandList() const -> std::shared_ptr<const FMonaUICommandList> override
		{
			return CommandSource ? CommandSource() : nullptr;
		}

		auto SetActivationHandler(std::function<bool()> Handler) -> void { ActivationHandler = std::move(Handler); }
		auto RequestActivation() const -> bool
		{
			const auto Activate = ActivationHandler;
			return !Activate || Activate();
		}
		// User close requests may be deferred by the owner; destruction bypasses this policy.
		auto SetCloseRequestHandler(std::function<void()> Handler) -> void { CloseRequestHandler = std::move(Handler); }
		auto SetMaximizedChangedHandler(std::function<void(bool)> Handler) -> void { MaximizedChangedHandler = std::move(Handler); }
		auto SetGeometryChangedHandler(std::function<void()> Handler) -> void { GeometryChangedHandler = std::move(Handler); }
		MONA_API auto RequestCloseWindow() -> void;
		MONA_API auto RequestDestroyWindow() -> void;

		MONA_API auto GetTitle() const -> std::string;

		MONA_API auto SetTitle(TAttribute<std::string> InTitle) -> void;

		MONA_API auto SetWindowDecorationMode(EWindowDecorationMode Mode) -> void;

		MONA_API auto GetWindowDecorationMode() const -> EWindowDecorationMode;

		MONA_API auto GetEffectiveWindowDecorationMode() const -> EWindowDecorationMode;

		MONA_API auto PublishTitleBarLayout(const FWindowTitleBarLayout& Layout) -> void;

		MONA_API auto GetTitleBarInteractionState() const -> FWindowTitleBarInteractionState;

		MONA_API auto GetTitleBarPlatformMetrics() const -> FWindowTitleBarPlatformMetrics;

		MONA_API auto SetTitleBarDarkMode(bool bDarkMode) -> void;

		MONA_API auto GetDesiredScreenPosition() const -> FVector2f;

		auto SetMinimumClientSize(FVector2f Minimum) -> void { MinimumClientSize = Minimum; }
		auto GetMinimumClientSize() const -> FVector2f { return MinimumClientSize; }
		MONA_API auto GetDesiredSize() const -> FVector2f;

		MONA_API auto MoveWindowTo(const FVector2f& NewScreenPosition) -> void;

		MONA_API auto ReshapeWindow(const FVector2f& NewScreenPosition, const FVector2f& NewSize) -> void;

		MONA_API auto ResizeWindow(const FVector2f& NewSize) -> void;

		MONA_API auto GetWindowGeometryInScreen() const -> FMonaWindowGeometry;
		MONA_API auto GetScreenPosition() const -> FVector2f;

		MONA_API auto GetWindowSize() const -> FVector2f;

		MONA_API auto GetViewportSize() const -> FVector2f;

		MONA_API auto SetCachedScreenPosition(const FVector2f& NewScreenPosition) -> void;

		MONA_API auto SetCachedSize(const FVector2f& NewSize) -> void;

		MONA_API auto SetCachedViewportSize(const FVector2f& NewViewportSize) -> void;

		MONA_API auto GetWindowMode() const -> EWindowMode;

		MONA_API auto SetViewportPresentationPolicy(EViewportPresentationPolicy InPolicy) -> void;

		MONA_API auto GetViewportPresentationPolicy() const -> EViewportPresentationPolicy;

		MONA_API auto ShowWindow() -> void;

		MONA_API auto HideWindow() -> void;

		MONA_API auto IsMinimized() const -> bool;

		MONA_API auto IsMaximized() const -> bool;

		MONA_API auto MaximizeWindow() -> void;

		MONA_API auto RestoreWindow() -> void;
		MONA_API auto BringToFront() -> void;

		MONA_API auto MinimizeWindow() -> void;

	private:
		friend class Mona::FSlateApplication;
		bool bPopupWindow = false;
		bool bInputTransparent = false;

	protected:
		FCommandSource CommandSource;
		std::function<bool()> ActivationHandler;
		std::function<void()> CloseRequestHandler, GeometryChangedHandler;
		std::function<void(bool)> MaximizedChangedHandler;

		TMonaAttribute<std::string, EMonaInvalidateWidgetReason::None> Title;

		EWindowDecorationMode WindowDecorationMode = EWindowDecorationMode::System;

		bool bTitleBarDarkMode = true;

		FVector2f InitialDesiredScreenPosition = {};

		FVector2f InitialDesiredSize = {};
		FVector2f MinimumClientSize{};

		// Cached screen and viewport geometry is updated from platform callbacks.
		FVector2f ScreenPosition = {};

		FVector2f Size = {};

		FVector2f ViewportSize = {};

		EViewportPresentationPolicy ViewportPresentationPolicy = EViewportPresentationPolicy::FramePaced;

		// The Mona window owns its platform window for the same visible lifetime.
		std::shared_ptr<FGenericWindow> NativeWindow;

		// Parent is weak while children are strong to keep the window tree acyclic.
		std::weak_ptr<MWindow> ParentWindow;

		std::vector<std::shared_ptr<MWindow>> ChildWindows;
	};
}
