#pragma once

#include "Panels/ConsoleSession.h"

struct ImGuiInputTextCallbackData;

namespace Durin::MainFrame
{
	class FConsolePanel final : public FConsoleSession
	{
	public:
		using FConsoleSession::FConsoleSession;
		auto DrawContents() -> void;
		auto RequestInputFocus() -> void { bRefocusInput = true; }

	private:
		static auto InputTextCallback(ImGuiInputTextCallbackData* Data) -> int;
		auto DrawBody(bool bReceivedRecords) -> void;
		auto RefreshVisibleRecordLayout(float ContentWidth) -> bool;
		auto CopyVisibleRecords() const -> void;
		std::vector<float> VisibleRecordOffsets;
		std::optional<std::string> ContextRecordText;
		bool bRefocusInput = false;
		float VisibleRecordLayoutWidth = 0.0f;
		float VisibleRecordLayoutFontSize = 0.0f;
	};
}
