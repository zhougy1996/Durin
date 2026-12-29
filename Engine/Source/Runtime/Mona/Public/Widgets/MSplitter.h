#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Styling/MonaStyle.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	enum class EMonaOrientation { Horizontal, Vertical };

	// A single adjustable boundary embedded in an owner-managed layout.
	// The owner supplies logical limits and keeps the unclamped preference across resizes.
	class MSplitterHandle : public TMonaStyled<MLeafWidget, &FMonaStyles::Splitter>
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

	private:
		MONA_API auto ApplyStyle(const FMonaSplitterStyle& Value) -> void override;
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		MONA_API auto IsCaptureGeometryValid() const -> bool override;
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;

		struct FDrag { float Origin; FRange Range; };
		std::optional<FDrag> Drag;
		FMonaSplitterStyle Style;
		bool Horizontal;
	};

	// Pane indices stay stable across collapse and expansion. Content-sized panes
	// use nullopt and keep their desired length during fractional resizes.
	class MSplitter final : public TMonaStyled<TMonaSlotPanel<FMonaSplitTrack>, &FMonaStyles::Splitter>
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::ClipToBounds; }

	public:
		struct FPane
		{
			std::shared_ptr<MWidget> Content;
			std::optional<float> Share = 1.f;
			float Minimum = 0;
		};
		// When bound, the owner accepts a request by setting the shares. An
		// unbound splitter commits the drag itself.
		using FOnResizeRequested = std::function<void(size_t Before, float BeforeShare, size_t After, float AfterShare)>;

		using FRequired = EMonaOrientation;
		struct FArguments
		{
			std::vector<FPane> Panes;
			FOnResizeRequested OnResizeRequested;
		};
		// Restore owner state without committing a user gesture or replacing pane content.
		MONA_API auto SetShare(size_t Index, float Share) -> bool;
		auto GetShare(size_t Index) const -> std::optional<float> { return Index < PaneCount ? SlotAt(Index).Value.Share : std::nullopt; }

	private:
		friend struct FMonaBuilder;
		MONA_API auto Construct(FArguments Args) -> bool;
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

		explicit MSplitter(EMonaOrientation Axis) : Horizontal(Axis == EMonaOrientation::Horizontal) {}
		auto Main(FVector2f Size) const -> float { return Horizontal ? Size.x : Size.y; }
		auto Cross(FVector2f Size) const -> float { return Horizontal ? Size.y : Size.x; }
		auto Point(float Along, float Across) const -> FVector2f
		{
			return Horizontal ? FVector2f{Along, Across} : FVector2f{Across, Along};
		}
		MONA_API auto ApplyStyle(const FMonaSplitterStyle& Value) -> void override;
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;
		auto Resize(size_t Boundary, const FMonaInput& Event) -> FMonaReply;

		bool Horizontal;
		FMonaSplitterStyle Style;
		size_t PaneCount = 0;
		FOnResizeRequested OnResizeRequested;
		mutable FLayout Layout{};
		std::optional<FDrag> Drag;
	};
}
