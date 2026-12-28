#pragma once

#include "Widgets/MControls.h"
#include "Widgets/MonaDeclarativeSyntax.h"

namespace Durin
{
	// The host supplies artwork and owns filtering, command routing and selection.
	class MSearchBox final : public MHorizontalBox
	{
	public:
		struct FArguments
		{
			MONA_ARGUMENT(FMonaBrush, SearchIcon)
			MONA_ARGUMENT(FMonaBrush, ClearIcon)
			MONA_ARGUMENT(std::string, InitialText)
			MONA_ATTRIBUTE(std::string, HintText, "Search")
			MONA_EVENT(MTextEntry::FTextChanged, OnTextChanged)
			MONA_EVENT(std::function<void()>, OnEditFinished)
		};
		MONA_API static auto Create(const FArguments& Args) -> std::shared_ptr<MSearchBox>;
		auto GetInput() const -> const std::shared_ptr<MEditableText>& { return Input; }

	private:
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		MONA_API auto OnStyleChanged() -> void override;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		std::shared_ptr<MEditableText> Input;
	};
}
