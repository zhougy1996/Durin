#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaTextStyle.h"
#include "MonaAPI.h"
#include "Widgets/MTextBlock.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class MLabel : public MTextBlock
	{
	public:
		struct FArguments
		{
			TAttribute<std::string> Text;
			FName Role = "Label";
			std::optional<FMonaLabelStyle> Style;
		};
		auto Construct(FArguments Args) -> void
		{
			MTextBlock::Construct({std::move(Args.Text)});
			StyleName = Args.Role;
			InitializeStyle(std::move(Args.Style));
		}
		MONA_API auto SetStyleName(FName Value) -> void;
		MONA_API auto SetStyle(FMonaLabelStyle Value) -> void;
		MONA_API auto ClearStyle() -> void;

	private:
		virtual auto ApplyStyle(const FMonaLabelStyle& Value) -> void { ApplyLabel(Value); }
		FName StyleName = "Label";
		std::unique_ptr<FMonaLabelStyle> LocalStyle;

	protected:
		MONA_API auto InitializeStyle(std::optional<FMonaLabelStyle> Value) -> void;
		MONA_API auto OnStyleChanged() -> void override;
	};

	// Wrap long unbroken diagnostics at shaped cluster boundaries, retaining the original text for copy.
	class MWrappedLabel final : public MLabel
	{
	private:
		auto HasDynamicChildren() const -> bool override { return true; }
		MONA_API auto UpdateChildrenAfterLayout() -> void override;
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		mutable Mona::FTextLayout Wrapped;
		float Width = 0;
	};

	// Single-line labels keep the full desired size and source text for search and rename.
	class MEllipsisLabel : public MLabel
	{
	public:
		struct FArguments
		{
			TAttribute<std::string> Text;
			FName Role = "Label";
			std::optional<FMonaLabelStyle> Style;
			EMonaAlign Align = EMonaAlign::Start;
			FMonaOptionalSize Padding;
		};
		auto Construct(FArguments Args) -> void
		{
			Alignment = Args.Align;
			PaddingOverride = Args.Padding;
			MLabel::Construct({std::move(Args.Text), Args.Role, std::move(Args.Style)});
		}
		// An optional ASCII separator gives the final segment priority over the prefix.
		MONA_API auto SetMiddleEllipsis(bool Enabled, char Separator = 0) -> void;
		MONA_API auto GetToolTip() const -> std::shared_ptr<const FMonaToolTip> override;

	protected:
		// Optional search paint uses the same shaped clusters as trailing ellipsis.
		MONA_API auto PaintEllipsized(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip,
			std::string_view Highlight) const -> void;

	private:
		auto ApplyStyle(const FMonaLabelStyle& Value) -> void override
		{
			if (!PaddingOverride.IsSet()) return ApplyLabel(Value);
			auto Style = Value;
			Style.Padding = PaddingOverride.Get();
			Style.HorizontalPadding = {};
			ApplyLabel(Style);
		}
		EMonaAlign Alignment = EMonaAlign::Start;
		FMonaOptionalSize PaddingOverride;
		bool bMiddleEllipsis = false;
		char TailSeparator = 0;
		mutable std::shared_ptr<const FMonaToolTip> OverflowTip;
		auto FitText(float Available) const -> void;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		mutable std::weak_ptr<const Mona::FShapedGlyphSequence> Source;
		mutable Mona::FShapedGlyphSequencePtr Display;
		mutable float Width = -1, MarkerWidth = 0;
	};
}
