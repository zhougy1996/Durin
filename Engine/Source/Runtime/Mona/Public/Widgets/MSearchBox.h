#pragma once

#include "Widgets/MControls.h"
#include "Widgets/MonaDeclarativeSyntax.h"

namespace Durin
{
	// The host supplies artwork and owns filtering, command routing and selection.
	class MSearchBox final : public MHorizontalBox
	{
	public:
		static constexpr float MinWidth = 22;
		struct FArguments
		{
			MONA_ARGUMENT(FMonaBrush, SearchIcon)
			MONA_ARGUMENT(FMonaBrush, ClearIcon)
			MONA_ARGUMENT(std::string, InitialText)
			MONA_ATTRIBUTE(std::string, HintText, "Search")
			MONA_EVENT(MTextEntry::FTextChanged, OnTextChanged)
			MONA_EVENT(std::function<void()>, OnEditFinished)
		};
		auto GetInput() const -> const std::shared_ptr<MEditableText>& { return Input; }

	private:
		friend struct FMonaBuilder;
		MSearchBox() = default;
		MONA_API auto Construct(const FArguments& Args) -> bool;
		auto HasDynamicChildren() const -> bool override { return true; }
		MONA_API auto UpdateChildrenAfterLayout() -> void override;
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		MONA_API auto OnStyleChanged() -> void override;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		std::shared_ptr<MEditableText> Input;
		std::shared_ptr<MWidget> Magnifier, ClearButton;
	};
}
