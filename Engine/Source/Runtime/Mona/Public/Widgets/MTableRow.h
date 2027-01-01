#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaTableStyle.h"
#include "MonaAPI.h"
#include "Widgets/MTableRowBase.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class MTableRow : public MTableRowBase
	{
	public:
		MTableRow() { OnStyleChanged(); }
		MONA_API auto SetStyleName(FName Value) -> void;

	protected:
		MONA_API auto ApplyStyle(const FMonaTableRowStyle& Value) -> void;
		MONA_API auto OnPaintDragOver(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		MONA_API auto OnStyleChanged() -> void override;

	private:
		FMonaTableRowStyle Style;
		FName StyleName = "TableRow";
	};
}
