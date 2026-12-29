#pragma once

#include "CoreMinimal.h"

#include "Input/InputCoreTypes.h"
#include "Math/Vector.h"
#include "Rendering/MonaDrawElements.h"
#include "MonaCoreAPI.h"
#include "Widgets/MListSelection.h"
#include "Widgets/MonaAttribute.h"

namespace Durin
{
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

		auto IsArranged() const -> bool { return Clip.Min.x < Clip.Max.x && Clip.Min.y < Clip.Max.y; }
		auto GetLocalSize() const -> FVector2f { return Bounds.Max - Bounds.Min; }
		auto SurfaceToLocal(FVector2f Point) const -> FVector2f { return Point - Bounds.Min; }
		auto LocalToSurface(FVector2f Point) const -> FVector2f { return Point + Bounds.Min; }
		auto PixelsToSurface(FVector2f Pixels) const -> FVector2f { return Pixels / PixelScale; }
		auto SurfaceToPixels(FVector2f Point) const -> FVector2f { return Point * PixelScale; }
		auto MakeChild(FMonaRect ChildBounds) const -> FMonaGeometry
		{
			return {ChildBounds, {
				{std::max(ChildBounds.Min.x, PaintClip.Min.x), std::max(ChildBounds.Min.y, PaintClip.Min.y)},
				{std::min(ChildBounds.Max.x, PaintClip.Max.x), std::min(ChildBounds.Max.y, PaintClip.Max.y)}
			}, PixelScale, PaintClip};
		}
	};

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
	};

	// Local to one arrangement. Validate widget identity before following a saved index.
	struct FMonaInvalidationWidgetIndex
	{
		size_t Value = SIZE_MAX;
	};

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
		MONACORE_API virtual auto Construct() -> void;
		MONACORE_API virtual auto AsWidget() -> std::shared_ptr<MWidget>;
		virtual auto IsWindow() -> bool { return false; }

		auto GetParent() const -> std::shared_ptr<MWidget> { return ParentWidget.lock(); }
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
		auto IsCollapsed() const -> bool { return CollapsedAttribute.Get(); }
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
		struct FRowRequest
		{
			FMonaRect Bounds{};
			// Losing focus during realization is valid only if the source row left the viewport.
			std::function<std::shared_ptr<MWidget>(bool LostSource)> Resolve;
		};
		virtual auto RequestAdjacentRow(const MWidget&, bool) const -> FRowRequest { return {}; }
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
		auto GetChildren() const -> const std::vector<std::shared_ptr<MWidget>>& { return Children; }
		MONACORE_API auto Invalidate(EMonaInvalidateWidgetReason Reason) -> void;
		// Only arranged subscribers run. Return true when this sample changes paint.
		MONACORE_API auto SetVolatilePaint(bool Active) -> void;
		virtual auto UpdateVolatilePaint(double TimeSeconds) -> bool { return true; }
		// Reorder an exact permutation without detaching surviving interactive subtrees.
		MONACORE_API auto SetChildOrder(std::vector<std::shared_ptr<MWidget>> Order) -> bool;
		MONACORE_API virtual auto ComputeDesiredSize() const -> FVector2f;
		MONACORE_API virtual auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void;
		// Root changes can occur during tree edits. Schedule structural work for the next update.
		virtual auto OnRootChanged() -> void {}
		MONACORE_API auto RequestWidgetUpdate() -> void;
		virtual auto OnWidgetUpdate() -> void {}
		// Opt in for the lifetime of the widget. Tick may edit the tree before layout.
		virtual auto CanTick() const -> bool { return false; }
		virtual auto Tick(const FMonaGeometry&, double /*CurrentTime*/, float /*DeltaSeconds*/) -> void {}
		virtual auto HasDynamicChildren() const -> bool { return false; }
		// Runs outside traversal with an empty clip for hidden widgets.
		virtual auto UpdateChildrenAfterLayout() -> void {}
		virtual auto GetClipping() const -> EMonaClipping { return EMonaClipping::Inherit; }
		// Each phase appends to its own list. Invalidate the parent when its decoration changes.
		virtual auto OnPaint(FMonaWindowElementList&, FMonaRect, FMonaRect) const -> void {}
		virtual auto OnPaintAfterChildren(FMonaWindowElementList&, FMonaRect, FMonaRect) const -> void {}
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

		// Editable controls can update the same storage locally without replacing its source.
		// Apply owns validation, equality and invalidation for both literals and samples.
		template<typename T, typename F>
		auto AssignAttribute(const void* Member, TAttribute<T> Source, F Apply, bool AffectsVisibility = false,
			std::source_location Site = std::source_location::current()) -> void
		{
			if (!CanChange()) return;
			if (!Source.IsBound())
			{
				if (Attributes) BindAttribute(Member, AffectsVisibility, Site, {});
				Apply(std::move(Source).Get());
				return;
			}
			BindAttribute(Member, AffectsVisibility, Site, [Source = std::move(Source), Apply = std::move(Apply)]() mutable {
				Apply(Source.Get());
			});
		}

	private:
		friend class FMonaWidgetRoot;
		friend struct FMonaEventRouter;
		friend class FMonaInvalidationWidgetList;
		friend class FMonaInvalidationRoot;
		friend class MPanel;
		friend class MFixedPanel;
		friend class MCompoundWidget;
		friend class MTableViewBase;
		template<typename> friend class TMonaPanel;
		using FPlacementData = std::variant<std::monostate, FMonaBoxSize, int32, FMonaGridCell>;
		virtual auto OnSlotsChanged() -> void {}
		enum class EEdit { Append, Prepend, Replace, Remove, Configure };
		MONACORE_API auto EditChild(EEdit Edit, std::shared_ptr<MWidget> Child, FMonaSlot Slot = {}, FPlacementData Data = {}) -> bool;
		MONACORE_API auto AlignIn(FMonaRect Bounds) const -> FMonaRect;
		auto SetRoot(FMonaWidgetRoot* Owner) -> void;
		auto RefreshStyle() -> void;
		auto Measure() -> void;

		FName Name;
		std::shared_ptr<const FMonaToolTip> ToolTip;
		std::weak_ptr<MWidget> ParentWidget;
		// Each child has one incoming edge. Only its parent can configure this slot.
		FMonaSlot ParentSlot;
		FPlacementData PlacementData;
		std::vector<std::shared_ptr<MWidget>> Children;
		template<typename, EMonaInvalidateWidgetReason, bool> friend class TMonaAttribute;
		struct FAttributeBinding
		{
			const void* Member;
			bool AffectsVisibility;
			std::function<void()> Evaluate;
#if !DURIN_BUILD_SHIPPING
			std::source_location Site;
#endif
		};
		using FBindings = std::vector<std::shared_ptr<FAttributeBinding>>;
		std::shared_ptr<FBindings> Attributes;
		MONACORE_API auto BindAttribute(const void* Member, bool AffectsVisibility, std::source_location Site, std::function<void()> Evaluate) -> void;
		auto UpdateAttributes() -> void;
		FMonaWidgetRoot* Root = nullptr;
		uint64 MountGeneration = 0;
#if !DURIN_BUILD_SHIPPING
		uint64 LifetimeId;
		std::source_location CreationSite;
#endif
		FMonaInvalidationWidgetIndex ArrangementIndex;
		FVector2f Desired{};
		TMonaAttribute<bool, EMonaInvalidateWidgetReason::Visibility> CollapsedAttribute;
		TMonaAttribute<bool, EMonaInvalidateWidgetReason::Paint> EnabledAttribute{true};
		bool bHovered = false;
		bool bVolatilePaint = false;
	};

	template<typename T, EMonaInvalidateWidgetReason Reason, bool AffectsVisibility>
	template<typename F>
	auto TMonaAttribute<T, Reason, AffectsVisibility>::Assign(MWidget& Owner, TAttribute<T> Source, F Changed, std::source_location Site) -> void
	{
		Owner.AssignAttribute(this, std::move(Source), [this, &Owner, Changed = std::move(Changed)](T Next) mutable {
			if (Value == Next) return;
			Value = std::move(Next);
			if constexpr (Reason != EMonaInvalidateWidgetReason::None) Owner.Invalidate(Reason);
			Changed(Value);
		}, AffectsVisibility, Site);
	}

	class MCompoundWidget : public MWidget
	{
	protected:
		auto ReplaceContent(const std::shared_ptr<MWidget>& Child, FMonaSlot Slot = {}) -> bool
		{
			return EditChild(EEdit::Replace, Child, Slot);
		}
	};

	class MFixedPanel : public MWidget
	{
	protected:
		auto AppendChild(const std::shared_ptr<MWidget>& Child) -> bool { return EditChild(EEdit::Append, Child); }
	};

	class MPanel : public MFixedPanel
	{
	public:
		auto AddChild(const std::shared_ptr<MWidget>& Child) -> bool { return AppendChild(Child); }
		auto RemoveChild(const std::shared_ptr<MWidget>& Child) -> bool { return EditChild(EEdit::Remove, Child); }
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
	class TMonaPanel : public MWidget
	{
	public:
		auto AddChild(const std::shared_ptr<MWidget>& Child, Placement Value = {}, FMonaSlot Slot = {}) -> bool
		{
			return EditChild(EEdit::Append, Child, Slot, Value);
		}
		auto SetSlot(const std::shared_ptr<MWidget>& Child, Placement Value, FMonaSlot Slot = {}) -> bool
		{
			return EditChild(EEdit::Configure, Child, Slot, Value);
		}
		auto RemoveChild(const std::shared_ptr<MWidget>& Child) -> bool { return EditChild(EEdit::Remove, Child); }

	protected:
		static auto PlacementOf(const MWidget& Child) -> const Placement& { return std::get<Placement>(Child.PlacementData); }
		static auto LayoutOf(const MWidget& Child) -> const FMonaSlot& { return Child.ParentSlot; }
		static auto Align(const MWidget& Child, FMonaRect Bounds) -> FMonaRect { return Child.AlignIn(Bounds); }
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

	class MListView;
	enum class EMonaItemDropZone { AboveItem, OntoItem, BelowItem };

	// Optional direct child of a keyed list. Selection and keyboard focus belong to the list.
	class MTableRowBase : public MCompoundWidget
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }

	public:
		auto SetContent(const std::shared_ptr<MWidget>& Child, FMonaSlot Slot = {}) -> bool { return ReplaceContent(Child, Slot); }
		MONACORE_API auto GetOwnerList() const -> std::shared_ptr<MListView>;
		MONACORE_API auto GetIndexInList() const -> std::optional<int32>;
		MONACORE_API auto GetItemId() const -> std::optional<FMonaListItemId>;
		MONACORE_API auto IsItemSelected() const -> bool;
		MONACORE_API auto IsItemSelectable() const -> bool;
		MONACORE_API auto HasSelectorFocus() const -> bool;
		MONACORE_API auto GetItemDropZone() const -> std::optional<EMonaItemDropZone>;

	protected:
		// Return the proposed zone, redirect it, or reject with nullopt. Commit only in OnAcceptDrop.
		MONACORE_API virtual auto OnCanAcceptDrop(const FMonaDragDropEvent&, EMonaItemDropZone, FMonaListItemId) const
			-> std::optional<EMonaItemDropZone>;
		MONACORE_API virtual auto OnAcceptDrop(const FMonaDragDropEvent&, EMonaItemDropZone, FMonaListItemId) -> bool;
		auto OnDragLeave(const FMonaDragDropEvent&) -> void override { DropZone.reset(); }
		MONACORE_API auto OnDragOver(const FMonaDragDropEvent& Event) -> bool override;
		MONACORE_API auto OnDrop(const FMonaDragDropEvent& Event) -> bool override;
		MONACORE_API auto OnDragAutoScroll(const FMonaDragDropEvent& Event, float DeltaSeconds) -> void override;
		virtual auto InitializeRow() -> void {}
		virtual auto ResetRow() -> void {}
		MONACORE_API virtual auto OnDragDetected(const FMonaInput&) -> std::shared_ptr<FMonaDragDropOperation>;
		MONACORE_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;

	private:
		friend class MListView;
		MONACORE_API auto IsCaptureGeometryValid() const -> bool override;
		auto ResolveDropZone(const FMonaDragDropEvent& Event) const -> std::optional<EMonaItemDropZone>;
		std::optional<EMonaItemDropZone> DropZone;
		float HoverSeconds = 0;
		std::weak_ptr<MListView> Owner;
		int32 Index = -1;
		FMonaListItemId Item;
		FVector2f PressPosition{};
		uint64 PressRevision = 0;
		bool bDeferred = false;
	};

	// Logical units. Offset and viewport describe the scrolling body only.
	struct FMonaTableScrollMetrics
	{
		float Offset, Viewport, Content;
		auto MaxOffset() const -> float { return std::max(0.f, Content - Viewport); }
		auto ThumbFraction() const -> float { return Content > Viewport ? Viewport / Content : 1.f; }
		auto Position() const -> float { return MaxOffset() > 0 ? std::clamp(Offset / MaxOffset(), 0.f, 1.f) : 0.f; }
	};

	// A vertical virtual viewport. Derived views map visible lines to model items and widgets.
	class MTableViewBase : public MWidget
	{
	public:
		using FOnScrolled = std::function<void(FMonaTableScrollMetrics)>;
		auto GetOffset() const -> float { return Offset; }
		auto GetLineHeight() const -> float { return LineHeight; }
		auto IsPendingRefresh() const -> bool { return bRefresh; }
		// Measured lists use the line height as a minimum and an offscreen estimate.
		MONACORE_API auto GetLineOffset(int32 Index) const -> float;
		MONACORE_API auto GetLineAtOffset(float Position) const -> int32;
		MONACORE_API auto GetContentHeight() const -> float;
		MONACORE_API auto GetScrollMetrics() const -> FMonaTableScrollMetrics;
		MONACORE_API auto SetScrollOffset(float Value) -> bool;
		MONACORE_API auto ScrollBy(float Delta) -> bool;
		MONACORE_API auto SetOnScrolled(FOnScrolled Callback) -> void;
		MONACORE_API auto ScrollAtEdge(FVector2f Position, float DeltaSeconds) -> bool;

	protected:
		MONACORE_API explicit MTableViewBase(float InLineHeight);
		enum class ERowEdge { Start, End };
		MONACORE_API auto InsertRow(ERowEdge Edge, std::shared_ptr<MWidget> Row) -> bool;
		MONACORE_API auto RemoveRow(const std::shared_ptr<MWidget>& Row) -> bool;
		MONACORE_API auto RequestListRefresh() -> void;
		auto GetRefreshVersion() const -> uint64 { return Generation; }
		MONACORE_API auto LineBounds(int32 Index) const -> FMonaRect;
		virtual auto GetLineCount() const -> int32 = 0;
		virtual auto ResolveOffset(bool Reset) -> float { return Offset; }
		virtual auto OnManualScroll() -> void {}
		virtual auto RegenerateItems(int32 Begin, int32 End, bool Reset) -> void = 0;
		MONACORE_API auto UpdateChildrenAfterLayout() -> void override;
		auto ComputeDesiredSize() const -> FVector2f override { return {}; }
		MONACORE_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;

	private:
		auto GetClipping() const -> EMonaClipping final { return EMonaClipping::ClipToBounds; }
		auto IsVerticalScrollOwner() const -> bool final { return true; }
		MONACORE_API auto RevealRect(FMonaRect Target) -> float final;
		auto HasDynamicChildren() const -> bool final { return true; }
		auto ApplyOffset(float Value) -> bool;
		friend class MListView;
		// Empty for uniform tables. Otherwise includes a trailing total-height sentinel.
		std::vector<float> LineOffsets;
		const float LineHeight;
		float Offset = 0, PublishedOffset = 0;
		uint64 Generation = 0;
		bool bRefresh = false;
		FOnScrolled OnScrolled;
	};

	// Fixed-height by default. A generator receives only detached widgets for recycling.
	class MListView : public MTableViewBase
	{
	public:
		using FGenerate = std::function<std::shared_ptr<MWidget>(int32, std::shared_ptr<MWidget>)>;
		using FGenerateItem = std::function<std::shared_ptr<MWidget>(FMonaListItemId, std::shared_ptr<MWidget>)>;
		using FSource = std::shared_ptr<const FMonaListItemsSource>;
		MONACORE_API MListView(float InRowHeight, FGenerate InGenerate);
		MONACORE_API MListView(float InRowHeight, FSource Items, FGenerateItem InGenerate);
		// Count refresh resets index bindings. Snapshot refresh retains rows by identity.
		MONACORE_API auto RefreshItems(int32 Count) -> bool;
		MONACORE_API virtual auto RefreshItems(FSource Items) -> bool;
		auto GetItemsSource() const -> FSource { return Source; }
		// Keyed lists can retain measured heights across source refreshes.
		MONACORE_API auto EnableMeasuredRows() -> void;
		MONACORE_API auto RebuildList() -> void;

		using FSelectionChanged = std::function<void(const FMonaListSelectionModel&, EMonaSelectInfo)>;
		auto GetSelection() const -> const FMonaListSelectionModel& { return Selection; }
		MONACORE_API auto GetSelectedItems() const -> std::vector<FMonaListItemId>;
		MONACORE_API auto SetSelectionMode(EMonaSelectionMode Mode) -> bool;
		MONACORE_API auto SetOnSelectionChanged(FSelectionChanged Callback) -> void;
		// An owner may consume user gestures before the list changes membership.
		enum class ESelectionIntent { Press, Release, Clear, SelectAll, Navigate, Activate };
		enum class EPressResult { Reject, Handle, Defer };
		using FSelectionIntent = std::function<EPressResult(ESelectionIntent, FMonaListItemId, EKeyModFlags)>;
		MONACORE_API auto SetOnSelectionIntent(FSelectionIntent Callback) -> void;
		using FOnMouseButtonDoubleClick = std::function<void(FMonaListItemId)>;
		auto SetOnMouseButtonDoubleClick(FOnMouseButtonDoubleClick Callback) -> void
		{
			if (CanChange()) OnMouseButtonDoubleClick = std::move(Callback);
		}
		// Hosts may reserve Ctrl+Space for an enclosing command scope.
		auto SetControlSpaceSelectionEnabled(bool Enabled) -> void
		{
			if (CanChange()) bControlSpaceSelection = Enabled;
		}
		auto SetSelectAllCommand(std::shared_ptr<const FMonaUICommandInfo> Command) -> void
		{
			if (CanChange()) SelectAllCommand = std::move(Command);
		}
		// Project unique IDs and cursor together. A local highlight is outside selectable ranges.
		MONACORE_API auto SetSelectionProjection(std::span<const FMonaListItemId> Items, FMonaListItemId Cursor,
			FMonaListItemId Local = {}) -> void;
		// Selection commands return whether membership changed.
		MONACORE_API auto SetSelection(FMonaListItemId Item) -> bool;
		MONACORE_API auto SetItemSelection(FMonaListItemId Item, bool Selected) -> bool;
		MONACORE_API auto SetItemsSelection(std::span<const FMonaListItemId> Items, bool Selected) -> bool;
		MONACORE_API auto SelectRange(FMonaListItemId To, bool Additive = false) -> bool;
		MONACORE_API auto SelectAll() -> bool;
		MONACORE_API auto ClearSelection() -> bool;

		MONACORE_API auto RequestScrollIntoView(FMonaListItemId Item) -> bool;
		// Lookups describe mounted rows only. A pending refresh revokes the old mapping.
		// Borrow the mounted rows only until the next layout or source change.
		auto GetRealizedRows() const -> std::span<const std::shared_ptr<MWidget>>
		{
			if (IsPendingRefresh() || Source != BoundSource) return {};
			return GetChildren();
		}
		MONACORE_API auto GetVisibleRow(int32 Index) const -> std::shared_ptr<MWidget>;
		MONACORE_API auto GetVisibleRow(FMonaListItemId Item) const -> std::shared_ptr<MWidget>;
		MONACORE_API auto GetItemId(const MWidget& Row) const -> std::optional<FMonaListItemId>;

	protected:
		auto NotifyDoubleClick(FMonaListItemId Item) -> void
		{
			if (auto Callback = OnMouseButtonDoubleClick) Callback(Item);
		}
		auto CancelRowPress() -> void { ++RowInteractionRevision; }
		// Default table rows defer drag policy to the view. Custom row overrides take priority.
		virtual auto BeginRowDrag(FMonaListItemId) -> std::shared_ptr<FMonaDragDropOperation> { return {}; }
		virtual auto CanDropOnRow(const FMonaDragDropEvent&, EMonaItemDropZone, FMonaListItemId) const -> bool { return false; }
		virtual auto DropOnRow(const FMonaDragDropEvent&, EMonaItemDropZone, FMonaListItemId) -> bool { return false; }
		virtual auto UpdateRowHover(const FMonaDragDropEvent&, EMonaItemDropZone, FMonaListItemId, float) -> void {}
		MONACORE_API auto NavigationSelect(FMonaListItemId Item, const FMonaInput& Event) -> void;
		MONACORE_API auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;
		MONACORE_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;

	private:
		MONACORE_API auto RequestAdjacentRow(const MWidget& Child, bool Reverse) const -> FRowRequest override;
		auto GetLineCount() const -> int32 override { return ItemCount(); }
		auto OnManualScroll() -> void override { ScrollTarget.reset(); }
		MONACORE_API auto ResolveOffset(bool Reset) -> float override;
		MONACORE_API auto RegenerateItems(int32 Begin, int32 End, bool Reset) -> void override;
		friend class MTableRowBase;
		FOnMouseButtonDoubleClick OnMouseButtonDoubleClick;
		uint64 RowInteractionRevision = 0;
		auto MeasureRows() -> float;
		auto UpdateRows(int32 Begin, int32 End, bool Reset) -> void;
		auto SelectOnClick(FMonaListItemId Item, EKeyModFlags Mods) -> void;
		auto RequestRefresh() -> void;
		auto GenerateRow(int32 Index, std::shared_ptr<MWidget> Row) const -> std::shared_ptr<MWidget>;
		using EOperation = FMonaListSelectionModel::EOperation;
		auto SupportsKeyboardFocus() const -> bool override { return Selection.GetMode() != EMonaSelectionMode::None; }
		auto ApplySelection(EOperation Operation, FMonaListItemId Item, EMonaSelectInfo Info) -> bool;
		auto NotifySelection(bool Changed, EMonaSelectInfo Info, bool PresentationChanged = false) -> void;
		FMonaListSelectionModel Selection;
		FSelectionChanged OnSelectionChanged;
		FSelectionIntent OnSelectionIntent;
		std::shared_ptr<const FMonaUICommandInfo> SelectAllCommand;
		FMonaListItemId LocalHighlight;
		auto ItemCount() const -> int32 { return Source ? static_cast<int32>(Source->GetItems().size()) : Count; }
		std::variant<FGenerate, FGenerateItem> Generate;
		FSource Source, BoundSource;
		std::vector<std::shared_ptr<MWidget>> SpareRows;
		std::optional<FMonaListItemId> ScrollTarget;
		int32 Count = 0;
		int32 First = 0;
		bool bControlSpaceSelection = true;
	};

	class MLeafWidget : public MWidget {};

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
