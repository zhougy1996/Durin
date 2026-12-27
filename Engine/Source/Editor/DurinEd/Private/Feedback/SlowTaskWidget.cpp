#include "Feedback/SlowTaskWidget.h"
#include "MonaImGui.h"

namespace Durin
{
	namespace
	{
		constexpr float ProgressWidth = 360.0f;

		auto ShowDetails(const FSlowTaskSnapshot& Task) -> void
		{
			if (!Task.Details.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", Task.Details.c_str());
		}

		auto DrawProgressBar(const FSlowTaskSnapshot& Task, float Height) -> void
		{
			const float Fraction = Task.Fraction ? static_cast<float>(*Task.Fraction) : -1.0f - static_cast<float>(ImGui::GetTime());
			ImGui::ProgressBar(Fraction, ImVec2(MonaImGui::ScaleUI(ProgressWidth), MonaImGui::ScaleUI(Height)), "");
		}

		auto DrawProgressFooter(const FSlowTaskSnapshot& Task, float ContentLeft, bool bShowCancel, bool bShowElapsed) -> bool
		{
			if (bShowElapsed)
			{
				ImGui::SetCursorPosX(ContentLeft);
				ImGui::AlignTextToFramePadding();
				ImGui::TextDisabled("%.1f s elapsed", Task.ElapsedSeconds);
			}
			if (!bShowCancel || !Task.bCanCancel) return false;
			constexpr float ButtonWidth = 70.f;
			const float ButtonLeft = ContentLeft + MonaImGui::ScaleUI(ProgressWidth - ButtonWidth);
			if (bShowElapsed) ImGui::SameLine(ButtonLeft);
			else ImGui::SetCursorPosX(ButtonLeft);
			ImGui::BeginDisabled(Task.bCancelRequested);
			const bool bCancel = ImGui::Button(Task.bCancelRequested ? "Canceling" : "Cancel", ImVec2(MonaImGui::ScaleUI(ButtonWidth), 0.0f));
			ImGui::EndDisabled();
			return bCancel;
		}
	}

	auto DrawSlowTaskProgress(const FSlowTaskSnapshot& Task, bool bShowCancel, bool bShowElapsed) -> bool
	{
		const float ContentLeft = ImGui::GetCursorPosX();
		const float Width = MonaImGui::ScaleUI(ProgressWidth);
		const auto CenterText = [&](const std::string& Text) {
			ImGui::SetCursorPosX(ContentLeft + std::max(0.0f, (Width - ImGui::CalcTextSize(Text.c_str()).x) * 0.5f));
			const ImVec2 Position = ImGui::GetCursorScreenPos();
			ImGui::PushClipRect(Position, ImVec2(Position.x + Width, Position.y + ImGui::GetTextLineHeight()), true);
			ImGui::TextUnformatted(Text.c_str());
			ImGui::PopClipRect();
			ShowDetails(Task);
		};
		if (!Task.Title.empty() && Task.Title != Task.Message)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
			CenterText(Task.Title);
			ImGui::PopStyleColor();
			ImGui::Spacing();
		}
		CenterText(Task.Message);
		ImGui::Spacing();
		ImGui::SetCursorPosX(ContentLeft);
		DrawProgressBar(Task, 8.0f);
		ImGui::Spacing();
		return DrawProgressFooter(Task, ContentLeft, bShowCancel, bShowElapsed);
	}
}
