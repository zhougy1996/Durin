#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaSplitterStyle.h"
#include "MonaAPI.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	enum class EMonaOrientation { Horizontal, Vertical };

	// A single adjustable boundary embedded in an owner-managed layout.
	// The owner supplies logical limits and keeps the unclamped preference across resizes.
	class MSplitterHandle : public MLeafWidget
	{
	protected:
		explicit MSplitterHandle(EMonaOrientation Axis) : Horizontal(Axis == EMonaOrientation::Horizontal) {}
		struct FRange
		{
			float Extent, Minimum, Maximum, Current, Preference;
		};
		enum class EChange { Preview, Commit, Cancel };
		virtual auto GetRange() const -> FRange = 0;
		virtual auto ChangeShare(float Share, EChange Change) -> void = 0;
		virtual auto ResetShare() -> bool { return false; }
		auto HitWidth() const -> float { return Style.HitWidth; }
		auto IsDragging() const -> bool { return Drag.has_value(); }

		MONA_API auto ApplyStyle(const FMonaSplitterStyle& Value) -> void;
		MONA_API auto OnStyleChanged() -> void override;

	private:
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		MONA_API auto IsCaptureGeometryValid() const -> bool override;
		MONA_API auto OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONA_API auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONA_API auto OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONA_API auto OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONA_API auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override;
		MONA_API auto OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void override;
		auto CancelShare() -> void;
		auto UpdateShare(float Position, bool Done) -> FMonaReply;

		struct FDrag { float Origin; FRange Range; };
		std::optional<FDrag> Drag;
		FMonaSplitterStyle Style;
		bool Horizontal;
	};

	// Pane indices stay stable across collapse and expansion. Content-sized panes
	// use nullopt and keep their desired length during fractional resizes.
	class MSplitter final : public TMonaSlotPanel<FMonaSplitTrack>
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::ClipToBounds; }

	public:
		struct FPane
		{
			std::shared_ptr<MWidget> Content;
			FMonaOptionalSize Share = 1;
			float Minimum = 0;
		};
		// When bound, the owner accepts a request by setting the shares. An
		// unbound splitter commits the drag itself.
		using FOnResizeRequested = std::function<void(size_t Before, float BeforeShare, size_t After, float AfterShare)>;

		struct FArguments
		{
			EMonaOrientation Orientation = EMonaOrientation::Horizontal;
			std::vector<FPane> Panes;
			FOnResizeRequested OnResizeRequested;
		};
		MONA_API auto Construct(FArguments Args) -> void;
		// Restore owner state without committing a user gesture or replacing pane content.
		MONA_API auto SetShare(size_t Index, float Share) -> bool;
		auto GetShare(size_t Index) const -> std::optional<float>
		{
			if (Index >= PaneCount || !SlotAt(Index).Value.Share.IsSet()) return {};
			return SlotAt(Index).Value.Share.Get();
		}
		MONA_API auto SetStyleName(FName Value) -> void;

	private:
		class MHandle;
		struct FLayout
		{
			FMonaRect Bounds;
			float Scale, Thickness, HitWidth;
			std::vector<size_t> Visible;
			std::vector<FMonaSplitTrack> Tracks;
			// Shares and assigned lengths vary during preview. Only external inputs
			// can invalidate a gesture on the fixed set of panes.
			auto Matches(const FLayout& Other) const -> bool
			{
				return Bounds == Other.Bounds && Scale == Other.Scale && Thickness == Other.Thickness
					&& HitWidth == Other.HitWidth && Visible == Other.Visible
					&& std::ranges::equal(Tracks, Other.Tracks, {}, &FMonaSplitTrack::Desired, &FMonaSplitTrack::Desired);
			}
		};
		struct FDrag
		{
			FLayout Initial;
			size_t Boundary;
			float Origin;
			float Left, Right;
			double InitialOffset;
		};

		auto Main(FVector2f Size) const -> float { return Horizontal ? Size.x : Size.y; }
		auto Cross(FVector2f Size) const -> float { return Horizontal ? Size.y : Size.x; }
		auto Point(float Along, float Across) const -> FVector2f
		{
			return Horizontal ? FVector2f{Along, Across} : FVector2f{Across, Along};
		}
		MONA_API auto ApplyStyle(const FMonaSplitterStyle& Value) -> void;
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;
		auto BeginResize(size_t Boundary, FVector2f Point) -> bool;
		auto CancelResize(size_t Boundary) -> void;
		auto Resize(size_t Boundary, FVector2f Point, bool Commit) -> FMonaReply;

		bool Horizontal;
		FMonaSplitterStyle Style;
		size_t PaneCount = 0;
		FOnResizeRequested OnResizeRequested;
		mutable FLayout Layout{};
		std::optional<FDrag> Drag;
		FName StyleName = "Splitter";

	protected:
		MONA_API auto OnStyleChanged() -> void override;
	};
}
