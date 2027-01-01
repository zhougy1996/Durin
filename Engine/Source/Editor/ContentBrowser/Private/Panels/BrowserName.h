#pragma once

#include "Widgets/MEditableText.h"

namespace Durin::ContentBrowser::Private
{
	class MBrowserName final : public MTextEntry
	{
	public:
		struct FArguments { std::string Text; };
		auto Construct(FArguments Args) -> void { MTextEntry::Construct(std::move(Args.Text), {}); }
		std::function<void()> Submit;
		auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
		{
			if (Event.IsCancel()) return FMonaReply::Unhandled();
			if (Event.IsSubmit())
			{
				Submit();
				return FMonaReply::Handled();
			}
			return MTextEntry::OnKeyDown(Geometry, Event);
		}

		auto OnFocusReceived(const FMonaGeometry& Geometry, const FMonaFocusEvent& Event) -> FMonaReply override
		{
			BeginText(GetText(), true);
			return MTextEntry::OnFocusReceived(Geometry, Event);
		}
		auto AcceptText(const std::string& Text, EMonaTextCommit) -> bool override
		{
			SetText(Text);
			return true;
		}
	};
}
