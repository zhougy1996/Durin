#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Styling/MonaStyle.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	enum class EMonaOrientation { Horizontal, Vertical };

	// Pane indices stay stable across collapse and expansion. Content-sized panes
	// use nullopt and keep their desired length during fractional resizes.
	class MSplitter final : public TMonaStyled<MFixedPanel, &FMonaStyles::Splitter>
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::ClipToBounds; }

	public:
		struct FPane
		{
			std::shared_ptr<MWidget> Content;
			std::optional<float> Share = 1.f;
			float Minimum = 0;
		};
		using FFinished = std::function<void(size_t Before, float BeforeShare, size_t After, float AfterShare)>;

		MONA_API static auto Create(EMonaOrientation Orientation, std::vector<FPane> Panes, FFinished Finished = {})
			-> std::shared_ptr<MSplitter>;
		// Restore owner state without committing a user gesture or replacing pane content.
		MONA_API auto SetShare(size_t Index, float Share) -> bool;
		auto GetShare(size_t Index) const -> std::optional<float> { return Sizes.at(Index).Share; }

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
		std::vector<FMonaSplitTrack> Sizes;
		FFinished Finished;
		mutable FLayout Layout{};
		std::optional<FDrag> Drag;
	};
}
