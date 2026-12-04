#include "Lifecycle/LevelDialogPresenter.h"

#include "DObject/AssetPath.h"
#include "MonaImGui.h"

namespace Durin::LevelEditor
{
	auto FLevelDialogPresenter::OpenUnsaved(std::string InMessage) -> void
	{
		bOpenUnsaved = true;
		bOpenSaveAs = false;
		Message = std::move(InMessage);
		Error.clear();
	}

	auto FLevelDialogPresenter::OpenSaveAs() -> void
	{
		bOpenUnsaved = false;
		bOpenSaveAs = true;
		Error.clear();
		PathInput.fill('\0');
	}

	auto FLevelDialogPresenter::DrawUnsaved(bool bActive, const FResolve& Resolve) -> void
	{
		if (std::exchange(bOpenUnsaved, false) && bActive) ImGui::OpenPopup("Unsaved Level");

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
		ImGui::TextWrapped("%s", Message.c_str());
		if (!Error.empty()) ImGui::TextWrapped("%s", Error.c_str());
		if (ImGui::Button("Save")) Decision = EUnsavedLevelDialogDecision::Save;
		ImGui::SameLine();
		if (ImGui::Button("Discard")) Decision = EUnsavedLevelDialogDecision::Discard;
		ImGui::SameLine();
		if (ImGui::Button("Cancel")) Decision = EUnsavedLevelDialogDecision::Cancel;

		if (Decision != EUnsavedLevelDialogDecision::None && Resolve(Decision)) ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
	}

	auto FLevelDialogPresenter::DrawSaveAs(bool bActive, const FSubmitPath& Submit, const std::function<void()>& Cancel) -> void
	{
		if (std::exchange(bOpenSaveAs, false) && bActive) ImGui::OpenPopup("Save Level As");
		if (!ImGui::BeginPopupModal("Save Level As", nullptr,
			ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
		if (!bActive)
		{
			ImGui::CloseCurrentPopup();
			ImGui::EndPopup();
			return;
		}

		ImGui::InputTextWithHint("Package path", "/Game/Maps/Level", PathInput.data(), PathInput.size());
		bool bClose = false;
		if (ImGui::Button("Save"))
		{
			FPackagePath Path;
			if (!FPackagePath::TryCreate(PathInput.data(), Path)) Error = "Enter a valid package path.";
			else bClose = Submit(Path);
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel"))
		{
			Cancel();
			bClose = true;
		}
		if (bClose) ImGui::CloseCurrentPopup();
		else if (!Error.empty()) ImGui::TextWrapped("%s", Error.c_str());
		ImGui::EndPopup();
	}
} // namespace Durin::LevelEditor
