#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaComboStyle.h"
#include "MonaAPI.h"
#include "Widgets/MWidget.h"
#include "Widgets/MonaDeclarativeSyntax.h"
#include "Widgets/SComboButton.h"

namespace Durin
{
	// The first option represents an unfiltered view. An optional final command
	// can reset additional filters owned by the host.
	class MFilterButton final : public SComboButton
	{
	public:
		// A missing index requests a reset. Index zero only clears the type.
		using FFilter = std::function<void(std::optional<size_t>)>;
		struct FArguments
		{
			MONA_ARGUMENT(FMonaBrush, Icon)
			MONA_ARGUMENT(std::vector<std::string>, Labels)
			MONA_ARGUMENT(std::string, ResetLabel)
			MONA_ATTRIBUTE(size_t, Selection)
			MONA_ATTRIBUTE(bool, CanReset)
			MONA_ATTRIBUTE(bool, Compact)
			MONA_EVENT(FFilter, OnSelect)
		};
		MONA_API auto Construct(const FArguments& Args) -> void;

	private:
		TMonaAttribute<bool, EMonaInvalidateWidgetReason::None> Compact;
		FMonaBrush Artwork;
		std::shared_ptr<MImage> Image;
		size_t FilterCount = 0;
		MONA_API auto ApplyStyle(const FMonaComboStyle& Value) -> void override;
	};
}
