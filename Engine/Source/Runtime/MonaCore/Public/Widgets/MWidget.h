#pragma once

#include "CoreMinimal.h"
#include "Framework/Application/IMenu.h"

#include "Input/InputCoreTypes.h"
#include "Math/Vector.h"
#include "Misc/AssertionMacros.h"
#include "Rendering/MonaDrawElements.h"
#include "MonaCoreAPI.h"
#include "Widgets/MonaAttribute.h"

namespace Durin
{
	enum class EMonaActiveTimerReturn { Stop, Continue };
	using FMonaActiveTimerDelegate = std::function<EMonaActiveTimerReturn(double, float)>;

	class FMonaActiveTimerHandle
	{
	public:
		MONACORE_API auto Cancel() const -> void;
		MONACORE_API auto IsActive() const -> bool;

	private:
		friend class FMonaWidgetRoot;
		struct FTimer;
		std::weak_ptr<FTimer> Timer;
	};

	struct FUICommandInfo;
	class FUICommandList;
	class FMonaWidgetRoot;
	class MWidget;
	class FMonaStyleSet;

	// Immutable description. The presenting module builds content only after hover admission.
	struct FMonaToolTip
	{
		std::string Text, Shortcut;
		std::function<std::shared_ptr<MWidget>()> MakeContent;
	};

	// Clip is the visible part of Bounds for interaction and culling. PaintClip
	// can span siblings. Both are logical, relative to the surface origin.
	struct FMonaGeometry
	{
		FMonaRect Bounds{};
		FMonaRect Clip{};
		float PixelScale = 1;
		FMonaRect PaintClip = Clip;
		FMonaTransform RenderTransform{}, Inverse{};
		std::shared_ptr<const FMonaClipZone> ClipZone;
		bool ChildrenHitTestable = true;

		auto Contains(FVector2f Point) const -> bool
		{
			if (!Clip.Contains(Point) || !Bounds.Contains(Inverse.Point(Point))) return false;
			for (auto* Zone = ClipZone.get(); Zone; Zone = Zone->Parent.get())
				if (!Zone->Bounds.Contains(Zone->Inverse.Point(Point))) return false;
			return true;
		}
		auto LocalToSurfaceRect(FMonaRect Local) const -> FMonaRect
		{
			return RenderTransform.BoundsOf({Bounds.Min + Local.Min, Bounds.Min + Local.Max});
		}

		auto ToPaintGeometry() const -> FMonaPaintGeometry { return {Bounds, PixelScale}; }
		auto ToPaintGeometry(FVector2f PaintOrigin, FVector2f Size) const -> FMonaPaintGeometry
		{
			return {{PaintOrigin, PaintOrigin + Size}, PixelScale};
		}

		auto IsArranged() const -> bool { return Clip.Min.x < Clip.Max.x && Clip.Min.y < Clip.Max.y; }
		auto GetLocalSize() const -> FVector2f { return Bounds.Max - Bounds.Min; }
		auto SurfaceToLocal(FVector2f Point) const -> FVector2f { return Inverse.Point(Point) - Bounds.Min; }
		auto LocalToSurface(FVector2f Point) const -> FVector2f { return RenderTransform.Point(Point + Bounds.Min); }
		auto PixelsToSurface(FVector2f Pixels) const -> FVector2f { return Pixels / PixelScale; }
		auto SurfaceToPixels(FVector2f Point) const -> FVector2f { return Point * PixelScale; }
		auto MakeChild(FMonaRect ChildBounds) const -> FMonaGeometry
		{
			auto Child = *this;
			Child.Bounds = ChildBounds;
			const auto Box = RenderTransform.BoundsOf(ChildBounds);
			Child.Clip = {{std::max(Box.Min.x, PaintClip.Min.x), std::max(Box.Min.y, PaintClip.Min.y)},
				{std::min(Box.Max.x, PaintClip.Max.x), std::min(Box.Max.y, PaintClip.Max.y)}};
			return Child;
		}
	};

	enum class EMonaVisibility { Visible, Hidden, Collapsed, SelfHitTestInvisible, HitTestInvisible };

	enum class EMonaClipping { Inherit, ClipToBounds, OnDemand };

	enum class EMonaAlign { Start, Center, End, Fill };

	struct FMonaMargin
	{
		float Left = 0, Top = 0, Right = 0, Bottom = 0;
		auto Size() const -> FVector2f { return {Left + Right, Top + Bottom}; }
		auto operator==(const FMonaMargin&) const -> bool = default;
	};

	struct FMonaSlot
	{
		FMonaMargin Padding{};
		EMonaAlign Horizontal = EMonaAlign::Fill;
		EMonaAlign Vertical = EMonaAlign::Fill;
		auto IsValid() const -> bool
		{
			return Padding.Left >= 0 && Padding.Right >= 0 && Padding.Top >= 0 && Padding.Bottom >= 0
				&& std::isfinite(Padding.Left + Padding.Right) && std::isfinite(Padding.Top + Padding.Bottom);
		}
		MONACORE_API auto Align(FVector2f Desired, FMonaRect Bounds) const -> FMonaRect;
		auto operator==(const FMonaSlot&) const -> bool = default;
	};

	// -1 leaves a dimension unconstrained. Zero is an explicit size.
	class FMonaOptionalSize
	{
	public:
		constexpr FMonaOptionalSize() = default;
		constexpr FMonaOptionalSize(float InSize) : Size(InSize) {}
		constexpr auto IsSet() const -> bool { return Size != Unspecified; }
		constexpr auto Get() const -> float { return Size; }
		constexpr auto GetOr(float Fallback) const -> float { return IsSet() ? Size : Fallback; }
		auto IsValid() const -> bool { return !IsSet() || (std::isfinite(Size) && Size >= 0); }
		auto operator==(const FMonaOptionalSize&) const -> bool = default;

	private:
		static constexpr float Unspecified = -1.f;
		float Size = Unspecified;
	};

	struct FMonaLimits
	{
		FMonaOptionalSize Min, Max;
		auto IsValid() const -> bool
		{
			return Min.IsValid() && Max.IsValid() && (!Min.IsSet() || !Max.IsSet() || Min.Get() <= Max.Get());
		}
		auto Clamp(float Value) const -> float
		{
			return std::clamp(Value, Min.GetOr(0), Max.GetOr(std::numeric_limits<float>::max()));
		}
		auto operator==(const FMonaLimits&) const -> bool = default;
	};

	struct FMonaDimension
	{
		FMonaOptionalSize Override;
		FMonaLimits Limits;
		auto IsValid() const -> bool
		{
			return Limits.IsValid() && Override.IsValid();
		}
		auto Resolve(float Desired) const -> float { return Override.GetOr(Limits.Clamp(Desired)); }
		auto operator==(const FMonaDimension&) const -> bool = default;
	};

	enum class EMonaSizeRule { Auto, Stretch, StretchContent };

	struct FMonaBoxSize
	{
		EMonaSizeRule Rule = EMonaSizeRule::Auto;
		float Grow = 1, Shrink = 1;
		FMonaLimits Limits;
		static auto Fill(float Weight = 1) -> FMonaBoxSize { return {EMonaSizeRule::Stretch, Weight}; }
		auto IsValid() const -> bool
		{
			return Limits.IsValid() && std::isfinite(Grow) && std::isfinite(Shrink) && Grow >= 0 && Shrink >= 0
				&& (Rule == EMonaSizeRule::Auto || Rule == EMonaSizeRule::StretchContent
					|| (Rule == EMonaSizeRule::Stretch && Grow > 0));
		}
		auto NeedsMeasure(const FMonaBoxSize& Next) const -> bool { return Limits != Next.Limits; }
		auto operator==(const FMonaBoxSize&) const -> bool = default;
	};

	// A missing share reserves the desired length. Fractional tracks divide the remainder.
	struct FMonaSplitTrack
	{
		FMonaOptionalSize Share = 1;
		float Minimum = 0;
		float Desired = 0;
		float Length = 0;
		float Unconstrained = 0; // Proportional length before satisfying neighboring minima.
	};

	// Excludes handles and collapsed panes. Returns whether the minima fit.
	MONACORE_API auto AllocateSplitTracks(std::span<FMonaSplitTrack> Tracks, float Available) -> bool;

	struct FMonaGridCell
	{
		static constexpr int32 MaxTracks = 4096;
		int32 Column = 0, Row = 0, ColumnSpan = 1, RowSpan = 1;
		auto IsValid() const -> bool
		{
			return Column >= 0 && Row >= 0 && ColumnSpan > 0 && RowSpan > 0
				&& Column <= MaxTracks - ColumnSpan && Row <= MaxTracks - RowSpan;
		}
		auto operator==(const FMonaGridCell&) const -> bool = default;
	};

	enum class EMonaInput { Down, Move, Up, KeyDown, KeyUp, Character, Wheel, Action, MiddleDown, MiddleUp, RightDown, RightUp };
	enum class EMonaInputSource { Direct, Keyboard, Pointer, Gamepad };
	enum class EMonaFocusCause { Direct, Pointer, Navigation, Cancel };
	enum class EMonaNavigation { None, Next, Previous, Left, Right, Up, Down };
	enum class EMonaAction { None, Accept, Back };
	enum class EMonaNavigationRule { Escape, Stop, Wrap, Explicit, WrapSequential };

	struct FMonaNavigationReply
	{
		EMonaNavigationRule Rule = EMonaNavigationRule::Escape;
		std::weak_ptr<MWidget> Destination;
	};

	// A cached widget can be detached and mounted again before a modal closes.
	class FMonaFocusReturn
	{
	public:
		FMonaFocusReturn() = default;
		MONACORE_API explicit FMonaFocusReturn(const std::shared_ptr<MWidget>& Target);
		MONACORE_API auto Restore() -> bool;
	private:
		std::weak_ptr<MWidget> Widget;
		uint64 Mount = 0;
	};

	struct FMonaInputId
	{
		uint32 User = 0, Device = 0, Pointer = 0;
		auto operator<=>(const FMonaInputId&) const = default;
	};

	struct FMonaNavigationConfig
	{
		MONACORE_API auto Direction(EKey Key, EKeyModFlags Mods) const -> EMonaNavigation;
		MONACORE_API auto Action(EKey Key, EKeyModFlags Mods) const -> EMonaAction;
	};

	struct FMonaKeyEvent;
	struct FMonaPointerEvent;

	// Platform ingress only. Widget callbacks receive the specific event and arranged geometry.
	struct FMonaInput
	{
		EMonaInput Type{};
		FVector2f Position{}; // Logical surface coordinates
		EKey Key = EKey::None;
		float WheelDelta = 0;
		EKeyModFlags Mods = EKeyModFlags::None;
		bool bRepeat = false;
		uint32 Codepoint = 0;
		EMonaInputSource Source = DefaultSource(Type);
		EMonaAction Action = EMonaAction::None;
		std::optional<FVector2d> DesktopPosition; // Native pointer samples only, in platform screen units.
		bool bPointerOccluded = false; // Capture still receives coordinates, but this root cannot be hit.

		FMonaInputId Id{};
		EMonaNavigation Direction = EMonaNavigation::None;

		static constexpr auto DefaultSource(EMonaInput Kind) -> EMonaInputSource
		{
			switch (Kind)
			{
			case EMonaInput::KeyDown:
			case EMonaInput::KeyUp:
			case EMonaInput::Character: return EMonaInputSource::Keyboard;
			case EMonaInput::MiddleDown:
			case EMonaInput::MiddleUp:
			case EMonaInput::RightDown:
			case EMonaInput::RightUp:
			case EMonaInput::Down:
			case EMonaInput::Move:
			case EMonaInput::Up:
			case EMonaInput::Wheel: return EMonaInputSource::Pointer;
			default: return EMonaInputSource::Direct;
			}
		}
		auto Has(EKeyModFlags Flag) const -> bool { return (Mods & Flag) != EKeyModFlags::None; }
		auto AsKey() const -> FMonaKeyEvent;
		auto AsPointer() const -> FMonaPointerEvent;
	};

	struct FMonaKeyEvent
	{
		EKey Key;
		EKeyModFlags Mods;
		bool bRepeat;
		FMonaInputId Id;
		EMonaInputSource Source;
		EMonaAction Action;
		EMonaNavigation Direction;

		auto Has(EKeyModFlags Flag) const -> bool { return (Mods & Flag) != EKeyModFlags::None; }
		auto IsSubmit() const -> bool { return Key == EKey::Enter || Action == EMonaAction::Accept; }
		auto IsCancel() const -> bool { return Key == EKey::Escape || Action == EMonaAction::Back; }
		MONACORE_API auto GetNavigation() const -> EMonaNavigation;
		MONACORE_API auto GetAction() const -> EMonaAction;
	};

	struct FMonaTextEvent
	{
		uint32 Codepoint;
		EKeyModFlags Mods{};
		FMonaInputId Id{};
	};

	struct FMonaFocusEvent
	{
		EMonaFocusCause FocusCause;
		EMonaInputSource Source;
		FMonaInputId Id;
	};

	struct FMonaCaptureLostEvent
	{
		FMonaInputId Id;
	};

	struct FMonaPointerEvent
	{
		FVector2f Position{};
		std::optional<EMouseButton> Button;
		EKeyModFlags Mods{};
		float WheelDelta = 0;
		std::optional<FVector2d> DesktopPosition;
		bool bPointerOccluded = false;
		FMonaInputId Id{};
		EMonaInputSource Source = EMonaInputSource::Pointer;

		auto Has(EKeyModFlags Flag) const -> bool { return (Mods & Flag) != EKeyModFlags::None; }
	};

	inline auto FMonaInput::AsKey() const -> FMonaKeyEvent
	{
		if (Type == EMonaInput::Action) return {EKey::None, Mods, bRepeat, Id, Source, Action, Direction};
		return {Key, Mods, bRepeat, Id, Source, EMonaAction::None, EMonaNavigation::None};
	}

	inline auto FMonaInput::AsPointer() const -> FMonaPointerEvent
	{
		std::optional<EMouseButton> Button;
		switch (Type)
		{
		case EMonaInput::Down:
		case EMonaInput::Up: Button = EMouseButton::Left; break;
		case EMonaInput::MiddleDown:
		case EMonaInput::MiddleUp: Button = EMouseButton::Middle; break;
		case EMonaInput::RightDown:
		case EMonaInput::RightUp: Button = EMouseButton::Right; break;
		default: break;
		}
		return {Position, Button, Mods, WheelDelta, DesktopPosition, bPointerOccluded, Id, Source};
	}

	enum class EMonaDropResult { Accepted, Rejected, Cancelled };

	// One operation per gesture. Keep model identifiers here, independent of recycled source widgets.
	class FMonaDragDropOperation
	{
	public:
		virtual ~FMonaDragDropOperation() = default;
		auto IsSourceCurrent() const -> bool { return !SourceGuard || SourceGuard(); }
		virtual auto OnDragged(const FMonaGeometry& Geometry, const FMonaPointerEvent& Pointer, bool Handled) -> void {}
		virtual auto OnDrop(EMonaDropResult Result, const FMonaPointerEvent& Pointer) -> void {}
		virtual auto OnPaint(FMonaWindowElementList& Out, FVector2f Position, FMonaRect Clip) const -> void {}

	private:
		friend class MTreeViewBase;
		std::function<bool()> SourceGuard;
	};

	struct FMonaDragDropEvent
	{
		FMonaPointerEvent Pointer;
		std::shared_ptr<FMonaDragDropOperation> Operation;
		bool bDropping = false;

		template<typename T>
		auto GetOperationAs() const -> std::shared_ptr<T> { return std::dynamic_pointer_cast<T>(Operation); }
	};

	class FMonaReply
	{
	public:
		static auto Handled() -> FMonaReply { return FMonaReply(true); }
		static auto Unhandled() -> FMonaReply { return FMonaReply(false); }
		auto IsEventHandled() const -> bool { return bHandled; }

		auto SetUserFocus(const std::shared_ptr<MWidget>& Target) -> FMonaReply&
		{
			FocusTarget = Target;
			return *this;
		}
		auto CaptureMouse(const std::shared_ptr<MWidget>& Target) -> FMonaReply&
		{
			Capture = Target;
			return *this;
		}
		auto ReleaseMouseCapture() -> FMonaReply&
		{
			Capture = FRelease{};
			return *this;
		}
		auto DetectDrag(const std::shared_ptr<MWidget>& Target, EMouseButton Button) -> FMonaReply&
		{
			Drag = FDetectDrag{Target, Button};
			return *this;
		}
		auto BeginDragDrop(std::shared_ptr<FMonaDragDropOperation> Operation) -> FMonaReply&
		{
			Drag = std::move(Operation);
			return *this;
		}
		auto EndDragDrop() -> FMonaReply&
		{
			Drag = FEndDrag{};
			return *this;
		}
		auto SetNavigation(EMonaNavigation Direction) -> FMonaReply&
		{
			Navigation = Direction;
			return *this;
		}

	private:
		friend struct FMonaEventRouter;
		explicit FMonaReply(bool Handled) : bHandled(Handled) {}
		struct FRelease {};
		struct FEndDrag {};
		struct FDetectDrag
		{
			std::shared_ptr<MWidget> Target;
			EMouseButton Button;
		};
		bool bHandled;
		std::shared_ptr<MWidget> FocusTarget;
		std::variant<std::monostate, FRelease, std::shared_ptr<MWidget>> Capture;
		std::variant<std::monostate, FDetectDrag, FEndDrag, std::shared_ptr<FMonaDragDropOperation>> Drag;
		EMonaNavigation Navigation = EMonaNavigation::None;
	};

	// Local to one arrangement. Validate widget identity before following a saved index.
	struct FMonaInvalidationWidgetIndex
	{
		size_t Value = SIZE_MAX;
	};

	struct FMonaChildSlot
	{
		explicit FMonaChildSlot(std::shared_ptr<MWidget> Child, FMonaSlot InLayout = {})
			: Content(std::move(Child)), Layout(InLayout) {}
		virtual ~FMonaChildSlot() = default;
		const std::shared_ptr<MWidget> Content;
		FMonaSlot Layout;
		std::weak_ptr<MWidget> Owner;

		virtual auto IsValid() const -> bool { return Layout.IsValid(); }
		auto ApplyLayout(FMonaSlot Next) -> EMonaInvalidateWidgetReason
		{
			if (Layout == Next) return EMonaInvalidateWidgetReason::None;
			const bool Measure = Layout.Padding != Next.Padding;
			Layout = Next;
			return Measure ? EMonaInvalidateWidgetReason::Layout : EMonaInvalidateWidgetReason::Arrange;
		}
	};

	struct FMonaSlotContent
	{
		auto operator()(const std::shared_ptr<FMonaChildSlot>& Slot) const -> const std::shared_ptr<MWidget>&
		{
			return Slot->Content;
		}
	};
	using FMonaChildView = std::ranges::transform_view<
		std::ranges::ref_view<const std::vector<std::shared_ptr<FMonaChildSlot>>>, FMonaSlotContent>;


	class MWidget : public std::enable_shared_from_this<MWidget>
	{
	public:
		MWidget() = default;
		DURIN_NONCOPYABLE(MWidget)
		MONACORE_API virtual ~MWidget() = default;
		virtual auto IsWindow() -> bool { return false; }
		auto CanBeChild() -> bool { return !IsMounted() && !GetParent() && !IsWindow(); }

		auto GetParent() const -> std::shared_ptr<MWidget>
		{
			auto Slot = Incoming.lock();
			return Slot ? Slot->Owner.lock() : nullptr;
		}
		auto SetName(FName InName) -> MWidget* { Name = InName; return this; }
		auto GetName() const -> FName { return Name; }
		MONACORE_API auto SetToolTipText(std::string_view Text, std::string_view Shortcut = {}) -> void;
		MONACORE_API auto SetToolTip(std::shared_ptr<const FMonaToolTip> Value) -> void;
		virtual auto GetToolTip() const -> std::shared_ptr<const FMonaToolTip> { return ToolTip; }
		auto GetCachedDesiredSize() const -> FVector2f { return Desired; }
		MONACORE_API auto SetEnabled(TAttribute<bool> Value) -> void;
		auto IsEnabled() const -> bool { return EnabledAttribute.Get(); }
		MONACORE_API auto IsEffectivelyEnabled() const -> bool;
		auto IsHovered() const -> bool { return bHovered; }
		// Requests widget focus within this root, without activating a native window.
		MONACORE_API auto RequestFocus() -> void;
		MONACORE_API auto HasFocus() const -> bool;
		MONACORE_API auto HasFocusWithin() const -> bool;
		MONACORE_API auto ShouldShowFocusWithin() const -> bool;
		MONACORE_API auto GetFocusedDescendant() const -> std::shared_ptr<MWidget>;
		MONACORE_API auto HasCapture() const -> bool;
		MONACORE_API auto ContainsWidget(std::shared_ptr<MWidget> Target) const -> bool;
		// Empty when detached or absent from the current arrangement.
		MONACORE_API auto GetArrangedGeometry() const -> FMonaGeometry;
		auto IsMounted() const -> bool { return Root != nullptr; }
		auto GetVisibility() const -> EMonaVisibility { return Visibility.Get(); }
		auto IsCollapsed() const -> bool { return GetVisibility() == EMonaVisibility::Collapsed; }
		auto IsVisible() const -> bool { return !IsCollapsed() && GetVisibility() != EMonaVisibility::Hidden; }
		MONACORE_API auto SetVisibility(TAttribute<EMonaVisibility> Value) -> void;
		MONACORE_API auto SetRenderTransform(FMonaTransform Transform, FVector2f Pivot = {.5f, .5f}) -> bool;
		MONACORE_API auto IsEffectivelyCollapsed() const -> bool;
		MONACORE_API auto SetCollapsed(TAttribute<bool> Value) -> void;

		// Summon at a point in the same logical surface coordinates as routed input.
		MONACORE_API auto PushMenu(const std::shared_ptr<MWidget>& Content, FVector2f Position,
			FPopupTransitionEffect Effect = FPopupTransitionEffect::ContextMenu) -> std::shared_ptr<IMenu>;
	protected:
		// A query projects one measured child without publishing layout or changing interaction state.
		struct FArrangeChild
		{
			std::function<void(MWidget&, FMonaRect)> Visit;
			MWidget* Query = nullptr;
			auto operator()(MWidget& Child, FMonaRect Bounds) const -> void
			{
				if (!Query || Query == &Child) Visit(Child, Bounds);
			}
		};
		// Sent once along the old and new paths during focus dispatch. Defer structural edits.
		virtual auto OnFocusChanging(const std::shared_ptr<MWidget>& Previous, const std::shared_ptr<MWidget>& Next) -> void {}
		virtual auto OnHoverChanged(bool Hovered) -> void {}
		// Checked after arrangement, before routing more events to a captured widget.
		virtual auto IsCaptureGeometryValid() const -> bool { return true; }
		// Update presentation values only. Tree structure must remain stable.
		virtual auto OnStyleChanged() -> void {}
		MONACORE_API auto GetStyleSet() const -> const FMonaStyleSet*;
		// Decorative overlays can paint above a sibling without taking its pointer input.
		virtual auto IsSelfHitTestVisible() const -> bool { return true; }
		virtual auto SupportsKeyboardFocus() const -> bool { return false; }
		// Query only. Escape continues to the parent, Stop and Wrap bound the search.
		virtual auto OnNavigation(EMonaNavigation, EMonaInputSource) const -> FMonaNavigationReply { return {}; }
		MONACORE_API auto RevealDelta(FMonaRect Target, float Padding = 0) const -> float;
		// Responsive containers can re-reveal a focused descendant after changing slots.
		MONACORE_API auto RequestRevealFocus() -> void;
		virtual auto IsVerticalScrollOwner() const -> bool { return false; }
		// Return the applied offset so outer owners can use the translated rectangle.
		virtual auto RevealRect(FMonaRect) -> float { return 0; }
		struct FNavigationRequest
		{
			FMonaRect Bounds{};
			// Realization may retire the source before the destination is ready.
			std::function<std::shared_ptr<MWidget>(bool LostSource)> Resolve;
		};
		virtual auto RequestAdjacentChild(const MWidget&, EMonaNavigation) const -> FNavigationRequest { return {}; }
		// Only registered peers of the active menu can bypass outside-press dismissal.
		virtual auto GetMenuOwner() const -> std::shared_ptr<MWidget> { return {}; }
		// A popup is attached to the surface, outside the anchor's measured subtree.
		MONACORE_API auto ShowPopup(std::shared_ptr<MWidget> Content, std::shared_ptr<MWidget> InitialFocus = {}, int32 FocusUserIndex = -1) -> bool;
		MONACORE_API auto DismissPopup() -> void;
		MONACORE_API auto GetOpenPopup() const -> std::shared_ptr<MWidget>;
		// Menu rows request a single hover transition. The stack owns its lifetime.
		MONACORE_API auto RequestSubMenuToggle() -> void;
		MONACORE_API auto CancelPendingSubMenu() -> void;
		virtual auto OnSubMenuToggle() -> void {}
		virtual auto GetOpenPopupEffect() const -> FPopupTransitionEffect { return FPopupTransitionEffect::TypeInPopup; }
		virtual auto OnPopupOpened() -> void {}
		MONACORE_API auto FinishMenuAction(bool CloseSelfOnly, std::function<void()> Execute) -> void;
		virtual auto OnPopupDismissed() -> void {}
		MONACORE_API auto GetSurfaceScale() const -> float;
		MONACORE_API auto GetSurfaceSize() const -> FVector2f;
		MONACORE_API auto ReleaseFocus() -> void;
		auto GetArrangedClip() const -> FMonaRect { return GetArrangedGeometry().Clip; }
		auto GetArrangedBounds() const -> FMonaRect { return GetArrangedGeometry().Bounds; }
		MONACORE_API auto CanChange() const -> bool;
		MONACORE_API auto DeferEdit(std::function<void()> Apply) -> void;
		MONACORE_API virtual auto GetChildren() const -> const FMonaChildView&;
		MONACORE_API auto Invalidate(EMonaInvalidateWidgetReason Reason) -> void;
		virtual auto ComputeDesiredSize() const -> FVector2f { return {}; }
		virtual auto OnArrangeChildren(FMonaRect, const FArrangeChild&) const -> void {}
		// Root changes can occur during tree edits. Schedule structural work for the next update.
		virtual auto OnRootChanged() -> void {}
		MONACORE_API auto RequestWidgetUpdate() -> void;
		virtual auto OnWidgetUpdate() -> void {}
		// Opt in for the lifetime of the widget. Tick may edit the tree before layout.
		MONACORE_API auto RegisterActiveTimer(double Period, FMonaActiveTimerDelegate Callback) -> FMonaActiveTimerHandle;
		MONACORE_API auto GetCurrentTime() const -> double;
		virtual auto CanTick() const -> bool { return false; }
		virtual auto Tick(const FMonaGeometry&, double /*CurrentTime*/, float /*DeltaSeconds*/) -> void {}
		virtual auto HasDynamicChildren() const -> bool { return false; }
		// Runs outside traversal with an empty clip for hidden widgets.
		virtual auto UpdateChildrenAfterLayout() -> void {}
		virtual auto GetClipping() const -> EMonaClipping { return EMonaClipping::Inherit; }
		// Each phase appends to its own list. Invalidate the parent when its decoration changes.
		virtual auto OnPaint(FMonaWindowElementList&, FMonaRect, FMonaRect) const -> void {}
		virtual auto OnPaintAfterChildren(FMonaWindowElementList&, FMonaRect, FMonaRect) const -> void {}
		virtual auto OnMouseButtonDown(const FMonaGeometry&, const FMonaPointerEvent&) -> FMonaReply { return FMonaReply::Unhandled(); }
		virtual auto OnMouseButtonUp(const FMonaGeometry&, const FMonaPointerEvent&) -> FMonaReply { return FMonaReply::Unhandled(); }
		virtual auto OnMouseMove(const FMonaGeometry&, const FMonaPointerEvent&) -> FMonaReply { return FMonaReply::Unhandled(); }
		virtual auto OnMouseWheel(const FMonaGeometry&, const FMonaPointerEvent&) -> FMonaReply { return FMonaReply::Unhandled(); }
		virtual auto OnMouseButtonDoubleClick(const FMonaGeometry&, const FMonaPointerEvent&) -> FMonaReply { return FMonaReply::Unhandled(); }
		virtual auto OnContextMenu(const FMonaGeometry&, const FMonaPointerEvent&) -> FMonaReply { return FMonaReply::Unhandled(); }
		virtual auto OnDragDetected(const FMonaGeometry&, const FMonaPointerEvent&) -> FMonaReply { return FMonaReply::Unhandled(); }
		virtual auto OnKeyDown(const FMonaGeometry&, const FMonaKeyEvent&) -> FMonaReply { return FMonaReply::Unhandled(); }
		virtual auto OnKeyUp(const FMonaGeometry&, const FMonaKeyEvent&) -> FMonaReply { return FMonaReply::Unhandled(); }
		virtual auto OnKeyChar(const FMonaGeometry&, const FMonaTextEvent&) -> FMonaReply { return FMonaReply::Unhandled(); }
		virtual auto OnFocusReceived(const FMonaGeometry&, const FMonaFocusEvent&) -> FMonaReply { return FMonaReply::Unhandled(); }
		virtual auto OnFocusLost(const FMonaFocusEvent&) -> void {}
		virtual auto OnMouseCaptureLost(const FMonaCaptureLostEvent&) -> void {}
		virtual auto OnPreviewKeyDown(const FMonaGeometry&, const FMonaKeyEvent&) -> FMonaReply { return FMonaReply::Unhandled(); }
		virtual auto OnPreviewMouseButtonDown(const FMonaGeometry&, const FMonaPointerEvent&) -> FMonaReply { return FMonaReply::Unhandled(); }
		virtual auto GetCommandList() const -> std::shared_ptr<const FUICommandList> { return {}; }
		virtual auto OnDragEnter(const FMonaGeometry& Geometry, const FMonaDragDropEvent&) -> void {}
		virtual auto OnDragLeave(const FMonaDragDropEvent&) -> void {}
		virtual auto OnDragOver(const FMonaGeometry& Geometry, const FMonaDragDropEvent&) -> FMonaReply { return FMonaReply::Unhandled(); }
		virtual auto OnDrop(const FMonaGeometry& Geometry, const FMonaDragDropEvent&) -> FMonaReply { return FMonaReply::Unhandled(); }
		// Only the current drag-over handler receives frame updates and foreground paint.
		virtual auto OnDragAutoScroll(const FMonaDragDropEvent&, float DeltaSeconds) -> void {}
		virtual auto OnPaintDragOver(FMonaWindowElementList&, FMonaRect, FMonaRect) const -> void {}
		MONACORE_API auto IsDragOverHandler() const -> bool;

		MONACORE_API virtual auto GetAttributeDescriptor() const -> const FMonaAttributeDescriptor&;

		// Editable controls can update the same storage locally without replacing its source.
		// Apply owns validation, equality and invalidation for both literals and samples.
		template<typename Field, typename T, typename F>
		auto AssignAttribute(Field& Member, TAttribute<T> Source, F Apply) -> void
		{
			AssignSource(&Member, std::move(Source), [Apply = std::move(Apply)](T Next, const FMonaAttributeDefinition&) mutable {
				Apply(std::move(Next));
			}, {});
		}

	private:
		template<typename T, typename F>
		auto AssignSource(const void* Member, TAttribute<T> Source, F Apply, FMonaAttributeDefinition Definition) -> void
		{
			if (!CanChange())
			{
				DeferEdit([this, Member, Source = std::move(Source), Apply = std::move(Apply), Definition]() mutable {
					AssignSource(Member, std::move(Source), std::move(Apply), Definition);
				});
				return;
			}
			if (const auto* Registered = GetAttributeDescriptor().Find(*this, Member)) Definition = *Registered;
			InstallSource(Member, std::move(Source), std::move(Apply), Definition);
		}

		template<typename T, typename F>
		auto InstallSource(const void* Member, TAttribute<T> Source, F Apply, FMonaAttributeDefinition Definition) -> void
		{
			if (!Source.IsBound())
			{
				if (Attributes) UnbindAttribute(Member);
				Apply(std::move(Source).Get(), Definition);
				return;
			}
			BindAttribute(Member, Definition,
				[this, Source = std::move(Source), Apply = std::move(Apply)](const FAttributeBinding& Entry) mutable {
					const auto Mount = MountGeneration;
					auto Next = Source.Get();
					// Reading the model can synchronously rebind this member or retire the entire subtree.
					if (Entry.Active && MountGeneration == Mount) Apply(std::move(Next), Entry.Definition);
				});
		}

		friend class FMonaWidgetRoot;
		friend struct FMonaEventRouter;
		friend struct FMonaWidgetAttachment;
		friend class FMonaInvalidationWidgetList;
		friend class FMonaInvalidationRoot;
		friend class MContainerWidget;
		friend class FMenuStack;
		friend class FMonaUser;
		friend class FMonaFocusReturn;
		template<typename> friend class TMonaSlotPanel;
		auto ScrollDescendantIntoView(const std::shared_ptr<MWidget>& Target) -> float;
		auto SetRoot(FMonaWidgetRoot* Owner) -> void;
		auto RefreshStyle() -> void;
		auto Measure() -> void;

		FName Name;
		std::shared_ptr<const FMonaToolTip> ToolTip;
		std::weak_ptr<FMonaChildSlot> Incoming;
		template<typename, EMonaInvalidateWidgetReason, bool, typename> friend class TMonaAttribute;
		struct FAttributeBinding
		{
			const void* Member;
			FMonaAttributeDefinition Definition;
			std::function<void(const FAttributeBinding&)> Evaluate;
			bool Active = true;
		};
		using FBindings = std::vector<std::shared_ptr<FAttributeBinding>>;
		std::shared_ptr<FBindings> Attributes;
		using FEvaluate = std::function<void(const FAttributeBinding&)>;
		MONACORE_API auto BindAttribute(const void* Member, FMonaAttributeDefinition Definition, FEvaluate Evaluate) -> void;
		auto UnbindAttribute(const void* Member) -> void { BindAttribute(Member, {}, {}); }
		auto UpdateAttributes() -> void;
		FMonaWidgetRoot* Root = nullptr;
		uint64 MountGeneration = 0;
		FMonaInvalidationWidgetIndex ArrangementIndex;
		FVector2f Desired{};
		TMonaAttribute<EMonaVisibility, EMonaInvalidateWidgetReason::Visibility> Visibility;
		FMonaTransform RenderTransform;
		FVector2f RenderPivot{.5f, .5f};
		TMonaAttribute<bool, EMonaInvalidateWidgetReason::Paint> EnabledAttribute{true};
		bool bHovered = false;
	};

	template<typename T, EMonaInvalidateWidgetReason Reason, bool Visibility, typename Compare>
	auto TMonaAttribute<T, Reason, Visibility, Compare>::Store(MWidget& Owner, T Next,
		const FMonaAttributeDefinition& Definition) -> bool
	{
		if (Compare{}(Value, Next)) return false;
		Value = std::move(Next);
		if constexpr (Reason != EMonaInvalidateWidgetReason::None) Owner.Invalidate(Reason);
		if (Definition.OnChanged) Definition.OnChanged(Owner);
		return true;
	}

	template<typename T, EMonaInvalidateWidgetReason Reason, bool Visibility, typename Compare>
	auto TMonaAttribute<T, Reason, Visibility, Compare>::SetLocal(MWidget& Owner, T Next) -> bool
	{
		const auto* Entry = Owner.GetAttributeDescriptor().Find(Owner, this);
		return Owner.CanChange() && Store(Owner, std::move(Next), Entry ? *Entry : FMonaAttributeDefinition{});
	}

	template<typename T, EMonaInvalidateWidgetReason Reason, bool Visibility, typename Compare>
	template<typename F>
	auto TMonaAttribute<T, Reason, Visibility, Compare>::Assign(MWidget& Owner, TAttribute<T> Source, F Changed) -> void
	{
		Owner.AssignSource(this, std::move(Source),
			[this, &Owner, Changed = std::move(Changed)](T Next, const FMonaAttributeDefinition& Definition) mutable {
				if (Store(Owner, std::move(Next), Definition) && !Definition.OnChanged) Changed(Value);
			}, {.AffectsVisibility = Visibility});
	}

	// Construct runs once under shared ownership, before the widget is published.
	template<typename T>
	auto MNew(typename T::FArguments Args) -> std::shared_ptr<T>
	{
		auto Result = std::make_shared<T>();
		Result->Construct(std::move(Args));
		return Result;
	}

	template<typename T>
	auto MAssignNew(std::shared_ptr<T>& Out, typename T::FArguments Args) -> std::shared_ptr<T>
	{
		return Out = MNew<T>(std::move(Args));
	}

	// Slots stay at fixed addresses. Reordering changes only the owning sequence.
	class MContainerWidget : public MWidget
	{
		friend class MCompoundWidget;
		friend class MFixedPanel;
		template<typename> friend class TMonaSlotPanel;
		using FSlots = std::vector<std::shared_ptr<FMonaChildSlot>>;
		FSlots Slots;
		FMonaChildView View{std::as_const(Slots), {}};
		enum class EEdit { Append, Replace, Remove };
		MONACORE_API auto Edit(EEdit Operation, std::shared_ptr<FMonaChildSlot> Slot) -> bool;
		MONACORE_API auto Attach(FSlots Batch) -> bool;
		MONACORE_API auto CanAttach(const std::shared_ptr<MWidget>& Child) const -> bool;
		auto Remove(const std::shared_ptr<MWidget>& Child) -> bool
		{
			auto Slot = Child ? Child->Incoming.lock() : nullptr;
			return Slot && Edit(EEdit::Remove, std::move(Slot));
		}

	protected:
		virtual auto OnSlotsChanged() -> void {}
		virtual auto BindSlot(const std::shared_ptr<FMonaChildSlot>&) -> void {}
		auto SlotChanged(EMonaInvalidateWidgetReason Reason = EMonaInvalidateWidgetReason::ChildOrder) -> void
		{
			if (Reason == EMonaInvalidateWidgetReason::None) return;
			OnSlotsChanged();
			Invalidate(Reason);
		}
		MONACORE_API auto SetChildOrder(std::vector<std::shared_ptr<MWidget>> Order) -> bool;
		auto GetChildren() const -> const FMonaChildView& final { return View; }
		MONACORE_API auto ComputeDesiredSize() const -> FVector2f override;
		MONACORE_API auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;
	};

	class MCompoundWidget : public MContainerWidget
	{
	public:
		struct FArguments
		{
			std::shared_ptr<MWidget> Content;
			FMonaSlot Layout;
		};
		auto Construct(FArguments Args) -> void { require(ReplaceContent(Args.Content, Args.Layout)); }

	protected:
		auto ReplaceContent(const std::shared_ptr<MWidget>& Child, FMonaSlot Slot = {}) -> bool
		{
			return Edit(EEdit::Replace, std::make_shared<FMonaChildSlot>(Child, Slot));
		}
	};

	class MFixedPanel : public MContainerWidget
	{
	protected:
		auto AppendChild(const std::shared_ptr<MWidget>& Child) -> bool
		{
			return Edit(EEdit::Append, std::make_shared<FMonaChildSlot>(Child));
		}
		auto DetachChild(const std::shared_ptr<MWidget>& Child) -> bool
		{
			return Remove(Child);
		}
		auto AttachChildren(std::initializer_list<std::shared_ptr<MWidget>> Children) -> bool
		{
			return AttachChildren(std::span(Children));
		}
		auto AttachChildren(std::span<const std::shared_ptr<MWidget>> Children) -> bool
		{
			FSlots Batch;
			Batch.reserve(Children.size());
			for (const auto& Child : Children) Batch.push_back(std::make_shared<FMonaChildSlot>(Child));
			return Attach(std::move(Batch));
		}
	};

	class MSizeBox : public MCompoundWidget
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }

	public:
		struct FArguments
		{
			FMonaDimension Width, Height;
			std::shared_ptr<MWidget> Content;
			FMonaSlot Layout;
		};
		auto Construct(FArguments Args) -> void
		{
			require(SetConstraints(Args.Width, Args.Height));
			require(Args.Content ? SetContent(Args.Content, Args.Layout) : Args.Layout.IsValid());
		}
		auto SetContent(const std::shared_ptr<MWidget>& Child, FMonaSlot Slot = {}) -> bool { return ReplaceContent(Child, Slot); }
		MONACORE_API auto SetConstraints(FMonaDimension Width, FMonaDimension Height) -> bool;

	protected:
		MONACORE_API auto ComputeDesiredSize() const -> FVector2f override;

	private:
		FMonaDimension X, Y;
	};

	// The panel type fixes which placement data may be submitted with a child.
	template<typename PlacementType>
	class TMonaSlotPanel : public MContainerWidget
	{
	protected:
		struct FSlotSettings
		{
			PlacementType Value{};
			FMonaSlot Layout{};
		};
		struct FSlotArguments
		{
			std::shared_ptr<MWidget> Content;
			PlacementType Placement{};
			FMonaSlot Layout{};
			std::optional<TAttribute<FSlotSettings>> Binding;
		};
		struct FArguments { std::vector<FSlotArguments> Slots; };
		auto Construct(FArguments Args) -> void { require(AttachSlots(std::move(Args.Slots))); }

		auto AddSlot(FSlotArguments Args) -> bool
		{
			return Edit(EEdit::Append, std::make_shared<FSlot>(std::move(Args)));
		}
		auto SetSlot(FSlotArguments Args) -> bool
		{
			if (!Args.Content || Args.Content->GetParent().get() != this) return false;
			auto Slot = std::static_pointer_cast<FSlot>(Args.Content->Incoming.lock());
			if (Args.Binding) SetSettings(Slot, std::move(*Args.Binding));
			else SetSettings(Slot, FSlotSettings{std::move(Args.Placement), Args.Layout});
			return true;
		}
		auto RemoveChild(const std::shared_ptr<MWidget>& Child) -> bool
		{
			return Remove(Child);
		}

	protected:
		struct FSlot final : FMonaChildSlot
		{
			explicit FSlot(FSlotArguments Args)
				: FMonaChildSlot(std::move(Args.Content), Args.Layout), Value(std::move(Args.Placement))
			{
				if (Args.Binding && Args.Binding->IsBound())
					Binding = std::make_unique<TAttribute<FSlotSettings>>(std::move(*Args.Binding));
				else if (Args.Binding)
				{
					auto Initial = std::move(*Args.Binding).Get();
					Value = std::move(Initial.Value);
					Layout = Initial.Layout;
				}
			}
			PlacementType Value;
			std::unique_ptr<TAttribute<FSlotSettings>> Binding;

			static auto Valid(const PlacementType& Item, const FMonaSlot& Layout) -> bool
			{
				if constexpr (requires { Item.IsValid(); })
					if (!Item.IsValid()) return false;
				return Layout.IsValid();
			}
			auto IsValid() const -> bool override { return Valid(Value, Layout); }
			auto Apply(FSlotSettings Next) -> EMonaInvalidateWidgetReason
			{
				if (!Valid(Next.Value, Next.Layout)) return EMonaInvalidateWidgetReason::None;
				auto Reason = ApplyLayout(Next.Layout);
				if constexpr (std::equality_comparable<PlacementType>)
					if (Value == Next.Value) return Reason;
				bool Measure = true;
				if constexpr (requires { Value.NeedsMeasure(Next.Value); }) Measure = Value.NeedsMeasure(Next.Value);
				Value = std::move(Next.Value);
				return Measure || Reason == EMonaInvalidateWidgetReason::Layout
					? EMonaInvalidateWidgetReason::Layout : EMonaInvalidateWidgetReason::Arrange;
			}
		};

		auto SlotAt(size_t Index) const -> const FSlot& { return static_cast<const FSlot&>(*Slots.at(Index)); }
		auto SlotAt(size_t Index) -> FSlot& { return static_cast<FSlot&>(*Slots.at(Index)); }
		auto SlotCount() const -> size_t { return Slots.size(); }
		auto SlotOf(const MWidget& Child) const -> const FSlot&
		{
			require(Child.GetParent().get() == this);
			return static_cast<const FSlot&>(*Child.Incoming.lock());
		}
		auto Align(const MWidget& Child, FMonaRect Bounds) const -> FMonaRect
		{
			return SlotOf(Child).Layout.Align(Child.GetCachedDesiredSize(), Bounds);
		}
		auto AttachSlots(std::vector<FSlotArguments> Args) -> bool
		{
			FSlots Batch;
			Batch.reserve(Args.size());
			for (auto& Arg : Args) Batch.push_back(std::make_shared<FSlot>(std::move(Arg)));
			return Attach(std::move(Batch));
		}

	private:
		auto BindSlot(const std::shared_ptr<FMonaChildSlot>& BaseSlot) -> void final
		{
			auto Slot = std::static_pointer_cast<FSlot>(BaseSlot);
			if (Slot->Binding) SetSettings(Slot, std::move(*Slot->Binding));
			Slot->Binding.reset();
		}
		auto SetSettings(const std::shared_ptr<FSlot>& Slot, TAttribute<FSlotSettings> Settings) -> void
		{
			if (!CanChange())
			{
				DeferEdit([this, Weak = std::weak_ptr(Slot), Settings = std::move(Settings)]() mutable {
					if (auto Live = Weak.lock(); Live && Live->Owner.lock().get() == this)
						SetSettings(Live, std::move(Settings));
				});
				return;
			}
			InstallSource(Slot.get(), std::move(Settings),
				[this, Weak = std::weak_ptr(Slot)](FSlotSettings Sample, const FMonaAttributeDefinition&) {
					if (auto Live = Weak.lock()) SlotChanged(Live->Apply(std::move(Sample)));
				}, {.Name = "Slot", .Order = std::numeric_limits<size_t>::max()});
		}
	};

	template<typename Placement>
	class TMonaPanel : public TMonaSlotPanel<Placement>
	{
	public:
		using Base = TMonaSlotPanel<Placement>;
		using typename Base::FArguments;
		using Base::Construct;
		using typename Base::FSlotArguments;
		using typename Base::FSlotSettings;
		using Base::AddSlot;
		using Base::SetSlot;
		using Base::RemoveChild;
	};

	class MPanel : public TMonaPanel<std::monostate> {};

	class MOverlay : public TMonaPanel<int32>
	{
	protected:
		MONACORE_API auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;
		auto OnSlotsChanged() -> void override { Order.clear(); }

	private:
		mutable std::vector<size_t> Order;
	};

	class MGridPanel final : public TMonaPanel<FMonaGridCell>
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }

	public:
		MONACORE_API auto SetColumnFill(int32 Index, float Weight) -> bool;
		MONACORE_API auto SetRowFill(int32 Index, float Weight) -> bool;

	protected:
		MONACORE_API auto ComputeDesiredSize() const -> FVector2f override;
		MONACORE_API auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;

	private:
		struct FTracks
		{
			std::vector<float> Desired, Fill;
			auto Contribute(int32 Start, int32 Span, float Size) -> void;
			auto Edges(float Start, float End) const -> std::vector<float>;
			auto Total() const -> float;
		};
		auto SetFill(FTracks& Tracks, int32 Index, float Weight) -> bool;
		mutable FTracks Columns, Rows;
	};

	class MBoxPanel : public TMonaPanel<FMonaBoxSize>
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }

	protected:
		explicit MBoxPanel(bool Horizontal) : bHorizontal(Horizontal) {}
		MONACORE_API auto ComputeDesiredSize() const -> FVector2f override;
		MONACORE_API auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;

	private:
		bool bHorizontal;
	};

	class MVerticalBox : public MBoxPanel
	{
	public:
		MVerticalBox() : MBoxPanel(false) {}
	};

	class MHorizontalBox : public MBoxPanel
	{
	public:
		MHorizontalBox() : MBoxPanel(true) {}
	};

	class MLeafWidget : public MWidget
	{
	protected:
		auto GetChildren() const -> const FMonaChildView& final { return MWidget::GetChildren(); }
	};

	class MBox : public MLeafWidget
	{
	public:
		struct FArguments
		{
			FVector2f Size{};
			uint32 Color = 0;
		};
		auto Construct(FArguments Args) -> void
		{
			Color = Args.Color;
			SetSize(Args.Size);
		}
		MONACORE_API auto SetSize(FVector2f Value) -> void;
		MONACORE_API auto SetColor(uint32 Value) -> void;

	protected:
		auto ComputeDesiredSize() const -> FVector2f override { return Size; }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			Out.push_back({Bounds, Clip, Color});
		}

	private:
		FVector2f Size{};
		uint32 Color = 0;
	};
}
