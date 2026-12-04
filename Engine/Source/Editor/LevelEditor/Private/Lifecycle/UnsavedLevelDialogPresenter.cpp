#include "Lifecycle/UnsavedLevelDialogPresenter.h"

#include "MonaImGui.h"

namespace Durin::LevelEditor
{
	auto FUnsavedLevelDialogPresenter::Draw(bool bActive, bool bRequestOpen, std::string_view Message, std::string_view Error, const FResolve& Resolve)
		-> void
	{
		if (bRequestOpen) ImGui::OpenPopup("Unsaved Level");

		if (!ImGui::BeginPopupModal(
			"Unsaved Level",
			nullptr,
			ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings))
			return;
		if (!bActive)
		{
			ImGui::CloseCurrentPopup();
			ImGui::EndPopup();
			return;
		}

		auto Decision = EUnsavedLevelDialogDecision::None;
		ImGui::TextWrapped("%.*s", static_cast<int>(Message.size()), Message.data());
		if (!Error.empty()) ImGui::TextWrapped("%.*s", static_cast<int>(Error.size()), Error.data());
		if (ImGui::Button("Save")) Decision = EUnsavedLevelDialogDecision::Save;
		ImGui::SameLine();
		if (ImGui::Button("Discard")) Decision = EUnsavedLevelDialogDecision::Discard;
		ImGui::SameLine();
		if (ImGui::Button("Cancel")) Decision = EUnsavedLevelDialogDecision::Cancel;

		if (Decision != EUnsavedLevelDialogDecision::None && Resolve(Decision)) ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
	}
} // namespace Durin::LevelEditor
