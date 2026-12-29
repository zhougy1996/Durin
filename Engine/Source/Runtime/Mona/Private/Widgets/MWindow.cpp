#include "Widgets/MWindow.h"

#include "Framework/Application/SlateApplication.h"

namespace Durin
{
	MWindow::~MWindow()
	{
		SetContent(nullptr);
		NativeWindow = nullptr;
	}

	auto MWindow::SetContent(const std::shared_ptr<MWidget>& InContent) -> bool
	{
		return ReplaceContent(InContent);
	}

	auto MWindow::PollEvents() const -> void
	{
		NativeWindow->PollEvents();
	}

	auto MWindow::SetNativeWindow(std::shared_ptr<FGenericWindow> InNativeWindow) -> void
	{
		NativeWindow = std::move(InNativeWindow);
		NativeWindow->SetTitleBarDarkMode(bTitleBarDarkMode);
		// Custom frame setup can expand the client area before resize callbacks are bound.
		ScreenPosition = NativeWindow->GetWindowPosition();
		Size = NativeWindow->GetWindowSize();
		ViewportSize = NativeWindow->GetViewportSize();
	}

	auto MWindow::GetNativeWindow() const -> std::shared_ptr<FGenericWindow>
	{
		return NativeWindow;
	}

	auto MWindow::SetParentWindow(const std::shared_ptr<MWindow>& InParentWindow) -> void
	{
		const std::shared_ptr<MWindow> ThisWindow = SharedThis(this);
		const std::shared_ptr<MWindow> CurrentParentWindow = ParentWindow.lock();

		if (CurrentParentWindow == InParentWindow)
		{
			return;
		}

		if (CurrentParentWindow != nullptr)
		{
			std::erase(CurrentParentWindow->ChildWindows, ThisWindow);
		}

		ParentWindow.reset();

		if (InParentWindow != nullptr)
		{
			ParentWindow = InParentWindow;
			if (!std::ranges::contains(InParentWindow->ChildWindows, ThisWindow))
			{
				InParentWindow->ChildWindows.push_back(ThisWindow);
			}
		}
	}

	auto MWindow::GetParentWindow() const -> std::shared_ptr<MWindow>
	{
		return ParentWindow.lock();
	}

	auto MWindow::AddChildWindow(const std::shared_ptr<MWindow>& InChildWindow) -> void
	{
		if (InChildWindow == nullptr || InChildWindow.get() == this)
		{
			return;
		}

		InChildWindow->SetParentWindow(SharedThis(this));
	}

	auto MWindow::RemoveChildWindow(const std::shared_ptr<MWindow>& InChildWindow) -> void
	{
		if (InChildWindow == nullptr)
		{
			return;
		}

		if (InChildWindow->GetParentWindow().get() == this)
		{
			InChildWindow->SetParentWindow(nullptr);
		}
	}

	auto MWindow::GetChildWindows() const -> const std::vector<std::shared_ptr<MWindow>>&
	{
		return ChildWindows;
	}

	auto MWindow::RequestCloseWindow() -> void
	{
		if (CloseRequestHandler) CloseRequestHandler();
		else RequestDestroyWindow();
	}

	auto MWindow::RequestDestroyWindow() -> void
	{
		// A module may release its last window after the application has retired all surfaces.
		if (Mona::FSlateApplication::IsInitialized())
			Mona::FSlateApplication::Get().RequestDestroyWindow(SharedThis(this));
	}

	auto MWindow::GetTitle() const -> std::string
	{
		return Title.Get();
	}

	auto MWindow::SetTitle(TAttribute<std::string> InTitle) -> void
	{
		auto Apply = [this](const std::string& Text) {
			if (NativeWindow) NativeWindow->SetTitle(Text);
		};
		// Native creation reads the initial caption before the first attribute pass.
		if (InTitle.IsBound()) Title.Assign(*this, InTitle.Get(), Apply);
		Title.Assign(*this, std::move(InTitle), Apply);
	}

	auto MWindow::SetWindowDecorationMode(EWindowDecorationMode Mode) -> void
	{
		WindowDecorationMode = Mode;
		if (NativeWindow != nullptr)
		{
			NativeWindow->SetWindowDecorationMode(Mode);
		}
	}

	auto MWindow::GetWindowDecorationMode() const -> EWindowDecorationMode
	{
		return WindowDecorationMode;
	}

	auto MWindow::GetEffectiveWindowDecorationMode() const -> EWindowDecorationMode
	{
		return NativeWindow != nullptr ? NativeWindow->GetEffectiveWindowDecorationMode() : WindowDecorationMode;
	}

	auto MWindow::PublishTitleBarLayout(const FWindowTitleBarLayout& Layout) -> void
	{
		if (NativeWindow != nullptr) NativeWindow->PublishTitleBarLayout(Layout);
	}

	auto MWindow::GetTitleBarInteractionState() const -> FWindowTitleBarInteractionState
	{
		return NativeWindow != nullptr ? NativeWindow->GetTitleBarInteractionState() : FWindowTitleBarInteractionState{};
	}

	auto MWindow::GetTitleBarPlatformMetrics() const -> FWindowTitleBarPlatformMetrics
	{
		return NativeWindow != nullptr ? NativeWindow->GetTitleBarPlatformMetrics() : FWindowTitleBarPlatformMetrics{};
	}

	auto MWindow::SetTitleBarDarkMode(bool bDarkMode) -> void
	{
		bTitleBarDarkMode = bDarkMode;
		if (NativeWindow != nullptr)
		{
			NativeWindow->SetTitleBarDarkMode(bDarkMode);
		}
	}

	auto MWindow::GetDesiredScreenPosition() const -> FVector2f
	{
		return InitialDesiredScreenPosition;
	}

	auto MWindow::GetDesiredSize() const -> FVector2f
	{
		return InitialDesiredSize;
	}

	auto MWindow::MoveWindowTo(const FVector2f& NewScreenPosition) -> void
	{
		if (NativeWindow != nullptr)
		{
			FVector2f NewPositionTruncated = FVector2f(FMath::TruncToFloat(NewScreenPosition.x), FMath::TruncToFloat(NewScreenPosition.y));
			SetCachedScreenPosition(NewPositionTruncated);

			NativeWindow->MoveWindowTo(FMath::TruncToInt(NewScreenPosition.x), FMath::TruncToInt(NewScreenPosition.y));
		}
		else
		{
			InitialDesiredScreenPosition = NewScreenPosition;
		}
	}

	auto MWindow::ReshapeWindow(const FVector2f& NewScreenPosition, const FVector2f& NewSize) -> void
	{
		// TODO: return when window shape not changed
		if (NativeWindow != nullptr)
		{
			FVector2i NewPositionTruncated = FVector2i(FMath::TruncToInt(NewScreenPosition.x), FMath::TruncToInt(NewScreenPosition.y));
			FVector2i NewSizeTruncated = FVector2i(FMath::TruncToInt(NewSize.x), FMath::TruncToInt(NewSize.y));
			SetCachedScreenPosition(NewScreenPosition);

			NativeWindow->ReshapeWindow(NewPositionTruncated.x, NewPositionTruncated.y, NewSizeTruncated.x, NewSizeTruncated.y);

			// Native frame adjustments can make the client geometry differ from the request.
			SetCachedSize(NativeWindow->GetWindowSize());
			SetCachedScreenPosition(NativeWindow->GetWindowPosition());
			SetCachedViewportSize(NativeWindow->GetViewportSize());
		}
		else
		{
			InitialDesiredScreenPosition = NewScreenPosition;
			InitialDesiredSize = NewSize;
		}
	}

	auto MWindow::ResizeWindow(const FVector2f& NewSize) -> void
	{
		FVector2i NewIntSize = FVector2i(FMath::TruncToInt(NewSize.x), FMath::TruncToInt(NewSize.y));

		if (NativeWindow)
		{
			NativeWindow->ResizeWindow(NewIntSize.x, NewIntSize.y);
			SetCachedSize(NativeWindow->GetWindowSize());
			SetCachedViewportSize(NativeWindow->GetViewportSize());
		}
		else
		{
			InitialDesiredSize = NewSize;
			SetCachedSize(NewSize);
		}
	}

	auto MWindow::GetWindowGeometryInScreen() const -> FMonaWindowGeometry
	{
		float Scale = 1;
#if defined(_WIN32)
		if (NativeWindow) Scale = NativeWindow->GetDpiScale();
#endif
		return {FVector2d(ScreenPosition), Size, Scale};
	}

	auto MWindow::GetScreenPosition() const -> FVector2f
	{
		return ScreenPosition;
	}

	auto MWindow::GetWindowSize() const -> FVector2f
	{
		return Size;
	}

	auto MWindow::GetViewportSize() const -> FVector2f
	{
		return ViewportSize;
	}

	auto MWindow::SetCachedScreenPosition(const FVector2f& NewScreenPosition) -> void
	{
		if (ScreenPosition == NewScreenPosition) return;
		ScreenPosition = NewScreenPosition;
		if (GeometryChangedHandler) GeometryChangedHandler();
	}

	auto MWindow::SetCachedSize(const FVector2f& NewSize) -> void
	{
		if (Size == NewSize) return;
		Size = NewSize;
		if (GeometryChangedHandler) GeometryChangedHandler();
	}

	auto MWindow::SetCachedViewportSize(const FVector2f& NewViewportSize) -> void
	{
		ViewportSize = NewViewportSize;
	}

	auto MWindow::GetWindowMode() const -> EWindowMode
	{
		return NativeWindow->GetWindowMode();
	}

	auto MWindow::SetViewportPresentationPolicy(EViewportPresentationPolicy InPolicy) -> void
	{
		ViewportPresentationPolicy = InPolicy;
	}

	auto MWindow::GetViewportPresentationPolicy() const -> EViewportPresentationPolicy
	{
		return ViewportPresentationPolicy;
	}

	bool MWindow::IsWindow()
	{
		return true;
	}

	auto MWindow::ShowWindow() -> void
	{
		if (NativeWindow != nullptr)
		{
			NativeWindow->Show();
		}
	}

	auto MWindow::HideWindow() -> void
	{
		if (NativeWindow != nullptr)
		{
			NativeWindow->Hide();
		}
	}

	auto MWindow::IsMinimized() const -> bool
	{
		return NativeWindow && NativeWindow->IsMinimized();
	}

	auto MWindow::IsMaximized() const -> bool
	{
		return NativeWindow ? NativeWindow->IsMaximized() : false;
	}

	auto MWindow::MaximizeWindow() -> void
	{
		if (NativeWindow != nullptr)
		{
			NativeWindow->MaximizeWindow();
		}
	}

	auto MWindow::RestoreWindow() -> void
	{
		if (NativeWindow != nullptr)
		{
			NativeWindow->RestoreWindow();
		}
	}

	auto MWindow::BringToFront() -> void
	{
		if (IsMinimized()) RestoreWindow();
		if (auto Native = GetNativeWindow(); Native && !Native->IsFocused()) Native->Focus();
	}

	auto MWindow::MinimizeWindow() -> void
	{
		if (NativeWindow != nullptr) NativeWindow->MinimizeWindow();
	}
} // namespace Durin
