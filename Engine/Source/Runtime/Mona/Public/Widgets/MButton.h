#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaButtonStyle.h"
#include "MonaAPI.h"
#include "Widgets/MPressable.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class MLabel;

	class MButton final : public MPressable
	{
	public:
		struct FArguments
		{
			std::optional<TAttribute<std::string>> Caption;
			std::function<void()> OnClick;
			std::optional<FMonaButtonStyle> Style;
			std::shared_ptr<MWidget> Content;
			FMonaSlot Layout;
			std::function<void(bool)> OnHoverChanged;
		};
		MONA_API auto Construct(FArguments Args) -> void;
		MONA_API auto SetText(TAttribute<std::string> Caption) -> void;
		auto SetOnHoverChanged(std::function<void(bool)> Handler) -> void { HoverChanged = std::move(Handler); }
		MONA_API auto GetCaption() const -> std::string;
		MONA_API auto SetStyleName(FName Value) -> void;
		MONA_API auto SetStyle(FMonaButtonStyle Value) -> void;
		MONA_API auto ClearStyle() -> void;

	private:
		auto Activate(EMonaInputSource) -> void override { if (Click) Click(); }
		MONA_API auto ApplyStyle(const FMonaButtonStyle& Style) -> void;
		auto OnHoverChanged(bool Inside) -> void override { if (HoverChanged) HoverChanged(Inside); }
		std::function<void(bool)> HoverChanged;
		std::weak_ptr<MLabel> CaptionLabel;
		std::function<void()> Click;
		FName StyleName = "Button";
		std::unique_ptr<FMonaButtonStyle> LocalStyle;

	protected:
		MONA_API auto InitializeStyle(std::optional<FMonaButtonStyle> Value) -> void;
		MONA_API auto OnStyleChanged() -> void override;
	};
}
