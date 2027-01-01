#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaButtonStyle.h"
#include "MonaAPI.h"
#include "Widgets/MPressable.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class MLabel;

	// Setters synchronize the display silently. User input requests a change from the owner.
	class MCheckBox final : public MPressable
	{
	public:
		using FChange = std::function<void(bool)>;
		struct FArguments
		{
			std::optional<TAttribute<std::string>> Caption;
			std::shared_ptr<MWidget> Content;
			TAttribute<std::optional<bool>> IsChecked = false;
			FChange OnChanged;
			std::optional<FMonaCheckBoxStyle> Style;
		};
		MONA_API auto Construct(FArguments Args) -> void;
		MONA_API auto SetChecked(TAttribute<std::optional<bool>> Value) -> void;
		auto IsChecked() const -> bool { return Checked.Get() == true; }
		auto IsUndetermined() const -> bool { return !Checked.Get().has_value(); }

	private:
		using MBorder::SetContent;
		auto Activate(EMonaInputSource) -> void override { if (Change) Change(Checked.Get() == false); }
		MONA_API auto ApplyStyle(const FMonaCheckBoxStyle& Style) -> void;
		std::shared_ptr<MHorizontalBox> Row;
		std::shared_ptr<class MStateImage> Indicator;
		std::shared_ptr<MLabel> CaptionLabel;
		FChange Change;
		TMonaAttribute<std::optional<bool>, EMonaInvalidateWidgetReason::None> Checked{false};
		std::unique_ptr<FMonaCheckBoxStyle> LocalStyle;

	protected:
		MONA_API auto InitializeStyle(std::optional<FMonaCheckBoxStyle> Value) -> void;
		MONA_API auto OnStyleChanged() -> void override;
	};
}
