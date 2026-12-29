#pragma once

#include "CoreMinimal.h"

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

	struct FMonaUICommandInfo;
	class FMonaUICommandList;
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
		FMonaTransform LayoutTransform{}, RenderTransform{}, Inverse{};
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

	struct FMonaLimits
	{
		std::optional<float> Min, Max;
		auto IsValid() const -> bool
		{
			return (!Min || (std::isfinite(*Min) && *Min >= 0)) && (!Max || (std::isfinite(*Max) && *Max >= 0))
				&& (!Min || !Max || *Min <= *Max);
		}
		auto Clamp(float Value) const -> float
		{
			return std::clamp(Value, Min.value_or(0), Max.value_or(std::numeric_limits<float>::max()));
		}
		auto operator==(const FMonaLimits&) const -> bool = default;
	};

	struct FMonaDimension
	{
		std::optional<float> Override;
		FMonaLimits Limits;
		auto IsValid() const -> bool
		{
			return Limits.IsValid() && (!Override || (std::isfinite(*Override) && *Override >= 0));
		}
		auto Resolve(float Desired) const -> float { return Override.value_or(Limits.Clamp(Desired)); }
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
		std::optional<float> Share = 1.f;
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

	enum class EMonaInput { Down, Move, Up, KeyDown, KeyUp, Character, Wheel, PointerLeave, CaptureLost, FocusLost, FocusReceived, Action, DragDetected, ContextMenu, MiddleDown, MiddleUp, RightUp };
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

	struct FMonaInput
	{
		EMonaInput Type{};
		FVector2f Position{}; // Logical surface coordinates
		EKey Key = EKey::None;
		float WheelDelta = 0;
		EKeyModFlags Mods = EKeyModFlags::None;
		bool bRepeat = false;
		uint32 Codepoint = 0;
		EMonaFocusCause FocusCause = EMonaFocusCause::Direct;
		EMonaInputSource Source = DefaultSource(Type);
		EMonaAction Action = EMonaAction::None;
		FMonaGeometry Geometry{}; // Snapshot of the current routing recipient.
		std::optional<FVector2d> DesktopPosition; // Native pointer samples only, in platform screen units.
		// Primary press and matching release only. Consumers may defer activation until release.
		bool bDoubleClick = false;
		bool bPointerOccluded = false; // Capture still receives coordinates, but this root cannot be hit.

		FMonaInputId Id{};
		EMonaNavigation Direction = EMonaNavigation::None;

		auto GetLocalPosition() const -> std::optional<FVector2f>
		{
			if (!Geometry.IsArranged() || DefaultSource(Type) != EMonaInputSource::Pointer) return {};
			return Geometry.SurfaceToLocal(Position);
		}

		auto ForWidget(const FMonaGeometry& Recipient) const -> FMonaInput
		{
			auto Routed = *this;
			Routed.Geometry = Recipient;
			return Routed;
		}

		static constexpr auto DefaultSource(EMonaInput Kind) -> EMonaInputSource
		{
			switch (Kind)
			{
			case EMonaInput::KeyDown:
			case EMonaInput::KeyUp:
			case EMonaInput::Character: return EMonaInputSource::Keyboard;
			case EMonaInput::MiddleDown:
			case EMonaInput::MiddleUp:
			case EMonaInput::RightUp:
			case EMonaInput::ContextMenu:
			case EMonaInput::DragDetected:
			case EMonaInput::Down:
			case EMonaInput::Move:
			case EMonaInput::Up:
			case EMonaInput::Wheel:
			case EMonaInput::PointerLeave: return EMonaInputSource::Pointer;
			default: return EMonaInputSource::Direct;
			}
		}

		// Editors reserve Space for text and retain their raw Enter/Escape shortcuts.
		auto IsSubmit() const -> bool
		{
			return Type == EMonaInput::Action ? Action == EMonaAction::Accept : Type == EMonaInput::KeyDown && Key == EKey::Enter;
		}
		auto IsCancel() const -> bool
		{
			return Type == EMonaInput::Action ? Action == EMonaAction::Back : Type == EMonaInput::KeyDown && Key == EKey::Escape;
		}
		auto Has(EKeyModFlags Flag) const -> bool { return (Mods & Flag) != EKeyModFlags::None; }
		MONACORE_API auto GetNavigation() const -> EMonaNavigation;
		MONACORE_API auto GetAction() const -> EMonaAction;
	};

	// Native adapters only supply fields belonging to the originating device.
	struct FMonaKeyEvent
	{
		EKey Key;
		EKeyModFlags Mods{};
		bool Repeat = false, Released = false;
		auto Input() const -> FMonaInput { return {Released ? EMonaInput::KeyUp : EMonaInput::KeyDown, {}, Key, 0, Mods, Repeat}; }
	};
	struct FMonaTextEvent
	{
		uint32 Codepoint;
		auto Input() const -> FMonaInput { return {.Type = EMonaInput::Character, .Codepoint = Codepoint}; }
	};
	struct FMonaPointerEvent
	{
		EMonaInput Type;
		FVector2f Pixels{};
		EKeyModFlags Mods{};
		float Wheel = 0;
		auto Input() const -> FMonaInput { return {Type, Pixels, EKey::None, Wheel, Mods}; }
	};
	struct FMonaNavigationEvent
	{
		EMonaNavigation Direction;
		EMonaAction Action = EMonaAction::None;
		auto Input() const -> FMonaInput
		{
			return {.Type = EMonaInput::Action, .Source = EMonaInputSource::Gamepad, .Action = Action, .Direction = Direction};
		}
	};
	using FMonaInputPayload = std::variant<FMonaKeyEvent, FMonaTextEvent, FMonaPointerEvent, FMonaNavigationEvent>;

	enum class EMonaDropResult { Accepted, Rejected, Cancelled };

	// One operation per gesture. Keep model identifiers here, independent of recycled source widgets.
	class FMonaDragDropOperation
	{
	public:
		virtual ~FMonaDragDropOperation() = default;
		auto IsSourceCurrent() const -> bool { return !SourceGuard || SourceGuard(); }
		virtual auto OnDragged(const FMonaInput& Pointer, bool Handled) -> void {}
		virtual auto OnDrop(EMonaDropResult Result, const FMonaInput& Pointer) -> void {}
		virtual auto OnPaint(FMonaWindowElementList& Out, FVector2f Position, FMonaRect Clip) const -> void {}

	private:
		friend class MTreeView;
		std::function<bool()> SourceGuard;
	};

	struct FMonaDragDropEvent
	{
		FMonaInput Pointer;
		std::shared_ptr<FMonaDragDropOperation> Operation;

		auto ForWidget(const FMonaGeometry& Recipient) const -> FMonaDragDropEvent
		{
			return {Pointer.ForWidget(Recipient), Operation};
		}

		template<typename T>
		auto GetOperationAs() const -> std::shared_ptr<T> { return std::dynamic_pointer_cast<T>(Operation); }
	};

	struct FMonaReply
	{
		bool bHandled = false;
		bool bFocus = false;
		bool bCapture = false;
		bool bRelease = false;
		EMonaNavigation Navigation = EMonaNavigation::None;
		bool bDetectDrag = false; // Handled Down. Requests capture and one DragDetected event.
		std::shared_ptr<FMonaDragDropOperation> DragDrop; // Handled DragDetected only.
		std::shared_ptr<MWidget> FocusTarget;
		std::shared_ptr<MWidget> CaptureTarget;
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
		virtual auto Update(FMonaChildSlot& Proposal) -> EMonaInvalidateWidgetReason { return ApplyLayout(Proposal.Layout); }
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
#if DURIN_BUILD_SHIPPING
		MWidget() = default;
#else
		MONACORE_API MWidget(std::source_location Site = std::source_location::current());
#endif
		DURIN_NONCOPYABLE(MWidget)
		MONACORE_API virtual ~MWidget() = default;
		virtual auto IsWindow() -> bool { return false; }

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
		MONACORE_API auto SetLayoutScale(float Scale) -> bool;
		MONACORE_API auto IsEffectivelyCollapsed() const -> bool;
		MONACORE_API auto SetCollapsed(TAttribute<bool> Value) -> void;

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
		virtual auto RequestAdjacentChild(const MWidget&, bool) const -> FNavigationRequest { return {}; }
		// Only registered peers of the active menu can bypass outside-press dismissal.
		virtual auto GetMenuOwner() const -> std::shared_ptr<MWidget> { return {}; }
		// A popup is attached to the surface, outside the anchor's measured subtree.
		MONACORE_API auto ShowPopup(std::shared_ptr<MWidget> Content) -> bool;
		MONACORE_API auto DismissPopup() -> void;
		MONACORE_API auto GetOpenPopup() const -> std::shared_ptr<MWidget>;
		// Menu rows request a single hover transition. The stack owns its lifetime.
		MONACORE_API auto RequestSubMenuToggle() -> void;
		MONACORE_API auto CancelPendingSubMenu() -> void;
		virtual auto OnSubMenuToggle() -> void {}
		virtual auto OnPopupDismissed() -> void {}
		MONACORE_API auto GetSurfaceScale() const -> float;
		MONACORE_API auto GetSurfaceSize() const -> FVector2f;
		MONACORE_API auto ReleaseFocus() -> void;
		auto GetArrangedClip() const -> FMonaRect { return GetArrangedGeometry().Clip; }
		auto GetArrangedBounds() const -> FMonaRect { return GetArrangedGeometry().Bounds; }
		MONACORE_API auto CanChange() const -> bool;
		MONACORE_API virtual auto GetChildren() const -> const FMonaChildView&;
		MONACORE_API auto Invalidate(EMonaInvalidateWidgetReason Reason) -> void;
		// Only arranged subscribers run. Return true when this sample changes paint.
		MONACORE_API auto SetVolatilePaint(bool Active) -> void;
		virtual auto UpdateVolatilePaint(double TimeSeconds) -> bool { return true; }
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
		virtual auto OnPreviewInput(const FMonaInput&) -> FMonaReply { return {}; }
		virtual auto OnInput(const FMonaInput&) -> FMonaReply { return {}; }
		virtual auto GetCommandList() const -> std::shared_ptr<const FMonaUICommandList> { return {}; }
		virtual auto OnDragEnter(const FMonaDragDropEvent&) -> void {}
		virtual auto OnDragLeave(const FMonaDragDropEvent&) -> void {}
		virtual auto OnDragOver(const FMonaDragDropEvent&) -> bool { return false; }
		virtual auto OnDrop(const FMonaDragDropEvent&) -> bool { return false; }
		// Only the current drag-over handler receives frame updates and foreground paint.
		virtual auto OnDragAutoScroll(const FMonaDragDropEvent&, float DeltaSeconds) -> void {}
		virtual auto OnPaintDragOver(FMonaWindowElementList&, FMonaRect, FMonaRect) const -> void {}
		MONACORE_API auto IsDragOverHandler() const -> bool;

		MONACORE_API virtual auto GetAttributeDescriptor() const -> const FMonaAttributeDescriptor&;

		// Editable controls can update the same storage locally without replacing its source.
		// Apply owns validation, equality and invalidation for both literals and samples.
		template<typename T, typename F>
		auto AssignAttribute(const void* Member, TAttribute<T> Source, F Apply,
			std::source_location Site = std::source_location::current()) -> void
		{
			AssignSource(Member, std::move(Source), [Apply = std::move(Apply)](T Next, const FMonaAttributeDefinition&) mutable {
				Apply(std::move(Next));
			}, {}, Site);
		}

	private:
		template<typename T, typename F>
		auto AssignSource(const void* Member, TAttribute<T> Source, F Apply, FMonaAttributeDefinition Definition,
			std::source_location Site = std::source_location::current()) -> void
		{
			if (!CanChange()) return;
			if (Definition.Name.empty())
				if (const auto* Registered = GetAttributeDescriptor().Find(*this, Member)) Definition = *Registered;
			if (!Source.IsBound())
			{
				if (Attributes) UnbindAttribute(Member);
				Apply(std::move(Source).Get(), Definition);
				return;
			}
			auto Revision = Source.GetRevision();
			BindAttribute(Member, Definition, Site, std::move(Revision),
				[this, Source = std::move(Source), Apply = std::move(Apply)](const FAttributeBinding& Entry) mutable {
					const auto Mount = MountGeneration;
					auto Next = Source.Get();
					// Reading the model can synchronously rebind this member or retire the entire subtree.
					if (Entry.Active && MountGeneration == Mount) Apply(std::move(Next), Entry.Definition);
				});
		}

		friend class FMonaWidgetRoot;
		friend struct FMonaEventRouter;
		friend class FMonaInvalidationWidgetList;
		friend class FMonaInvalidationRoot;
		friend struct FMonaBuilder;
		friend class MContainerWidget;
		friend class FMonaMenuStack;
		friend class FMonaUser;
		friend class FMonaFocusReturn;
		template<typename> friend class TMonaSlotPanel;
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
			std::shared_ptr<const uint64> Revision;
			uint64 Consumed = 0;
			bool Active = true;
#if !DURIN_BUILD_SHIPPING
			std::source_location Site;
#endif
		};
		using FBindings = std::vector<std::shared_ptr<FAttributeBinding>>;
		std::shared_ptr<FBindings> Attributes;
		using FEvaluate = std::function<void(const FAttributeBinding&)>;
		MONACORE_API auto BindAttribute(const void* Member, FMonaAttributeDefinition Definition, std::source_location Site,
			std::shared_ptr<const uint64> Revision, FEvaluate Evaluate) -> void;
		auto UnbindAttribute(const void* Member) -> void { BindAttribute(Member, {}, {}, {}, {}); }
		auto UpdateAttributes() -> void;
		FMonaWidgetRoot* Root = nullptr;
		uint64 MountGeneration = 0;
#if !DURIN_BUILD_SHIPPING
		uint64 LifetimeId;
		std::source_location CreationSite;
#endif
		FMonaInvalidationWidgetIndex ArrangementIndex;
		FVector2f Desired{};
		TMonaAttribute<EMonaVisibility> Visibility;
		FMonaTransform RenderTransform;
		FVector2f RenderPivot{.5f, .5f};
		float LayoutScale = 1;
		TMonaAttribute<bool> EnabledAttribute{true};
		bool bHovered = false;
		bool bVolatilePaint = false;
	};

	template<typename T, EMonaInvalidateWidgetReason Reason, bool Visibility, typename Compare>
	auto TMonaAttribute<T, Reason, Visibility, Compare>::Store(MWidget& Owner, T Next,
		const FMonaAttributeDefinition& Definition) -> bool
	{
		if (Compare{}(Value, Next)) return false;
		Value = std::move(Next);
		if (Definition.Reason != EMonaInvalidateWidgetReason::None) Owner.Invalidate(Definition.Reason);
		if (Definition.OnChanged) Definition.OnChanged(Owner);
		return true;
	}

	template<typename T, EMonaInvalidateWidgetReason Reason, bool Visibility, typename Compare>
	auto TMonaAttribute<T, Reason, Visibility, Compare>::SetLocal(MWidget& Owner, T Next) -> bool
	{
		const auto* Entry = Owner.GetAttributeDescriptor().Find(Owner, this);
		return Owner.CanChange() && Store(Owner, std::move(Next), Entry ? *Entry : FMonaAttributeDefinition{.Reason = Reason});
	}

	template<typename T, EMonaInvalidateWidgetReason Reason, bool Visibility, typename Compare>
	template<typename F>
	auto TMonaAttribute<T, Reason, Visibility, Compare>::Assign(MWidget& Owner, TAttribute<T> Source, F Changed,
		std::source_location Site) -> void
	{
		Owner.AssignSource(this, std::move(Source),
			[this, &Owner, Changed = std::move(Changed)](T Next, const FMonaAttributeDefinition& Definition) mutable {
				if (Store(Owner, std::move(Next), Definition)) Changed(Value);
			}, {.Reason = Reason, .AffectsVisibility = Visibility}, Site);
	}

	struct FMonaBuilder
	{
		template<typename T, typename... Required>
		static auto Make(std::source_location Site, typename T::FArguments Args, Required&&... Values) -> std::shared_ptr<T>
		{
			auto Result = std::shared_ptr<T>(new T(std::forward<Required>(Values)...));
#if !DURIN_BUILD_SHIPPING
			Result->CreationSite = Site;
#endif
			if (!Result->Construct(std::move(Args))) return {};
			return Result;
		}
	};

	template<typename T>
	auto MNew(typename T::FArguments Args, std::source_location Site = std::source_location::current()) -> std::shared_ptr<T>
	{
		return FMonaBuilder::Make<T>(Site, std::move(Args));
	}

	template<typename T>
	auto MNew(typename T::FRequired Required, typename T::FArguments Args,
		std::source_location Site = std::source_location::current()) -> std::shared_ptr<T>
	{
		return FMonaBuilder::Make<T>(Site, std::move(Args), std::move(Required));
	}

	template<typename T>
	auto MAssignNew(std::shared_ptr<T>& Out, typename T::FArguments Args,
		std::source_location Site = std::source_location::current()) -> std::shared_ptr<T>
	{
		return Out = MNew<T>(std::move(Args), Site);
	}

	template<typename T>
	auto MAssignNew(std::shared_ptr<T>& Out, typename T::FRequired Required, typename T::FArguments Args,
		std::source_location Site = std::source_location::current()) -> std::shared_ptr<T>
	{
		return Out = MNew<T>(std::move(Required), std::move(Args), Site);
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
		enum class EEdit { Append, Prepend, Replace, Remove, Configure };
		MONACORE_API auto Edit(EEdit Operation, std::shared_ptr<FMonaChildSlot> Slot) -> bool;
		MONACORE_API auto Attach(FSlots Batch, bool Prepend = false) -> bool;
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

	protected:
		auto ReplaceContent(const std::shared_ptr<MWidget>& Child, FMonaSlot Slot = {}) -> bool
		{
			return Edit(EEdit::Replace, std::make_shared<FMonaChildSlot>(Child, Slot));
		}

	private:
		friend struct FMonaBuilder;
		auto Construct(FArguments Args) -> bool { return ReplaceContent(Args.Content, Args.Layout); }
	};

	class MFixedPanel : public MContainerWidget
	{
	protected:
		auto AppendChild(const std::shared_ptr<MWidget>& Child) -> bool
		{
			return Edit(EEdit::Append, std::make_shared<FMonaChildSlot>(Child));
		}
		auto PrependChild(const std::shared_ptr<MWidget>& Child) -> bool
		{
			return Edit(EEdit::Prepend, std::make_shared<FMonaChildSlot>(Child));
		}
		auto DetachChild(const std::shared_ptr<MWidget>& Child) -> bool
		{
			return Remove(Child);
		}
		auto AttachChildren(std::initializer_list<std::shared_ptr<MWidget>> Children) -> bool
		{
			FSlots Batch;
			for (const auto& Child : Children) Batch.push_back(std::make_shared<FMonaChildSlot>(Child));
			return Attach(std::move(Batch));
		}
	};

	class MPanel : public MFixedPanel
	{
	public:
		auto AddChild(const std::shared_ptr<MWidget>& Child) -> bool { return AppendChild(Child); }
		auto RemoveChild(const std::shared_ptr<MWidget>& Child) -> bool { return DetachChild(Child); }
	};

	class MSizeBox : public MCompoundWidget
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }

	public:
		auto SetContent(const std::shared_ptr<MWidget>& Child, FMonaSlot Slot = {}) -> bool { return ReplaceContent(Child, Slot); }
		MONACORE_API auto SetConstraints(FMonaDimension Width, FMonaDimension Height) -> bool;

	protected:
		MONACORE_API auto ComputeDesiredSize() const -> FVector2f override;

	private:
		FMonaDimension X, Y;
	};

	// The panel type fixes which placement data may be submitted with a child.
	template<typename Placement>
	class TMonaSlotPanel : public MContainerWidget
	{
	protected:
		struct FSlotSettings
		{
			Placement Value{};
			FMonaSlot Layout{};
		};
		using FGetSlot = std::optional<TAttribute<FSlotSettings>>;
		struct FSlotArguments
		{
			std::shared_ptr<MWidget> Content;
			Placement Value{};
			FMonaSlot Layout{};
			FGetSlot Binding;
		};
		struct FArguments { std::vector<FSlotArguments> Slots; };

		// A callback bound to a removed slot cannot edit a later attachment of the same child.
		class FSlotHandle
		{
			friend class TMonaSlotPanel;
			std::weak_ptr<FMonaChildSlot> Slot;

		public:
			auto Set(Placement Value, FMonaSlot Layout = {}) const -> bool
			{
				auto Live = Slot.lock();
				auto Owner = Live ? Live->Owner.lock() : nullptr;
				return Owner && static_cast<TMonaSlotPanel&>(*Owner).SetSlot(Live->Content, std::move(Value), Layout);
			}
			auto IsValid() const -> bool
			{
				auto Live = Slot.lock();
				return Live && !Live->Owner.expired();
			}
		};

		auto GetSlotHandle(const std::shared_ptr<MWidget>& Child) const -> FSlotHandle
		{
			FSlotHandle Handle;
			if (Child && Child->GetParent().get() == this) Handle.Slot = Child->Incoming;
			return Handle;
		}
		auto AddSlot(FSlotArguments Args) -> bool
		{
			return Edit(EEdit::Append, std::make_shared<FSlot>(std::move(Args)));
		}
		auto AddChild(const std::shared_ptr<MWidget>& Child, Placement Value = {}, FMonaSlot Layout = {}) -> bool
		{
			return AddSlot({Child, std::move(Value), Layout});
		}
		auto SetSlot(FSlotArguments Args) -> bool
		{
			return Edit(EEdit::Configure, std::make_shared<FSlot>(std::move(Args)));
		}
		auto SetSlot(const std::shared_ptr<MWidget>& Child, Placement Value, FMonaSlot Layout = {}) -> bool
		{
			return SetSlot({Child, std::move(Value), Layout});
		}
		auto RemoveChild(const std::shared_ptr<MWidget>& Child) -> bool
		{
			return Remove(Child);
		}

	protected:
		struct FSlot final : FMonaChildSlot
		{
			explicit FSlot(FSlotArguments Args)
				: FMonaChildSlot(std::move(Args.Content), Args.Layout), Value(std::move(Args.Value))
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
			Placement Value;
			std::unique_ptr<TAttribute<FSlotSettings>> Binding;

			auto IsValid() const -> bool override
			{
				if constexpr (requires { Value.IsValid(); })
					if (!Value.IsValid()) return false;
				return Layout.IsValid();
			}
			auto Update(FMonaChildSlot& Proposal) -> EMonaInvalidateWidgetReason override
			{
				auto& Next = static_cast<FSlot&>(Proposal);
				Binding = std::move(Next.Binding);
				return Apply({std::move(Next.Value), Next.Layout});
			}
			auto Apply(FSlotSettings Next) -> EMonaInvalidateWidgetReason
			{
				if (!Next.Layout.IsValid()) return EMonaInvalidateWidgetReason::None;
				if constexpr (requires { Next.Value.IsValid(); })
					if (!Next.Value.IsValid()) return EMonaInvalidateWidgetReason::None;
				auto Reason = ApplyLayout(Next.Layout);
				if constexpr (std::equality_comparable<Placement>)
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
		friend struct FMonaBuilder;
		auto Construct(FArguments Args) -> bool { return AttachSlots(std::move(Args.Slots)); }

		auto BindSlot(const std::shared_ptr<FMonaChildSlot>& BaseSlot) -> void final
		{
			auto Slot = std::static_pointer_cast<FSlot>(BaseSlot);
			if (!Slot->Binding) return UnbindAttribute(Slot.get());
			AssignSource(Slot.get(), std::move(*Slot->Binding),
				[this, Weak = std::weak_ptr(Slot)](FSlotSettings Sample, const FMonaAttributeDefinition&) {
					if (auto Live = Weak.lock()) SlotChanged(Live->Apply(std::move(Sample)));
				}, {.Name = "Slot", .Order = std::numeric_limits<size_t>::max()});
			Slot->Binding.reset();
		}
	};

	template<typename Placement>
	class TMonaPanel : public TMonaSlotPanel<Placement>
	{
	public:
		using Base = TMonaSlotPanel<Placement>;
		using typename Base::FArguments;
		using typename Base::FSlotArguments;
		using typename Base::FSlotSettings;
		using typename Base::FSlotHandle;
		using Base::GetSlotHandle;
		using Base::AddSlot;
		using Base::AddChild;
		using Base::SetSlot;
		using Base::RemoveChild;
	};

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
		MBox(FVector2f InSize, uint32 InColor) : Color(InColor) { SetSize(InSize); }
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
		uint32 Color;
	};
}
