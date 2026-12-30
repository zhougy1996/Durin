#include "Widgets/MTileView.h"

namespace Durin
{
	MTileView::MTileView() = default;

	auto MTileView::ResolveOffset(bool Reset) -> float
	{
		const auto Width = GetArrangedGeometry().GetLocalSize().x;
		if (Width > 0)
		{
			const int32 Columns = static_cast<int32>(std::clamp(double(Width) / ItemWidth, 1., double(std::numeric_limits<int32>::max())));
			if (Columns != ItemsPerLine)
			{
				const auto Anchor = CaptureScrollAnchor();
				const auto Cursor = GetSelection().GetSelectorItem();
				const bool Follow = Cursor && GetVisibleRow(*Cursor);
				ItemsPerLine = Columns;
				CancelRowPress();
				Invalidate(EMonaInvalidateWidgetReason::Arrange);
				if (!HasPendingReveal())
				{
					RestoreScrollAnchor(Anchor);
					if (Follow) RequestScrollIntoView(*Cursor);
				}
			}
		}
		return MListViewBase::ResolveOffset(Reset);
	}
}
