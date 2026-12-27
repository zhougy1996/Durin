#pragma once

#include "Widgets/MControls.h"

namespace Durin
{
	// The host supplies artwork and owns filtering, command routing and selection.
	class MSearchBox final : public MHorizontalBox
	{
	public:
		MONA_API static auto Create(std::string Initial, FMonaBrush SearchIcon, FMonaBrush ClearIcon,
			std::string Hint = "Search", std::function<void()> ClearAction = {}) -> std::shared_ptr<MSearchBox>;
		auto GetInput() const -> const std::shared_ptr<MEditableText>& { return Input; }
		// Read the current draft and synchronize the hint and clear affordance.
		MONA_API auto Refresh() -> std::string_view;

	private:
		MONA_API auto OnStyleChanged() -> void override;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		std::shared_ptr<MEditableText> Input;
		bool Focused = false;
		std::shared_ptr<MWidget> Hint, Clear;
	};
}
