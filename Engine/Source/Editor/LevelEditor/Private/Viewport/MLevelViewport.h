#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaCoreStyle.h"
#include "Viewport/LevelEditorViewportInput.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/MViewport.h"
#include "Widgets/MWindow.h"
#include "Window/GenericWindow.h"
#include "Asset/MAssetDragDrop.h"

namespace Durin::LevelEditor
{
	// Events belong to the arranged image, not the enclosing tab or its toolbar.
	// Convert logical coordinates exactly once, into the pixels used by PrepareDisplay.
	class MLevelViewport final : public MViewport
	{
	public:
		struct FPlacement
		{
			std::vector<FTopLevelAssetPath> Paths;
			FVector2f Size;
			FVector2f Position;
			uint64 Generation;
		};
		auto TakePlacement(uint64 Generation) -> std::optional<FPlacement>
		{
			if (SceneGeneration != Generation) CancelContextClick();
			SceneGeneration = Generation;
			auto Pending = std::exchange(Placement, {});
			if (PlayState != EPlayState::Editing || !Generation || !Pending || Pending->Generation != Generation) return {};
			return Pending;
		}

		auto TakeContextClick() -> std::optional<FVector2f>
		{
			return std::exchange(ContextClick, {});
		}

		enum class EPlayState { Editing, Running, Paused };
		auto SetPlayState(EPlayState State) -> void
		{
			if (std::exchange(PlayState, State) == State) return;
			if (Input.bRightMouseDown) Reset();
			else CancelContextClick();
			Invalidate(EMonaInvalidateWidgetReason::Paint);
		}

		auto Sample() -> FLevelEditorViewportInput
		{
			const auto Now = std::chrono::steady_clock::now();
			const auto Geometry = GetArrangedGeometry();
			Input.DeltaSeconds = std::min(.1f, std::chrono::duration<float>(Now - LastFrame).count());
			LastFrame = Now;
			Input.bFocused = HasFocus();
			Input.bHovered = IsHovered() && !bOccluded;
			Input.ViewportSize = Geometry.SurfaceToPixels(Geometry.Bounds.Max - Geometry.Bounds.Min);
			Input.MousePosition = Geometry.SurfaceToPixels(Geometry.SurfaceToLocal(Position));
			auto Result = Input;
			Input.MouseDelta = {};
			Input.MouseWheel = 0;
			Input.bLeftMousePressed = Input.bMiddleMousePressed = Input.bRightMousePressed = false;
			Input.bLeftMouseDoubleClicked = false;
			Input.bCancel = false;
			Input.PressedKeys.clear();
			return Result;
		}

		auto Reset() -> void
		{
			ReleaseCursor();
			CancelContextClick();
			Input = {};
			Input.bCancel = true;
			Previous.reset();
		}

	protected:
		auto OnDragOver(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) -> FMonaReply override
		{
			if (Placement || PlayState != EPlayState::Editing || !SceneGeneration || Event.Pointer.bPointerOccluded) return FMonaReply::Unhandled();
			if (auto Asset = Event.GetOperationAs<FAssetDragDropOp>()) return Asset->IsCurrent() ? FMonaReply::Handled() : FMonaReply::Unhandled();
			auto Assets = Event.GetOperationAs<FAssetCollectionDragDropOp>();
			return Assets && Assets->IsCurrent() && !Assets->Paths.empty() ? FMonaReply::Handled() : FMonaReply::Unhandled();
		}

		auto OnDrop(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) -> FMonaReply override
		{
			if (!OnDragOver(Geometry, Event).IsEventHandled()) return FMonaReply::Unhandled();
			FPlacement Drop;
			if (auto Asset = Event.GetOperationAs<FAssetDragDropOp>()) Drop.Paths.push_back(Asset->Path);
			else Drop.Paths = Event.GetOperationAs<FAssetCollectionDragDropOp>()->Paths;
			Drop.Position = Geometry.SurfaceToPixels(Geometry.SurfaceToLocal(Event.Pointer.Position));
			Drop.Size = Geometry.SurfaceToPixels(Geometry.GetLocalSize());
			Drop.Generation = SceneGeneration;
			Placement = std::move(Drop);
			return FMonaReply::Handled();
		}

		auto OnStyleChanged() -> void override { Invalidate(EMonaInvalidateWidgetReason::Paint); }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			MViewport::OnPaint(Out, Bounds, Clip);
			if (PlayState == EPlayState::Editing) return;
			const auto& Styles = MonaCoreStyle::Resolve(GetStyleSet());
			const auto& Border = PlayState == EPlayState::Paused ? Styles.GetWidgetStyle<FMonaBrush>("PausedOutline") : Styles.GetWidgetStyle<FMonaBrush>("RunningOutline");
			Border.Paint(Out, Bounds, Clip, GetSurfaceScale());
		}

		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
		{
			CancelContextClick();
			return UpdateKey(Event, true);
		}

		auto OnKeyUp(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
		{
			return UpdateKey(Event, false);
		}

		auto UpdateKey(const FMonaKeyEvent& Event, bool Held) -> FMonaReply
		{
			UpdateModifiers(Event.Mods);
			if (Held && !Event.bRepeat && Event.Key != EKey::Delete) Input.PressedKeys.push_back(Event.Key);
			if (Event.Mods != EKeyModFlags::None && !Input.bRightMouseDown && Held) return FMonaReply::Unhandled();
			switch (Event.Key)
			{
			case EKey::W: Input.bMoveForward = Held; break;
			case EKey::S: Input.bMoveBackward = Held; break;
			case EKey::A: Input.bMoveLeft = Held; break;
			case EKey::D: Input.bMoveRight = Held; break;
			case EKey::Q: Input.bMoveDown = Held; break;
			case EKey::E: Input.bMoveUp = Held; break;
			default: return FMonaReply::Unhandled();
			}
			return FMonaReply::Handled();
		}

		auto UpdateModifiers(EKeyModFlags Mods) -> void
		{
			Input.bCtrl = (Mods & EKeyModFlags::Control) != EKeyModFlags::None;
			Input.bShift = (Mods & EKeyModFlags::Shift) != EKeyModFlags::None;
			Input.bAlt = (Mods & EKeyModFlags::Alt) != EKeyModFlags::None;
			Input.bSuper = (Mods & EKeyModFlags::Super) != EKeyModFlags::None;
		}

		auto UpdatePointer(const FMonaPointerEvent& Event) -> void
		{
			// Virtual motion rotates the camera without moving the picking point.
			if (CapturedWindow.expired()) Position = Event.Position;
			bOccluded = Event.bPointerOccluded;
			Previous = Event.Position;
		}

		auto OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			if (Event.Button == EMouseButton::Left) Input.bLeftMouseDoubleClicked = true;
			return OnMouseButtonDown(Geometry, Event);
		}

		auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			UpdateModifiers(Event.Mods);
			CancelContextClick();
			UpdatePointer(Event);
			switch (*Event.Button)
			{
			case EMouseButton::Left:
				Input.bLeftMousePressed = Input.bLeftMouseDown = true;
				break;
			case EMouseButton::Right:
				Input.bRightMousePressed = Input.bRightMouseDown = true;
				if (PlayState == EPlayState::Editing && !Input.bAlt)
				{
					if (!Input.bMoveForward && !Input.bMoveBackward && !Input.bMoveLeft
						&& !Input.bMoveRight && !Input.bMoveUp && !Input.bMoveDown)
						RightPress = Event.Position;
					auto Host = Mona::FSlateApplication::FindWidgetWindow(shared_from_this());
					auto Native = Host ? Host->GetNativeWindow() : nullptr;
					if (Native && Native->GetCursorMode() == ECursorMode::Free)
					{
						CapturedWindow = Native;
						Native->SetCursorMode(ECursorMode::Captured);
					}
				}
				break;
			case EMouseButton::Middle: Input.bMiddleMousePressed = Input.bMiddleMouseDown = true; break;
			}
			return FMonaReply::Handled().SetUserFocus(shared_from_this()).CaptureMouse(shared_from_this());
		}

		auto OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			UpdatePointer(Event);
			switch (*Event.Button)
			{
			case EMouseButton::Left: Input.bLeftMouseDown = false; break;
			case EMouseButton::Middle: Input.bMiddleMouseDown = false; break;
			case EMouseButton::Right:
				if (HasCapture()) ContextClick = std::exchange(RightPress, {});
				Input.bRightMouseDown = false;
				ReleaseCursor();
				break;
			}
			if (Input.bLeftMouseDown || Input.bMiddleMouseDown || Input.bRightMouseDown) return FMonaReply::Handled();
			return FMonaReply::Handled().ReleaseMouseCapture();
		}

		auto OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			if (Previous && HasCapture())
			{
				// Hold small involuntary motion until the gesture becomes a drag.
				const auto Delta = Event.Position - RightPress.value_or(*Previous);
				constexpr float DragDistance = 3.f;
				if (!RightPress || Delta.x * Delta.x + Delta.y * Delta.y >= DragDistance * DragDistance)
				{
					RightPress.reset();
					Input.MouseDelta += Geometry.SurfaceToPixels(Delta);
				}
			}
			UpdatePointer(Event);
			return FMonaReply::Handled();
		}

		auto OnMouseWheel(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			CancelContextClick();
			UpdatePointer(Event);
			Input.MouseWheel += Event.WheelDelta;
			return FMonaReply::Handled();
		}

		auto OnFocusLost(const FMonaFocusEvent& Event) -> void override
		{
			Reset();
		}

		auto OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void override
		{
			if (Input.bLeftMouseDown || Input.bRightMouseDown || Input.bMiddleMouseDown) Reset();
		}

	private:
		auto CancelContextClick() -> void
		{
			RightPress.reset();
			ContextClick.reset();
		}

		auto ReleaseCursor() -> void
		{
			auto Native = CapturedWindow.lock();
			CapturedWindow.reset();
			if (Native && Native->GetCursorMode() == ECursorMode::Captured)
				Native->SetCursorMode(ECursorMode::Free);
		}

		std::optional<FVector2f> RightPress, ContextClick;
		std::weak_ptr<FGenericWindow> CapturedWindow;
		uint64 SceneGeneration = 0;
		std::optional<FPlacement> Placement;
		FLevelEditorViewportInput Input;
		std::chrono::steady_clock::time_point LastFrame = std::chrono::steady_clock::now();
		std::optional<FVector2f> Previous;
		FVector2f Position{};
		bool bOccluded = false;
		EPlayState PlayState = EPlayState::Editing;
	};
}
