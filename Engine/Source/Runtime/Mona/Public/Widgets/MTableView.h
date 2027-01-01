#pragma once

#include "Widgets/MHeaderRow.h"
#include "Widgets/MTableViewBase.h"

namespace Durin
{
	enum class EMonaTableScrollBar { Auto, Always, Hidden };

	// Pinned chrome and virtual body are siblings. The body owns the only scroll offset.
	class MTableView final : public MFixedPanel
	{
	public:
		struct FArguments
		{
			std::shared_ptr<MTableViewBase> Body;
			std::shared_ptr<MHeaderRow> Header;
			EMonaTableScrollBar Visibility = EMonaTableScrollBar::Auto;
		};
		MONA_API MTableView();
		MONA_API auto Construct(FArguments Args) -> void;
		auto GetHeaderRow() const -> std::shared_ptr<MHeaderRow> { return Header; }
		auto GetBody() const -> std::shared_ptr<MTableViewBase> { return Body; }
		auto GetScrollBar() const -> std::shared_ptr<MWidget> { return ScrollBar; }
		MONA_API auto SetScrollBarVisibility(EMonaTableScrollBar Value) -> void;

	private:
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;
		MONA_API auto OnMouseWheel(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		std::shared_ptr<MTableViewBase> Body;
		std::shared_ptr<MHeaderRow> Header;
		std::shared_ptr<MWidget> ScrollBar;
		EMonaTableScrollBar Visibility = EMonaTableScrollBar::Auto;
	};
}
