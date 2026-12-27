#pragma once

#include "Widgets/MControls.h"

namespace Durin::ContentBrowser::Private
{
	class MBrowserName final : public MTextEntry
	{
	public:
		explicit MBrowserName(std::string Initial) : MTextEntry(std::move(Initial), {}) {}
		auto CurrentName() const -> std::string_view { return IsEditingText() ? GetDraft() : std::string_view(GetText()); }
		std::function<void()> Submit;
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.IsCancel()) return {};
			if (Event.Type == EMonaInput::FocusReceived) BeginText(GetText(), true);
			if (Event.IsSubmit())
			{
				Submit();
				return {true};
			}
			return MTextEntry::OnInput(Event);
		}
		auto AcceptText(const std::string& Text, EMonaTextCommit) -> bool override
		{
			SetText(Text);
			return true;
		}
	};
}
