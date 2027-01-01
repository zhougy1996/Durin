#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaFrameStyle.h"
#include "Styling/MonaCoreStyle.h"
#include "MonaAPI.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class MBorder : public MCompoundWidget
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }

	public:
		struct FArguments
		{
			std::optional<FMonaFrameStyle> Style;
			std::shared_ptr<MWidget> Content;
			FMonaSlot Layout;
		};
		auto Construct(FArguments Args) -> void
		{
			if (Args.Style) SetFrameStyle(std::move(*Args.Style));
			require(SetContent(Args.Content, Args.Layout));
		}
		auto SetContent(const std::shared_ptr<MWidget>& Content, FMonaSlot Slot = {}) -> bool
		{
			return ReplaceContent(Content, Slot);
		}
		MONA_API auto SetFrameStyle(FMonaFrameStyle Style) -> void;
		auto ClearFrameStyle() -> void
		{
			if (!CanChange()) return;
			LocalFrame.reset();
			OnStyleChanged();
		}

	protected:
		auto OnStyleChanged() -> void override { ApplyFrame(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaFrameStyle>("Border")); }
		MONA_API auto ApplyFrame(const FMonaFrameStyle& Style) -> void;
		virtual auto IsPressed() const -> bool { return false; }
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;

	private:
		std::unique_ptr<FMonaFrameStyle> LocalFrame;
		FMonaFrameStyle Frame;
	};
}
