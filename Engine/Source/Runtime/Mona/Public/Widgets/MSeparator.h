#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaCoreStyle.h"
#include "MonaAPI.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class MSeparator final : public MLeafWidget
	{
	public:
		struct FArguments { std::optional<FMonaBrush> Style; };
		auto Construct(FArguments Args) -> void
		{
			if (Args.Style && Args.Style->IsValid()) LocalStyle = std::move(Args.Style);
			OnStyleChanged();
		}

	private:
		FMonaBrush Brush;
		auto ApplyStyle(const FMonaBrush& Next) -> void
		{
			if (Brush == Next) return;
			const bool Resize = Brush.Size != Next.Size;
			Brush = Next;
			Invalidate(Resize ? EMonaInvalidateWidgetReason::MeasureLeaf : EMonaInvalidateWidgetReason::Paint);
		}
		auto ComputeDesiredSize() const -> FVector2f override { return Brush.Size; }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			Brush.Paint(Out, Bounds, Clip, GetSurfaceScale());
		}
		std::optional<FMonaBrush> LocalStyle;

	protected:
		auto OnStyleChanged() -> void override
		{
			ApplyStyle(LocalStyle ? *LocalStyle : MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaBrush>("Separator"));
		}
	};
}
