#include "Lifecycle/LevelSaveDialogs.h"

#include "DObject/AssetPath.h"
#include "MonaImGui.h"

namespace Durin::LevelEditor
{
	auto FLevelSaveDialogs::PrepareUnsavedPrompt(std::string InMessage) -> void
	{
		Message = std::move(InMessage);
		Error.clear();
	}

	auto FLevelSaveDialogs::ResetSaveAsForm() -> void
	{
		Error.clear();
		PathInput.fill('\0');
	}

	auto FLevelSaveDialogs::DrawUnsaved(bool bActive, const FResolve& Resolve) -> void
	{
		if (bActive && !ImGui::IsPopupOpen("Unsaved Level"))
			ImGui::OpenPopup("Unsaved Level", ImGuiPopupFlags_NoOpenOverExistingPopup);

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

	auto FLevelSaveDialogs::DrawSaveAs(bool bActive, const FSubmitPath& Submit, const std::function<void()>& Cancel) -> void
	{
		if (bActive && !ImGui::IsPopupOpen("Save Level As"))
			ImGui::OpenPopup("Save Level As", ImGuiPopupFlags_NoOpenOverExistingPopup);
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
