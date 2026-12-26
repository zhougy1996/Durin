#include "Panels/ContentBrowserPanel.h"

#include "MonaImGui.h"

namespace Durin::ContentBrowser::Private
{
	auto FContentBrowserPanel::CurrentSettings() const -> FPresentationSettings
	{
		FPresentationSettings NextSettings = PresentationSettings;
		NextSettings.ViewMode = static_cast<uint8>(ViewMode);
		NextSettings.IconSize = IconSize;
		NextSettings.bIconSizeLocked = bIconSizeLocked;
		NextSettings.TreeWidth = DirectoryTreeWidth;
		NextSettings.bShowHiddenFiles = Model.IsShowingHiddenFiles();
		NextSettings.LastDirectory = Model.GetCurrentPhysicalPath().empty() ? Model.GetCurrentVirtualPath() : Model.GetCurrentPhysicalPath();
		return NextSettings;
	}

	auto FContentBrowserPanel::SaveViewSettings() -> void
	{
		const auto Next = CurrentSettings();
		if (Next == PresentationSettings || Next == FailedSave) return;
		if (SavePresentationSettings && !SavePresentationSettings(Next))
		{
			SetError("Could not save Content Browser settings.");
			RestoreViewSettings(PresentationSettings);
			FailedSave = CurrentSettings();
			return;
		}
		FailedSave.reset();
		PresentationSettings = Next;
	}

	auto FContentBrowserPanel::RestoreViewSettings(const FPresentationSettings& Next) -> void
	{
		DirectoryTreeWidth = Next.TreeWidth;
		ViewMode = static_cast<EContentBrowserViewMode>(Next.ViewMode);
		IconSize = Next.IconSize;
		bIconSizeLocked = Next.bIconSizeLocked;
		Model.SetShowHiddenFiles(Next.bShowHiddenFiles);
	}

	auto FContentBrowserPanel::ApplyPreferences(const FPresentationSettings& Next) -> bool
	{
		if (!SavePresentationSettings || !SavePresentationSettings(Next)) return false;
		RestoreViewSettings(Next);
		FailedSave.reset();
		PresentationSettings = Next;
		return true;
	}

	auto FContentBrowserPanel::DrawPreferences(std::string& OutError) -> void
	{
		auto Next = CurrentSettings();
		int Mode = Next.ViewMode;
		ImGui::SeparatorText("Presentation");
		ImGui::SetNextItemWidth(MonaImGui::ScaleUI(220.0f));
		bool bChanged = ImGui::Combo("View mode", &Mode, "Grid\0Details\0");
		Next.ViewMode = static_cast<uint8>(Mode);
		ImGui::SetNextItemWidth(MonaImGui::ScaleUI(220.0f));
		bChanged |= ImGui::SliderFloat("Thumbnail size", &Next.IconSize, FPresentationSettings::MinimumIconSize, FPresentationSettings::MaximumIconSize, "%.0f px", ImGuiSliderFlags_AlwaysClamp);
		bChanged |= ImGui::Checkbox("Lock Ctrl + wheel resizing", &Next.bIconSizeLocked);
		bChanged |= ImGui::Checkbox("Show hidden files and folders", &Next.bShowHiddenFiles);
		ImGui::SeparatorText("Asset operations");
		bChanged |= ImGui::Checkbox("Automatically save pasted assets", &Next.bSaveAssetsOnPaste);
		if (bChanged) OutError = ApplyPreferences(Next) ? std::string{} : "Could not save Content Browser preferences.";
	}

	auto FContentBrowserPanel::ResetPreferences() -> bool
	{
		FPresentationSettings Next;
		Next.TreeWidth = DirectoryTreeWidth;
		Next.LastDirectory = Model.GetCurrentPhysicalPath().empty() ? Model.GetCurrentVirtualPath() : Model.GetCurrentPhysicalPath();
		return ApplyPreferences(Next);
	}
}
