#include "Panels/ConsolePanel.h"
#include "Panels/ConsolePanelLayout.h"
#include "Icons/FontAwesomeIcons.h"
#include "MonaImGui.h"

namespace Durin::MainFrame
{
	namespace
	{
		auto DrawToolbarIconButton(const char* Icon, const char* Id) -> bool
		{
			return MonaImGui::ToolbarIconButton(Icon, Id);
		}

		auto LevelInitial(ELogLevel Level) -> const char*
		{
			switch (Level)
			{
			case ELogLevel::Trace: return "T";
			case ELogLevel::Debug: return "D";
			case ELogLevel::Info: return "I";
			case ELogLevel::Warn: return "W";
			case ELogLevel::Error: return "E";
			case ELogLevel::Fatal: return "F";
			default: return "?";
			}
		}

		auto LevelColor(ELogLevel Level) -> ImVec4
		{
			switch (Level)
			{
			case ELogLevel::Trace: return ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
			case ELogLevel::Debug: return MonaImGui::GetThemeColor(MonaImGui::EUIThemeColor::Info);
			case ELogLevel::Info: return MonaImGui::GetThemeColor(MonaImGui::EUIThemeColor::Success);
			case ELogLevel::Warn: return MonaImGui::GetThemeColor(MonaImGui::EUIThemeColor::Warning);
			case ELogLevel::Error: return MonaImGui::GetThemeColor(MonaImGui::EUIThemeColor::Error);
			case ELogLevel::Fatal: return MonaImGui::GetThemeColor(MonaImGui::EUIThemeColor::Error);
			default: return {1.0f, 1.0f, 1.0f, 1.0f};
			}
		}

		auto MeasureLogPrefixWidth(const FLogRecord& Record) -> float
		{
			const float Spacing = MonaImGui::GetUIStyleMetrics().SpacingS;
			const std::array<char, 16> TimeText = FormatTime(Record);
			const std::string Category = std::format("[{}]", Record.GetCategory());
			return ImGui::CalcTextSize(TimeText.data()).x + Spacing
				+ ImGui::CalcTextSize("W").x + Spacing
				+ ImGui::CalcTextSize(Category.c_str()).x + Spacing;
		}

		auto DrawLogRecord(const FLogRecord& Record) -> void
		{
			const float ContentWidth = std::max(1.0f, ImGui::GetContentRegionAvail().x);
			const std::array<char, 16> TimeText = FormatTime(Record);
			const float Spacing = MonaImGui::GetUIStyleMetrics().SpacingS;
			ImGui::TextColored(MonaImGui::GetThemeColor(MonaImGui::EUIThemeColor::ConsoleTimestamp), "%s", TimeText.data());
			ImGui::SameLine(0.0f, Spacing);
			const float LevelStartX = ImGui::GetCursorPosX();
			const char* LevelText = LevelInitial(Record.Level);
			const float LevelSlotWidth = ImGui::CalcTextSize("W").x;
			const float LevelTextWidth = ImGui::CalcTextSize(LevelText).x;
			ImGui::SetCursorPosX(LevelStartX + (LevelSlotWidth - LevelTextWidth) * 0.5f);
			const ImVec4 Color = LevelColor(Record.Level);
			ImGui::TextColored(Color, "%s", LevelText);
			// A subtle second pass gives narrow glyphs such as "I" enough weight to read as a level marker.
			ImGui::GetWindowDrawList()->AddText(
				ImGui::GetItemRectMin() + ImVec2(MonaImGui::ScaleUI(0.6f), 0.0f), ImGui::ColorConvertFloat4ToU32(Color), LevelText);
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("%s", LevelName(Record.Level));
			ImGui::SameLine(LevelStartX + LevelSlotWidth, Spacing);
			const std::string_view Category = Record.GetCategory();
			ImGui::TextColored(MonaImGui::GetThemeColor(MonaImGui::EUIThemeColor::ConsoleModule), "[%.*s]",
				static_cast<int>(Category.size()), Category.data());
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
			{
				ImGui::BeginTooltip();
				ImGui::Text("Module: %s", Record.Module.c_str());
				if (!Record.ThreadName.empty())
					ImGui::Text("Thread: %s (%u)", Record.ThreadName.c_str(), Record.ThreadId);
				else if (Record.ThreadId != 0)
					ImGui::Text("Thread: %u", Record.ThreadId);
				if (!Record.File.empty()) ImGui::Text("Source: %s:%u", Record.File.c_str(), Record.Line);
				ImGui::EndTooltip();
			}
			const float RemainingWidth = ContentWidth - MeasureLogPrefixWidth(Record);
			const float MinimumInlineMessageWidth = std::min(
				MonaImGui::ScaleUI(160.0f), ContentWidth * 0.45f);
			if (RemainingWidth >= MinimumInlineMessageWidth)
				ImGui::SameLine(0.0f, Spacing);
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextUnformatted(Record.Message.c_str());
			ImGui::PopTextWrapPos();
		}

		auto MeasureLogRecordHeight(const FLogRecord& Record, float ContentWidth) -> float
		{
			const float PrefixWidth = MeasureLogPrefixWidth(Record);
			const float MessageWidth = std::max(ImGui::GetFontSize(), ContentWidth - PrefixWidth);
			const float MinimumInlineMessageWidth = std::min(
				MonaImGui::ScaleUI(160.0f), ContentWidth * 0.45f);
			if (ContentWidth - PrefixWidth >= MinimumInlineMessageWidth)
				return std::max(ImGui::GetTextLineHeight(),
					ImGui::CalcTextSize(Record.Message.c_str(), nullptr, false, MessageWidth).y);
			return ImGui::GetTextLineHeight() + ImGui::GetStyle().ItemSpacing.y
				+ std::max(ImGui::GetTextLineHeight(),
					ImGui::CalcTextSize(Record.Message.c_str(), nullptr, false, ContentWidth).y);
		}

		auto MeasureConsoleRecordHeight(const FConsoleRecord& Record, float ContentWidth) -> float
		{
			if (Record.Type == EConsoleRecordType::Log)
				return MeasureLogRecordHeight(Record.Log, ContentWidth);
			return std::max(ImGui::GetTextLineHeight(),
				ImGui::CalcTextSize(Record.Text.c_str(), nullptr, false,
					std::max(ImGui::GetFontSize(), ContentWidth)).y);
		}

		auto DrawConsoleRecord(const FConsoleRecord& Record) -> void
		{
			if (Record.Type == EConsoleRecordType::Log)
			{
				DrawLogRecord(Record.Log);
				return;
			}
			const ImVec4 Color = Record.Type == EConsoleRecordType::Command ? MonaImGui::GetThemeColor(MonaImGui::EUIThemeColor::Info) :
				Record.Type == EConsoleRecordType::HistoryGap ? MonaImGui::GetThemeColor(MonaImGui::EUIThemeColor::Warning) :
				Record.Type == EConsoleRecordType::Error ? MonaImGui::GetThemeColor(MonaImGui::EUIThemeColor::Error) :
				ImGui::GetStyleColorVec4(ImGuiCol_Text);
			ImGui::PushStyleColor(ImGuiCol_Text, Color);
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextUnformatted(Record.Text.c_str());
			ImGui::PopTextWrapPos();
			ImGui::PopStyleColor();
		}

	}

	auto FConsolePanel::DrawContents() -> void
	{
		const bool bHadNewConsoleRecords = std::exchange(bHasNewConsoleRecords, false);
		UnreadImportantRecordCount = 0;
		DrawBody(bHadNewConsoleRecords);
	}

	auto FConsolePanel::DrawBody(bool bReceivedRecords) -> void
	{
		if (DrawToolbarIconButton(Icons::Gear, "ConsoleOptionsButton")) ImGui::OpenPopup("ConsoleOptions");
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("Options");
		if (ImGui::BeginPopup("ConsoleOptions"))
		{
			ImGui::Checkbox("Auto Scroll", &bAutoScroll);
			ImGui::EndPopup();
		}
		ImGui::SameLine();
		if (DrawToolbarIconButton(Icons::ArrowDown, "ConsoleScrollToLatest")) RequestScrollToLatest();
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("Scroll to latest record");
		ImGui::SameLine();
		if (DrawToolbarIconButton(Icons::Copy, "ConsoleCopyVisible")) CopyVisibleRecords();
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("Copy visible records");
		ImGui::SameLine();
		if (DrawToolbarIconButton(Icons::Trash, "ConsoleClear")) Clear();
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("Clear console");
		ImGui::SameLine();
		ImGui::SetNextItemWidth(ImGui::CalcTextSize("Level: Debug").x
			+ ImGui::GetStyle().FramePadding.x * 2.0f + ImGui::GetFrameHeight());
		const std::string LevelPreview = std::format("Level: {}", LevelName(MinimumLogLevel));
		if (ImGui::BeginCombo("###ConsoleMinimumLogLevel", LevelPreview.c_str()))
		{
			for (int Index = static_cast<int>(ELogLevel::Trace); Index <= static_cast<int>(ELogLevel::Fatal); ++Index)
			{
				const ELogLevel Level = static_cast<ELogLevel>(Index);
				const bool bSelected = Level == MinimumLogLevel;
				ImGui::PushStyleColor(ImGuiCol_Text, LevelColor(Level));
				if (ImGui::Selectable(LevelName(Level), bSelected))
				{
					MinimumLogLevel = Level;
					MarkRecordsChanged();
				}
				ImGui::PopStyleColor();
				if (bSelected) ImGui::SetItemDefaultFocus();
			}
			ImGui::EndCombo();
		}
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
			ImGui::SetTooltip("Show logs at the selected level and above. Trace shows all logs.");
		ImGui::SameLine();
		ImGui::SetNextItemWidth(-1.0f);
		if (ImGui::InputTextWithHint("###ConsoleSearch", "Search output...", SearchText.data(), SearchText.size())) MarkRecordsChanged();
		ImGui::Separator();

		const float InputHeight = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
		if (ImGui::BeginChild("ConsoleRecords", ImVec2(0, -InputHeight)))
		{
			const float ScrollY = ImGui::GetScrollY();
			const float PreviousMaxY = ImGui::GetScrollMaxY();
			RefreshVisibleRecords();
			const float ContentWidth = std::max(1.0f, ImGui::GetContentRegionAvail().x);
			const bool bLayoutChanged = RefreshVisibleRecordLayout(ContentWidth);
			if (ImGui::IsMouseReleased(ImGuiMouseButton_Right)
				&& ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup))
			{
				ContextRecordText.reset();
				const ImVec2 Start = ImGui::GetCursorScreenPos();
				const ImVec2 End(Start.x + ContentWidth, Start.y + VisibleRecordOffsets.back());
				if (ImGui::IsMouseHoveringRect(Start, End))
				{
					const float OffsetY = ImGui::GetMousePos().y - Start.y;
					const auto Next = std::upper_bound(VisibleRecordOffsets.begin(), VisibleRecordOffsets.end(), OffsetY);
					if (Next != VisibleRecordOffsets.begin() && Next != VisibleRecordOffsets.end())
					{
						const size_t VisibleIndex = static_cast<size_t>(Next - VisibleRecordOffsets.begin() - 1);
						// Keep the clicked text even if incoming records move or evict the row.
						ContextRecordText = FormatConsoleRecord(GetRecords()[VisibleRecordIndices[VisibleIndex]]);
					}
				}
			}
			if (VisibleRecordIndices.empty())
			{
				ImGui::TextDisabled("%s", GetRecords().empty() ? "No console records." : "No records match the current filters.");
			}
			else
			{
				const bool bShouldFollow = ScrollToLatestFrames > 0
					|| ShouldFollowConsole(ScrollY, PreviousMaxY, bAutoScroll, bReceivedRecords || bLayoutChanged);
				const float RecordsStartY = ImGui::GetCursorPosY();
				const FConsoleVisibleRange Range = ResolveConsoleVisibleRange(
					VisibleRecordOffsets, ScrollY, ImGui::GetWindowHeight());
				for (size_t VisibleIndex = Range.Begin; VisibleIndex < Range.End; ++VisibleIndex)
				{
					ImGui::SetCursorPosY(RecordsStartY + VisibleRecordOffsets[VisibleIndex]);
					DrawConsoleRecord(GetRecords()[VisibleRecordIndices[VisibleIndex]]);
				}
				ImGui::SetCursorPosY(RecordsStartY + VisibleRecordOffsets.back());
				ImGui::Dummy(ImVec2(0.0f, 0.0f));
				if (bShouldFollow) ImGui::SetScrollHereY(1.0f);
			}
			if (ScrollToLatestFrames > 0) --ScrollToLatestFrames;
			if (ImGui::BeginPopupContextWindow("ConsoleRecordsContext", ImGuiPopupFlags_MouseButtonRight))
			{
				if (ContextRecordText && ImGui::MenuItem("Copy Record")) ImGui::SetClipboardText(ContextRecordText->c_str());
				if (ImGui::MenuItem("Copy Visible")) CopyVisibleRecords();
				if (ImGui::MenuItem("Clear")) Clear();
				ImGui::EndPopup();
			}
			else ContextRecordText.reset();
		}
		ImGui::EndChild();

		ImGui::Separator();
		ImGui::AlignTextToFramePadding();
		ImGui::TextColored(MonaImGui::GetThemeColor(MonaImGui::EUIThemeColor::Info), ">");
		ImGui::SameLine(0.0f, MonaImGui::GetUIStyleMetrics().SpacingM);
		ImGui::SetNextItemWidth(-1.0f);
		const ImGuiInputTextFlags Flags = ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackCompletion | ImGuiInputTextFlags_CallbackHistory;
		if (bRefocusInput)
		{
			ImGui::SetKeyboardFocusHere();
			bRefocusInput = false;
		}
		if (ImGui::InputTextWithHint("###ConsoleInput", "Command (Enter: run, Tab: autocomplete, Up/Down: history)", CommandText.data(), CommandText.size(), Flags, InputTextCallback, this))
		{
			ExecuteCommand(CommandText.data());
			CommandText.fill('\0');
			bRefocusInput = true;
		}
	}

	auto FConsolePanel::InputTextCallback(ImGuiInputTextCallbackData* Data) -> int
	{
		auto* Panel = static_cast<FConsolePanel*>(Data->UserData);
		if (Data->EventFlag == ImGuiInputTextFlags_CallbackHistory)
		{
			if (const auto Text = Panel->Recall(Data->EventKey == ImGuiKey_UpArrow))
			{
				Data->DeleteChars(0, Data->BufTextLen);
				Data->InsertChars(0, Text->c_str());
			}
		}
		else if (Data->EventFlag == ImGuiInputTextFlags_CallbackCompletion)
		{
			const auto Suffix = Panel->Complete({Data->Buf, static_cast<size_t>(Data->CursorPos)});
			Data->InsertChars(Data->CursorPos, Suffix.c_str());
		}
		return 0;
	}

	auto FConsolePanel::RefreshVisibleRecordLayout(float ContentWidth) -> bool
	{
		const float FontSize = ImGui::GetFontSize();
		if (!bVisibleRecordLayoutDirty
			&& std::abs(VisibleRecordLayoutWidth - ContentWidth) < 0.5f
			&& std::abs(VisibleRecordLayoutFontSize - FontSize) < 0.01f) return false;
		VisibleRecordOffsets.clear();
		VisibleRecordOffsets.reserve(VisibleRecordIndices.size() + 1);
		VisibleRecordOffsets.push_back(0.0f);
		const std::deque<FConsoleRecord>& Records = GetRecords();
		for (const size_t RecordIndex : VisibleRecordIndices)
		{
			const float Height = MeasureConsoleRecordHeight(Records[RecordIndex], ContentWidth)
				+ ImGui::GetStyle().ItemSpacing.y;
			VisibleRecordOffsets.push_back(VisibleRecordOffsets.back() + Height);
		}
		VisibleRecordLayoutWidth = ContentWidth;
		VisibleRecordLayoutFontSize = FontSize;
		bVisibleRecordLayoutDirty = false;
		return true;
	}

	auto FConsolePanel::CopyVisibleRecords() const -> void
	{
		ImGui::SetClipboardText(CopyText().c_str());
	}
}
