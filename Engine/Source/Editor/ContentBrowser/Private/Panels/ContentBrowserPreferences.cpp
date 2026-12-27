#include "Panels/ContentBrowserPanel.h"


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

	auto FContentBrowserPanel::DescribePreferences(ISettingsForm& Form) -> void
	{
		const auto Current = CurrentSettings();
		auto Edit = [this](auto Member) {
			return [this, Member](auto Value) {
				auto Next = CurrentSettings();
				Next.*Member = Value;
				return ApplyPreferences(Next);
			};
		};
		Form.Choice("View mode", {"Grid", "Details"}, Current.ViewMode, Edit(&FPresentationSettings::ViewMode));
		Form.Number("Thumbnail size (px)", Current.IconSize, FPresentationSettings::MinimumIconSize,
			FPresentationSettings::MaximumIconSize, Edit(&FPresentationSettings::IconSize));
		Form.Toggle("Lock Ctrl + wheel resizing", Current.bIconSizeLocked, Edit(&FPresentationSettings::bIconSizeLocked));
		Form.Toggle("Show hidden files and folders", Current.bShowHiddenFiles, Edit(&FPresentationSettings::bShowHiddenFiles));
		Form.Toggle("Automatically save pasted assets", Current.bSaveAssetsOnPaste, Edit(&FPresentationSettings::bSaveAssetsOnPaste));
	}

	auto FContentBrowserPanel::ResetPreferences() -> bool
	{
		FPresentationSettings Next;
		Next.TreeWidth = DirectoryTreeWidth;
		Next.LastDirectory = Model.GetCurrentPhysicalPath().empty() ? Model.GetCurrentVirtualPath() : Model.GetCurrentPhysicalPath();
		return ApplyPreferences(Next);
	}
}
