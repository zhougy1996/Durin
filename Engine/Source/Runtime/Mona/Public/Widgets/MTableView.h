#pragma once

#include "Widgets/MHeaderRow.h"
#include "Widgets/MListView.h"

namespace Durin
{
	enum class EMonaTableScrollBar { Auto, Always, Hidden };

	// Pinned chrome and virtual body are siblings. The body owns the only scroll offset.
	class MTableView final : public MFixedPanel
	{
	public:
		MONA_API static auto Create(std::shared_ptr<MTableViewBase> Body, std::shared_ptr<MHeaderRow> Header = {},
			EMonaTableScrollBar Visibility = EMonaTableScrollBar::Auto) -> std::shared_ptr<MTableView>;
		auto GetHeaderRow() const -> std::shared_ptr<MHeaderRow> { return Header; }
		auto GetBody() const -> std::shared_ptr<MTableViewBase> { return Body; }
		auto GetScrollBar() const -> std::shared_ptr<MWidget> { return ScrollBar; }
		MONA_API auto SetScrollBarVisibility(EMonaTableScrollBar Value) -> void;

	private:
		MTableView() = default;
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		std::shared_ptr<MTableViewBase> Body;
		std::shared_ptr<MHeaderRow> Header;
		std::shared_ptr<MWidget> ScrollBar;
		EMonaTableScrollBar Visibility = EMonaTableScrollBar::Auto;
	};
}
