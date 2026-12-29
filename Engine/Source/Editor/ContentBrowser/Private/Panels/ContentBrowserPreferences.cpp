#include "Panels/ContentBrowserPanel.h"


namespace Durin::ContentBrowser::Private
{
	auto FContentBrowserPanel::IsFavorite(std::string_view Path) const -> bool
	{
		return std::ranges::contains(PresentationSettings.FavoriteFolders, Path);
	}

	auto FContentBrowserPanel::SetFavorite(std::string Path, bool Favorite) -> void
	{
		if (AdmissionState != EAdmissionState::Accepting || Path.empty() || Path == "/") return;
		if (!Path.ends_with('/')) Path += '/';
		if (IsFavorite(Path) == Favorite) return;
		auto Next = CurrentSettings();
		if (Favorite) Next.FavoriteFolders.push_back(std::move(Path));
		else std::erase(Next.FavoriteFolders, Path);
		if (!ApplyPreferences(Next)) SetError("Could not save favorite folders.");
	}

	auto FContentBrowserPanel::CurrentSettings() const -> FPresentationSettings
	{
		FPresentationSettings NextSettings = PresentationSettings;
		NextSettings.ViewMode = static_cast<uint8>(ViewMode);
		NextSettings.IconSize = IconSize;
		NextSettings.bIconSizeLocked = bIconSizeLocked;
		NextSettings.TreeWidth = ManualTreeRatio;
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
		RequestViewUpdate();
		ManualTreeRatio = Next.TreeWidth;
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
		Form.Section("View");
		Form.Choice("View mode", {"Grid", "Details"}, Current.ViewMode, Edit(&FPresentationSettings::ViewMode));
		if (Current.ViewMode == static_cast<uint8>(EContentBrowserViewMode::Grid))
		{
			Form.Number("Thumbnail size (px)", Current.IconSize,
				{.Min = FPresentationSettings::MinimumIconSize, .Max = FPresentationSettings::MaximumIconSize,
					.Precision = 1, .Slider = true},
				Edit(&FPresentationSettings::IconSize));
			Form.Toggle("Lock Ctrl + wheel resizing", Current.bIconSizeLocked, Edit(&FPresentationSettings::bIconSizeLocked));
		}
		Form.Section("Files and assets");
		Form.Toggle("Show hidden files and folders", Current.bShowHiddenFiles, Edit(&FPresentationSettings::bShowHiddenFiles));
		Form.Toggle("Automatically save pasted assets", Current.bSaveAssetsOnPaste, Edit(&FPresentationSettings::bSaveAssetsOnPaste));
	}

	auto FContentBrowserPanel::ResetPreferences() -> bool
	{
		FPresentationSettings Next;
		Next.FavoriteFolders = PresentationSettings.FavoriteFolders;
		Next.LastDirectory = Model.GetCurrentPhysicalPath().empty() ? Model.GetCurrentVirtualPath() : Model.GetCurrentPhysicalPath();
		return ApplyPreferences(Next);
	}
}
