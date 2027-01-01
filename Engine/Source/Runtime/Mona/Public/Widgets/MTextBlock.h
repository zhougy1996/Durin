#pragma once

#include "CoreMinimal.h"
#include "Fonts/MonaTextMetrics.h"
#include "MonaAPI.h"
#include "Styling/MonaTextStyle.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class MTextBlock : public MLeafWidget
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }

	public:
		struct FArguments { TAttribute<std::string> Text; };
		auto Construct(FArguments Args) -> void { MTextBlock::SetText(std::move(Args.Text)); }
		MONA_API virtual auto SetText(TAttribute<std::string> Value) -> void;
		auto GetText() const -> const std::string& { return Text.Get(); }

	protected:
		MONA_API auto GetAttributeDescriptor() const -> const FMonaAttributeDescriptor& override;
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		MONA_API auto ApplyLabel(const FMonaLabelStyle& Value) -> void;
		auto GetStyle() const -> const FMonaLabelStyle& { return Style; }
		MONA_API auto PaintText(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip,
			const Mona::FShapedGlyphSequencePtr& Run) const -> void;
		MONA_API auto ApplyText(std::string Value) -> void;
		virtual auto OnTextUpdated() -> void {}
		auto GetTextLayout() const -> const Mona::FShapedGlyphSequencePtr& { return Layout; }

	private:
		TMonaAttribute<std::string, EMonaInvalidateWidgetReason::MeasureLeaf> Text;
		FMonaLabelStyle Style;
		mutable Mona::FShapedGlyphSequencePtr Layout;
	};
}
