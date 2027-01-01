#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaIconStyle.h"
#include "Widgets/MTableRowBase.h"

namespace Durin
{
	// Put in an auto-width slot before the label in a table row or a single tree column.
	class MTreeExpander final : public MLeafWidget
	{
	public:
		struct FArguments
		{
			float Indent = 16;
			bool Guides = false;
		};
		auto Construct(FArguments Args) -> void
		{
			Indent = std::isfinite(Args.Indent) ? std::max(0.f, Args.Indent) : 16.f;
			Guides = Args.Guides;
			OnStyleChanged();
		}

	private:
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }
		auto HasDynamicChildren() const -> bool override { return true; }
		MONA_API auto UpdateChildrenAfterLayout() -> void override;
		MONA_API auto ApplyStyle(const FMonaIconStyle& Value) -> void;
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		auto OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			return OnMouseButtonDown(Geometry, Event);
		}

		MONA_API auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		auto ArrowBounds(FMonaRect Bounds) const -> FMonaRect;
		FMonaIconStyle Style;
		float Indent;
		bool Guides;
		int32 Depth = 0;
		std::weak_ptr<MTableRowBase> Row;
		bool bBranch = false;
		bool bExpanded = false;

	protected:
		MONA_API auto OnStyleChanged() -> void override;
	};
}
