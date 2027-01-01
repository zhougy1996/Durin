#include "Widgets/MListViewBase.h"

namespace Durin
{
	auto MListViewBase::ResolveTileOffset(float ItemWidth, bool Reset) -> float
	{
		const auto Width = GetArrangedGeometry().GetLocalSize().x;
		if (Width > 0)
		{
			const int32 Columns = static_cast<int32>(std::clamp(double(Width) / ItemWidth, 1., double(std::numeric_limits<int32>::max())));
			if (Columns != ItemsPerLine)
			{
				const int32 Anchor = GetLineAtOffset(GetOffset()) * ItemsPerLine;
				const float Within = GetOffset() - GetLineOffset(Anchor / ItemsPerLine);
				const auto Cursor = SelectorIndex();
				const bool Follow = Cursor && GetVisibleRow(*Cursor);
				ItemsPerLine = Columns;
				++RowInteractionRevision;
				Invalidate(EMonaInvalidateWidgetReason::Arrange);
				if (!HasPendingReveal())
				{
					SetScrollOffset(GetLineOffset(Anchor / ItemsPerLine) + Within);
					if (Follow) ScrollToRow(*Cursor);
				}
			}
		}
		return ResolveListOffset(Reset);
	}
}
