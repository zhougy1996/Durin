#pragma once

#include "CoreMinimal.h"
#include "Viewport/LevelEditorViewportInput.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/MViewport.h"
#include "Widgets/MWindow.h"
#include "Window/GenericWindow.h"
#include "Styling/MonaStyle.h"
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
		auto OnDragOver(const FMonaDragDropEvent& Event) -> bool override
		{
			if (Placement || PlayState != EPlayState::Editing || !SceneGeneration || Event.Pointer.bPointerOccluded) return false;
			if (auto Asset = Event.GetOperationAs<FAssetDragDropOp>()) return Asset->IsCurrent();
			auto Assets = Event.GetOperationAs<FAssetCollectionDragDropOp>();
			return Assets && Assets->IsCurrent() && !Assets->Paths.empty();
		}

		auto OnDrop(const FMonaDragDropEvent& Event) -> bool override
		{
			if (!OnDragOver(Event)) return false;
			const auto& Geometry = Event.Pointer.Geometry;
			FPlacement Drop;
			if (auto Asset = Event.GetOperationAs<FAssetDragDropOp>()) Drop.Paths.push_back(Asset->Path);
			else Drop.Paths = Event.GetOperationAs<FAssetCollectionDragDropOp>()->Paths;
			Drop.Position = Geometry.SurfaceToPixels(Geometry.SurfaceToLocal(Event.Pointer.Position));
			Drop.Size = Geometry.SurfaceToPixels(Geometry.GetLocalSize());
			Drop.Generation = SceneGeneration;
			Placement = std::move(Drop);
			return true;
		}

		auto OnStyleChanged() -> void override { Invalidate(EMonaInvalidateWidgetReason::Paint); }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			MViewport::OnPaint(Out, Bounds, Clip);
			if (PlayState == EPlayState::Editing) return;
			const auto& Styles = FMonaStyleSet::Resolve(GetStyleSet());
			const auto& Border = PlayState == EPlayState::Paused ? Styles.PausedOutline : Styles.RunningOutline;
			Border.Paint(Out, Bounds, Clip, GetSurfaceScale());
		}

		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			using enum EMonaInput;
			if (Event.Type == CaptureLost || Event.Type == FocusLost)
			{
				Reset();
				return {};
			}
			if (Event.Type == Down || Event.Type == ContextMenu || Event.Type == MiddleDown
				|| Event.Type == KeyDown || Event.Type == KeyUp)
			{
				Input.bCtrl = Event.Has(EKeyModFlags::Control);
				Input.bShift = Event.Has(EKeyModFlags::Shift);
				Input.bAlt = Event.Has(EKeyModFlags::Alt);
				Input.bSuper = Event.Has(EKeyModFlags::Super);
			}
			if (Event.Type == KeyDown || Event.Type == Wheel || Event.Type == Down
				|| Event.Type == MiddleDown || Event.Type == ContextMenu)
				CancelContextClick();
			if (FMonaInput::DefaultSource(Event.Type) == EMonaInputSource::Pointer)
			{
				// Virtual motion rotates the camera without moving the picking point.
				if (CapturedWindow.expired()) Position = Event.Position;
				bOccluded = Event.bPointerOccluded;
				if (Event.Type == Move && Previous && HasCapture())
				{
					// Hold small involuntary motion until the gesture becomes a drag.
					const auto Delta = Event.Position - RightPress.value_or(*Previous);
					constexpr float DragDistance = 3.f;
					if (!RightPress || Delta.x * Delta.x + Delta.y * Delta.y >= DragDistance * DragDistance)
					{
						RightPress.reset();
						Input.MouseDelta += Event.Geometry.SurfaceToPixels(Delta);
					}
				}
				Previous = Event.Position;
			}
			switch (Event.Type)
			{
			case Down:
				Input.bLeftMousePressed = Input.bLeftMouseDown = true;
				Input.bLeftMouseDoubleClicked |= Event.bDoubleClick;
				break;
			case ContextMenu:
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
			case MiddleDown: Input.bMiddleMousePressed = Input.bMiddleMouseDown = true; break;
			case Up: Input.bLeftMouseDown = false; return {.bHandled = true, .bRelease = true};
			case RightUp:
				if (HasCapture()) ContextClick = std::exchange(RightPress, {});
				Input.bRightMouseDown = false;
				ReleaseCursor();
				return {.bHandled = true, .bRelease = true};
			case MiddleUp: Input.bMiddleMouseDown = false; return {.bHandled = true, .bRelease = true};
			case Wheel: Input.MouseWheel += Event.WheelDelta; return {.bHandled = true};
			case Move: return {.bHandled = true};
			case KeyDown:
			case KeyUp:
			{
				const bool Held = Event.Type == KeyDown;
				if (Held && !Event.bRepeat && Event.Key != EKey::Delete) Input.PressedKeys.push_back(Event.Key);
				if (Event.Mods != EKeyModFlags::None && !Input.bRightMouseDown && Held) return {};
				switch (Event.Key)
				{
				case EKey::W: Input.bMoveForward = Held; break;
				case EKey::S: Input.bMoveBackward = Held; break;
				case EKey::A: Input.bMoveLeft = Held; break;
				case EKey::D: Input.bMoveRight = Held; break;
				case EKey::Q: Input.bMoveDown = Held; break;
				case EKey::E: Input.bMoveUp = Held; break;
				default: return {};
				}
				return {.bHandled = true};
			}
			default: return {};
			}
			return {.bHandled = true, .bFocus = true, .bCapture = true};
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
