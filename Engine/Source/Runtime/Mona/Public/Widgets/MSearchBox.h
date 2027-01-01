#pragma once

#include "Widgets/MEditableText.h"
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
		MONA_API auto Construct(const FArguments& Args) -> void;
		auto GetInput() const -> const std::shared_ptr<MEditableText>& { return Input; }

	private:
		auto HasDynamicChildren() const -> bool override { return true; }
		MONA_API auto UpdateChildrenAfterLayout() -> void override;
		MONA_API auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONA_API auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override;
		MONA_API auto OnStyleChanged() -> void override;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		std::shared_ptr<MEditableText> Input;
		std::shared_ptr<MWidget> Magnifier, ClearButton;
	};
}
