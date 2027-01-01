#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaComboStyle.h"
#include "MonaAPI.h"
#include "Widgets/MWidget.h"
#include "Widgets/MonaDeclarativeSyntax.h"
#include "Widgets/SComboButton.h"

namespace Durin
{
	class MComboBox final : public SComboButton
	{
	public:
		struct FArguments
		{
			MONA_ARGUMENT(std::string, Caption)
			MONA_ARGUMENT(std::vector<std::string>, Options)
			MONA_ATTRIBUTE(std::optional<size_t>, Selection)
			MONA_ATTRIBUTE(std::string, FallbackText)
			MONA_EVENT(FSelect, OnSelect)
			MONA_ARGUMENT(std::optional<FMonaComboStyle>, Style)
		};
		MONA_API auto Construct(FArguments Args) -> void;
		MONA_API auto SetSelection(TAttribute<std::optional<size_t>> Index, TAttribute<std::string> FallbackText = {}) -> void;
		// Opt in for short, fixed option sets in auto-sized toolbars.
		MONA_API auto SetFitOptions(bool Enabled) -> void;
		auto GetSelection() const -> std::optional<size_t> { return Selected.Get(); }

	private:
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		bool bFitOptions = false;
		TMonaAttribute<std::string, EMonaInvalidateWidgetReason::None> Fallback;
	};
}
