#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaStyle.h"
#include "Widgets/MTreeView.h"

namespace Durin
{
	// Put in an auto-width slot before the label in a table row or a single tree column.
	class MTreeExpander final : public TMonaStyled<MLeafWidget, &FMonaStyles::TreeExpander>
	{
	public:
		explicit MTreeExpander(float InIndent = 16.f, bool InGuides = false)
			: Indent(std::isfinite(InIndent) ? std::max(0.f, InIndent) : 16.f), Guides(InGuides) { InitializeStyle({}); }

	private:
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }
		auto HasDynamicChildren() const -> bool override { return true; }
		MONA_API auto UpdateChildrenAfterLayout() -> void override;
		MONA_API auto ApplyStyle(const FMonaIconStyle& Value) -> void override;
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		auto ArrowBounds(FMonaRect Bounds) const -> FMonaRect;
		FMonaIconStyle Style;
		float Indent;
		bool Guides;
		int32 Depth = 0;
		std::weak_ptr<MTableRowBase> Row;
		bool bBranch = false;
		bool bExpanded = false;
	};
}
